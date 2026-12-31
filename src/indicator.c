/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Status indicators: the per-device state shown on the status
 *          bar, and the ui_sb_update_icon*() compatibility calls that
 *          set it from SB_* tags.
 *
 * Authors: David Hrdlička, <hrdlickadavid@outlook.com>
 *
 *          Copyright 2026 David Hrdlička.
 */
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include <86box/86box.h>
#include <86box/timer.h>
#include <86box/device.h>
#include <86box/fdd.h>
#include <86box/hdc.h>
#include <86box/scsi.h>
#include <86box/scsi_device.h>
#include <86box/cartridge.h>
#include <86box/cassette.h>
#include <86box/cdrom.h>
#include <86box/rdisk.h>
#include <86box/mo.h>
#include <86box/scsi_tape.h>
#include <86box/md.h>
#include <86box/hdd.h>
#include <86box/thread.h>
#include <86box/network.h>
#include <86box/plat.h>
#include <86box/ui.h>
#include <86box/indicator.h>

/* One mask of IND_* flags per indicator, and a second latch of the access
   flags for automation, which clears it on its own schedule
   (indicator_take_automation()) without stealing the UI's blinks. */
#define SLOTS(name, n)                  \
    static atomic_uint name##_slots[n]; \
    static atomic_uint name##_auto[n]
SLOTS(cassette, 1);
SLOTS(cartridge, CART_NUM);
SLOTS(fdd, FDD_NUM);
SLOTS(cdrom, CDROM_NUM);
SLOTS(rdisk, RDISK_NUM);
SLOTS(mo, MO_NUM);
SLOTS(tape, TAPE_NUM);
SLOTS(md, MD_NUM);
SLOTS(hdd, HDD_BUS_MAX);
SLOTS(net, NET_CONF_MAX);

/* The flags whose changes are announced. */
#define NOTIFIED (IND_EMPTY | IND_WRITE_PROTECT)

#define SLOT(name)                                                                       \
    return ((index >= 0) && (index < (int) (sizeof(name##_slots) / sizeof(name##_slots[0])))) \
        ? &(latch ? name##_auto : name##_slots)[index]                                     \
        : NULL

/* The indicator's state, or with latch its automation access latch. */
static atomic_uint *
slot_ex(indicator_kind_t kind, int index, int latch)
{
    switch (kind) {
        case IND_CASSETTE:
            SLOT(cassette);
        case IND_CARTRIDGE:
            SLOT(cartridge);
        case IND_FLOPPY:
            SLOT(fdd);
        case IND_CDROM:
            SLOT(cdrom);
        case IND_RDISK:
            SLOT(rdisk);
        case IND_MO:
            SLOT(mo);
        case IND_TAPE:
            SLOT(tape);
        case IND_MD:
            SLOT(md);
        case IND_HDD:
            SLOT(hdd);
        case IND_NETWORK:
            SLOT(net);
        default:
            return NULL;
    }
}

static atomic_uint *
slot(indicator_kind_t kind, int index)
{
    return slot_ex(kind, index, 0);
}

static void
slot_init(atomic_uint *s, bool empty, bool write_protect)
{
    atomic_store(s, (empty ? IND_EMPTY : 0) | (write_protect ? IND_WRITE_PROTECT : 0));
}

void
indicator_init(void)
{
    for (int i = 0; i < FDD_NUM; i++)
        slot_init(&fdd_slots[i], drives[i].image_path[0] == '\0', !!drives[i].writeprot);
    for (int i = 0; i < CDROM_NUM; i++)
        slot_init(&cdrom_slots[i], cdrom[i].image_path[0] == '\0', false);
    for (int i = 0; i < RDISK_NUM; i++)
        slot_init(&rdisk_slots[i], rdisk_drives[i].image_path[0] == '\0', !!rdisk_drives[i].read_only);
    for (int i = 0; i < MO_NUM; i++)
        slot_init(&mo_slots[i], mo_drives[i].image_path[0] == '\0', !!mo_drives[i].read_only);
    for (int i = 0; i < TAPE_NUM; i++)
        slot_init(&tape_slots[i], tape_drives[i].image_path[0] == '\0', !!tape_drives[i].read_only);
    for (int i = 0; i < MD_NUM; i++)
        slot_init(&md_slots[i], md_drives[i].image_path[0] == '\0', !!md_drives[i].read_only);
    for (int i = 0; i < CART_NUM; i++)
        slot_init(&cartridge_slots[i], cart_fns[i][0] == '\0', false);
    slot_init(&cassette_slots[0], cassette_fname[0] == '\0', !!cassette_ui_writeprot);
    for (int i = 0; i < HDD_BUS_MAX; i++)
        slot_init(&hdd_slots[i], false, false);
    for (int i = 0; i < NET_CONF_MAX; i++)
        slot_init(&net_slots[i], !network_is_connected(i), false);
}

/* Automation's latch only collects access; it is cleared when taken. */
void
indicator_latch_automation(indicator_kind_t kind, int index, uint32_t flags)
{
    atomic_uint   *a   = slot_ex(kind, index, 1);
    const uint32_t acc = flags & IND_ACCESS;

    if (!a || !acc)
        return;

    /* Access is reported often; skip the write when nothing changes. */
    if ((atomic_load_explicit(a, memory_order_relaxed) & acc) != acc)
        atomic_fetch_or(a, acc);
}

void
indicator_set(indicator_kind_t kind, int index, uint32_t flags, int on)
{
    atomic_uint *s = slot(kind, index);

    if (!s)
        return;

    if (on)
        indicator_latch_automation(kind, index, flags);

    /* Access is reported on every I/O; skip the write when nothing changes. */
    const uint32_t want = on ? flags : 0;
    if ((atomic_load_explicit(s, memory_order_relaxed) & flags) == want)
        return;

    const uint32_t old = on ? atomic_fetch_or(s, flags) : atomic_fetch_and(s, ~flags);
    if ((old & flags & NOTIFIED) != (want & NOTIFIED))
        ui_notify(UI_NOTIFY_INDICATORS);
}

uint32_t
indicator_get(indicator_kind_t kind, int index)
{
    atomic_uint *s = slot(kind, index);

    return s ? atomic_load(s) : 0;
}

uint32_t
indicator_take(indicator_kind_t kind, int index, uint32_t flags)
{
    atomic_uint *s = slot(kind, index);

    if (!s)
        return 0;

    const uint32_t cur = atomic_load(s);
    if (!(cur & flags))
        return cur;

    const uint32_t old = atomic_fetch_and(s, ~flags);
    if (old & flags & NOTIFIED)
        ui_notify(UI_NOTIFY_INDICATORS);
    return old;
}

uint32_t
indicator_take_automation(indicator_kind_t kind, int index, uint32_t flags)
{
    atomic_uint *a = slot_ex(kind, index, 1);

    if (!a)
        return 0;

    flags &= IND_ACCESS;
    if (!(atomic_load_explicit(a, memory_order_relaxed) & flags))
        return 0;
    return atomic_fetch_and(a, ~flags) & flags;
}

/* Compatibility with the SB_* tags (ui.h): the category is in the high bits,
   the index in the low 4. Each call only reaches the kinds it always has. */
static int
decode(int tag, uint32_t flag, int *index)
{
    const unsigned category = (unsigned) tag & 0xfffffff0;
    uint32_t       allowed;
    int            kind;

    *index = tag & 0xf;
    switch (category) {
        case SB_CASSETTE:
            *index  = 0;
            kind    = IND_CASSETTE;
            allowed = IND_EMPTY | IND_WRITE_PROTECT;
            break;
        case SB_CARTRIDGE:
            kind    = IND_CARTRIDGE;
            allowed = IND_EMPTY;
            break;
        case SB_FLOPPY:
            kind    = IND_FLOPPY;
            allowed = ~0u;
            break;
        case SB_CDROM:
            kind    = IND_CDROM;
            allowed = IND_EMPTY | IND_ACCESS;
            break;
        case SB_RDISK:
            kind    = IND_RDISK;
            allowed = ~0u;
            break;
        case SB_MO:
            kind    = IND_MO;
            allowed = ~0u;
            break;
        case SB_TAPE:
            kind    = IND_TAPE;
            allowed = ~0u;
            break;
        case SB_MD:
            kind    = IND_MD;
            allowed = ~0u;
            break;
        case SB_HDD:
            kind    = IND_HDD;
            allowed = IND_ACCESS;
            break;
        case SB_NETWORK:
            kind    = IND_NETWORK;
            allowed = IND_EMPTY | IND_ACCESS;
            break;
        default:
            return -1;
    }

    return (flag & allowed) ? kind : -1;
}

static void
sb_set(int tag, uint32_t flag, int on)
{
    int       index;
    const int kind = decode(tag, flag, &index);

    if (kind >= 0)
        indicator_set((indicator_kind_t) kind, index, flag, on);
}

void
ui_sb_update_icon(int tag, int active)
{
    sb_set(tag, IND_READ, active > 0);
}

void
ui_sb_update_icon_write(int tag, int write)
{
    sb_set(tag, IND_WRITE, write > 0);
}

void
ui_sb_update_icon_state(int tag, int state)
{
    sb_set(tag, IND_EMPTY, state > 0);
}

void
ui_sb_update_icon_wp(int tag, int state)
{
    sb_set(tag, IND_WRITE_PROTECT, state > 0);
}
