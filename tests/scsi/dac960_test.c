/*
 * Tests of the Mylex DAC960M emulation (src/scsi/scsi_dac960.c).
 *
 * The file is included whole and linked against fake 86Box services: guest
 * memory, a timer list that runs only when told to, a directory for the NVR
 * file, and fake SCSI disks that hand the card buffers of exactly the size
 * a command needs, so that AddressSanitizer catches an overrun. Commands go
 * through the mailbox, the attention port and the status registers as a
 * host would send them, and states are read back with the card's own
 * commands (07h, 14h, 0Ch) where the guest can see them.
 *
 * Usage: dac960_tests [seed [fuzz-rounds]]
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "../../src/scsi/scsi_dac960.c"

#include <assert.h>
#include <unistd.h>
#include <sys/stat.h>

/* ---- fake services ------------------------------------------------------ */

#define GMEM_SIZE (16 << 20)
static uint8_t *gmem;

void
dma_bm_read(uint32_t a, uint8_t *d, uint32_t n, int ts)
{
    (void) ts;
    for (uint32_t i = 0; i < n; i++)
        d[i] = gmem[(a + i) & (GMEM_SIZE - 1)];
}

void
dma_bm_write(uint32_t a, const uint8_t *d, uint32_t n, int ts)
{
    (void) ts;
    for (uint32_t i = 0; i < n; i++)
        gmem[(a + i) & (GMEM_SIZE - 1)] = d[i];
}

void
picint_common(uint16_t num, int level, int set, uint8_t *st)
{
    (void) num;
    (void) level;
    (void) set;
    (void) st;
}

typedef struct {
    pc_timer_t *t;
    void (*cb)(void *);
    void *priv;
    int   on;
} ftimer_t;
static ftimer_t timers[4];
static int      ntimers;

static ftimer_t *
ft(pc_timer_t *t)
{
    for (int i = 0; i < ntimers; i++)
        if (timers[i].t == t)
            return &timers[i];
    return NULL;
}

void
timer_add(pc_timer_t *t, void (*cb)(void *), void *priv, int start)
{
    ftimer_t *f = ft(t);

    if (f == NULL) {
        assert(ntimers < 4);
        f = &timers[ntimers++];
    }
    f->t    = t;
    f->cb   = cb;
    f->priv = priv;
    f->on   = start;
}

void
timer_disable(pc_timer_t *t)
{
    ftimer_t *f = ft(t);

    if (f != NULL)
        f->on = 0;
}

void
timer_on_auto(pc_timer_t *t, double period)
{
    ftimer_t *f = ft(t);

    (void) period;
    assert(f != NULL);
    f->on = 1;
}

/* Run a timer once if it is armed. */
static int
fire(pc_timer_t *t)
{
    ftimer_t *f = ft(t);

    if ((f == NULL) || !f->on)
        return 0;
    f->on = 0;
    f->cb(f->priv);
    return 1;
}

static char nvr_dir[256];
static char nvr_file[512];

FILE *
nvr_fopen(char *s, char *m)
{
    char p[512];

    snprintf(p, sizeof(p), "%s/%s", nvr_dir, s);
    return fopen(p, m);
}

static void (*mca_w)(uint16_t, uint8_t, void *);

uint8_t
mca_add(uint8_t (*r)(uint16_t, void *), void (*w)(uint16_t, uint8_t, void *), uint8_t (*fb)(void *),
        void (*rst)(void *), void *priv)
{
    (void) r;
    (void) fb;
    (void) rst;
    (void) priv;
    mca_w = w;
    return 0;
}

void
io_sethandler(uint16_t base, uint16_t size, uint8_t (*ib)(uint16_t, void *), uint16_t (*iw)(uint16_t, void *),
              uint32_t (*il)(uint16_t, void *), void (*ob)(uint16_t, uint8_t, void *),
              void (*ow)(uint16_t, uint16_t, void *), void (*ol)(uint16_t, uint32_t, void *), void *priv)
{
    (void) base, (void) size, (void) ib, (void) iw, (void) il, (void) ob, (void) ow, (void) ol, (void) priv;
}

void
io_removehandler(uint16_t base, uint16_t size, uint8_t (*ib)(uint16_t, void *), uint16_t (*iw)(uint16_t, void *),
                 uint32_t (*il)(uint16_t, void *), void (*ob)(uint16_t, uint8_t, void *),
                 void (*ow)(uint16_t, uint16_t, void *), void (*ol)(uint16_t, uint32_t, void *), void *priv)
{
    (void) base, (void) size, (void) ib, (void) iw, (void) il, (void) ob, (void) ow, (void) ol, (void) priv;
}

void
mem_mapping_add(mem_mapping_t *m, uint32_t base, uint32_t size,
                uint8_t (*rb)(uint32_t, void *), uint16_t (*rw_)(uint32_t, void *), uint32_t (*rl)(uint32_t, void *),
                void (*wb)(uint32_t, uint8_t, void *), void (*ww)(uint32_t, uint16_t, void *),
                void (*wl)(uint32_t, uint32_t, void *), uint8_t *exec, uint32_t flags, void *priv)
{
    (void) m, (void) base, (void) size, (void) rb, (void) rw_, (void) rl, (void) wb, (void) ww, (void) wl;
    (void) exec, (void) flags, (void) priv;
}

void
mem_mapping_set_addr(mem_mapping_t *m, uint32_t base, uint32_t size)
{
    (void) m, (void) base, (void) size;
}

void
mem_mapping_disable(mem_mapping_t *m)
{
    (void) m;
}

void
mem_mapping_enable(mem_mapping_t *m)
{
    (void) m;
}

static int rom_fail;

int
rom_init(rom_t *r, const char *fn, uint32_t addr, int sz, int mask, int off, uint32_t flags)
{
    (void) fn, (void) addr, (void) mask, (void) off, (void) flags;
    if (rom_fail) {
        r->rom = NULL;
        return -1;
    }
    r->rom = calloc(1, sz);
    r->sz  = sz;
    return 0;
}

int
rom_present(const char *fn)
{
    (void) fn;
    return 1;
}

int
device_get_instance(void)
{
    return 1;
}

uint8_t
scsi_get_bus(void)
{
    return 0;
}

void
scsi_bus_set_speed(uint8_t bus, double speed)
{
    (void) bus, (void) speed;
}

/* Fake disks on bus 0. */
scsi_device_t scsi_devices[SCSI_BUS_MAX][SCSI_ID_MAX];

typedef struct {
    int      present;
    int      fail; /* every command fails */
    int      fail_read;  /* READ (10) fails */
    int      fail_write; /* WRITE (10) fails */
    int      ua;   /* the next command reports a unit attention */
    uint32_t sectors;
    uint8_t *data;
    uint32_t pend_lba;
    uint32_t pend_n;
    int      pend_write;
} fdisk_t;
static fdisk_t        disks[SCSI_ID_MAX];
static scsi_common_t *commons[SCSI_ID_MAX];

static int
idx_of(const scsi_device_t *d)
{
    return (int) (d - scsi_devices[0]);
}

int
scsi_device_present(scsi_device_t *d)
{
    const int i = idx_of(d);

    return (i >= 0) && (i < SCSI_ID_MAX) && disks[i].present;
}

void
scsi_device_identify(scsi_device_t *d, uint8_t lun)
{
    (void) d, (void) lun;
}

double
scsi_device_get_callback(scsi_device_t *d)
{
    (void) d;
    return 10.0;
}

/* A buffer of exactly n bytes, so that ASan sees an overrun. It is filled
   with A5h, standing for what a real device's buffer held before. */
static void
setbuf_(scsi_device_t *d, uint32_t n)
{
    free(d->sc->temp_buffer);
    d->sc->temp_buffer    = malloc(n ? n : 1);
    d->sc->temp_buffer_sz = n;
    d->buffer_length      = (int32_t) n;
    memset(d->sc->temp_buffer, 0xa5, n ? n : 1);
}

void
scsi_device_command_phase0(scsi_device_t *d, uint8_t *cdb)
{
    fdisk_t *k = &disks[idx_of(d)];

    d->status = SCSI_STATUS_OK;
    if (k->fail)
        goto check;
    /* As 86Box's disk does after it is put in while the machine runs. */
    if (k->ua && (cdb[0] != 0x03) && (cdb[0] != 0x12)) {
        k->ua = 0;
        goto check;
    }
    switch (cdb[0]) {
        case 0x25: /* READ CAPACITY */
            setbuf_(d, 8);
            d->sc->temp_buffer[0] = (k->sectors - 1) >> 24;
            d->sc->temp_buffer[1] = (k->sectors - 1) >> 16;
            d->sc->temp_buffer[2] = (k->sectors - 1) >> 8;
            d->sc->temp_buffer[3] = (k->sectors - 1);
            d->sc->temp_buffer[4] = 0;
            d->sc->temp_buffer[5] = 0;
            d->sc->temp_buffer[6] = 2;
            d->sc->temp_buffer[7] = 0;
            d->phase              = SCSI_PHASE_DATA_IN;
            return;
        case 0x03: /* REQUEST SENSE */
            setbuf_(d, MIN(cdb[4], 18));
            memset(d->sc->temp_buffer, 0x70, d->buffer_length);
            d->phase = SCSI_PHASE_DATA_IN;
            return;
        case 0x28: /* READ (10) */
        case 0x2a: /* WRITE (10) */
            {
                const uint32_t lba = ((uint32_t) cdb[2] << 24) | (cdb[3] << 16) | (cdb[4] << 8) | cdb[5];
                const uint32_t n   = (cdb[7] << 8) | cdb[8];

                if ((((uint64_t) lba + n) > k->sectors) || (n == 0))
                    goto check;
                if ((cdb[0] == 0x28) ? k->fail_read : k->fail_write)
                    goto check;
                setbuf_(d, n * 512);
                k->pend_lba   = lba;
                k->pend_n     = n;
                k->pend_write = (cdb[0] == 0x2a);
                if (!k->pend_write) {
                    memcpy(d->sc->temp_buffer, k->data + (size_t) lba * 512, (size_t) n * 512);
                    d->phase = SCSI_PHASE_DATA_IN;
                } else
                    d->phase = SCSI_PHASE_DATA_OUT;
                return;
            }
        default:
            break;
    }
check:
    d->status        = SCSI_STATUS_CHECK_CONDITION;
    d->phase         = SCSI_PHASE_STATUS;
    d->buffer_length = 0;
}

void
scsi_device_command_phase1(scsi_device_t *d)
{
    fdisk_t *k = &disks[idx_of(d)];

    if ((d->phase == SCSI_PHASE_DATA_OUT) && k->pend_write)
        memcpy(k->data + (size_t) k->pend_lba * 512, d->sc->temp_buffer, (size_t) k->pend_n * 512);
    k->pend_write = 0;
    d->phase      = SCSI_PHASE_STATUS;
}

/* ---- checks ------------------------------------------------------------- */

static int checks;
static int fails;

#define CHECK(c, ...)                                     \
    do {                                                  \
        checks++;                                         \
        if (!(c)) {                                       \
            fails++;                                      \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

/* ---- the card, as a host drives it --------------------------------------- */

#define BUF       0x100000 /* guest buffer for data and replies */
#define DSZ       20480    /* 10 MB disks */
#define LOST      0xdead   /* no completion came back */
#define ST_REBUILD_ONLINE  0x0002 /* asked to rebuild a disk that is not dead */
#define ST_REBUILD_NO_SRC  0x0002 /* the drive is offline, or the other members can't be read */
#define ST_REBUILD_NEW_BAD 0x0004 /* the disk being rebuilt is gone, too small or can't be written */
#define ST_NONE_RUNNING   0x0105

static dac960_t *dev;

static void
disk_new(uint8_t id, uint32_t sectors)
{
    free(disks[id].data);
    disks[id].sectors        = sectors;
    disks[id].data           = calloc(sectors, 512);
    disks[id].present        = 1;
    disks[id].fail           = 0;
    disks[id].fail_read      = 0;
    disks[id].fail_write     = 0;
    disks[id].ua             = 0;
    scsi_devices[0][id].type = SCSI_FIXED_DISK;
    if (commons[id] == NULL)
        commons[id] = calloc(1, sizeof(scsi_common_t));
    scsi_devices[0][id].sc = commons[id];
}

/* Power the card on, as at the start of a session: it reads its NVR file. */
static void
card_on(void)
{
    static const device_t info = { .internal_name = "dac960m_ibm", .local = 0xbb };

    ntimers = 0;
    dev     = dac960_mca_init(&info);
    if (dev != NULL)
        mca_w(0x102, 0x01, dev);
}

static void
card_off(void)
{
    if (dev != NULL)
        dac960_close(dev);
    dev = NULL;
}

static void
restart(void)
{
    card_off();
    card_on();
}

/* A new card with no NVR file and no disks. */
static void
fresh(void)
{
    card_off();
    unlink(nvr_file);
    for (int i = 0; i < SCSI_ID_MAX; i++)
        disks[i].present = 0;
    card_on();
}

/* Post one command and wait for its completion as the host would. */
static uint16_t
cmd(const uint8_t *mbox)
{
    uint16_t st;

    memcpy(&dev->ram[RAM_MAILBOX], mbox, 13);
    dac960_io_write(dev->io_base + REG_ATTENTION, ATTN_NEW_COMMAND, dev);
    for (int guard = 0; !(dev->status & STAT_COMPLETE); guard++) {
        assert(guard < 100);
        if (!fire(&dev->timer))
            return LOST;
    }
    st = dev->ram[RAM_STATUS] | (dev->ram[RAM_STATUS + 1] << 8);
    dac960_io_write(dev->io_base + REG_ATTENTION, ATTN_STATUS_ACK, dev);
    return st;
}

static uint16_t
cmd_buf(uint8_t op, uint8_t b2, uint8_t b3, uint8_t b4, uint8_t b7)
{
    const uint8_t m[13] = { op, 0x42, b2, b3, b4, 0, 0, b7, BUF & 0xff, (BUF >> 8) & 0xff, (BUF >> 16) & 0xff, 0, 0 };

    return cmd(m);
}

static uint16_t
rw(int write, uint8_t drive, uint32_t lba, uint32_t count, const uint8_t *data, uint8_t *out)
{
    const uint8_t m[13] = { write ? 0x03 : 0x02, 0x11, count & 0xff, ((count >> 8) & 7) | ((lba >> 24) << 6),
                            lba & 0xff, (lba >> 8) & 0xff, (lba >> 16) & 0xff, drive,
                            BUF & 0xff, (BUF >> 8) & 0xff, (BUF >> 16) & 0xff, 0, 0 };
    uint16_t      st;

    if (write)
        memcpy(gmem + BUF, data, (size_t) count * 512);
    st = cmd(m);
    if (!write && (out != NULL))
        memcpy(out, gmem + BUF, (size_t) count * 512);
    return st;
}

static uint16_t
enquiry(void)
{
    return cmd_buf(0x05, 0, 0, 0, 0);
}

static uint16_t
start_dev(uint8_t id, uint8_t state)
{
    return cmd_buf(0x10, id / 8, id % 8, state, 0);
}

static uint16_t
rebuild(uint8_t id, int wait)
{
    return cmd_buf(wait ? 0x09 : 0x16, id / 8, id % 8, 0, 0);
}

static uint16_t
rebuild_stat(void)
{
    return cmd_buf(0x0c, 0, 0, 0, 0);
}

static void
run_rebuild(void)
{
    for (int g = 0; dev->rb_active; g++) {
        assert(g < 1000000);
        fire(&dev->rb_timer);
    }
}

/* The configuration as 07h returns it, with the current states. */
static uint8_t gcfg[CFG_SIZE];

static uint16_t
read_cfg(void)
{
    const uint16_t st = cmd_buf(0x07, 0, 0, 0, 0);

    memcpy(gcfg, gmem + BUF, CFG_SIZE);
    return st;
}

static uint8_t
g_sd_state(int i)
{
    read_cfg();
    return gcfg[CFG_SD_OFFSET + (i * CFG_SD_SIZE)];
}

static uint8_t
g_pd_state(uint8_t id)
{
    read_cfg();
    return gcfg[CFG_PD_OFFSET + ((((id / 8) * DAC_TARGETS) + (id % 8)) * CFG_PD_SIZE) + 3];
}

/* 14h: byte 0 present, byte 3 state. Returns FFh for a disk not there. */
static uint8_t
dev_state(uint8_t id)
{
    cmd_buf(0x14, id / 8, id % 8, 0, 0);
    return gmem[BUF] ? gmem[BUF + 3] : 0xff;
}

/* Configurations written through 06h. */
static uint8_t cfgb[CFG_SIZE];

static void
cfg_clear(void)
{
    memset(cfgb, 0, sizeof(cfgb));
}

static uint8_t *
cfg_pd(uint8_t id)
{
    return &cfgb[CFG_PD_OFFSET + ((((id / 8) * DAC_TARGETS) + (id % 8)) * CFG_PD_SIZE)];
}

static void
cfg_sd(int i, uint8_t level, int narms, const uint8_t *ids, uint32_t start, uint32_t size)
{
    uint8_t *c = &cfgb[CFG_SD_OFFSET + (i * CFG_SD_SIZE)];

    if (cfgb[0] < (i + 1))
        cfgb[0] = i + 1;
    c[0] = SD_ONLINE;
    c[1] = level;
    c[2] = narms;
    for (int k = 0; k < narms; k++) {
        uint8_t *a = c + 4 + (k * CFG_ARM_SIZE);
        uint8_t *pd = cfg_pd(ids[k]);

        a[0] = 1;
        a[4] = ids[k] / 8;
        a[5] = ids[k] % 8;
        dac960_put32(&a[8], start);
        dac960_put32(&a[12], size);
        pd[0] = 1;
        pd[1] = 0xf1;
        pd[3] = PD_ONLINE;
    }
}

static void
cfg_arm_size(int i, int k, uint32_t size)
{
    dac960_put32(&cfgb[CFG_SD_OFFSET + (i * CFG_SD_SIZE) + 4 + (k * CFG_ARM_SIZE) + 12], size);
}

static void
cfg_spare(uint8_t id)
{
    uint8_t *pd = cfg_pd(id);

    pd[0] = 1;
    pd[1] = 0xf1;
    pd[3] = PD_STANDBY;
}

static uint16_t
write_block(const uint8_t *block)
{
    memcpy(gmem + BUF, block, CFG_SIZE);
    return cmd_buf(0x06, 0, 0, 0, 0);
}

static uint16_t
cfg_write(void)
{
    return write_block(cfgb);
}

/* ---- what each system drive should hold ---------------------------------- */

static uint8_t *shadow[DAC_MAX_SYSDRIVES];
static uint32_t shsize[DAC_MAX_SYSDRIVES];
static uint8_t  wbuf[2048 * 512];
static uint8_t  rbuf[2048 * 512];

static void
shadow_reset(void)
{
    enquiry();
    for (int i = 0; i < DAC_MAX_SYSDRIVES; i++) {
        free(shadow[i]);
        shadow[i] = NULL;
        shsize[i] = 0;
    }
    for (int i = 0; i < dev->nsys; i++) {
        shsize[i] = dev->sd[i].size;
        shadow[i] = calloc(shsize[i] ? shsize[i] : 1, 512); /* blank disks read as zero at every level */
    }
}

/* Write random data over the whole drive, so no part of it is still zero. */
static void
fill(int drive)
{
    for (uint32_t l = 0; l < shsize[drive]; l += 256) {
        const uint32_t n = MIN(256, shsize[drive] - l);

        for (uint32_t j = 0; j < n * 512; j++)
            wbuf[j] = rand();
        CHECK(rw(1, drive, l, n, wbuf, NULL) == 0, "fill drive %d at %u", drive, l);
        memcpy(shadow[drive] + (size_t) l * 512, wbuf, (size_t) n * 512);
    }
}

/* Random reads and writes, checked against the shadow. Returns how many
   failed or read back wrong. */
static int
random_io(int drive, int nops)
{
    int bad = 0;

    for (int i = 0; i < nops; i++) {
        uint32_t cnt = 1 + rand() % 300;
        uint32_t lba;

        if (cnt > shsize[drive])
            cnt = shsize[drive];
        lba = rand() % (shsize[drive] - cnt + 1);
        if (rand() & 1) {
            for (uint32_t j = 0; j < cnt * 512; j++)
                wbuf[j] = rand();
            if (rw(1, drive, lba, cnt, wbuf, NULL) == 0)
                memcpy(shadow[drive] + (size_t) lba * 512, wbuf, (size_t) cnt * 512);
            else
                bad++;
        } else if ((rw(0, drive, lba, cnt, NULL, rbuf) != 0) ||
                   memcmp(rbuf, shadow[drive] + (size_t) lba * 512, (size_t) cnt * 512))
            bad++;
    }
    return bad;
}

/* Read the whole drive back. Returns the number of 256-sector blocks that
   failed or differ. */
static int
verify_all(int drive)
{
    int bad = 0;

    for (uint32_t lba = 0; lba < shsize[drive]; lba += 256) {
        const uint32_t cnt = MIN(256, shsize[drive] - lba);

        if (rw(0, drive, lba, cnt, NULL, rbuf) || memcmp(rbuf, shadow[drive] + (size_t) lba * 512, (size_t) cnt * 512))
            bad++;
    }
    return bad;
}

/* Raw check of the images: every RAID 5 row XORs to zero, every RAID 1
   slot pair is equal. */
static int
raw_check(int drive)
{
    const dac960_sd_t *sd  = &dev->sd[drive];
    int                bad = 0;
    uint8_t            acc[512];

    if (sd->level == 5) {
        const uint32_t rows = shsize[drive] / (DAC_STRIPE * (sd->narms - 1));

        for (uint32_t s = 0; s < rows * DAC_STRIPE; s++) {
            memset(acc, 0, 512);
            for (int k = 0; k < sd->narms; k++)
                dac960_xor(acc, disks[sd->arm[k].id].data + ((size_t) sd->arm[k].start + s) * 512, 512);
            for (int j = 0; j < 512; j++)
                if (acc[j]) {
                    bad++;
                    break;
                }
        }
    } else if (sd->level == 1) {
        for (uint32_t u = 0; u < shsize[drive] / DAC_STRIPE; u++) {
            const uint32_t      s0 = 2 * u;
            const uint32_t      s1 = s0 + 1;
            const dac960_arm_t *a0 = &sd->arm[s0 % sd->narms];
            const dac960_arm_t *a1 = &sd->arm[s1 % sd->narms];

            if (memcmp(disks[a0->id].data + ((size_t) a0->start + (s0 / sd->narms) * DAC_STRIPE) * 512,
                       disks[a1->id].data + ((size_t) a1->start + (s1 / sd->narms) * DAC_STRIPE) * 512,
                       DAC_STRIPE * 512))
                bad++;
        }
    }
    return bad;
}

static const uint8_t ids7[7] = { 0, 1, 2, 3, 8, 9, 10 };

/* One redundant drive of the given level over n disks, filled with data. */
static void
setup_drive(uint8_t level, int n)
{
    fresh();
    for (int k = 0; k < n; k++)
        disk_new(ids7[k], DSZ);
    cfg_clear();
    cfg_sd(0, level, n, ids7, 0, DSZ);
    CHECK(cfg_write() == 0, "configuration accepted");
    shadow_reset();
    fill(0);
}

static const char *
level_name(uint8_t level, int n)
{
    static char s[32];

    snprintf(s, sizeof(s), "RAID %d x%d%s", level, n, ((level == 1) && (n > 2)) ? " hybrid" : "");
    return s;
}

/* ---- tests --------------------------------------------------------------- */

/* Random I/O at every level against a shadow copy, then for the redundant
   ones: lose a member, degraded I/O, the stale disk put back stays dead,
   replace it and rebuild in the background with I/O going on, then lose a
   different member to prove the rebuilt disk holds its share. */
static void
t_levels(void)
{
    static const struct {
        uint8_t level;
        int     n;
    } L[] = {
        { 0, 3 }, { 1, 2 }, { 1, 3 }, { 1, 5 }, { 5, 3 }, { 5, 4 }, { 5, 7 },
    };

    for (unsigned t = 0; t < sizeof(L) / sizeof(L[0]); t++) {
        const char   *name   = level_name(L[t].level, L[t].n);
        const uint8_t victim = ids7[1];
        int           b;

        fresh();
        for (int k = 0; k < L[t].n; k++)
            disk_new(ids7[k], DSZ);
        cfg_clear();
        cfg_sd(0, L[t].level, L[t].n, ids7, 0, DSZ - 100);
        CHECK(cfg_write() == 0, "%s: configuration", name);
        shadow_reset();
        b = random_io(0, 1500);
        CHECK(b == 0, "%s: random I/O, %d bad", name, b);
        CHECK(raw_check(0) == 0, "%s: parity or mirror on the images", name);

        if (L[t].level == 0) {
            printf("ok   %s\n", name);
            continue;
        }

        disks[victim].present = 0;
        CHECK(g_sd_state(0) == SD_CRITICAL, "%s: critical after losing a member", name);
        b = random_io(0, 800);
        CHECK(b == 0, "%s: degraded I/O, %d bad", name, b);

        disks[victim].present = 1;
        enquiry();
        CHECK(g_pd_state(victim) == PD_DEAD, "%s: the stale disk stays dead", name);
        CHECK(dev_state(victim) == PD_DEAD, "%s: 14h reports the stale disk dead", name);
        CHECK(verify_all(0) == 0, "%s: data after the stale disk is back", name);

        CHECK(start_dev(victim, PD_WRONLY) == 0, "%s: replace", name);
        CHECK(dev_state(victim) == PD_WRONLY, "%s: 14h reports the replaced disk write-only", name);
        CHECK(rebuild(victim, 0) == 0, "%s: start rebuild", name);
        for (int steps = 0; dev->rb_active; steps++) {
            fire(&dev->rb_timer);
            if ((steps % 3) == 0) {
                b = random_io(0, 20);
                CHECK(b == 0, "%s: I/O during rebuild, %d bad", name, b);
            }
        }
        CHECK(g_pd_state(victim) == PD_ONLINE, "%s: disk online after rebuild", name);
        CHECK(dev_state(victim) == PD_ONLINE, "%s: 14h reports the disk online", name);
        CHECK(g_sd_state(0) == SD_ONLINE, "%s: drive online after rebuild", name);
        CHECK(verify_all(0) == 0, "%s: data after rebuild", name);
        CHECK(raw_check(0) == 0, "%s: images after rebuild", name);

        disks[ids7[0]].present = 0;
        enquiry(); /* the card notices a missing disk when it next looks */
        CHECK(verify_all(0) == 0, "%s: data with the rebuilt disk standing in", name);
        printf("ok   %s, degraded, stale disk, rebuild\n", name);
    }
}

/* M1: two members lost, one replaced and rebuilt. Nothing can restore it:
   09h returns 0004h, the disk stays dead, the drive stays offline. */
static void
t_double_failure(uint8_t level, int n)
{
    const char   *name = level_name(level, n);
    const uint8_t a    = ids7[n - 2];
    const uint8_t b    = ids7[n - 1];
    uint16_t      st;

    setup_drive(level, n);
    disks[a].present = 0;
    disks[b].present = 0;
    CHECK(g_sd_state(0) == SD_OFFLINE, "%s: offline after losing two members", name);
    CHECK(rw(0, 0, 0, 8, NULL, rbuf) != 0, "%s: offline drive refuses reads", name);

    disk_new(a, DSZ); /* blank replacement */
    CHECK(start_dev(a, PD_WRONLY) == 0, "%s: replace", name);
    st = rebuild(a, 1);
    CHECK(st == ST_REBUILD_NO_SRC, "%s: 09h returns %04x, not 0002h", name, st);
    CHECK(g_pd_state(a) == PD_DEAD, "%s: disk %02x after the rebuild, not dead", name, g_pd_state(a));
    CHECK(dev_state(a) == PD_DEAD, "%s: 14h reports %02x, not dead", name, dev_state(a));
    CHECK(g_sd_state(0) == SD_OFFLINE, "%s: drive %02x after the rebuild, not offline", name, g_sd_state(0));
    CHECK(rw(0, 0, 0, 8, NULL, rbuf) != 0, "%s: reads still refused", name);

    /* The same through 16h, DACMCF's way, with the other disk. */
    disk_new(b, DSZ);
    CHECK(start_dev(b, PD_WRONLY) == 0, "%s: replace the other", name);
    st = rebuild(b, 0);
    CHECK(st == ST_REBUILD_NO_SRC, "%s: 16h returns %04x, not 0002h at once", name, st);
    for (int g = 0; (rebuild_stat() == 0) && (g < 100000); g++)
        fire(&dev->rb_timer);
    CHECK(dev_state(b) == PD_DEAD, "%s: after 16h, 14h reports %02x, not dead", name, dev_state(b));
    CHECK(g_sd_state(0) == SD_OFFLINE, "%s: after 16h, drive not offline", name);
    CHECK(rw(0, 0, 0, 8, NULL, rbuf) != 0, "%s: after 16h, reads still refused", name);
    printf("ok   %s, double failure, rebuild fails\n", name);
}

/* M1: a second member dies part-way through a background rebuild. The
   half-rebuilt disk must not come online. The host polls 0Ch as DACMCF
   does and then looks at the disk with 14h. */
static void
t_failure_during_rebuild(uint8_t level, int n)
{
    const char   *name   = level_name(level, n);
    const uint8_t victim = ids7[n - 1];
    const uint8_t second = ids7[0];
    int           g;

    setup_drive(level, n);
    disks[victim].present = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: critical", name);
    disk_new(victim, DSZ);
    CHECK(start_dev(victim, PD_WRONLY) == 0, "%s: replace", name);
    CHECK(rebuild(victim, 0) == 0, "%s: start rebuild", name);
    fire(&dev->rb_timer);
    fire(&dev->rb_timer);
    CHECK(dev->rb_active, "%s: rebuild still running part-way", name);
    CHECK(rebuild_stat() == 0, "%s: 0Ch reports progress", name);

    disks[second].present = 0;
    for (g = 0; (rebuild_stat() == 0) && (g < 100000); g++)
        fire(&dev->rb_timer);
    CHECK(rebuild_stat() == ST_NONE_RUNNING, "%s: 0Ch reports no rebuild running", name);
    CHECK(dev_state(victim) == PD_DEAD, "%s: 14h reports the half-rebuilt disk %02x, not dead", name,
          dev_state(victim));
    CHECK(g_pd_state(victim) == PD_DEAD, "%s: half-rebuilt disk not dead in the configuration", name);
    CHECK(g_sd_state(0) == SD_OFFLINE, "%s: drive %02x, not offline", name, g_sd_state(0));
    CHECK(rw(0, 0, 0, 8, NULL, rbuf) != 0, "%s: reads refused", name);

    /* The same, left to the rebuild timer. */
    setup_drive(level, n);
    disks[victim].present = 0;
    enquiry();
    disk_new(victim, DSZ);
    start_dev(victim, PD_WRONLY);
    rebuild(victim, 0);
    fire(&dev->rb_timer);
    disks[second].present = 0;
    run_rebuild();
    CHECK(g_pd_state(victim) == PD_DEAD, "%s: background rebuild, disk not dead", name);
    CHECK(g_sd_state(0) == SD_OFFLINE, "%s: background rebuild, drive not offline", name);
    printf("ok   %s, second member dies during rebuild\n", name);
}

/* The disk being rebuilt is pulled part-way: it must not come online, and
   the drive goes on degraded with the right data. */
static void
t_rebuild_disk_pulled(void)
{
    const uint8_t victim = ids7[2];

    setup_drive(5, 3);
    disks[victim].present = 0;
    enquiry();
    disk_new(victim, DSZ);
    start_dev(victim, PD_WRONLY);
    CHECK(rebuild(victim, 0) == 0, "start rebuild");
    fire(&dev->rb_timer);
    disks[victim].present = 0;
    run_rebuild();
    CHECK(g_pd_state(victim) != PD_ONLINE, "a disk pulled during its rebuild came online");
    CHECK(g_sd_state(0) == SD_CRITICAL, "drive %02x, not critical", g_sd_state(0));
    CHECK(verify_all(0) == 0, "data with the rebuilt disk pulled");
    disks[victim].present = 1;
    enquiry();
    CHECK(g_pd_state(victim) != PD_ONLINE, "the pulled disk came online when put back");
    CHECK(verify_all(0) == 0, "data with the pulled disk back");
    printf("ok   disk pulled during its rebuild\n");
}

/* A RAID 0 drive of n disks after the disk of one arm was replaced by a
   blank one: every unit on the other arms holds what was written, every
   unit on the replaced arm reads as zeros. Returns the number of units
   that failed or differ. */
static int
verify_raid0_lost(int drive, int n, int lost_arm)
{
    static const uint8_t zero[DAC_STRIPE * 512];
    int                  bad = 0;

    for (uint32_t u = 0; u < (shsize[drive] / DAC_STRIPE); u++) {
        const uint8_t *want = ((int) (u % n) == lost_arm) ? zero : (shadow[drive] + (size_t) u * DAC_STRIPE * 512);

        if (rw(0, drive, u * DAC_STRIPE, DAC_STRIPE, NULL, rbuf) || memcmp(rbuf, want, DAC_STRIPE * 512))
            bad++;
    }
    return bad;
}

/* M2, following the utility: a RAID 0 drive on the same disks as a RAID 1
   or 5 drive. While the lost disk is dead or being rebuilt the RAID 0
   drive is offline. Once the disk has been rebuilt for the redundant drive
   it comes back online, with that disk's share of its data gone and the
   rest intact, and stays so across restarts and rewrites. */
static void
t_shared_raid0(uint8_t level, int n)
{
    const char   *name   = level_name(level, n);
    const uint8_t victim = ids7[n - 1];
    uint8_t       block[CFG_SIZE];
    uint8_t       both[CFG_SIZE];
    uint8_t       swapped[CFG_SIZE];

    fresh();
    for (int k = 0; k < n; k++)
        disk_new(ids7[k], DSZ);
    cfg_clear();
    cfg_sd(0, level, n, ids7, 0, DSZ / 2);
    cfg_sd(1, 0, n, ids7, DSZ / 2, DSZ / 2);
    memcpy(both, cfgb, CFG_SIZE);
    CHECK(cfg_write() == 0, "%s + RAID 0: configuration", name);
    shadow_reset();
    fill(0);
    fill(1);

    disks[victim].present = 0;
    CHECK(g_sd_state(1) == SD_OFFLINE, "%s + RAID 0: RAID 0 offline after the loss", name);
    CHECK(rw(0, 1, 0, 8, NULL, rbuf) != 0, "%s + RAID 0: RAID 0 reads refused after the loss", name);
    disk_new(victim, DSZ);
    CHECK(g_sd_state(1) == SD_OFFLINE, "%s + RAID 0: RAID 0 offline with the dead disk back in", name);
    CHECK(start_dev(victim, PD_WRONLY) == 0, "%s + RAID 0: replace", name);
    CHECK(rebuild(victim, 0) == 0, "%s + RAID 0: start the rebuild", name);
    fire(&dev->rb_timer);
    CHECK(dev->rb_active, "%s + RAID 0: rebuild still running part-way", name);
    CHECK(g_sd_state(1) == SD_OFFLINE, "%s + RAID 0: RAID 0 %02x during the rebuild, not offline", name, g_sd_state(1));
    CHECK(rw(0, 1, 0, 8, NULL, rbuf) != 0, "%s + RAID 0: RAID 0 reads refused during the rebuild", name);
    run_rebuild();
    CHECK(g_pd_state(victim) == PD_ONLINE, "%s + RAID 0: rebuilt disk online", name);
    CHECK(g_sd_state(0) == SD_ONLINE, "%s + RAID 0: redundant drive online", name);
    CHECK(verify_all(0) == 0, "%s + RAID 0: redundant drive's data", name);
    CHECK(raw_check(0) == 0, "%s + RAID 0: redundant drive's parity or mirror", name);
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: RAID 0 %02x after the rebuild, not online", name, g_sd_state(1));
    CHECK(verify_raid0_lost(1, n, n - 1) == 0, "%s + RAID 0: RAID 0 keeps the other disks' shares, the rebuilt disk's is blank", name);

    restart();
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: RAID 0 online after a restart", name);
    CHECK(verify_raid0_lost(1, n, n - 1) == 0, "%s + RAID 0: RAID 0 data after a restart", name);
    CHECK(verify_all(0) == 0, "%s + RAID 0: redundant drive's data after a restart", name);

    /* The utility writes back what 07h gave it. */
    read_cfg();
    memcpy(block, gcfg, CFG_SIZE);
    CHECK(write_block(block) == 0, "%s + RAID 0: rewrite", name);
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: RAID 0 online after a rewrite", name);

    /* An FFh from the host for it changes nothing. */
    block[CFG_SD_OFFSET + CFG_SD_SIZE] = SD_OFFLINE;
    CHECK(write_block(block) == 0, "%s + RAID 0: rewrite with FFh", name);
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: RAID 0 offline after a rewrite with FFh", name);
    restart();
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: RAID 0 offline after a rewrite with FFh and a restart", name);
    block[CFG_SD_OFFSET + CFG_SD_SIZE] = SD_ONLINE;

    /* Nor does moving it to another slot, as deleting a drive before it
       would. */
    memcpy(swapped, block, CFG_SIZE);
    memcpy(&swapped[CFG_SD_OFFSET], &block[CFG_SD_OFFSET + CFG_SD_SIZE], CFG_SD_SIZE);
    memcpy(&swapped[CFG_SD_OFFSET + CFG_SD_SIZE], &block[CFG_SD_OFFSET], CFG_SD_SIZE);
    CHECK(write_block(swapped) == 0, "%s + RAID 0: swapped slots", name);
    CHECK(g_sd_state(0) == SD_ONLINE, "%s + RAID 0: RAID 0 online in the other slot", name);
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: redundant drive in the other slot", name);
    CHECK(write_block(block) == 0, "%s + RAID 0: slots back", name);

    /* It is an ordinary drive again. */
    fill(1);
    CHECK(verify_all(1) == 0, "%s + RAID 0: RAID 0 rewritten and read back", name);
    CHECK(verify_all(0) == 0, "%s + RAID 0: redundant drive untouched by that", name);

    /* Delete it, then create it again: still there. */
    block[0] = 1;
    memset(&block[CFG_SD_OFFSET + CFG_SD_SIZE], 0, CFG_SD_SIZE);
    CHECK(write_block(block) == 0, "%s + RAID 0: delete", name);
    enquiry();
    CHECK(dev->nsys == 1, "%s + RAID 0: one drive after deleting", name);
    CHECK(write_block(both) == 0, "%s + RAID 0: create again", name);
    CHECK(g_sd_state(1) == SD_ONLINE, "%s + RAID 0: RAID 0 %02x after being created again", name, g_sd_state(1));
    CHECK(rw(0, 1, 0, 8, NULL, rbuf) == 0, "%s + RAID 0: RAID 0 reads after being created again", name);
    CHECK(verify_all(0) == 0, "%s + RAID 0: redundant drive's data at the end", name);

    /* A rebuild that fails brings nothing back: lose the disk again and a
       second member of the redundant drive with it. */
    if (n >= 3) {
        disks[victim].present  = 0;
        disks[ids7[0]].present = 0;
        enquiry();
        disk_new(victim, DSZ);
        start_dev(victim, PD_WRONLY);
        CHECK(rebuild(victim, 1) == ST_REBUILD_NO_SRC, "%s + RAID 0: rebuild with a second member gone", name);
        CHECK(g_pd_state(victim) == PD_DEAD, "%s + RAID 0: disk dead after the failed rebuild", name);
        CHECK(g_sd_state(0) == SD_OFFLINE, "%s + RAID 0: redundant drive offline after the failed rebuild", name);
        CHECK(g_sd_state(1) == SD_OFFLINE, "%s + RAID 0: RAID 0 %02x after a failed rebuild, not offline", name, g_sd_state(1));
        CHECK(rw(0, 1, 0, 8, NULL, rbuf) != 0, "%s + RAID 0: RAID 0 reads refused after a failed rebuild", name);
    }
    printf("ok   %s + RAID 0 on the same disks\n", name);
}

/* M2, the plain case: a disk of a RAID 0 drive dies and is replaced. The
   drive is offline until the disk is online again; "rebuilding" it, which
   has nothing to restore, or setting it online brings the drive back with
   that disk's share blank. */
static void
t_raid0_disk_replaced(void)
{
    uint16_t st;

    for (int how = 0; how < 2; how++) {
        fresh();
        disk_new(0, DSZ);
        disk_new(1, DSZ);
        cfg_clear();
        cfg_sd(0, 0, 2, ids7, 0, DSZ);
        cfg_write();
        shadow_reset();
        fill(0);
        disks[1].present = 0;
        CHECK(g_sd_state(0) == SD_OFFLINE, "RAID 0 offline after the loss");
        disk_new(1, DSZ);
        CHECK(g_sd_state(0) == SD_OFFLINE, "RAID 0 offline with a blank disk in the dead one's place");
        if (how == 0) {
            start_dev(1, PD_WRONLY);
            CHECK(g_sd_state(0) == SD_OFFLINE, "RAID 0 offline while its disk is write-only");
            st = rebuild(1, 1);
            CHECK(st == 0, "09h on a RAID 0 disk returns %04x", st);
        } else
            CHECK(start_dev(1, PD_ONLINE) == 0, "10h 03h on a RAID 0 disk");
        CHECK(g_pd_state(1) == PD_ONLINE, "RAID 0 disk %02x, not online (%d)", g_pd_state(1), how);
        CHECK(g_sd_state(0) == SD_ONLINE, "RAID 0 %02x after its disk came back, not online (%d)", g_sd_state(0), how);
        CHECK(verify_raid0_lost(0, 2, 1) == 0, "RAID 0 keeps the other disk's share (%d)", how);
        restart();
        CHECK(g_sd_state(0) == SD_ONLINE, "RAID 0 online after a restart (%d)", how);
        CHECK(verify_raid0_lost(0, 2, 1) == 0, "RAID 0 data after a restart (%d)", how);
    }
    printf("ok   RAID 0 disk replaced, by a rebuild and by 10h 03h\n");
}

/* 10h with state 03h: the host sets a disk online. A RAID 0 drive whose
   disk was only missing for a while comes back whole, also when it shares
   the disk with a mirror. A RAID 1 or RAID 5 drive that lost two members
   keeps its mark and stays offline. */
static void
t_made_online(void)
{
    const uint8_t pair[2] = { 3, 4 };

    fresh();
    disk_new(0, DSZ);
    disk_new(1, DSZ);
    cfg_clear();
    cfg_sd(0, 1, 2, ids7, 0, DSZ / 2);
    cfg_sd(1, 0, 2, ids7, DSZ / 2, DSZ / 2);
    cfg_write();
    shadow_reset();
    fill(0);
    fill(1);
    disks[1].present = 0;
    CHECK(g_sd_state(1) == SD_OFFLINE, "made online: RAID 0 offline with a disk missing");
    CHECK(g_sd_state(0) == SD_CRITICAL, "made online: mirror critical with a disk missing");
    disks[1].present = 1; /* the same disk, nothing written meanwhile */
    CHECK(g_pd_state(1) == PD_DEAD, "made online: the disk stays dead when it is back");
    CHECK(g_sd_state(1) == SD_OFFLINE, "made online: RAID 0 offline while its disk is dead");
    CHECK(start_dev(1, PD_ONLINE) == 0, "made online: 10h 03h");
    CHECK(dev_state(1) == PD_ONLINE, "made online: 14h reports %02x", dev_state(1));
    CHECK(g_sd_state(1) == SD_ONLINE, "made online: RAID 0 %02x, not online", g_sd_state(1));
    CHECK(verify_all(1) == 0, "made online: RAID 0 data whole");
    CHECK(g_sd_state(0) == SD_ONLINE, "made online: mirror online");
    CHECK(verify_all(0) == 0, "made online: mirror data");
    restart();
    CHECK(g_sd_state(1) == SD_ONLINE, "made online: RAID 0 online after a restart");
    CHECK(verify_all(1) == 0, "made online: RAID 0 data after a restart");

    /* Two members of a RAID 5 gone, then both set online: it stays lost. */
    setup_drive(5, 3);
    disk_new(pair[0], DSZ);
    disk_new(pair[1], DSZ);
    disks[1].present = 0;
    disks[2].present = 0;
    CHECK(g_sd_state(0) == SD_OFFLINE, "made online: RAID 5 offline after losing two");
    disks[1].present = 1;
    disks[2].present = 1;
    CHECK(start_dev(1, PD_ONLINE) == 0, "made online: 10h 03h on the first");
    CHECK(start_dev(2, PD_ONLINE) == 0, "made online: 10h 03h on the second");
    CHECK(g_pd_state(1) == PD_ONLINE && g_pd_state(2) == PD_ONLINE, "made online: both disks online");
    CHECK(g_sd_state(0) == SD_OFFLINE, "made online: a RAID 5 that lost two members is %02x, not offline", g_sd_state(0));
    CHECK(rw(0, 0, 0, 8, NULL, rbuf) != 0, "made online: its reads refused");
    restart();
    CHECK(g_sd_state(0) == SD_OFFLINE, "made online: still offline after a restart");
    printf("ok   disks set online with 10h 03h\n");
}

/* Why a rebuild failed: 0002h when the drive it rebuilds into is offline
   or the surviving members can't be read, 0004h when the disk being
   rebuilt is gone, too small or can't be written. In every case the disk
   ends dead and the drive, if it was critical, stays critical with its
   data. */
static void
t_rebuild_codes(uint8_t level, int n)
{
    const char   *name   = level_name(level, n);
    const uint8_t victim = ids7[n - 1];
    const uint8_t other  = ids7[0];
    uint16_t      st;

    /* Not dead at all. */
    setup_drive(level, n);
    st = rebuild(other, 1);
    CHECK(st == ST_REBUILD_ONLINE, "%s: 09h on an online disk returns %04x, not 0002h", name, st);
    CHECK(g_pd_state(other) == PD_ONLINE, "%s: an online disk stays online", name);

    /* The disk being rebuilt isn't there. */
    disks[victim].present = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: critical", name);
    st = rebuild(victim, 1);
    CHECK(st == ST_REBUILD_NEW_BAD, "%s: 09h with the disk gone returns %04x, not 0004h", name, st);
    st = rebuild(victim, 0);
    CHECK(st == ST_REBUILD_NEW_BAD, "%s: 16h with the disk gone returns %04x, not 0004h", name, st);

    /* The replacement is too small for its share. */
    disk_new(victim, DSZ / 2);
    CHECK(start_dev(victim, PD_WRONLY) == 0, "%s: replace with a small disk", name);
    st = rebuild(victim, 0);
    CHECK(st == ST_REBUILD_NEW_BAD, "%s: 16h with a small disk returns %04x, not 0004h at once", name, st);
    CHECK(!dev->rb_active, "%s: no rebuild running onto a small disk", name);
    CHECK(g_pd_state(victim) == PD_DEAD, "%s: small disk %02x, not dead", name, g_pd_state(victim));
    start_dev(victim, PD_WRONLY);
    st = rebuild(victim, 1);
    CHECK(st == ST_REBUILD_NEW_BAD, "%s: 09h with a small disk returns %04x, not 0004h", name, st);
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: still critical after the small disk", name);

    /* The replacement can't be written. */
    disk_new(victim, DSZ);
    disks[victim].fail_write = 1;
    CHECK(start_dev(victim, PD_WRONLY) == 0, "%s: replace with a disk that can't be written", name);
    st = rebuild(victim, 1);
    CHECK(st == ST_REBUILD_NEW_BAD, "%s: 09h with failing writes returns %04x, not 0004h", name, st);
    CHECK(g_pd_state(victim) == PD_DEAD, "%s: unwritable disk %02x, not dead", name, g_pd_state(victim));
    CHECK(dev_state(victim) == PD_DEAD, "%s: 14h reports the unwritable disk %02x", name, dev_state(victim));
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: still critical after the unwritable disk", name);
    CHECK(verify_all(0) == 0, "%s: data after the unwritable disk", name);

    /* A good replacement, but a surviving member can't be read. */
    disk_new(victim, DSZ);
    disks[other].fail_read = 1;
    CHECK(start_dev(victim, PD_WRONLY) == 0, "%s: replace, with a member that can't be read", name);
    st = rebuild(victim, 1);
    CHECK(st == ST_REBUILD_NO_SRC, "%s: 09h with a member unreadable returns %04x, not 0002h", name, st);
    CHECK(g_pd_state(victim) == PD_DEAD, "%s: disk %02x after the source failed, not dead", name, g_pd_state(victim));
    disks[other].fail_read = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: still critical after the source failed", name);
    CHECK(verify_all(0) == 0, "%s: data after the source failed", name);

    /* The same through 16h: it starts, fails in the background, and a
       09h for the same disk then reports why. */
    disk_new(victim, DSZ);
    disks[other].fail_read = 1;
    start_dev(victim, PD_WRONLY);
    CHECK(rebuild(victim, 0) == 0, "%s: 16h starts with a member unreadable", name);
    run_rebuild();
    CHECK(g_pd_state(victim) == PD_DEAD, "%s: background rebuild, disk not dead", name);
    CHECK(rebuild_stat() == ST_NONE_RUNNING, "%s: 0Ch reports no rebuild running", name);
    disks[other].fail_read = 0;

    /* And with nothing in the way it works. */
    start_dev(victim, PD_WRONLY);
    st = rebuild(victim, 1);
    CHECK(st == 0, "%s: 09h with nothing wrong returns %04x", name, st);
    CHECK(g_sd_state(0) == SD_ONLINE, "%s: online after the good rebuild", name);
    CHECK(verify_all(0) == 0, "%s: data after the good rebuild", name);
    CHECK(raw_check(0) == 0, "%s: parity or mirror after the good rebuild", name);
    printf("ok   %s, rebuild failure codes\n", name);
}

/* The lost-data mark is the card's own. An FFh from the host for a healthy
   or new drive is not kept; the mark on a RAID 5 that lost two members
   survives a rewrite with 03h and a restart, and goes when the drive is
   deleted and created again. */
static void
t_host_ffh(void)
{
    uint8_t block[CFG_SIZE];
    uint8_t made[CFG_SIZE];

    setup_drive(1, 2);
    read_cfg();
    memcpy(block, gcfg, CFG_SIZE);
    block[CFG_SD_OFFSET] = SD_OFFLINE;
    CHECK(write_block(block) == 0, "host FFh: rewrite a healthy mirror with FFh");
    CHECK(g_sd_state(0) == SD_ONLINE, "host FFh: healthy mirror %02x, not online", g_sd_state(0));
    restart();
    CHECK(g_sd_state(0) == SD_ONLINE, "host FFh: healthy mirror offline after a restart");
    CHECK(verify_all(0) == 0, "host FFh: its data");

    /* Created with FFh in the state byte, at each level. */
    for (int lv = 0; lv < 3; lv++) {
        static const uint8_t levels[3] = { 0, 1, 5 };

        fresh();
        for (int k = 0; k < 3; k++)
            disk_new(ids7[k], DSZ);
        cfg_clear();
        cfg_sd(0, levels[lv], 3, ids7, 0, DSZ);
        cfgb[CFG_SD_OFFSET] = SD_OFFLINE;
        CHECK(cfg_write() == 0, "host FFh: create a level %d drive with FFh", levels[lv]);
        CHECK(g_sd_state(0) == SD_ONLINE, "host FFh: new level %d drive %02x, not online", levels[lv], g_sd_state(0));
        CHECK(rw(0, 0, 0, 8, NULL, rbuf) == 0, "host FFh: new level %d drive reads", levels[lv]);
    }

    /* A mirror offline only because a second member doesn't answer just
       now: the utility reads FFh and writes it back. */
    setup_drive(1, 2);
    disks[1].present = 0;
    enquiry();
    disks[0].fail = 1;
    CHECK(g_sd_state(0) == SD_OFFLINE, "host FFh: offline while the last member doesn't answer");
    memcpy(block, gcfg, CFG_SIZE);
    CHECK(write_block(block) == 0, "host FFh: write back what was read");
    disks[0].fail = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "host FFh: %02x once the member answers, not critical", g_sd_state(0));
    CHECK(verify_all(0) == 0, "host FFh: its data");

    /* The card's own mark. */
    setup_drive(5, 3);
    memcpy(made, cfgb, CFG_SIZE);
    disks[1].present = 0;
    disks[2].present = 0;
    CHECK(g_sd_state(0) == SD_OFFLINE, "own mark: RAID 5 offline after losing two");
    disks[1].present = 1;
    disks[2].present = 1;
    read_cfg();
    memcpy(block, gcfg, CFG_SIZE);
    block[CFG_SD_OFFSET] = SD_ONLINE;
    for (int id = 1; id <= 2; id++)
        block[CFG_PD_OFFSET + (id * CFG_PD_SIZE) + 3] = PD_ONLINE;
    CHECK(write_block(block) == 0, "own mark: rewrite with everything set to online");
    CHECK(g_sd_state(0) == SD_OFFLINE, "own mark: lost RAID 5 %02x after a rewrite with 03h, not offline", g_sd_state(0));
    restart();
    CHECK(g_sd_state(0) == SD_OFFLINE, "own mark: lost RAID 5 online after a restart");
    block[0] = 0;
    memset(&block[CFG_SD_OFFSET], 0, CFG_SD_SIZE);
    CHECK(write_block(block) == 0, "own mark: delete");
    CHECK(write_block(made) == 0, "own mark: create again");
    CHECK(g_sd_state(0) == SD_ONLINE, "own mark: recreated RAID 5 %02x, not online", g_sd_state(0));
    printf("ok   FFh from the host and the card's own mark\n");
}

/* 09h whose disk fails while a hot spare is free to take its place: the
   spare takes over as the rebuild ends, in the background, and 09h still
   reports its own disk's failure. Before, 09h waited for the spare's
   rebuild as well and returned 0000h with its disk dead. */
static void
t_09h_spare(uint8_t level, int n)
{
    const char   *name   = level_name(level, n);
    const uint8_t victim = ids7[n - 1];
    uint16_t      st;

    fresh();
    for (int k = 0; k < n; k++)
        disk_new(ids7[k], DSZ);
    cfg_clear();
    cfg_sd(0, level, n, ids7, 0, DSZ);
    cfg_spare(12); /* defined but not plugged in until after the loss */
    cfg_write();
    shadow_reset();
    fill(0);
    disks[victim].present = 0;
    enquiry();
    CHECK(g_pd_state(victim) == PD_DEAD, "%s, 09h and a spare: disk dead", name);
    disk_new(12, DSZ);
    disk_new(victim, DSZ);
    disks[victim].fail_write = 1;
    st = rebuild(victim, 1);
    CHECK(st == ST_REBUILD_NEW_BAD, "%s, 09h and a spare: 09h returns %04x, not 0004h", name, st);
    CHECK(g_pd_state(victim) == PD_DEAD, "%s, 09h and a spare: disk %02x, not dead", name, g_pd_state(victim));
    CHECK(dev->rb_active == RB_STANDBY, "%s, 09h and a spare: takeover not running in the background (%d)", name,
          dev->rb_active);
    run_rebuild();
    CHECK(g_pd_state(12) == PD_ONLINE, "%s, 09h and a spare: spare %02x, not online", name, g_pd_state(12));
    CHECK(g_sd_state(0) == SD_ONLINE, "%s, 09h and a spare: drive %02x, not online", name, g_sd_state(0));
    CHECK(verify_all(0) == 0, "%s, 09h and a spare: data", name);
    CHECK(raw_check(0) == 0, "%s, 09h and a spare: parity or mirror", name);
    printf("ok   %s, 09h fails while a spare takes over\n", name);
}

/* A hot spare is not spent where the rebuild can't succeed: the dead disk
   is shared by a critical mirror and by a RAID 5 that has lost a second
   member. Both spares stay in standby until the RAID 5 is deleted; then
   one takes over. */
static void
t_spare_not_wasted(void)
{
    uint8_t block[CFG_SIZE];

    fresh();
    for (int k = 0; k < 3; k++)
        disk_new(ids7[k], DSZ);
    disk_new(9, DSZ);
    disk_new(10, DSZ);
    cfg_clear();
    cfg_sd(0, 5, 3, ids7, 0, DSZ / 2);
    cfg_sd(1, 1, 2, ids7, DSZ / 2, DSZ / 2);
    cfg_spare(9);
    cfg_spare(10);
    cfg_write();
    shadow_reset();
    fill(0);
    fill(1);

    disks[1].present = 0;
    disks[2].present = 0;
    for (int look = 0; look < 4; look++)
        enquiry();
    CHECK(g_sd_state(0) == SD_OFFLINE, "spares: RAID 5 offline");
    CHECK(g_sd_state(1) == SD_CRITICAL, "spares: mirror %02x, not critical", g_sd_state(1));
    CHECK(!dev->rb_active, "spares: a rebuild started that can't succeed");
    CHECK(g_pd_state(9) == PD_STANDBY, "spares: first spare %02x, not standby", g_pd_state(9));
    CHECK(g_pd_state(10) == PD_STANDBY, "spares: second spare %02x, not standby", g_pd_state(10));
    CHECK(verify_all(1) == 0, "spares: mirror data while critical");
    restart();
    enquiry();
    CHECK(g_pd_state(9) == PD_STANDBY && g_pd_state(10) == PD_STANDBY, "spares: both in standby after a restart");

    /* Delete the lost RAID 5: the mirror moves to the first slot. */
    read_cfg();
    memcpy(block, gcfg, CFG_SIZE);
    memcpy(&block[CFG_SD_OFFSET], &gcfg[CFG_SD_OFFSET + CFG_SD_SIZE], CFG_SD_SIZE);
    memset(&block[CFG_SD_OFFSET + CFG_SD_SIZE], 0, CFG_SD_SIZE);
    block[0] = 1;
    CHECK(write_block(block) == 0, "spares: delete the lost drive");
    free(shadow[0]);
    shadow[0] = shadow[1];
    shsize[0] = shsize[1];
    shadow[1] = NULL;
    shsize[1] = 0;
    enquiry();
    CHECK(dev->rb_active == RB_STANDBY, "spares: no takeover once the lost drive is gone (%d)", dev->rb_active);
    run_rebuild();
    CHECK(g_sd_state(0) == SD_ONLINE, "spares: mirror %02x after the takeover, not online", g_sd_state(0));
    CHECK(verify_all(0) == 0, "spares: mirror data after the takeover");
    CHECK(raw_check(0) == 0, "spares: mirror halves after the takeover");
    CHECK((g_pd_state(9) == PD_ONLINE) != (g_pd_state(10) == PD_ONLINE), "spares: exactly one spare used");
    CHECK((g_pd_state(9) == PD_STANDBY) || (g_pd_state(10) == PD_STANDBY), "spares: the other still in standby");
    printf("ok   hot spares kept back from a takeover that can't succeed\n");
}

/* A member that stops answering for a while, while another is dead: the
   drive is offline meanwhile, but nothing on the answering-again disk was
   lost, so the drive comes back critical with its data. */
static void
t_member_not_answering(uint8_t level, int n)
{
    const char   *name = level_name(level, n);
    const uint8_t dead = ids7[n - 1];
    const uint8_t mute = ids7[0];

    setup_drive(level, n);
    disks[dead].present = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: critical", name);
    disks[mute].fail = 1;
    CHECK(g_sd_state(0) == SD_OFFLINE, "%s: offline while a member does not answer", name);
    disks[mute].fail = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: drive %02x once the member answers again, not critical", name,
          g_sd_state(0));
    CHECK(verify_all(0) == 0, "%s: data once the member answers again", name);
    restart();
    CHECK(g_sd_state(0) == SD_CRITICAL, "%s: drive %02x after a restart, not critical", name, g_sd_state(0));
    printf("ok   %s, a member not answering for a while\n", name);
}

/* A disk put back in while the machine runs reports a unit attention on its
   first command. The card must not take that for a missing disk: here the
   last good member of a mirror is reseated before the card next looks. */
static void
t_unit_attention(void)
{
    uint8_t st;

    setup_drive(1, 2);
    disks[1].present = 0;
    CHECK(g_sd_state(0) == SD_CRITICAL, "unit attention: critical");
    disks[0].ua = 1;
    CHECK(g_sd_state(0) == SD_CRITICAL, "unit attention: drive %02x, not critical", g_sd_state(0));
    CHECK(verify_all(0) == 0, "unit attention: data");
    disks[0].ua = 1;
    st = dev_state(0);
    CHECK(st == PD_ONLINE, "unit attention: 14h reports %02x", st);
    printf("ok   unit attention from a disk put back in\n");
}

static void
t_hot_spare(void)
{
    fresh();
    disk_new(0, DSZ);
    disk_new(1, DSZ);
    disk_new(9, DSZ);
    cfg_clear();
    cfg_sd(0, 1, 2, ids7, 0, DSZ);
    cfg_spare(9);
    cfg_write();
    shadow_reset();
    CHECK(dev_state(9) == PD_STANDBY, "14h reports the spare as standby");
    CHECK(random_io(0, 300) == 0, "I/O before");
    disks[1].present = 0;
    enquiry();
    CHECK(dev->rb_active == RB_STANDBY, "spare rebuild started (%d)", dev->rb_active);
    run_rebuild();
    CHECK(g_pd_state(9) == PD_ONLINE, "spare online");
    CHECK(g_sd_state(0) == SD_ONLINE, "drive online on the spare");
    disks[0].present = 0;
    enquiry(); /* the card notices a missing disk when it next looks */
    CHECK(verify_all(0) == 0, "data on the spare alone");
    printf("ok   hot spare takeover\n");
}

/* States survive a power-off: a dead disk stays dead, and a rebuild cut
   short starts again from the beginning and finishes. */
static void
t_restart(void)
{
    const uint8_t victim = ids7[2];

    setup_drive(5, 3);
    disks[victim].present = 0;
    enquiry();
    disks[victim].present = 1;
    restart();
    CHECK(g_pd_state(victim) == PD_DEAD, "dead disk alive after a restart");
    CHECK(g_sd_state(0) == SD_CRITICAL, "drive not critical after a restart");
    CHECK(verify_all(0) == 0, "data after a restart");

    start_dev(victim, PD_WRONLY);
    CHECK(rebuild(victim, 0) == 0, "start rebuild");
    fire(&dev->rb_timer);
    fire(&dev->rb_timer);
    restart();
    enquiry();
    CHECK(dev->rb_active, "rebuild did not resume after a restart");
    CHECK(g_pd_state(victim) == PD_WRONLY, "disk not write-only while resuming");
    run_rebuild();
    CHECK(g_pd_state(victim) == PD_ONLINE, "resumed rebuild did not finish");
    CHECK(verify_all(0) == 0, "data after the resumed rebuild");
    CHECK(raw_check(0) == 0, "parity after the resumed rebuild");
    printf("ok   restart persistence\n");
}

static void
write_nvr(const uint8_t *data, size_t len)
{
    FILE *f = fopen(nvr_file, "wb");

    assert(f != NULL);
    if (len > 0)
        fwrite(data, 1, len, f);
    fclose(f);
}

static long
nvr_size(void)
{
    struct stat sb;

    return (stat(nvr_file, &sb) == 0) ? (long) sb.st_size : -1;
}

/* Short, long, old-format and corrupt NVR files. */
static void
t_nvr(int rounds)
{
    uint8_t file[CFG_SIZE * 2];

    /* The file holds exactly the configuration block, as before. */
    setup_drive(1, 2);
    CHECK(nvr_size() == CFG_SIZE, "NVR file is %ld bytes, not %d", nvr_size(), CFG_SIZE);
    {
        FILE *f = fopen(nvr_file, "rb");

        assert(f != NULL);
        CHECK(fread(file, 1, CFG_SIZE, f) == CFG_SIZE, "read the NVR file");
        fclose(f);
    }

    /* A file written before sticky offline states existed: the same
       block, loaded the same way. */
    card_off();
    write_nvr(file, CFG_SIZE);
    card_on();
    CHECK(g_sd_state(0) == SD_ONLINE, "old-format file: drive online");
    CHECK(verify_all(0) == 0, "old-format file: data");

    /* A file from a build that marked a lost RAID 0 drive with FFh: the
       byte is ignored for a RAID 0 drive, kept for a mirror. */
    fresh();
    for (int k = 0; k < 4; k++)
        disk_new(ids7[k], DSZ);
    cfg_clear();
    cfg_sd(0, 0, 2, ids7, 0, DSZ);
    cfg_sd(1, 1, 2, &ids7[2], 0, DSZ);
    cfgb[CFG_SD_OFFSET]               = SD_OFFLINE;
    cfgb[CFG_SD_OFFSET + CFG_SD_SIZE] = SD_OFFLINE;
    card_off();
    write_nvr(cfgb, CFG_SIZE);
    card_on();
    CHECK(g_sd_state(0) == SD_ONLINE, "old file with FFh: RAID 0 %02x, not online", g_sd_state(0));
    CHECK(rw(0, 0, 0, 8, NULL, rbuf) == 0, "old file with FFh: RAID 0 reads");
    CHECK(g_sd_state(1) == SD_OFFLINE, "old file with FFh: mirror %02x, not offline", g_sd_state(1));
    CHECK(nvr_size() == CFG_SIZE, "old file with FFh: the file is still %d bytes", CFG_SIZE);

    /* Too short: no configuration, each disk is a drive of its own. */
    setup_drive(1, 2);
    card_off();
    write_nvr(file, CFG_SIZE - 1);
    card_on();
    enquiry();
    CHECK(dev->nsys == 2, "short file: %d drives, not one per disk", dev->nsys);
    CHECK(read_cfg() == STS_NO_CONFIG, "short file: 07h reports no configuration");

    /* Empty. */
    card_off();
    write_nvr(file, 0);
    card_on();
    CHECK(read_cfg() == STS_NO_CONFIG, "empty file: 07h reports no configuration");

    /* Longer: the block is the start of it. */
    card_off();
    memset(file + CFG_SIZE, 0x5a, CFG_SIZE);
    write_nvr(file, CFG_SIZE * 2);
    card_on();
    CHECK(g_sd_state(0) == SD_ONLINE, "long file: drive online");
    CHECK(verify_all(0) == 0, "long file: data");

    /* Garbage of random length: every command still completes. */
    for (int r = 0; r < rounds; r++) {
        const int len = rand() % (CFG_SIZE * 2);

        for (int i = 0; i < len; i++)
            file[i] = rand();
        card_off();
        write_nvr(file, len);
        card_on();
        for (int c = 0; c < 20; c++) {
            static const uint8_t ops[] = { 0x02, 0x03, 0x05, 0x07, 0x08, 0x0c, 0x14, 0x16 };
            const uint8_t        m[13] = { ops[rand() % sizeof(ops)], 1, rand() % 3, rand() % 8, rand(), rand(), 0,
                                           rand() % 9, 0, 0, 1, 0, 1 };

            CHECK(cmd(m) != LOST, "corrupt file: completion lost for opcode %02x", m[0]);
            fire(&dev->rb_timer);
        }
    }
    printf("ok   NVR files: exact, old, old with FFh, short, empty, long, %d corrupt\n", rounds);
}

/* Arms of unequal size: the rebuild covers the length the drive uses on
   every arm, not the bigger arm's own size. */
static void
t_unequal_arms(uint8_t level, int n)
{
    const char *name = level_name(level, n);
    uint16_t    st;

    fresh();
    for (int k = 0; k < n; k++)
        disk_new(ids7[k], DSZ);
    cfg_clear();
    cfg_sd(0, level, n, ids7, 0, DSZ - 512);
    cfg_arm_size(0, 0, DSZ);
    cfg_write();
    shadow_reset();
    fill(0);
    disks[ids7[0]].present = 0;
    enquiry();
    disk_new(ids7[0], DSZ);
    start_dev(ids7[0], PD_WRONLY);
    st = rebuild(ids7[0], 1);
    CHECK(st == 0, "%s, unequal arms: rebuild returned %04x", name, st);
    CHECK(g_pd_state(ids7[0]) == PD_ONLINE, "%s, unequal arms: disk not online", name);
    CHECK(raw_check(0) == 0, "%s, unequal arms: images", name);
    disks[ids7[1]].present = 0;
    enquiry(); /* the card notices a missing disk when it next looks */
    CHECK(verify_all(0) == 0, "%s, unequal arms: data from the rebuilt disk", name);
    printf("ok   %s, arms of unequal size\n", name);
}

/* More commands than completion slots, posted as fast as the mailbox
   takes them: every one comes back once. */
static void
t_queue_full(void)
{
    enum { N = 2 * DAC_QUEUE_LEN + 3 };
    int got[N + 1] = { 0 };
    int posted     = 0;
    int seen       = 0;
    int held       = 0;
    int dup        = 0;

    fresh();
    disk_new(0, DSZ);
    while (seen < N) {
        if ((posted < N) && (dev->ram[RAM_MAILBOX] == 0x00)) {
            const uint8_t m[13] = { 0x05, posted + 1, 0, 0, 0, 0, 0, 0, BUF & 0xff, (BUF >> 8) & 0xff,
                                    (BUF >> 16) & 0xff, 0, 0 };

            memcpy(&dev->ram[RAM_MAILBOX], m, 13);
            dac960_io_write(dev->io_base + REG_ATTENTION, ATTN_NEW_COMMAND, dev);
            posted++;
            continue;
        }
        if (dev->ram[RAM_MAILBOX] != 0x00)
            held = 1;
        if (!(dev->status & STAT_COMPLETE)) {
            if (!fire(&dev->timer))
                break;
            continue;
        }
        if (dev->ram[RAM_STATUS_ID] <= N) {
            if (got[dev->ram[RAM_STATUS_ID]]++)
                dup++;
        }
        seen++;
        dac960_io_write(dev->io_base + REG_ATTENTION, ATTN_STATUS_ACK, dev);
    }
    CHECK(seen == N, "%d commands posted, %d completions came back", N, seen);
    CHECK(dup == 0, "%d completions came back twice", dup);
    CHECK(held, "the mailbox was never held busy with the queue full");
    printf("ok   %d commands through a %d-slot queue\n", N, DAC_QUEUE_LEN);
}

/* A direct CDB that sends fewer bytes than the disk takes: the rest of the
   sector is written as zeros, not stale buffer contents. */
static void
t_dcdb_short_write(void)
{
    uint8_t *d = gmem + 0x2000;
    uint16_t st;

    fresh();
    disk_new(0, DSZ);
    memset(disks[0].data + 5 * 512, 0x77, 512);
    memset(gmem + 0x3000, 0x11, 512);
    memset(d, 0, 88);
    d[0]  = 0x00;        /* channel 0, target 0 */
    d[1]  = 0x02;        /* data out */
    d[2]  = 100;         /* transfer length */
    d[4]  = 0x00;        /* data at 3000h */
    d[5]  = 0x30;
    d[8]  = 10;          /* CDB length */
    d[10] = 0x2a;        /* WRITE (10), LBA 5, one block */
    d[15] = 5;
    d[18] = 1;
    {
        const uint8_t m[13] = { 0x04, 7, 0, 0, 0, 0, 0, 0, 0x00, 0x20, 0, 0, 0 };

        st = cmd(m);
    }
    CHECK(st == 0, "DCDB write returned %04x", st);
    for (int i = 0; i < 100; i++)
        if (disks[0].data[5 * 512 + i] != 0x11) {
            CHECK(0, "DCDB short write: byte %d not written", i);
            break;
        }
    for (int i = 100; i < 512; i++)
        if (disks[0].data[5 * 512 + i] != 0x00) {
            CHECK(0, "DCDB short write: byte %d is %02x, not zero", i, disks[0].data[5 * 512 + i]);
            break;
        }
    printf("ok   short DCDB write\n");
}

/* 14h on disks the configuration doesn't hold, and on none. */
static void
t_device_state(void)
{
    fresh();
    disk_new(0, DSZ);
    disk_new(1, DSZ);
    CHECK(dev_state(0) == PD_ONLINE, "no configuration: disk online");
    CHECK(dev_state(5) == 0xff, "no disk: not present");
    disk_new(2, DSZ);
    cfg_clear();
    cfg_sd(0, 1, 2, ids7, 0, DSZ);
    cfg_write();
    CHECK(dev_state(1) == PD_ONLINE, "member online");
    CHECK(dev_state(2) == PD_ONLINE, "disk in no array online");
    printf("ok   14h device states\n");
}

/* An arm whose start plus size wraps past 2^32 is not accepted. */
static void
t_wrap_cfg(void)
{
    fresh();
    disk_new(0, DSZ);
    cfg_clear();
    cfg_sd(0, 0, 1, ids7, 0xfffff000u, 0x2000);
    cfg_write();
    CHECK(g_sd_state(0) == SD_OFFLINE, "an arm wrapping past 2^32 accepted");
    printf("ok   wrapping arm refused\n");
}

static void
t_rom_fail(void)
{
    rom_fail = 1;
    fresh();
    CHECK(dev == NULL, "init went on without the option ROM");
    rom_fail = 0;
    card_off();
    printf("ok   missing option ROM\n");
}

/* Garbage from the guest: random configurations and mailboxes, disks
   pulled and failing, resets. Must not trip ASan or UBSan, and every
   command must complete. */
static void
t_fuzz(int rounds)
{
    static const uint8_t ops[] = { 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0c,
                                   0x10, 0x14, 0x16, 0x17, 0x1c, 0x3c, 0x3d, 0x82, 0x83 };

    for (int r = 0; r < rounds; r++) {
        fresh();
        for (int i = 0; i < SCSI_ID_MAX; i++)
            if (rand() % 3)
                disk_new(i, 64 + rand() % 4096);
        if (rand() & 1) {
            for (int i = 0; i < CFG_SIZE; i++)
                cfgb[i] = rand();
            if (rand() & 1) {
                /* Keep it in range often enough to reach the RAID code. */
                cfgb[0] = 1 + rand() % 8;
                for (int s = 0; s < 8; s++) {
                    static const uint8_t lv[] = { 0, 1, 5, 0x85 };
                    uint8_t             *c    = &cfgb[CFG_SD_OFFSET + s * CFG_SD_SIZE];

                    c[0] = (rand() & 3) ? SD_ONLINE : SD_OFFLINE;
                    c[1] = lv[rand() % 4];
                    c[2] = 1 + rand() % 9;
                    for (int k = 0; k < 8; k++) {
                        uint8_t *a = c + 4 + k * CFG_ARM_SIZE;

                        a[4] = rand() % 3;
                        a[5] = rand() % 8;
                        dac960_put32(&a[8], rand() % 64);
                        dac960_put32(&a[12], (rand() & 7) ? (uint32_t) (rand() % 2048) : (uint32_t) rand());
                    }
                }
                for (int j = 0; j < CFG_PD_COUNT; j++) {
                    static const uint8_t ps[] = { 0, 2, 3, 0x10, 0xff };

                    cfgb[CFG_PD_OFFSET + j * CFG_PD_SIZE + 3] = ps[rand() % 5];
                }
            }
            cfg_write();
        }
        for (int c = 0; c < 200; c++) {
            uint8_t  m[13];
            uint32_t a;

            for (int i = 0; i < 13; i++)
                m[i] = rand();
            m[0] = ops[rand() % sizeof(ops)];
            if ((m[0] == 0x06) && (rand() & 3))
                m[0] = 0x05; /* fewer rewrites */
            if (rand() & 1) {
                m[8]  = rand();
                m[9]  = rand();
                m[10] = rand() & 0x0f;
                m[11] = 0;
            }
            if (rand() & 1) {
                m[2] = rand() % 3;
                m[3] = rand() % 8;
            }
            if (rand() & 1) {
                m[7] = rand() % 9;
                m[3] &= 0x3f;
                m[6] = 0;
            }
            a = m[8] | (m[9] << 8) | (m[10] << 16) | ((uint32_t) m[11] << 24);
            for (int i = 0; i < 256; i++)
                gmem[(a + i) & (GMEM_SIZE - 1)] = rand();
            if ((m[0] == 0x04) && (rand() & 1) && (((a & (GMEM_SIZE - 1)) + 88) < GMEM_SIZE)) {
                static const uint8_t cdbs[] = { 0x25, 0x28, 0x2a, 0x03, 0x12 };
                uint8_t             *d      = gmem + (a & (GMEM_SIZE - 1));

                d[0]  = ((rand() % 3) << 4) | (rand() % 9);
                d[10] = cdbs[rand() % 5];
            }
            CHECK(cmd(m) != LOST, "fuzz: completion lost for opcode %02x", m[0]);
            if ((rand() % 10) == 0) {
                const int q = rand() % SCSI_ID_MAX;

                if (disks[q].data != NULL)
                    disks[q].present ^= 1;
            }
            if ((rand() % 20) == 0)
                disks[rand() % SCSI_ID_MAX].fail ^= 1;
            for (int i = 0; i < 3; i++)
                fire(&dev->rb_timer);
            if ((rand() % 50) == 0) {
                dac960_reset(dev);
                mca_w(0x102, 0x01, dev);
            }
        }
        for (int i = 0; i < SCSI_ID_MAX; i++)
            disks[i].fail = 0;
    }
    printf("ok   fuzz, %d rounds\n", rounds);
}

int
main(int argc, char **argv)
{
    const unsigned seed   = (argc > 1) ? (unsigned) strtoul(argv[1], NULL, 0) : 1;
    const int      rounds = (argc > 2) ? atoi(argv[2]) : 20;
    const char    *tmp    = getenv("TMPDIR");

    setvbuf(stdout, NULL, _IONBF, 0);
    srand(seed);
    gmem = calloc(1, GMEM_SIZE);
    snprintf(nvr_dir, sizeof(nvr_dir), "%s/dac960-test-XXXXXX", (tmp && *tmp) ? tmp : "/tmp");
    if (mkdtemp(nvr_dir) == NULL) {
        perror("mkdtemp");
        return 2;
    }
    snprintf(nvr_file, sizeof(nvr_file), "%s/dac960m_ibm_1.nvr", nvr_dir);
    printf("seed %u, NVR files in %s\n", seed, nvr_dir);

    t_levels();
    t_double_failure(5, 3);
    t_double_failure(5, 4);
    t_double_failure(1, 2);
    t_double_failure(1, 3);
    t_failure_during_rebuild(5, 3);
    t_failure_during_rebuild(1, 2);
    t_failure_during_rebuild(1, 3);
    t_rebuild_disk_pulled();
    t_rebuild_codes(5, 3);
    t_rebuild_codes(1, 2);
    t_rebuild_codes(1, 3);
    t_shared_raid0(5, 3);
    t_shared_raid0(1, 2);
    t_raid0_disk_replaced();
    t_made_online();
    t_host_ffh();
    t_spare_not_wasted();
    t_09h_spare(5, 3);
    t_09h_spare(1, 2);
    t_09h_spare(1, 3);
    t_member_not_answering(5, 3);
    t_member_not_answering(1, 2);
    t_unit_attention();
    t_hot_spare();
    t_restart();
    t_nvr(rounds);
    t_unequal_arms(1, 2);
    t_unequal_arms(5, 3);
    t_queue_full();
    t_dcdb_short_write();
    t_device_state();
    t_wrap_cfg();
    t_rom_fail();
    t_fuzz(rounds);

    card_off();
    unlink(nvr_file);
    rmdir(nvr_dir);
    for (int i = 0; i < SCSI_ID_MAX; i++) {
        free(disks[i].data);
        if (commons[i] != NULL)
            free(commons[i]->temp_buffer);
        free(commons[i]);
    }
    for (int i = 0; i < DAC_MAX_SYSDRIVES; i++)
        free(shadow[i]);
    free(gmem);

    printf("%d of %d checks failed\n", fails, checks);
    return fails ? 1 : 0;
}
