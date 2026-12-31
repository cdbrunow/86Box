/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          High-level emulation of the Mylex DAC960 family of RAID
 *          controllers, Micro Channel front end (Mylex DAC960M and the
 *          IBM-branded versions of the same board).
 *
 *          The card's own i960 firmware is not run. The host only ever
 *          sees a 13-byte command mailbox, a status word and three
 *          doorbell registers, so that is what is implemented here. The
 *          interface was recovered from the Mylex and IBM DOS and OS/2
 *          drivers, the option ROM and IBM's DACMCF setup utility; the
 *          research notes are in the pull request that added this file.
 *
 *          Arrays are defined with the card's own setup utility, which
 *          stores a configuration block that is kept in an NVR file. RAID
 *          levels 0, 1 and 5 are mapped onto the disks on the card's SCSI
 *          bus. Until a configuration has been written, every fixed disk
 *          is presented as one system drive of its own.
 *
 *          SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <inttypes.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <wchar.h>
#define HAVE_STDARG_H
#include <86box/86box.h>
#include <86box/io.h>
#include <86box/timer.h>
#include <86box/dma.h>
#include <86box/pic.h>
#include <86box/mca.h>
#include <86box/mem.h>
#include <86box/rom.h>
#include <86box/device.h>
#include <86box/plat.h>
#include <86box/nvr.h>
#include <86box/scsi.h>
#include <86box/scsi_device.h>
#include <86box/scsi_dac960.h>

#define DAC960M_IBM_ROM "roms/scsi/mylex/ibm_raid_bios_1.05.bin"

/* The card decodes an 8 KB window: option ROM below, shared RAM above. */
#define DAC_WINDOW_SIZE 0x2000
#define DAC_ROM_SIZE    0x1000
#define DAC_RAM_SIZE    0x1000

/* Offsets into the shared RAM half of the window. */
#define RAM_HANDSHAKE   0x088d /* bit 1 set by the host, cleared when ready */
#define RAM_INIT_ERROR  0x088f
#define RAM_MAILBOX     0x0890
#define RAM_STATUS_ID   0x089d
#define RAM_STATUS      0x089e

/* I/O registers, relative to the base chosen through POS. */
#define REG_ATTENTION   4
#define REG_CONTROL     5
#define REG_STATUS      7

#define ATTN_NEW_COMMAND 0xd0
#define ATTN_STATUS_ACK  0xd1

#define CTRL_IRQ_ENABLE  0x01
#define CTRL_IRQ_CLEAR   0x40
#define STAT_COMPLETE    0x02

/* Firmware opcodes, old (firmware 1.x/2.x) numbering. */
#define CMD_READ_OLD         0x02
#define CMD_WRITE_OLD        0x03
#define CMD_DCDB             0x04
#define CMD_ENQUIRY_OLD      0x05
#define CMD_WRITE_CONFIG_OLD 0x06
#define CMD_READ_CONFIG_OLD  0x07
#define CMD_SYSDRIVE_SIZE     0x08 /* not in any open driver; used by the BIOS */
#define CMD_REBUILD          0x09
#define CMD_FLUSH            0x0a
#define CMD_REBUILD_STAT     0x0c
#define CMD_START_DEVICE     0x10
#define CMD_DEVICE_STATE_OLD 0x14
#define CMD_REBUILD_ASYNC    0x16
#define CMD_ERROR_TABLE      0x17
#define CMD_WRITE_CONFIG2    0x3c
#define CMD_READ_CONFIG2     0x3d
#define CMD_READ_SG_OLD      0x82
#define CMD_WRITE_SG_OLD     0x83

#define STS_OK              0x0000
#define STS_DATA_ERROR      0x0001
#define STS_DRIVE_OFFLINE   0x0002
#define STS_CHECK_CONDITION 0x0002
#define STS_NO_DEVICE       0x000e
#define STS_NO_CONFIG       0x0002
/* Why a rebuild did not happen or did not finish. The first two share a
   number in the firmware, as Linux's tables of it show. */
#define STS_REBUILD_ONLINE  0x0002 /* the disk is not dead */
#define STS_REBUILD_NO_SRC  0x0002 /* its drive is offline, or the other members can't be read */
#define STS_REBUILD_NEW_BAD 0x0004 /* the disk being rebuilt is gone, too small or can't be written */
#define STS_REBUILD_BUSY    0x0106 /* another rebuild is running */
#define STS_UNSUPPORTED     0x0104 /* DACMCF accepts this for Config2 */
#define STS_INVALID         0x0105

#define DAC_MAX_SYSDRIVES 8
#define DAC_QUEUE_LEN     16
#define DAC_CHUNK_SECTORS 128
#define DAC_DELAY_US      200.0 /* the card's own overhead per command */
#define DAC_BUS_US_PER_BYTE 0.1 /* a 10 MB/s Fast/Wide SCSI bus */
#define DAC_MAX_ARMS      8
#define DAC_CHANNELS      2
#define DAC_TARGETS       7
#define DAC_STRIPE        16 /* sectors per stripe unit: 8 KB */
#define DAC_REBUILD_ROWS  32      /* rows rebuilt per tick: 256 KB */
#define DAC_REBUILD_US    10000.0 /* tick length, giving about 25 MB/s */

/* Enquiry's rebuild flag. */
#define RB_STANDBY    0x01 /* a hot spare is being brought in */
#define RB_BACKGROUND 0x02 /* a rebuild was asked for */

/* Layout of the configuration block exchanged by opcodes 06h and 07h, as
   written by IBM's DACMCF 2.13: a count, eight system drives of eight arms
   each, then one entry per channel and target. */
#define CFG_SD_OFFSET 4
#define CFG_ARM_SIZE  52
#define CFG_SD_SIZE   (4 + (DAC_MAX_ARMS * CFG_ARM_SIZE))
#define CFG_PD_OFFSET (CFG_SD_OFFSET + (DAC_MAX_SYSDRIVES * CFG_SD_SIZE))
#define CFG_PD_SIZE   12
#define CFG_PD_COUNT  (DAC_CHANNELS * DAC_TARGETS)
#define CFG_SIZE      (CFG_PD_OFFSET + (CFG_PD_COUNT * CFG_PD_SIZE))

/* System drive states, as the firmware reports them. */
#define SD_ONLINE   0x03
#define SD_CRITICAL 0x04
#define SD_OFFLINE  0xff

/* Physical disk states, likewise. */
#define PD_DEAD    0x00
#define PD_WRONLY  0x02 /* replaced, waiting for a rebuild */
#define PD_ONLINE  0x03
#define PD_STANDBY 0x10

typedef struct dac960_xfer_t {
    uint32_t addr; /* current guest address */
    uint32_t left; /* bytes left in the current segment */
    uint32_t sg;   /* address of the next scatter/gather entry */
    int      segs; /* entries left, or -1 for one flat buffer */
} dac960_xfer_t;

typedef struct dac960_arm_t {
    uint8_t  id;    /* SCSI ID on the card's bus */
    uint8_t  chan;
    uint8_t  targ;
    uint8_t  ok;    /* the disk is there, large enough and online */
    uint8_t  wr;    /* write-only: being rebuilt, so written but not read */
    uint32_t start; /* first sector used on the disk */
    uint32_t size;  /* sectors used */
} dac960_arm_t;

typedef struct dac960_sd_t {
    uint8_t      level;
    uint8_t      narms;
    uint8_t      state;
    uint32_t     size; /* usable sectors */
    uint32_t     used; /* sectors of each arm in use: the shortest arm's
                          size, rounded down to a stripe unit */
    dac960_arm_t arm[DAC_MAX_ARMS];
} dac960_sd_t;

typedef struct dac960_t {
    uint8_t pos_regs[8];
    uint8_t ram[DAC_RAM_SIZE];
    rom_t   rom;

    mem_mapping_t mapping;
    uint16_t      io_base;
    uint8_t       io_on;
    int8_t        irq;
    uint8_t       irq_raised;
    uint8_t       irq_pending;

    uint8_t control;
    uint8_t status;

    /* Completions not yet shown to the host. */
    struct {
        uint8_t  id;
        uint16_t status;
        double   delay; /* microseconds from when its clock starts */
    } queue[DAC_QUEUE_LEN];
    uint8_t q_head;
    uint8_t q_count;
    uint8_t q_armed;
    uint8_t mbox_held; /* a command waits in the mailbox for a free slot */

    /* Time each disk has spent on the command being executed. */
    double disk_us[SCSI_ID_MAX];

    uint8_t     bus;
    uint8_t     nsys;
    dac960_sd_t sd[DAC_MAX_SYSDRIVES];

    /* The configuration as the setup utility wrote it, kept in an NVR file. */
    uint8_t cfg[CFG_SIZE];
    uint8_t cfg_valid;
    char    nvr_name[64];

    uint8_t iobuf[DAC_CHUNK_SECTORS * 512];

    /* Background rebuild: the disk, and how far through its arms it is. */
    uint8_t    rb_active; /* 0, or the reason as Enquiry reports it */
    uint8_t    rb_chan;
    uint8_t    rb_targ;
    uint8_t    rb_sd;
    uint8_t    rb_arm;
    uint32_t   rb_row;
    uint16_t   rb_status; /* why the last rebuild failed */
    pc_timer_t rb_timer;

    pc_timer_t timer;
} dac960_t;

#ifdef ENABLE_DAC960_LOG
int dac960_do_log = ENABLE_DAC960_LOG;

static void
dac960_log(const char *fmt, ...)
{
    va_list ap;

    if (dac960_do_log) {
        va_start(ap, fmt);
        pclog_ex(fmt, ap);
        va_end(ap);
    }
}
#else
#    define dac960_log(fmt, ...)
#endif

static void dac960_scan(dac960_t *dev);
static void dac960_execute(dac960_t *dev);

static void
dac960_update_irq(dac960_t *dev)
{
    const uint8_t want = dev->irq_pending && (dev->control & CTRL_IRQ_ENABLE);

    if (dev->irq < 0)
        return;

    if (want && !dev->irq_raised)
        picint(1 << dev->irq);
    else if (!want && dev->irq_raised)
        picintc(1 << dev->irq);

    dev->irq_raised = want;
}

/* Move the oldest queued completion into the status registers. */
static void
dac960_post_next(dac960_t *dev)
{
    if ((dev->status & STAT_COMPLETE) || (dev->q_count == 0))
        return;

    dev->ram[RAM_STATUS_ID]  = dev->queue[dev->q_head].id;
    dev->ram[RAM_STATUS]     = dev->queue[dev->q_head].status & 0xff;
    dev->ram[RAM_STATUS + 1] = dev->queue[dev->q_head].status >> 8;
    dev->q_head              = (dev->q_head + 1) % DAC_QUEUE_LEN;
    dev->q_count--;

    dev->status |= STAT_COMPLETE;
    dev->irq_pending = 1;
    dac960_update_irq(dev);

    /* A slot is free again: take the command that was left waiting. */
    if (dev->mbox_held) {
        dev->mbox_held = 0;
        dac960_execute(dev);
    }
}

/* Start the clock on the oldest queued completion. They are timed one
   after another, as if the card worked through its commands in order. */
static void
dac960_arm(dac960_t *dev)
{
    if ((dev->q_count == 0) || dev->q_armed)
        return;

    dev->q_armed = 1;
    timer_on_auto(&dev->timer, dev->queue[dev->q_head].delay);
}

static void
dac960_timer(void *priv)
{
    dac960_t *dev = (dac960_t *) priv;

    dev->q_armed = 0;
    if (dev->q_count == 0)
        return;

    if (dev->status & STAT_COMPLETE) {
        /* The host has not taken the previous status yet. This one is
           due; it goes out shortly after the acknowledge. */
        dev->queue[dev->q_head].delay = DAC_DELAY_US;
        return;
    }

    dac960_post_next(dev);
    dac960_arm(dev);
}

/* Queue a command's completion, to appear after the time its disk work
   took: the card's own overhead plus the busiest disk, since the disks of
   an array work side by side. */
static void
dac960_complete(dac960_t *dev, uint8_t id, uint16_t status)
{
    double busiest = 0.0;

    for (uint8_t i = 0; i < SCSI_ID_MAX; i++) {
        if (dev->disk_us[i] > busiest)
            busiest = dev->disk_us[i];
    }

    if (dev->q_count < DAC_QUEUE_LEN) {
        const uint8_t slot      = (dev->q_head + dev->q_count) % DAC_QUEUE_LEN;
        dev->queue[slot].id     = id;
        dev->queue[slot].status = status;
        dev->queue[slot].delay  = DAC_DELAY_US + busiest;
        dev->q_count++;
    }

    dac960_arm(dev);
}

/* Copy between a host buffer and guest memory, following the transfer's
   scatter/gather list if it has one. Returns the bytes actually moved. */
static uint32_t
dac960_guest_copy(dac960_xfer_t *x, uint8_t *buf, uint32_t len, int to_guest)
{
    uint32_t done = 0;

    while (done < len) {
        if (x->left == 0) {
            uint8_t ent[8];

            if (x->segs <= 0)
                break;
            dma_bm_read(x->sg, ent, 8, 1);
            x->addr = ent[0] | (ent[1] << 8) | (ent[2] << 16) | ((uint32_t) ent[3] << 24);
            x->left = ent[4] | (ent[5] << 8) | (ent[6] << 16) | ((uint32_t) ent[7] << 24);
            x->sg += 8;
            x->segs--;
            continue;
        }

        uint32_t n = len - done;
        if (n > x->left)
            n = x->left;

        if (to_guest)
            dma_bm_write(x->addr, buf + done, n, 1);
        else
            dma_bm_read(x->addr, buf + done, n, 1);

        x->addr += n;
        x->left -= n;
        done += n;
    }

    return done;
}

/* Run one SCSI command against a device on the card's bus. The data, if
   any, goes to or comes from guest memory through x, or a host buffer when
   x is NULL. Returns the SCSI status byte, or 0xff if nothing is there. */
static uint8_t
dac960_scsi(dac960_t *dev, uint8_t id, uint8_t *cdb, dac960_xfer_t *x,
            uint8_t *buf, int32_t len)
{
    scsi_device_t *sd;
    double         period;

    if (id >= SCSI_ID_MAX)
        return 0xff;

    sd = &scsi_devices[dev->bus][id];
    if (!scsi_device_present(sd))
        return 0xff;

    sd->buffer_length = (len > 0) ? len : -1;
    scsi_device_identify(sd, cdb[1] >> 5);
    scsi_device_command_phase0(sd, cdb);

    /* What the disk says the operation takes (seek and transfer, from its
       speed profile), or failing that the time to move the data over a
       10 MB/s bus. */
    period = scsi_device_get_callback(sd);
    if (period > 0.0)
        dev->disk_us[id] += period;
    else if (sd->buffer_length > 0)
        dev->disk_us[id] += ((double) sd->buffer_length) * DAC_BUS_US_PER_BYTE;

    if ((sd->phase != SCSI_PHASE_STATUS) && (sd->buffer_length > 0)) {
        int32_t n = sd->buffer_length;

        if ((len > 0) && (n > len))
            n = len;

        if (sd->phase == SCSI_PHASE_DATA_IN) {
            if (x != NULL)
                dac960_guest_copy(x, sd->sc->temp_buffer, n, 1);
            else if (buf != NULL)
                memcpy(buf, sd->sc->temp_buffer, n);
        } else {
            int32_t got = 0;

            if (x != NULL)
                got = (int32_t) dac960_guest_copy(x, sd->sc->temp_buffer, n, 0);
            else if (buf != NULL) {
                memcpy(sd->sc->temp_buffer, buf, n);
                got = n;
            }
            /* The device writes all it asked for. Whatever the host did
               not send is zeros, not what the buffer held before. */
            if (got < sd->buffer_length)
                memset(sd->sc->temp_buffer + got, 0x00, sd->buffer_length - got);
        }

        scsi_device_command_phase1(sd);
    }

    scsi_device_identify(sd, SCSI_LUN_USE_CDB);

    return sd->status;
}

/* Channel and target as the firmware numbers them, to an ID on the single
   SCSI bus 86Box gives the card: channel 0 is IDs 0-6, channel 1 IDs 8-14. */
static uint8_t
dac960_id(uint8_t chan, uint8_t targ)
{
    if ((chan >= DAC_CHANNELS) || (targ >= DAC_TARGETS))
        return 0xff;

    return (chan * 8) + targ;
}

static int
dac960_disk_present(const dac960_t *dev, uint8_t id)
{
    if (id >= SCSI_ID_MAX)
        return 0;

    return scsi_device_present((scsi_device_t *) &scsi_devices[dev->bus][id]) && (scsi_devices[dev->bus][id].type == SCSI_FIXED_DISK);
}

/* Size of a disk in sectors, or 0 if it does not answer. A disk put in
   while the machine runs answers its first command with a unit attention,
   which a controller takes in its stride: the command is tried once more. */
static uint32_t
dac960_disk_size(dac960_t *dev, uint8_t id)
{
    uint8_t cdb[12] = { 0x25 }; /* READ CAPACITY (10) */
    uint8_t cap[8]  = { 0 };

    if (!dac960_disk_present(dev, id))
        return 0;
    if ((dac960_scsi(dev, id, cdb, NULL, cap, 8) != SCSI_STATUS_OK) &&
        (dac960_scsi(dev, id, cdb, NULL, cap, 8) != SCSI_STATUS_OK))
        return 0;

    return (((uint32_t) cap[0] << 24) | (cap[1] << 16) | (cap[2] << 8) | cap[3]) + 1;
}

/* Read or write up to DAC_CHUNK_SECTORS sectors of one disk. 0 on success. */
static int
dac960_disk_io(dac960_t *dev, uint8_t id, uint32_t lba, uint32_t n, uint8_t *buf, int write)
{
    uint8_t cdb[12] = { 0 };

    cdb[0] = write ? 0x2a : 0x28; /* WRITE (10) / READ (10) */
    cdb[2] = lba >> 24;
    cdb[3] = lba >> 16;
    cdb[4] = lba >> 8;
    cdb[5] = lba;
    cdb[7] = n >> 8;
    cdb[8] = n;

    return (dac960_scsi(dev, id, cdb, NULL, buf, n * 512) == SCSI_STATUS_OK) ? 0 : -1;
}

static int
dac960_arm_io(dac960_t *dev, const dac960_arm_t *arm, uint32_t sect, uint32_t n, uint8_t *buf, int write)
{
    if (!arm->ok || ((sect + n) > arm->size))
        return -1;

    return dac960_disk_io(dev, arm->id, arm->start + sect, n, buf, write);
}

/* Write to a member that is online or being rebuilt. */
static int
dac960_arm_wr(dac960_t *dev, const dac960_arm_t *arm, uint32_t sect, uint32_t n, uint8_t *buf)
{
    if ((!arm->ok && !arm->wr) || ((sect + n) > arm->size))
        return -1;

    return dac960_disk_io(dev, arm->id, arm->start + sect, n, buf, 1);
}

static void
dac960_xor(uint8_t *dst, const uint8_t *src, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++)
        dst[i] ^= src[i];
}

/* XOR together the same part of a RAID 5 row from every member but one.
   That yields the missing member's contents, or the parity of the rest. */
static int
dac960_r5_xor_others(dac960_t *dev, const dac960_sd_t *sd, uint8_t skip, uint8_t skip2,
                     uint32_t sect, uint32_t n, uint8_t *out)
{
    uint8_t tmp[DAC_STRIPE * 512];

    memset(out, 0x00, n * 512);
    for (uint8_t j = 0; j < sd->narms; j++) {
        if ((j == skip) || (j == skip2))
            continue;
        if (dac960_arm_io(dev, &sd->arm[j], sect, n, tmp, 0))
            return -1;
        dac960_xor(out, tmp, n * 512);
    }

    return 0;
}

/*
 * Read or write part of a system drive through a host buffer.
 *
 * The on-disk arrangement is this emulation's own; it is not known to match
 * what real firmware writes. Data is cut into units of DAC_STRIPE sectors.
 *   RAID 0: unit u is on member u mod n, row u / n.
 *   RAID 1: the members are treated as one run of slots, slot p being on
 *           member p mod n, row p / n; unit u is stored in slots 2u and
 *           2u + 1. With two members that is a plain mirror, with more it
 *           is the staggered mirror IBM's utility calls hybrid RAID 1.
 *   RAID 5: row r holds n - 1 data units and one parity unit, the parity
 *           on member (n - 1) - (r mod n), the data on the others in order.
 * One missing member is tolerated at levels 1 and 5.
 */
static int
dac960_sd_io(dac960_t *dev, const dac960_sd_t *sd, uint32_t lba, uint32_t count, uint8_t *buf, int write)
{
    const uint8_t n = sd->narms;

    if ((n == 0) || (sd->state == SD_OFFLINE))
        return -1;

    /* A drive that is one disk needs no cutting up. */
    if (n == 1)
        return dac960_arm_io(dev, &sd->arm[0], lba, count, buf, write);

    while (count > 0) {
        const uint32_t off = lba % DAC_STRIPE;
        const uint32_t len = MIN(count, DAC_STRIPE - off);
        const uint32_t u   = lba / DAC_STRIPE;
        int            err = 0;

        if (sd->level == 1) {
            const uint32_t      s  = u * 2;
            const dac960_arm_t *a0 = &sd->arm[s % n];
            const dac960_arm_t *a1 = &sd->arm[(s + 1) % n];
            const uint32_t      p0 = ((s / n) * DAC_STRIPE) + off;
            const uint32_t      p1 = (((s + 1) / n) * DAC_STRIPE) + off;

            if (write) {
                if (!a0->ok && !a1->ok)
                    err = -1;
                if (a0->ok || a0->wr)
                    err |= dac960_arm_wr(dev, a0, p0, len, buf);
                if (a1->ok || a1->wr)
                    err |= dac960_arm_wr(dev, a1, p1, len, buf);
            } else if (a0->ok)
                err = dac960_arm_io(dev, a0, p0, len, buf, 0);
            else
                err = dac960_arm_io(dev, a1, p1, len, buf, 0);
        } else if ((sd->level == 5) && (n >= 3)) {
            const uint32_t      r    = u / (n - 1);
            const uint8_t       k    = u % (n - 1);
            const uint8_t       p    = (n - 1) - (r % n);
            const uint8_t       a    = (k < p) ? k : (k + 1);
            const uint32_t      sect = (r * DAC_STRIPE) + off;
            const dac960_arm_t *da   = &sd->arm[a];
            const dac960_arm_t *pa   = &sd->arm[p];
            uint8_t             par[DAC_STRIPE * 512];
            uint8_t             old[DAC_STRIPE * 512];

            if (!write) {
                if (da->ok)
                    err = dac960_arm_io(dev, da, sect, len, buf, 0);
                else
                    err = dac960_r5_xor_others(dev, sd, a, a, sect, len, buf);
            } else if (da->ok && pa->ok) {
                /* New parity = old parity ^ old data ^ new data. */
                err = dac960_arm_io(dev, da, sect, len, old, 0) | dac960_arm_io(dev, pa, sect, len, par, 0);
                if (!err) {
                    dac960_xor(par, old, len * 512);
                    dac960_xor(par, buf, len * 512);
                    err = dac960_arm_io(dev, da, sect, len, buf, 1) | dac960_arm_io(dev, pa, sect, len, par, 1);
                }
            } else if (da->ok) {
                /* The parity member is the one that is gone. If it is
                   being rebuilt, give it the row's new parity. */
                err = dac960_arm_io(dev, da, sect, len, buf, 1);
                if (!err && pa->wr) {
                    err = dac960_r5_xor_others(dev, sd, p, p, sect, len, par);
                    if (!err)
                        err = dac960_arm_wr(dev, pa, sect, len, par);
                }
            } else if (pa->ok) {
                /* The data member is gone: only the parity can record it. */
                err = dac960_r5_xor_others(dev, sd, a, p, sect, len, par);
                if (!err) {
                    dac960_xor(par, buf, len * 512);
                    err = dac960_arm_io(dev, pa, sect, len, par, 1);
                }
                if (!err && da->wr)
                    err = dac960_arm_wr(dev, da, sect, len, buf);
            } else
                err = -1;
        } else
            err = dac960_arm_io(dev, &sd->arm[u % n], ((u / n) * DAC_STRIPE) + off, len, buf, write);

        if (err)
            return -1;

        buf += len * 512;
        lba += len;
        count -= len;
    }

    return 0;
}

static uint32_t
dac960_get32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t) p[3] << 24);
}

static void
dac960_put32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
    p[2] = (v >> 16) & 0xff;
    p[3] = (v >> 24) & 0xff;
}

static void
dac960_cfg_load(dac960_t *dev)
{
    FILE *fp = nvr_fopen(dev->nvr_name, "rb");

    dev->cfg_valid = 0;
    if (fp != NULL) {
        dev->cfg_valid = (fread(dev->cfg, 1, CFG_SIZE, fp) == CFG_SIZE);
        fclose(fp);
    }
}

static void
dac960_cfg_save(dac960_t *dev)
{
    FILE *fp = nvr_fopen(dev->nvr_name, "wb");

    if (fp != NULL) {
        fwrite(dev->cfg, 1, CFG_SIZE, fp);
        fclose(fp);
    }
}

/* The configuration's entry for one physical disk. */
static uint8_t *
dac960_pd(dac960_t *dev, uint8_t chan, uint8_t targ)
{
    return &dev->cfg[CFG_PD_OFFSET + (((chan * DAC_TARGETS) + targ) * CFG_PD_SIZE)];
}

/* Work out the system drives: from the stored configuration if there is
   one, otherwise one per disk found. Done on demand rather than at start-up,
   because the disks may attach to the bus after the card does. */
static void
dac960_scan_map(dac960_t *dev)
{
    uint8_t changed = 0;

    memset(dev->sd, 0x00, sizeof(dev->sd));
    dev->nsys = 0;

    if (!dev->cfg_valid) {
        for (uint8_t id = 0; (id < SCSI_ID_MAX) && (dev->nsys < DAC_MAX_SYSDRIVES); id++) {
            dac960_sd_t   *sd   = &dev->sd[dev->nsys];
            const uint32_t size = dac960_disk_size(dev, id);

            if (size == 0)
                continue;

            sd->level       = 0;
            sd->narms       = 1;
            sd->state       = SD_ONLINE;
            sd->size        = size;
            sd->arm[0].id   = id;
            sd->arm[0].ok   = 1;
            sd->arm[0].size = size;
            sd->used        = size;
            dev->nsys++;
        }
        return;
    }

    /* A configured disk that has gone missing is recorded as dead, and
       stays dead when it comes back: its contents are stale by then. Only
       a rebuild brings it online again. */
    for (uint8_t i = 0; i < CFG_PD_COUNT; i++) {
        uint8_t *pd = &dev->cfg[CFG_PD_OFFSET + (i * CFG_PD_SIZE)];

        if (pd[0] && (pd[3] == PD_ONLINE) && !dac960_disk_present(dev, dac960_id(i / DAC_TARGETS, i % DAC_TARGETS))) {
            pd[3]   = PD_DEAD;
            changed = 1;
        }
    }
    if (changed)
        dac960_cfg_save(dev);

    changed   = 0;
    dev->nsys = MIN(dev->cfg[0], DAC_MAX_SYSDRIVES);
    for (uint8_t i = 0; i < dev->nsys; i++) {
        uint8_t     *c       = &dev->cfg[CFG_SD_OFFSET + (i * CFG_SD_SIZE)];
        dac960_sd_t *sd      = &dev->sd[i];
        uint8_t      missing = 0;
        uint8_t      lost    = 0;
        uint8_t      redundant;
        uint32_t     arm_min = 0xffffffff;

        sd->level = c[1] & 0x7f;
        sd->narms = MIN(c[2], DAC_MAX_ARMS);
        for (uint8_t k = 0; k < sd->narms; k++) {
            const uint8_t *a   = c + 4 + (k * CFG_ARM_SIZE);
            dac960_arm_t  *arm = &sd->arm[k];

            /* Only the first of an arm's four possible extents is used. */
            arm->id    = dac960_id(a[4], a[5]);
            arm->start = dac960_get32(&a[8]);
            arm->size  = dac960_get32(&a[12]);
            arm->chan  = a[4];
            arm->targ  = a[5];
            /* The sum is taken in 64 bits: the guest writes these values,
               and a start near 2^32 must not wrap round to a small end. */
            if ((a[4] < DAC_CHANNELS) && (a[5] < DAC_TARGETS) &&
                ((uint64_t) dac960_disk_size(dev, arm->id) >= ((uint64_t) arm->start + arm->size))) {
                arm->ok = (dac960_pd(dev, a[4], a[5])[3] == PD_ONLINE);
                arm->wr = (dac960_pd(dev, a[4], a[5])[3] == PD_WRONLY);
            }
            if (!arm->ok)
                missing++;
            if ((a[4] < DAC_CHANNELS) && (a[5] < DAC_TARGETS) && dac960_pd(dev, a[4], a[5])[0] &&
                ((dac960_pd(dev, a[4], a[5])[3] == PD_DEAD) || (dac960_pd(dev, a[4], a[5])[3] == PD_WRONLY)))
                lost++;
            if (arm->size < arm_min)
                arm_min = arm->size;
        }

        if (sd->narms == 0)
            arm_min = 0;
        arm_min -= arm_min % DAC_STRIPE;
        sd->used = arm_min;

        if (sd->level == 5)
            sd->size = (sd->narms >= 3) ? (arm_min * (sd->narms - 1)) : 0;
        else if (sd->level == 1)
            sd->size = (((arm_min / DAC_STRIPE) * sd->narms) / 2) * DAC_STRIPE;
        else
            sd->size = arm_min * sd->narms;

        redundant = ((sd->level == 1) || (sd->level == 5)) && (sd->narms >= 2);
        if ((missing == 0) && (sd->size != 0))
            sd->state = SD_ONLINE;
        else if ((missing == 1) && (sd->size != 0) && redundant)
            sd->state = SD_CRITICAL;
        else
            sd->state = SD_OFFLINE;

        /* A RAID 1 or RAID 5 drive that went offline because more than one
           member's contents are gone (dead, or write-only while being
           rebuilt) has lost data for good, and stays offline even if its
           disks are all set online again. A member that is only not
           answering for now loses nothing. The state byte keeps the fact
           in the stored configuration until the drive is deleted and
           created again (see dac960_cmd_write_config).

           A RAID 0 drive gets no such mark, and one found in an older
           file is ignored: it is offline while one of its disks is dead
           or write-only, and comes back when that disk is online again,
           whether rebuilt for a redundant drive that shares it or set
           online by the host with 10h, with that disk's share of the data
           gone. IBM's DACMCF does the same: after a successful rebuild it
           marks every drive with an arm on the disk Good, whatever its
           level. */
        if (redundant && (c[0] == SD_OFFLINE))
            sd->state = SD_OFFLINE;
        else if (redundant && (sd->state == SD_OFFLINE) && (lost > 1)) {
            c[0]    = SD_OFFLINE;
            changed = 1;
        }
    }
    if (changed)
        dac960_cfg_save(dev);
}

/* Whether two system drive entries of the configuration describe the same
   drive: level, arms, and where each arm is. The write-back flag and the
   creation date may differ. */
static int
dac960_sd_same(const uint8_t *a, const uint8_t *b)
{
    if (((a[1] & 0x7f) != (b[1] & 0x7f)) || (a[2] != b[2]))
        return 0;

    for (uint8_t k = 0; k < MIN(a[2], DAC_MAX_ARMS); k++) {
        if (memcmp(a + 4 + (k * CFG_ARM_SIZE) + 4, b + 4 + (k * CFG_ARM_SIZE) + 4, 12) != 0)
            return 0;
    }

    return 1;
}

/* Opcode 06h: the setup utility hands over a complete configuration. */
static uint16_t
dac960_cmd_write_config(dac960_t *dev, uint32_t addr)
{
    uint8_t       old[CFG_SIZE];
    const uint8_t old_valid = dev->cfg_valid;

    /* A rebuild in progress is abandoned; if the new configuration still
       has the disk as write-only, it starts again from the beginning. */
    dev->rb_active = 0;
    timer_disable(&dev->rb_timer);

    memcpy(old, dev->cfg, CFG_SIZE);
    dma_bm_read(addr, dev->cfg, CFG_SIZE, 1);
    dev->cfg_valid = 1;

    /* A RAID 1 or RAID 5 drive that has lost data stays offline across a
       rewrite that keeps it as it was, whatever state byte the utility
       sends for it: only deleting it and creating it again brings it
       back. A drive is matched by its definition, not its slot, since
       deleting another drive moves it.

       The mark is the card's own. An FFh that arrives from the host for
       any other drive is not one: the utility writes back the state it
       last read, which is FFh for a drive that was merely offline at the
       time, and that must not keep the drive down for good. */
    for (uint8_t i = 0; i < MIN(dev->cfg[0], DAC_MAX_SYSDRIVES); i++) {
        uint8_t *c    = &dev->cfg[CFG_SD_OFFSET + (i * CFG_SD_SIZE)];
        uint8_t  keep = 0;

        for (uint8_t j = 0; old_valid && (j < MIN(old[0], DAC_MAX_SYSDRIVES)); j++) {
            const uint8_t *o = &old[CFG_SD_OFFSET + (j * CFG_SD_SIZE)];

            if ((o[0] == SD_OFFLINE) && dac960_sd_same(o, c))
                keep = 1;
        }

        if (keep)
            c[0] = SD_OFFLINE;
        else if (c[0] == SD_OFFLINE)
            c[0] = SD_ONLINE;
    }
    dac960_cfg_save(dev);
    dac960_scan(dev);

    return STS_OK;
}

/* Opcode 07h: return the stored configuration, with the state of each
   system drive as it is now. */
static uint16_t
dac960_cmd_read_config(dac960_t *dev, uint32_t addr)
{
    uint8_t out[CFG_SIZE];

    if (!dev->cfg_valid)
        return STS_NO_CONFIG;

    dac960_scan(dev);
    memcpy(out, dev->cfg, CFG_SIZE);

    for (uint8_t i = 0; i < dev->nsys; i++)
        out[CFG_SD_OFFSET + (i * CFG_SD_SIZE)] = dev->sd[i].state;

    dma_bm_write(addr, out, CFG_SIZE, 1);

    return STS_OK;
}

/*
 * Rebuilding a dead or replaced disk from the rest of its arrays runs in
 * the background, a few rows per timer tick, so the guest keeps running and
 * can ask how far it has got. While it runs the disk is write-only: new
 * data is written to it as well, but nothing is read from it.
 */

/* Move to the next arm that needs rebuilding, starting from the current
   position. Returns 1 if there is one, 0 when none is left, and -1 if one
   is left that cannot be rebuilt: its system drive has lost a second
   member, the disk being rebuilt has gone, or the disk is too small for
   its share. The disk must not come online with nothing restored. */
static int
dac960_rebuild_next(dac960_t *dev)
{
    const uint8_t id = dac960_id(dev->rb_chan, dev->rb_targ);

    if (!dac960_disk_present(dev, id)) {
        dev->rb_status = STS_REBUILD_NEW_BAD;
        return -1;
    }

    for (; dev->rb_sd < dev->nsys; dev->rb_sd++, dev->rb_arm = 0, dev->rb_row = 0) {
        const dac960_sd_t *sd = &dev->sd[dev->rb_sd];

        if ((sd->level != 1) && (sd->level != 5))
            continue; /* nothing can restore a striped drive's share */

        if (sd->state == SD_OFFLINE) {
            for (uint8_t k = 0; k < sd->narms; k++) {
                if ((sd->arm[k].id == id) && !sd->arm[k].ok) {
                    dev->rb_status = STS_REBUILD_NO_SRC;
                    return -1;
                }
            }
            continue;
        }

        for (; dev->rb_arm < sd->narms; dev->rb_arm++, dev->rb_row = 0) {
            const dac960_arm_t *arm = &sd->arm[dev->rb_arm];

            if ((arm->id != id) || arm->ok)
                continue;
            if (!arm->wr) {
                /* Too small for its share, or no longer write-only. */
                dev->rb_status = STS_REBUILD_NEW_BAD;
                return -1;
            }
            if (dev->rb_row < (sd->used / DAC_STRIPE))
                return 1;
        }
    }

    return 0;
}

static void
dac960_rebuild_end(dac960_t *dev, int ok)
{
    uint16_t status;

    if (ok)
        dev->rb_status = STS_OK;
    status = dev->rb_status;
    dac960_pd(dev, dev->rb_chan, dev->rb_targ)[3] = ok ? PD_ONLINE : PD_DEAD;
    dev->rb_active = 0;
    timer_disable(&dev->rb_timer);
    dac960_cfg_save(dev);
    dac960_log("DAC960: rebuild of %d:%d %s\n", dev->rb_chan, dev->rb_targ, ok ? "complete" : "failed");
    dac960_scan(dev);
    /* The scan may have started a hot spare's takeover, which can refuse
       at once and set a code of its own. This is still the result of the
       rebuild that has just ended. */
    dev->rb_status = status;
}

/* Rebuild up to this many rows. */
static void
dac960_rebuild_step(dac960_t *dev, uint32_t rows)
{
    uint8_t buf[DAC_STRIPE * 512];

    while (dev->rb_active && (rows-- > 0)) {
        const dac960_sd_t  *sd;
        const dac960_arm_t *arm;
        uint8_t             n;
        uint32_t            sect;

        const int more = dac960_rebuild_next(dev);

        if (more <= 0) {
            dac960_rebuild_end(dev, more == 0);
            return;
        }

        sd   = &dev->sd[dev->rb_sd];
        arm  = &sd->arm[dev->rb_arm];
        n    = sd->narms;
        sect = dev->rb_row * DAC_STRIPE;

        if (sd->level == 5) {
            if (dac960_r5_xor_others(dev, sd, dev->rb_arm, dev->rb_arm, sect, DAC_STRIPE, buf)) {
                dev->rb_status = STS_REBUILD_NO_SRC;
                dac960_rebuild_end(dev, 0);
                return;
            }
        } else {
            /* This row is one slot; its twin holds the same data. */
            const uint32_t twin = ((dev->rb_row * n) + dev->rb_arm) ^ 1;

            if ((twin / n) >= (sd->used / DAC_STRIPE)) {
                dev->rb_row++;
                continue;
            }
            if (dac960_arm_io(dev, &sd->arm[twin % n], (twin / n) * DAC_STRIPE, DAC_STRIPE, buf, 0)) {
                dev->rb_status = STS_REBUILD_NO_SRC;
                dac960_rebuild_end(dev, 0);
                return;
            }
        }

        if (dac960_disk_io(dev, arm->id, arm->start + sect, DAC_STRIPE, buf, 1)) {
            dev->rb_status = STS_REBUILD_NEW_BAD;
            dac960_rebuild_end(dev, 0);
            return;
        }
        dev->rb_row++;
    }
}

static void
dac960_rebuild_timer(void *priv)
{
    dac960_t *dev = (dac960_t *) priv;

    if (!dev->rb_active)
        return;

    /* The map is rebuilt from the configuration whenever the host asks
       about the drives, so refresh it here rather than trust it. */
    dac960_scan_map(dev);
    dac960_rebuild_step(dev, DAC_REBUILD_ROWS);
    if (dev->rb_active)
        timer_on_auto(&dev->rb_timer, DAC_REBUILD_US);
}

static uint16_t
dac960_rebuild_start(dac960_t *dev, uint8_t chan, uint8_t targ, uint8_t reason)
{
    const uint8_t id = dac960_id(chan, targ);
    uint8_t      *pd;

    if (!dev->cfg_valid || (id == 0xff))
        return STS_INVALID;
    if (dev->rb_active)
        return ((dev->rb_chan == chan) && (dev->rb_targ == targ)) ? STS_OK : STS_REBUILD_BUSY;

    pd = dac960_pd(dev, chan, targ);
    if (!pd[0] || (pd[3] == PD_ONLINE))
        return STS_REBUILD_ONLINE;
    if (!dac960_disk_present(dev, id))
        return STS_REBUILD_NEW_BAD;

    if (pd[3] != PD_WRONLY) {
        pd[3] = PD_WRONLY;
        dac960_cfg_save(dev);
    }
    dac960_scan_map(dev);

    dev->rb_active = reason;
    dev->rb_chan   = chan;
    dev->rb_targ   = targ;
    dev->rb_sd     = 0;
    dev->rb_arm    = 0;
    dev->rb_row    = 0;

    /* Refuse at once if there is nothing to rebuild it from. */
    if (dac960_rebuild_next(dev) < 0) {
        dev->rb_active = 0;
        pd[3]          = PD_DEAD;
        dac960_cfg_save(dev);
        dac960_scan_map(dev);
        return dev->rb_status;
    }
    dev->rb_sd  = 0;
    dev->rb_arm = 0;
    dev->rb_row = 0;

    dac960_log("DAC960: rebuild of %d:%d started\n", chan, targ);
    timer_on_auto(&dev->rb_timer, DAC_REBUILD_US);

    return STS_OK;
}

/*
 * A hot spare (a disk in standby) takes the place of a dead member of a
 * redundant system drive: every arm that used the dead disk is pointed at
 * the spare, which is then rebuilt. The dead disk stays in the table as
 * dead and belongs to nothing.
 */
static void
dac960_hot_spare(dac960_t *dev)
{
    if (dev->rb_active)
        return;

    for (uint8_t i = 0; i < dev->nsys; i++) {
        const dac960_sd_t *sd = &dev->sd[i];

        if (sd->state != SD_CRITICAL)
            continue;

        for (uint8_t k = 0; k < sd->narms; k++) {
            const uint8_t chan = sd->arm[k].chan;
            const uint8_t targ = sd->arm[k].targ;
            uint64_t      need    = 0;
            uint8_t       blocked = 0;

            if (sd->arm[k].ok || (chan >= DAC_CHANNELS) || (targ >= DAC_TARGETS))
                continue;

            /* A member already marked as replaced only needs rebuilding.
               That also resumes a rebuild cut short by a power-off. */
            if (sd->arm[k].wr) {
                dac960_rebuild_start(dev, chan, targ, RB_BACKGROUND);
                return;
            }
            if (dac960_pd(dev, chan, targ)[3] != PD_DEAD)
                continue;

            /* If a RAID 1 or RAID 5 drive that is offline also uses the
               dead disk, the rebuild would fail at once and the spare end
               up dead in its place, and the next spare after it. Leave
               the spares alone until that drive has been deleted. */
            for (uint8_t j = 0; j < dev->nsys; j++) {
                const dac960_sd_t *o = &dev->sd[j];

                if (((o->level != 1) && (o->level != 5)) || (o->state != SD_OFFLINE))
                    continue;
                for (uint8_t m = 0; m < o->narms; m++)
                    if ((o->arm[m].chan == chan) && (o->arm[m].targ == targ))
                        blocked = 1;
            }
            if (blocked)
                continue;

            /* The spare has to hold everything the dead disk held. */
            for (uint8_t j = 0; j < dev->nsys; j++)
                for (uint8_t m = 0; m < dev->sd[j].narms; m++)
                    if ((dev->sd[j].arm[m].chan == chan) && (dev->sd[j].arm[m].targ == targ))
                        need = MAX(need, (uint64_t) dev->sd[j].arm[m].start + dev->sd[j].arm[m].size);

            for (uint8_t s = 0; s < CFG_PD_COUNT; s++) {
                uint8_t      *spare = &dev->cfg[CFG_PD_OFFSET + (s * CFG_PD_SIZE)];
                const uint8_t sc    = s / DAC_TARGETS;
                const uint8_t st    = s % DAC_TARGETS;

                if (!spare[0] || (spare[3] != PD_STANDBY) || ((uint64_t) dac960_disk_size(dev, dac960_id(sc, st)) < need))
                    continue;

                for (uint8_t j = 0; j < MIN(dev->cfg[0], DAC_MAX_SYSDRIVES); j++) {
                    uint8_t *c = &dev->cfg[CFG_SD_OFFSET + (j * CFG_SD_SIZE)];

                    for (uint8_t m = 0; m < MIN(c[2], DAC_MAX_ARMS); m++) {
                        uint8_t *a = c + 4 + (m * CFG_ARM_SIZE);

                        if ((a[4] == chan) && (a[5] == targ)) {
                            a[4] = sc;
                            a[5] = st;
                        }
                    }
                }

                dac960_log("DAC960: hot spare %d:%d takes over from %d:%d\n", sc, st, chan, targ);
                spare[3] = PD_WRONLY;
                dac960_cfg_save(dev);
                dac960_rebuild_start(dev, sc, st, RB_STANDBY);
                return;
            }
        }
    }
}

static void
dac960_scan(dac960_t *dev)
{
    dac960_scan_map(dev);
    if (dev->cfg_valid)
        dac960_hot_spare(dev);
}

/* Opcode 09h waits for the rebuild; 16h starts it and returns. A rebuild
   that fails says why, in the terms Linux's driver gives the two codes:
   0002h when the system drive being rebuilt into has gone offline or the
   surviving members can't be read, 0004h when the disk being rebuilt is
   gone, too small or can't be written. DACMCF itself only tells zero from
   non-zero and judges the outcome by the disk's state (14h). */
static uint16_t
dac960_cmd_rebuild(dac960_t *dev, const uint8_t *mbox, int wait)
{
    const uint16_t status = dac960_rebuild_start(dev, mbox[2], mbox[3], RB_BACKGROUND);

    if ((status != STS_OK) || !wait)
        return status;

    /* Wait for this disk's rebuild only. If it fails, a hot spare may take
       the disk's place as it ends; that takeover goes on in the background,
       as after 16h, and must not decide what this command returns. */
    while (dev->rb_active && (dev->rb_chan == mbox[2]) && (dev->rb_targ == mbox[3]))
        dac960_rebuild_step(dev, DAC_REBUILD_ROWS);

    return (dac960_pd(dev, mbox[2], mbox[3])[3] == PD_ONLINE) ? STS_OK : dev->rb_status;
}

/* Opcode 0Ch: which system drive is being rebuilt, its size, and how many
   blocks are still to do. DACMCF turns the last two into a percentage. */
static uint16_t
dac960_cmd_rebuild_stat(dac960_t *dev, uint32_t addr)
{
    uint8_t  out[12];
    uint32_t rows;
    int      more;

    if (!dev->rb_active)
        return STS_INVALID;

    dac960_scan_map(dev);
    more = dac960_rebuild_next(dev);
    if (more <= 0) {
        /* Finish it now, so that the disk's state is settled when the
           host looks at it next: DACMCF checks it with 14h. */
        dac960_rebuild_end(dev, more == 0);
        return STS_INVALID;
    }

    rows = dev->sd[dev->rb_sd].used / DAC_STRIPE;
    dac960_put32(&out[0], dev->rb_sd);
    dac960_put32(&out[4], dev->sd[dev->rb_sd].size);
    dac960_put32(&out[8], (uint32_t) (((uint64_t) dev->sd[dev->rb_sd].size * (rows - dev->rb_row)) / rows));
    dma_bm_write(addr, out, sizeof(out), 1);

    return STS_OK;
}

static uint16_t
dac960_cmd_enquiry_old(dac960_t *dev, uint32_t addr)
{
    uint8_t enq[100] = { 0 };

    dac960_scan(dev);

    enq[0] = dev->nsys;
    for (uint8_t i = 0; i < dev->nsys; i++) {
        dac960_put32(&enq[4 + (i * 4)], dev->sd[i].size);
        if (dev->sd[i].state == SD_OFFLINE)
            enq[44]++;
        else if (dev->sd[i].state == SD_CRITICAL)
            enq[46]++;
    }
    enq[39] = 32; /* free state-change entries; DACMCF refuses to run below 14 */
    enq[40] = 99; /* firmware minor */
    enq[41] = 1;  /* firmware major */
    enq[42] = dev->rb_active;    /* rebuild flag */
    enq[43] = DAC_QUEUE_LEN / 2; /* maximum concurrent commands */

    dma_bm_write(addr, enq, sizeof(enq), 1);

    return STS_OK;
}

/* Returns one system drive's size in sectors as a 32-bit value. The BIOS
   uses it for INT 13h functions 08h and 15h; the drive number is in the
   same mailbox byte as for a read. */
static uint16_t
dac960_cmd_sysdrive_size(dac960_t *dev, const uint8_t *mbox, uint32_t addr)
{
    uint8_t out[4];

    if (dev->nsys == 0)
        dac960_scan(dev);

    if (mbox[7] >= dev->nsys)
        return STS_DRIVE_OFFLINE;

    dac960_put32(out, dev->sd[mbox[7]].size);
    dma_bm_write(addr, out, sizeof(out), 1);

    return STS_OK;
}

static uint16_t
dac960_cmd_rw(dac960_t *dev, const uint8_t *mbox, int write, int sg)
{
    uint32_t      count = mbox[2] | ((mbox[3] & 0x07) << 8);
    uint32_t      lba   = mbox[4] | (mbox[5] << 8) | (mbox[6] << 16) | ((uint32_t) (mbox[3] >> 6) << 24);
    const uint8_t drive = mbox[7];
    uint32_t      addr  = dac960_get32(&mbox[8]);
    dac960_xfer_t x;

    if (dev->nsys == 0)
        dac960_scan(dev);

    if ((drive >= dev->nsys) || (dev->sd[drive].state == SD_OFFLINE))
        return STS_DRIVE_OFFLINE;
    if ((lba + count) > dev->sd[drive].size)
        return STS_INVALID;

    if (sg) {
        x.addr = 0;
        x.left = 0;
        x.sg   = addr;
        x.segs = mbox[12] & 0x3f;
    } else {
        x.addr = addr;
        x.left = count * 512;
        x.sg   = 0;
        x.segs = -1;
    }

    while (count > 0) {
        const uint32_t n = MIN(count, DAC_CHUNK_SECTORS);

        if (write)
            dac960_guest_copy(&x, dev->iobuf, n * 512, 0);
        if (dac960_sd_io(dev, &dev->sd[drive], lba, n, dev->iobuf, write))
            return STS_DATA_ERROR;
        if (!write)
            dac960_guest_copy(&x, dev->iobuf, n * 512, 1);

        lba += n;
        count -= n;
    }

    return STS_OK;
}

/*
 * Opcode 10h: spin a disk up and, if mailbox byte 4 is not zero, put it in
 * that state. DACMCF probes every bay with a zero there, which must leave
 * the disk as it is, and sends 02h (write-only) when the user declares a
 * dead disk replaced, ahead of the rebuild.
 */
static uint16_t
dac960_cmd_start_device(dac960_t *dev, const uint8_t *mbox)
{
    if (!dac960_disk_present(dev, dac960_id(mbox[2], mbox[3])))
        return STS_INVALID;

    if ((mbox[4] != 0x00) && dev->cfg_valid) {
        uint8_t *pd = dac960_pd(dev, mbox[2], mbox[3]);

        if (pd[0] && (pd[3] != mbox[4])) {
            pd[3] = mbox[4];
            dac960_cfg_save(dev);
            dac960_scan(dev);
        }
    }

    return STS_OK;
}

static uint16_t
dac960_cmd_device_state_old(dac960_t *dev, const uint8_t *mbox)
{
    const uint8_t  id     = dac960_id(mbox[2], mbox[3]);
    const uint32_t addr   = dac960_get32(&mbox[8]);
    uint8_t        st[12] = { 0 };
    uint32_t       size;

    if (id == 0xff)
        return STS_INVALID;

    size = dac960_disk_size(dev, id);
    if (size != 0) {
        const uint8_t *pd = dac960_pd(dev, mbox[2], mbox[3]);

        st[0] = 0x01; /* present */
        st[1] = 0x01; /* disk */
        /* A disk in the configuration reports the state kept there: dead,
           write-only, online or standby, the same values as Linux's
           DAC960_V1_PhysicalDeviceState_T. Any other disk is online. */
        st[3] = (dev->cfg_valid && pd[0]) ? pd[3] : PD_ONLINE;
        /* The firmware deals in whole megabytes of a disk. */
        dac960_put32(&st[8], size & ~0x7ffU);
    }

    dma_bm_write(addr, st, sizeof(st), 1);

    return STS_OK;
}

/* Direct CDB: hand a SCSI command straight to a physical device. */
static uint16_t
dac960_cmd_dcdb(dac960_t *dev, uint32_t addr)
{
    uint8_t       dcdb[88];
    uint8_t       cdb[12] = { 0 };
    uint8_t       st;
    uint8_t       id;
    uint32_t      len;
    dac960_xfer_t x;

    dma_bm_read(addr, dcdb, sizeof(dcdb), 1);

    id = dac960_id(dcdb[0] >> 4, dcdb[0] & 0x0f);
    if (id == 0xff)
        return STS_NO_DEVICE;

    len = dcdb[2] | (dcdb[3] << 8) | ((uint32_t) (dcdb[8] >> 4) << 16);
    memcpy(cdb, &dcdb[10], MIN(dcdb[8] & 0x0f, 12));

    x.addr = dcdb[4] | (dcdb[5] << 8) | (dcdb[6] << 16) | ((uint32_t) dcdb[7] << 24);
    x.left = len;
    x.sg   = 0;
    x.segs = -1;

    st = dac960_scsi(dev, id, cdb, &x, NULL, len);
    if (st == 0xff)
        return STS_NO_DEVICE;

    /* Report how much was left untransferred, as the firmware does. */
    dcdb[2]  = x.left & 0xff;
    dcdb[3]  = (x.left >> 8) & 0xff;
    dcdb[8]  = (dcdb[8] & 0x0f) | (((x.left >> 16) & 0x0f) << 4);
    dcdb[86] = st;

    if ((st == SCSI_STATUS_CHECK_CONDITION) && !(dcdb[1] & 0x40)) {
        uint8_t rs[12] = { 0x03, 0, 0, 0, 0, 0 }; /* REQUEST SENSE */
        uint8_t n      = MIN(dcdb[9], 64);

        rs[4] = n;
        memset(&dcdb[22], 0, 64);
        if (n > 0)
            dac960_scsi(dev, id, rs, NULL, &dcdb[22], n);
    } else
        dcdb[9] = 0;

    dma_bm_write(addr, dcdb, sizeof(dcdb), 1);

    return (st == SCSI_STATUS_OK) ? STS_OK : STS_CHECK_CONDITION;
}

static void
dac960_execute(dac960_t *dev)
{
    uint8_t  mbox[13];
    uint32_t addr;
    uint16_t status;

    memset(dev->disk_us, 0x00, sizeof(dev->disk_us));
    memcpy(mbox, &dev->ram[RAM_MAILBOX], sizeof(mbox));
    /* The host takes a zero opcode byte to mean the mailbox is free. */
    dev->ram[RAM_MAILBOX] = 0x00;

    addr = mbox[8] | (mbox[9] << 8) | (mbox[10] << 16) | ((uint32_t) mbox[11] << 24);

    switch (mbox[0]) {
        case CMD_ENQUIRY_OLD:
            status = dac960_cmd_enquiry_old(dev, addr);
            break;
        case CMD_SYSDRIVE_SIZE:
            status = dac960_cmd_sysdrive_size(dev, mbox, addr);
            break;
        case CMD_READ_OLD:
        case CMD_WRITE_OLD:
            status = dac960_cmd_rw(dev, mbox, mbox[0] == CMD_WRITE_OLD, 0);
            break;
        case CMD_READ_SG_OLD:
        case CMD_WRITE_SG_OLD:
            status = dac960_cmd_rw(dev, mbox, mbox[0] == CMD_WRITE_SG_OLD, 1);
            break;
        case CMD_DEVICE_STATE_OLD:
            status = dac960_cmd_device_state_old(dev, mbox);
            break;
        case CMD_START_DEVICE:
            status = dac960_cmd_start_device(dev, mbox);
            break;
        case CMD_REBUILD:
        case CMD_REBUILD_ASYNC:
            status = dac960_cmd_rebuild(dev, mbox, mbox[0] == CMD_REBUILD);
            break;
        case CMD_WRITE_CONFIG_OLD:
            status = dac960_cmd_write_config(dev, addr);
            break;
        case CMD_READ_CONFIG_OLD:
            status = dac960_cmd_read_config(dev, addr);
            break;
        case CMD_READ_CONFIG2:
        case CMD_WRITE_CONFIG2:
            status = STS_UNSUPPORTED;
            break;
        case CMD_ERROR_TABLE: {
            /* Four error counters for each channel and target. Disks here
               never report errors, so they are all zero. */
            const uint8_t zero[CFG_PD_COUNT * 4] = { 0 };

            dma_bm_write(addr, zero, sizeof(zero), 1);
            status = STS_OK;
            break;
        }
        case CMD_REBUILD_STAT:
            status = dac960_cmd_rebuild_stat(dev, addr);
            break;
        case CMD_DCDB:
            status = dac960_cmd_dcdb(dev, addr);
            break;
        case CMD_FLUSH:
            status = STS_OK;
            break;
        default:
            dac960_log("DAC960: unimplemented opcode %02X (id %02X)\n", mbox[0], mbox[1]);
            status = STS_INVALID;
            break;
    }

    dac960_log("DAC960: mailbox %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X -> status %04X\n",
               mbox[0], mbox[1], mbox[2], mbox[3], mbox[4], mbox[5], mbox[6], mbox[7], mbox[8], mbox[9],
               mbox[10], mbox[11], mbox[12], status);
    dac960_complete(dev, mbox[1], status);
}

static void
dac960_io_write(uint16_t port, uint8_t val, void *priv)
{
    dac960_t *dev = (dac960_t *) priv;

    switch (port & 0x1f) {
        case REG_ATTENTION:
            if (val == ATTN_NEW_COMMAND) {
                /* With every completion slot taken, the command stays in
                   the mailbox, whose first byte the host sees as busy,
                   until a status has gone out. */
                if (dev->q_count >= DAC_QUEUE_LEN)
                    dev->mbox_held = 1;
                else
                    dac960_execute(dev);
            } else if (val == ATTN_STATUS_ACK) {
                /* Also the tail of the BIOS start-up handshake: it sets
                   this bit and waits for the firmware to clear it. */
                dev->ram[RAM_HANDSHAKE] &= ~0x02;
                dev->ram[RAM_INIT_ERROR] = 0x00;

                dev->status &= ~STAT_COMPLETE;
                dev->irq_pending = 0;
                dac960_update_irq(dev);
                dac960_arm(dev);
            } else {
                dac960_log("DAC960: unknown attention code %02X\n", val);
            }
            break;

        case REG_CONTROL:
            /* Bit 6 acknowledges the interrupt. The status stays readable
               until the host sends ATTN_STATUS_ACK. OS/2's driver relies on
               this: its handler writes 42h and returns, and acknowledges
               the status later. */
            if (val & CTRL_IRQ_CLEAR)
                dev->irq_pending = 0;
            dev->control = val;
            dac960_update_irq(dev);
            break;

        default:
            dac960_log("DAC960: write %02X to unknown register %02X\n", val, port & 0x1f);
            break;
    }
}

static uint8_t
dac960_io_read(uint16_t port, void *priv)
{
    const dac960_t *dev = (dac960_t *) priv;
    uint8_t         ret = 0xff;

    switch (port & 0x1f) {
        case REG_CONTROL:
            ret = dev->control;
            break;
        case REG_STATUS:
            ret = dev->status;
            break;
        default:
            dac960_log("DAC960: read of unknown register %02X\n", port & 0x1f);
            break;
    }

    return ret;
}

static uint8_t
dac960_mem_read(uint32_t addr, void *priv)
{
    const dac960_t *dev = (dac960_t *) priv;

    addr &= (DAC_WINDOW_SIZE - 1);
    if (addr < DAC_ROM_SIZE)
        return dev->rom.rom[addr];

    return dev->ram[addr - DAC_ROM_SIZE];
}

static void
dac960_mem_write(uint32_t addr, uint8_t val, void *priv)
{
    dac960_t *dev = (dac960_t *) priv;

    addr &= (DAC_WINDOW_SIZE - 1);
    if (addr >= DAC_ROM_SIZE)
        dev->ram[addr - DAC_ROM_SIZE] = val;
}

static void
dac960_soft_reset(dac960_t *dev)
{
    dev->control     = 0x00;
    dev->status      = 0x00;
    dev->irq_pending = 0;
    dev->q_head      = 0;
    dev->q_count     = 0;
    dev->q_armed     = 0;
    dev->mbox_held   = 0;
    dev->nsys        = 0;
    memset(dev->ram, 0x00, sizeof(dev->ram));
    timer_disable(&dev->timer);
    dac960_update_irq(dev);
}

/* 86Box numbers the POS registers from port 100h, so the software's
   "POS[0]" at port 102h is pos_regs[2] here. */
static void
dac960_mca_write(uint16_t port, uint8_t val, void *priv)
{
    static const int8_t irqs[4] = { 14, 12, 11, 10 };
    dac960_t           *dev     = (dac960_t *) priv;

    if (port < 0x102)
        return;

    if (dev->io_on)
        io_removehandler(dev->io_base, 0x0020, dac960_io_read, NULL, NULL,
                         dac960_io_write, NULL, NULL, dev);
    dev->io_on = 0;
    mem_mapping_disable(&dev->mapping);
    if (dev->irq_raised) {
        picintc(1 << dev->irq);
        dev->irq_raised = 0;
    }

    dev->pos_regs[port & 7] = val;

    dev->irq     = irqs[dev->pos_regs[2] >> 6];
    dev->io_base = 0x1c00 + (((dev->pos_regs[5] >> 3) & 7) * 0x2000);

    if (dev->pos_regs[2] & 0x01) {
        io_sethandler(dev->io_base, 0x0020, dac960_io_read, NULL, NULL,
                      dac960_io_write, NULL, NULL, dev);
        dev->io_on = 1;

        mem_mapping_set_addr(&dev->mapping,
                             0xc0000 + (((dev->pos_regs[2] >> 2) & 0x0f) * 0x2000),
                             DAC_WINDOW_SIZE);
        mem_mapping_enable(&dev->mapping);
        dac960_update_irq(dev);
    }
}

static uint8_t
dac960_mca_read(uint16_t port, void *priv)
{
    const dac960_t *dev = (dac960_t *) priv;

    return dev->pos_regs[port & 7];
}

static uint8_t
dac960_mca_feedb(void *priv)
{
    const dac960_t *dev = (dac960_t *) priv;

    return dev->pos_regs[2] & 0x01;
}

static void
dac960_mca_reset(void *priv)
{
    dac960_t *dev = (dac960_t *) priv;

    dac960_soft_reset(dev);
    dac960_mca_write(0x102, 0x00, dev);
}

static void
dac960_reset(void *priv)
{
    dac960_soft_reset((dac960_t *) priv);
}

static void *
dac960_mca_init(const device_t *info)
{
    dac960_t *dev = calloc(1, sizeof(dac960_t));

    dev->bus = scsi_get_bus();

    snprintf(dev->nvr_name, sizeof(dev->nvr_name), "%s_%d.nvr", info->internal_name, device_get_instance());
    dac960_cfg_load(dev);
    dev->irq = -1;

    /* The window reads the image straight from rom.rom, so the card can't
       work without it. */
    if (rom_init(&dev->rom, DAC960M_IBM_ROM, 0xc0000, DAC_ROM_SIZE, DAC_ROM_SIZE - 1, 0,
                 MEM_MAPPING_EXTERNAL) != 0) {
        free(dev);
        return NULL;
    }
    mem_mapping_disable(&dev->rom.mapping);

    mem_mapping_add(&dev->mapping, 0xc0000, DAC_WINDOW_SIZE,
                    dac960_mem_read, NULL, NULL,
                    dac960_mem_write, NULL, NULL,
                    NULL, MEM_MAPPING_EXTERNAL, dev);
    mem_mapping_disable(&dev->mapping);

    timer_add(&dev->timer, dac960_timer, dev, 0);
    timer_add(&dev->rb_timer, dac960_rebuild_timer, dev, 0);

    /* Adapter ID 8Fxxh; the low byte selects the board variant. */
    dev->pos_regs[0] = info->local & 0xff;
    dev->pos_regs[1] = 0x8f;
    mca_add(dac960_mca_read, dac960_mca_write, dac960_mca_feedb, dac960_mca_reset, dev);

    scsi_bus_set_speed(dev->bus, 10000000.0);

    return dev;
}

static void
dac960_close(void *priv)
{
    dac960_t *dev = (dac960_t *) priv;

    timer_disable(&dev->timer);
    timer_disable(&dev->rb_timer);
    free(dev->rom.rom);
    free(priv);
}

static int
dac960m_ibm_available(void)
{
    return rom_present(DAC960M_IBM_ROM);
}

/* IBM's version of the DAC960M. Its BIOS only looks for adapter ID 8FBBh. */
const device_t dac960m_ibm_device = {
    .name          = "IBM Fast/Wide RAID Adapter/A (Mylex DAC960M)",
    .internal_name = "dac960m_ibm",
    .flags         = DEVICE_MCA,
    .local         = 0xbb,
    .init          = dac960_mca_init,
    .close         = dac960_close,
    .reset         = dac960_reset,
    .available     = dac960m_ibm_available,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL,
    .short_name    = "IBM RAID (DAC960M)"
};
