/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          IBM's serial cards for the Micro Channel: the Dual Async
 *          Adapter/A, two ports, and the 300/1200/2400 Internal Modem/A,
 *          one port with a modem on it.
 *
 *          Each has one register of its own, 102h, which the Reference
 *          Diskette fills in as the cards' description files say
 *          (@EEFF.ADF, @E016.ADF):
 *
 *            bit 0     the card is on
 *            bits 1-3  the first port: Serial 1 to 8, less one
 *            bits 4-6  the Dual Async's second port, likewise
 *            bit 7     1 in every choice of the Dual Async's second port;
 *                      what it does isn't said, so here it does nothing
 *
 *          The UARTs are COM ports of the configuration like any other, the
 *          next ones after the machine's own, whichever Serial the register
 *          makes them for the guest.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <86box/86box.h>
#include <86box/device.h>
#include <86box/char.h>
#include <86box/machine.h>
#include <86box/mca.h>
#include <86box/mca_serial.h>
#include <86box/timer.h>
#include <86box/serial.h>

#define MCA_SERIAL_PORTS 2 /* on one card */

typedef struct mca_serial_t {
    uint16_t  id;
    uint8_t   pos2;
    serial_t *uart[MCA_SERIAL_PORTS];
} mca_serial_t;

int mca_serial_current[MCA_SERIAL_MAX];

/* Serial 1 to 8. */
static const struct {
    uint16_t addr;
    uint8_t  irq;
} mca_serial_places[8] = {
    { 0x03f8, 4 },
    { 0x02f8, 3 },
    { 0x3220, 3 },
    { 0x3228, 3 },
    { 0x4220, 3 },
    { 0x4228, 3 },
    { 0x5220, 3 },
    { 0x5228, 3 }
};

static void
mca_serial_place(mca_serial_t *dev)
{
    for (uint8_t i = 0; i < MCA_SERIAL_PORTS; i++) {
        if (dev->uart[i] == NULL)
            continue;

        /* Off the bus first: the two may change places. */
        serial_remove(dev->uart[i]);
        serial_irq(dev->uart[i], 0xff);
    }

    if (!(dev->pos2 & 0x01))
        return;

    for (uint8_t i = 0; i < MCA_SERIAL_PORTS; i++) {
        const uint8_t n = (dev->pos2 >> (1 + (3 * i))) & 0x07;

        if (dev->uart[i] != NULL)
            serial_setup(dev->uart[i], mca_serial_places[n].addr, mca_serial_places[n].irq);
    }
}

static uint8_t
mca_serial_read(uint16_t port, void *priv)
{
    const mca_serial_t *dev = (mca_serial_t *) priv;

    switch (port & 7) {
        case 0:
            return dev->id & 0xff;
        case 1:
            return dev->id >> 8;
        case 2:
            return dev->pos2;
        default:
            return 0xff; /* no such register on these cards */
    }
}

static void
mca_serial_write(uint16_t port, uint8_t val, void *priv)
{
    mca_serial_t *dev = (mca_serial_t *) priv;

    if ((port & 7) != 2)
        return;

    dev->pos2 = val;
    mca_serial_place(dev);
}

static uint8_t
mca_serial_feedb(void *priv)
{
    const mca_serial_t *dev = (mca_serial_t *) priv;

    return dev->pos2 & 0x01;
}

static void
mca_serial_reset(void *priv)
{
    mca_serial_t *dev = (mca_serial_t *) priv;

    dev->pos2 = 0x00;
    mca_serial_place(dev);
}

static void *
mca_serial_init(const device_t *info)
{
    mca_serial_t *dev   = (mca_serial_t *) calloc(1, sizeof(mca_serial_t));
    const int     ports = (int) (info->local >> 16);

    dev->id = info->local & 0xffff;

    for (int i = 0; i < ports; i++) {
        const int inst = serial_get_next_inst();

        /* The last one isn't a configured port (serial_standalone_init()). */
        if (inst >= (SERIAL_MAX - 1)) {
            always_log("%s: no COM port left for its port %i\n", info->name, i + 1);
            break;
        }

        /* A port on a card is there whatever its key says. */
        com_ports[inst].enabled = 1;
        if (info == &ibm_mca_modem_device)
            com_ports[inst].device = char_get_from_internal_name("char_modem", DEVICE_COM);
        dev->uart[i] = (serial_t *) device_add_inst(&ns16550_device, inst + 1);
    }
    mca_serial_place(dev);

    mca_add(mca_serial_read, mca_serial_write, mca_serial_feedb, mca_serial_reset, dev);

    return dev;
}

static void
mca_serial_close(void *priv)
{
    free(priv);
}

const device_t ibm_mca_dual_async_device = {
    .name          = "IBM Dual Async Adapter/A",
    .internal_name = "ibm_dual_async",
    .flags         = DEVICE_MCA,
    .local         = 0xeeff | (2 << 16),
    .init          = mca_serial_init,
    .close         = mca_serial_close,
    .reset         = NULL,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

const device_t ibm_mca_modem_device = {
    .name          = "IBM 300/1200/2400 Internal Modem/A",
    .internal_name = "ibm_modem",
    .flags         = DEVICE_MCA,
    .local         = 0xe016 | (1 << 16),
    .init          = mca_serial_init,
    .close         = mca_serial_close,
    .reset         = NULL,
    .available     = NULL,
    .speed_changed = NULL,
    .force_redraw  = NULL,
    .config        = NULL
};

static const struct {
    const device_t *device;
} mca_serial_cards[] = {
  // clang-format off
    { &device_none               },
    { &ibm_mca_dual_async_device },
    { &ibm_mca_modem_device      },
    { NULL                       }
  // clang-format on
};

const device_t *
mca_serial_get_device(int card)
{
    return mca_serial_cards[card].device;
}

const char *
mca_serial_get_internal_name(int card)
{
    return device_get_internal_name(mca_serial_cards[card].device);
}

int
mca_serial_get_from_internal_name(const char *s)
{
    for (int c = 0; mca_serial_cards[c].device != NULL; c++) {
        if (!strcmp(mca_serial_cards[c].device->internal_name, s))
            return c;
    }

    return -1;
}

void
mca_serial_cards_init(void)
{
    if (!machine_has_bus(machine, MACHINE_BUS_MCA))
        return;

    for (int i = 0; i < MCA_SERIAL_MAX; i++) {
        if (mca_serial_current[i] > 0)
            device_add_inst(mca_serial_cards[mca_serial_current[i]].device, i + 1);
    }
}
