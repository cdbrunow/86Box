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
 *          doorbell registers, so that is what is implemented here. See
 *          doc/dac960-research.md for where each fact comes from.
 *
 *          Every fixed disk on the card's SCSI bus is presented as one
 *          "system drive" of its own; there is no striping or parity.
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
#define STAT_COMPLETE    0x02

/* Firmware opcodes, old (firmware 1.x/2.x) numbering. */
#define CMD_READ_OLD         0x02
#define CMD_WRITE_OLD        0x03
#define CMD_DCDB             0x04
#define CMD_ENQUIRY_OLD      0x05
#define CMD_SYSDRIVE_SIZE     0x08 /* not in any open driver; used by the BIOS */
#define CMD_FLUSH            0x0a
#define CMD_DEVICE_STATE_OLD 0x14
#define CMD_READ_SG_OLD      0x82
#define CMD_WRITE_SG_OLD     0x83

#define STS_OK              0x0000
#define STS_DATA_ERROR      0x0001
#define STS_DRIVE_OFFLINE   0x0002
#define STS_CHECK_CONDITION 0x0002
#define STS_NO_DEVICE       0x000e
#define STS_INVALID         0x0105

#define DAC_MAX_SYSDRIVES 8
#define DAC_QUEUE_LEN     16
#define DAC_CHUNK_SECTORS 128
#define DAC_DELAY_US      200.0

typedef struct dac960_xfer_t {
    uint32_t addr; /* current guest address */
    uint32_t left; /* bytes left in the current segment */
    uint32_t sg;   /* address of the next scatter/gather entry */
    int      segs; /* entries left, or -1 for one flat buffer */
} dac960_xfer_t;

typedef struct dac960_t {
    uint8_t pos_regs[8];
    uint8_t ram[DAC_RAM_SIZE];
    rom_t   rom;

    mem_mapping_t mapping;
    uint16_t      io_base;
    uint8_t       io_on;
    int8_t        irq;
    uint8_t       irq_raised;

    uint8_t control;
    uint8_t status;

    /* Completions not yet shown to the host. */
    struct {
        uint8_t  id;
        uint16_t status;
    } queue[DAC_QUEUE_LEN];
    uint8_t q_head;
    uint8_t q_count;

    uint8_t bus;
    uint8_t nsys;
    uint8_t sys_id[DAC_MAX_SYSDRIVES];
    uint32_t sys_size[DAC_MAX_SYSDRIVES];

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

static void
dac960_update_irq(dac960_t *dev)
{
    const uint8_t want = (dev->status & STAT_COMPLETE) && (dev->control & CTRL_IRQ_ENABLE);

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
    dac960_update_irq(dev);
}

static void
dac960_timer(void *priv)
{
    dac960_post_next((dac960_t *) priv);
}

static void
dac960_complete(dac960_t *dev, uint8_t id, uint16_t status)
{
    if (dev->q_count < DAC_QUEUE_LEN) {
        const uint8_t slot      = (dev->q_head + dev->q_count) % DAC_QUEUE_LEN;
        dev->queue[slot].id     = id;
        dev->queue[slot].status = status;
        dev->q_count++;
    }

    timer_on_auto(&dev->timer, DAC_DELAY_US);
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

    if (id >= SCSI_ID_MAX)
        return 0xff;

    sd = &scsi_devices[dev->bus][id];
    if (!scsi_device_present(sd))
        return 0xff;

    sd->buffer_length = (len > 0) ? len : -1;
    scsi_device_identify(sd, cdb[1] >> 5);
    scsi_device_command_phase0(sd, cdb);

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
            if (x != NULL)
                dac960_guest_copy(x, sd->sc->temp_buffer, n, 0);
            else if (buf != NULL)
                memcpy(sd->sc->temp_buffer, buf, n);
        }

        scsi_device_command_phase1(sd);
    }

    scsi_device_identify(sd, SCSI_LUN_USE_CDB);

    return sd->status;
}

/* Work out which disks exist. Done on demand rather than at start-up,
   because the disks may attach to the bus after the card does. */
static void
dac960_scan(dac960_t *dev)
{
    dev->nsys = 0;

    for (uint8_t id = 0; (id < SCSI_ID_MAX) && (dev->nsys < DAC_MAX_SYSDRIVES); id++) {
        const scsi_device_t *sd     = &scsi_devices[dev->bus][id];
        uint8_t              cdb[12] = { 0x25 }; /* READ CAPACITY (10) */
        uint8_t              cap[8]  = { 0 };

        if (!scsi_device_present((scsi_device_t *) sd) || (sd->type != SCSI_FIXED_DISK))
            continue;

        if (dac960_scsi(dev, id, cdb, NULL, cap, 8) != SCSI_STATUS_OK)
            continue;

        dev->sys_id[dev->nsys]   = id;
        dev->sys_size[dev->nsys] = (((uint32_t) cap[0] << 24) | (cap[1] << 16) | (cap[2] << 8) | cap[3]) + 1;
        dev->nsys++;
    }
}

static uint16_t
dac960_cmd_enquiry_old(dac960_t *dev, uint32_t addr)
{
    uint8_t enq[100] = { 0 };

    dac960_scan(dev);

    enq[0] = dev->nsys;
    for (uint8_t i = 0; i < dev->nsys; i++) {
        enq[4 + (i * 4)] = dev->sys_size[i] & 0xff;
        enq[5 + (i * 4)] = (dev->sys_size[i] >> 8) & 0xff;
        enq[6 + (i * 4)] = (dev->sys_size[i] >> 16) & 0xff;
        enq[7 + (i * 4)] = (dev->sys_size[i] >> 24) & 0xff;
    }
    enq[39] = 32; /* free state-change entries; DACMCF refuses to run below 14 */
    enq[40] = 99; /* firmware minor */
    enq[41] = 1;  /* firmware major */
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

    out[0] = dev->sys_size[mbox[7]] & 0xff;
    out[1] = (dev->sys_size[mbox[7]] >> 8) & 0xff;
    out[2] = (dev->sys_size[mbox[7]] >> 16) & 0xff;
    out[3] = (dev->sys_size[mbox[7]] >> 24) & 0xff;
    dma_bm_write(addr, out, sizeof(out), 1);

    return STS_OK;
}

static uint16_t
dac960_cmd_rw(dac960_t *dev, const uint8_t *mbox, int write, int sg)
{
    uint32_t      count = mbox[2] | ((mbox[3] & 0x07) << 8);
    uint32_t      lba   = mbox[4] | (mbox[5] << 8) | (mbox[6] << 16) | ((uint32_t) (mbox[3] >> 6) << 24);
    const uint8_t drive = mbox[7];
    uint32_t      addr  = mbox[8] | (mbox[9] << 8) | (mbox[10] << 16) | ((uint32_t) mbox[11] << 24);
    dac960_xfer_t x;

    if (dev->nsys == 0)
        dac960_scan(dev);

    if (drive >= dev->nsys)
        return STS_DRIVE_OFFLINE;
    if ((lba + count) > dev->sys_size[drive])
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
        const uint32_t n      = (count > DAC_CHUNK_SECTORS) ? DAC_CHUNK_SECTORS : count;
        uint8_t        cdb[12] = { 0 };

        cdb[0] = write ? 0x2a : 0x28; /* WRITE (10) / READ (10) */
        cdb[2] = lba >> 24;
        cdb[3] = lba >> 16;
        cdb[4] = lba >> 8;
        cdb[5] = lba;
        cdb[7] = n >> 8;
        cdb[8] = n;

        if (dac960_scsi(dev, dev->sys_id[drive], cdb, &x, NULL, n * 512) != SCSI_STATUS_OK)
            return STS_DATA_ERROR;

        lba += n;
        count -= n;
    }

    return STS_OK;
}

static uint16_t
dac960_cmd_device_state_old(dac960_t *dev, const uint8_t *mbox)
{
    const uint8_t  chan = mbox[2];
    const uint8_t  targ = mbox[3];
    const uint32_t addr = mbox[8] | (mbox[9] << 8) | (mbox[10] << 16) | ((uint32_t) mbox[11] << 24);
    uint8_t        st[12] = { 0 };

    if ((chan != 0) || (targ >= SCSI_ID_MAX))
        return STS_INVALID;

    if (dev->nsys == 0)
        dac960_scan(dev);

    for (uint8_t i = 0; i < dev->nsys; i++) {
        if (dev->sys_id[i] != targ)
            continue;
        st[0]  = 0x01; /* present */
        st[1]  = 0x01; /* disk */
        st[3]  = 0x03; /* online */
        st[8]  = dev->sys_size[i] & 0xff;
        st[9]  = (dev->sys_size[i] >> 8) & 0xff;
        st[10] = (dev->sys_size[i] >> 16) & 0xff;
        st[11] = (dev->sys_size[i] >> 24) & 0xff;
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
    uint32_t      len;
    dac960_xfer_t x;

    dma_bm_read(addr, dcdb, sizeof(dcdb), 1);

    if ((dcdb[0] >> 4) != 0)
        return STS_NO_DEVICE;

    len = dcdb[2] | (dcdb[3] << 8) | ((uint32_t) (dcdb[8] >> 4) << 16);
    memcpy(cdb, &dcdb[10], MIN(dcdb[8] & 0x0f, 12));

    x.addr = dcdb[4] | (dcdb[5] << 8) | (dcdb[6] << 16) | ((uint32_t) dcdb[7] << 24);
    x.left = len;
    x.sg   = 0;
    x.segs = -1;

    st = dac960_scsi(dev, dcdb[0] & 0x0f, cdb, &x, NULL, len);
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
            dac960_scsi(dev, dcdb[0] & 0x0f, rs, NULL, &dcdb[22], n);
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
            if (val == ATTN_NEW_COMMAND)
                dac960_execute(dev);
            else if (val == ATTN_STATUS_ACK) {
                /* Also the tail of the BIOS start-up handshake: it sets
                   this bit and waits for the firmware to clear it. */
                dev->ram[RAM_HANDSHAKE] &= ~0x02;
                dev->ram[RAM_INIT_ERROR] = 0x00;

                dev->status &= ~STAT_COMPLETE;
                dac960_update_irq(dev);
                if (dev->q_count > 0)
                    timer_on_auto(&dev->timer, DAC_DELAY_US);
            } else {
                dac960_log("DAC960: unknown attention code %02X\n", val);
            }
            break;

        case REG_CONTROL:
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
    dev->control = 0x00;
    dev->status  = 0x00;
    dev->q_head  = 0;
    dev->q_count = 0;
    dev->nsys    = 0;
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
    dev->irq = -1;

    rom_init(&dev->rom, DAC960M_IBM_ROM, 0xc0000, DAC_ROM_SIZE, DAC_ROM_SIZE - 1, 0,
             MEM_MAPPING_EXTERNAL);
    mem_mapping_disable(&dev->rom.mapping);

    mem_mapping_add(&dev->mapping, 0xc0000, DAC_WINDOW_SIZE,
                    dac960_mem_read, NULL, NULL,
                    dac960_mem_write, NULL, NULL,
                    NULL, MEM_MAPPING_EXTERNAL, dev);
    mem_mapping_disable(&dev->mapping);

    timer_add(&dev->timer, dac960_timer, dev, 0);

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
