/*
 * Tests of the register of IBM's Micro Channel serial cards: where it puts
 * their ports, as the cards' description files say (@EEFF.ADF, @E016.ADF).
 * Runs mca_serial.c on the real mca.c, with UARTs that only remember where
 * they are.
 */
#include <stdarg.h>
#include "../../src/device/mca_serial.c"

#define CHECK(condition)                                                    \
    do {                                                                    \
        if (!(condition)) {                                                 \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #condition); \
            exit(1);                                                        \
        }                                                                   \
    } while (0)

#define MODEM 9 /* what char_get_from_internal_name() calls the modem */

ser_port_t     com_ports[SERIAL_MAX];
int            machine;
const device_t device_none = { .name = "None", .internal_name = "none" };
const device_t ns16550_device;

static serial_t uarts[SERIAL_MAX];
static int      next;
static int      has_mca = 1;

int
serial_get_next_inst(void)
{
    return next;
}

void
serial_setup(serial_t *dev, uint16_t addr, uint8_t irq)
{
    dev->base_address = addr;
    dev->irq          = irq;
}

void
serial_remove(serial_t *dev)
{
    dev->base_address = 0;
}

void
serial_irq(serial_t *dev, uint8_t irq)
{
    dev->irq = irq;
}

const int
char_get_from_internal_name(const char *internal_name, int bus)
{
    CHECK(!strcmp(internal_name, "char_modem") && (bus == DEVICE_COM));
    return MODEM;
}

int
machine_has_bus(int m, uintptr_t bus_flags)
{
    CHECK(bus_flags == MACHINE_BUS_MCA);
    return has_mca;
}

/* A UART comes up at its usual ISA place, a card runs its own init. */
void *
device_add_inst(const device_t *dev, int inst)
{
    if (dev != &ns16550_device)
        return dev->init(dev);

    CHECK(inst == next + 1);
    CHECK(com_ports[next].enabled);
    serial_setup(&uarts[next], 0x2f8, 3);
    return &uarts[next++];
}

const char *
device_get_internal_name(const device_t *dev)
{
    return dev ? dev->internal_name : "";
}

void
always_log(const char *fmt, ...)
{
}

void
pclog_ex(const char *fmt, va_list ap)
{
}

static const uint16_t addrs[8] = { 0x3f8, 0x2f8, 0x3220, 0x3228, 0x4220, 0x4228, 0x5220, 0x5228 };

static int
is_at(int inst, int serial)
{
    return (uarts[inst].base_address == addrs[serial]) && (uarts[inst].irq == ((serial == 0) ? 4 : 3));
}

static int
is_off(int inst)
{
    return (uarts[inst].base_address == 0) && (uarts[inst].irq == 0xff);
}

static void
start(const char *first, const char *second)
{
    memset(com_ports, 0, sizeof(com_ports));
    memset(uarts, 0, sizeof(uarts));
    next = 1; /* the board has COM1 */
    mca_init(4);
    mca_serial_current[0] = mca_serial_get_from_internal_name(first);
    mca_serial_current[1] = mca_serial_get_from_internal_name(second);
    mca_serial_cards_init();
}

int
main(void)
{
    /* The names of the configuration file. */
    CHECK(mca_serial_get_from_internal_name("none") == 0);
    CHECK(mca_serial_get_from_internal_name("ibm_dual_async") == 1);
    CHECK(mca_serial_get_from_internal_name("ibm_modem") == 2);
    CHECK(mca_serial_get_from_internal_name("esdi_mca") == -1);
    CHECK(!strcmp(mca_serial_get_internal_name(1), "ibm_dual_async"));
    CHECK(mca_serial_get_internal_name(3)[0] == '\0');

    /* The Dual Async: COM2 and COM3, off the bus until its register says. */
    start("ibm_dual_async", "ibm_modem");
    CHECK(next == 4);
    CHECK(com_ports[1].enabled && com_ports[2].enabled && com_ports[3].enabled && !com_ports[4].enabled);
    CHECK((com_ports[1].device == 0) && (com_ports[2].device == 0) && (com_ports[3].device == MODEM));
    CHECK(is_off(1) && is_off(2) && is_off(3));
    mca_set_index(0);
    CHECK((mca_read(0x100) == 0xff) && (mca_read(0x101) == 0xee) && (mca_read(0x102) == 0));
    CHECK((mca_read(0x103) == 0xff) && (mca_read(0x105) == 0xff));
    CHECK(!mca_feedb());

    for (int a = 0; a < 8; a++) {
        for (int b = 0; b < 8; b++) {
            const uint8_t val = 0x80 | (b << 4) | (a << 1) | 1;

            mca_write(0x102, val);
            CHECK(is_at(1, a) && is_at(2, b));
            CHECK((mca_read(0x102) == val) && mca_feedb());

            /* Bit 7 changes nothing, bit 0 is the whole card's. */
            mca_write(0x102, val & 0x7f);
            CHECK(is_at(1, a) && is_at(2, b) && (mca_read(0x102) == (val & 0x7f)));
            mca_write(0x102, val & 0xfe);
            CHECK(is_off(1) && is_off(2) && !mca_feedb());
        }
    }
    mca_write(0x102, 0x93);
    for (int port = 0x100; port < 0x108; port++) { /* the others do nothing */
        if (port != 0x102)
            mca_write(port, 0);
    }
    CHECK(is_at(1, 1) && is_at(2, 1) && (mca_read(0x102) == 0x93) && (mca_read(0x100) == 0xff));

    /* The modem, in the next place. */
    CHECK(is_off(3));
    mca_set_index(1);
    CHECK((mca_read(0x100) == 0x16) && (mca_read(0x101) == 0xe0));
    for (int a = 0; a < 8; a++) {
        mca_write(0x102, 0xf0 | (a << 1) | 1);
        CHECK(is_at(3, a) && is_at(1, 1) && is_at(2, 1) && mca_feedb());
        mca_write(0x102, a << 1);
        CHECK(is_off(3) && !mca_feedb());
    }

    /* A reset takes every port off. */
    mca_write(0x102, 0x05);
    CHECK(is_at(3, 2));
    mca_reset();
    CHECK(is_off(1) && is_off(2) && is_off(3) && (mca_read(0x102) == 0));

    /* Two dual cards in one machine have four ports of their own. */
    start("ibm_dual_async", "ibm_dual_async");
    CHECK(next == 5);
    mca_set_index(1);
    mca_write(0x102, 0xb5);
    CHECK(is_off(1) && is_off(2) && is_at(3, 2) && is_at(4, 3));

    /* No card, or no Micro Channel to put one in. */
    start("none", "none");
    CHECK(next == 1);
    has_mca = 0;
    start("ibm_dual_async", "ibm_modem");
    CHECK((next == 1) && !com_ports[1].enabled);

    return 0;
}
