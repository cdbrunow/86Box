#include <cstdarg>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>

extern "C" {
#define HAVE_STDARG_H
#include <86box/86box.h>
#include <86box/device.h>
#include <86box/timer.h>
#include <86box/serial.h>
}

namespace {
struct CallbackState {
    uint32_t flags = 0;
    int baud = 0;
    int data_bits = 0;
    int parity = -1;
    int stop_bits = 0;
    int dtr = -1;
};

void control(void *priv, uint32_t flags)
{
    static_cast<CallbackState *>(priv)->flags = flags;
}

void format(void *priv, int baud, int data_bits, int parity, int stop_bits)
{
    auto *state = static_cast<CallbackState *>(priv);
    state->baud = baud;
    state->data_bits = data_bits;
    state->parity = parity;
    state->stop_bits = stop_bits;
}

void dtr(serial_s *, int on, void *priv)
{
    static_cast<CallbackState *>(priv)->dtr = on;
}
}

TEST(SerialBackend, ForwardsOptionalDeviceCallbacks)
{
    CallbackState state;
    serial_device_t device = {};
    serial_backend_store_t store = {};
    device.priv = &state;
    device.dtr_callback = dtr;
    device.control_callback = control;
    device.format_callback = format;

    const serial_backend_t *backend = serial_backend_from_device(nullptr, &device, &store);
    ASSERT_NE(backend, nullptr);
    ASSERT_NE(backend->control, nullptr);
    ASSERT_NE(backend->set_format, nullptr);
    ASSERT_NE(backend->dtr, nullptr);
    backend->control(backend->priv, CHAR_COM_DTR | CHAR_COM_RTS);
    backend->set_format(backend->priv, 1200, 7, 0, 1);
    backend->dtr(backend->priv, 1);
    EXPECT_EQ(state.flags, CHAR_COM_DTR | CHAR_COM_RTS);
    EXPECT_EQ(state.baud, 1200);
    EXPECT_EQ(state.data_bits, 7);
    EXPECT_EQ(state.parity, 0);
    EXPECT_EQ(state.stop_bits, 1);
    EXPECT_EQ(state.dtr, 1);
}

TEST(SerialBackend, LegacyDeviceLeavesNewCallbacksAbsent)
{
    serial_device_t device = {};
    serial_backend_store_t store = {};
    device.dtr_callback = dtr;
    const serial_backend_t *backend = serial_backend_from_device(nullptr, &device, &store);
    ASSERT_NE(backend, nullptr);
    EXPECT_EQ(backend->control, nullptr);
    EXPECT_EQ(backend->set_format, nullptr);
    EXPECT_NE(backend->dtr, nullptr);
}

namespace {
struct Chip {
    int received = 0;
};

void chip_receive(void *chip, uint8_t)
{
    static_cast<Chip *>(chip)->received++;
}

void dev_write(serial_s *, void *, uint8_t)
{
}

const serial_port_ops_t chip_ops = { nullptr, chip_receive, nullptr, nullptr };
}

TEST(SerialBackend, CountsActivityPerComPort)
{
    Chip              chip;
    serial_endpoint_t ep;
    serial_device_t   device = {};
    uint64_t          tx = 0, rx = 0;

    serial_endpoint_init(&ep, &chip, &chip_ops);
    device.dev_write = dev_write;
    serial_endpoint_attach_device(&ep, &device);
    com_ports[1].ep = &ep;

    /* Start from a clean latch: other tests may have used the port. */
    serial_activity_take(1, nullptr, nullptr);
    serial_activity_take(1, &tx, &rx);
    const uint64_t tx0 = tx, rx0 = rx;

    EXPECT_EQ(serial_activity_take(1, nullptr, nullptr), 0u);

    ep.be->write_byte(ep.be->priv, 0x41);
    ep.be->write_byte(ep.be->priv, 0x42);
    EXPECT_EQ(serial_activity_take(1, &tx, &rx), (uint32_t) SERIAL_ACT_TX);
    EXPECT_EQ(tx - tx0, 2u);
    EXPECT_EQ(rx - rx0, 0u);

    /* Taken: clear until there is more. */
    EXPECT_EQ(serial_activity_take(1, nullptr, nullptr), 0u);

    serial_endpoint_receive(&ep, 0x43);
    EXPECT_EQ(chip.received, 1);
    EXPECT_EQ(serial_activity_take(1, &tx, &rx), (uint32_t) SERIAL_ACT_RX);
    EXPECT_EQ(rx - rx0, 1u);

    /* The other ports saw nothing. */
    EXPECT_EQ(serial_activity_take(0, nullptr, nullptr), 0u);

    com_ports[1].ep = nullptr;
}

namespace {
struct Far {
    std::string sent;             /* what the backend got */
    int         to_read = 0;      /* bytes it has for the guest */
    uint32_t    control = 0;
};

size_t far_read(uint8_t *buf, size_t, void *priv)
{
    auto *far = static_cast<Far *>(priv);
    if (!far->to_read)
        return 0;
    far->to_read--;
    *buf = 'r';
    return 1;
}

size_t far_write(uint8_t *buf, size_t len, void *priv)
{
    static_cast<Far *>(priv)->sent.append(reinterpret_cast<char *>(buf), len);
    return len;
}

uint32_t far_status(void *)
{
    return CHAR_COM_CTS | CHAR_COM_DSR | CHAR_COM_DCD | CHAR_COM_RI;
}

void far_control(uint32_t flags, void *priv)
{
    static_cast<Far *>(priv)->control = flags;
}
}

TEST(SerialBackend, CutsWires)
{
    Chip              chip;
    Far               far;
    char_port_t       port = {};
    serial_endpoint_t ep;

    port.chardev.read    = far_read;
    port.chardev.write   = far_write;
    port.chardev.status  = far_status;
    port.chardev.control = far_control;
    port.chardev.priv    = &far;
    serial_endpoint_init(&ep, &chip, &chip_ops);
    serial_endpoint_attach_chardev(&ep, &port);
    com_ports[2].ep = &ep;
    ep.be->control(ep.be->priv, CHAR_COM_DTR | CHAR_COM_RTS | CHAR_COM_BREAK);

    serial_cut_set(2, SERIAL_CUT_TD | SERIAL_CUT_RTS);
    EXPECT_EQ(far.control, (uint32_t) CHAR_COM_DTR);
    ep.be->write_byte(ep.be->priv, 'x');
    EXPECT_EQ(far.sent, "");

    /* Joined again, the lines come back at once; the byte doesn't. */
    serial_cut_set(2, SERIAL_CUT_DTR);
    EXPECT_EQ(far.control, (uint32_t) (CHAR_COM_RTS | CHAR_COM_BREAK));
    ep.be->write_byte(ep.be->priv, 'y');
    EXPECT_EQ(far.sent, "y");

    /* A byte on a cut RD is taken and lost. */
    far.to_read = 2;
    serial_cut_set(2, SERIAL_CUT_RD);
    EXPECT_EQ(ep.be->read_byte(ep.be->priv), -1);
    EXPECT_EQ(far.to_read, 1);
    serial_cut_set(2, 0);
    EXPECT_EQ(ep.be->read_byte(ep.be->priv), 'r');

    const uint32_t all = far_status(nullptr);
    EXPECT_EQ(ep.be->status(ep.be->priv), all);
    serial_cut_set(2, SERIAL_CUT_CTS);
    EXPECT_EQ(ep.be->status(ep.be->priv), all & ~CHAR_COM_CTS);
    serial_cut_set(2, SERIAL_CUT_DSR);
    EXPECT_EQ(ep.be->status(ep.be->priv), all & ~CHAR_COM_DSR);
    serial_cut_set(2, SERIAL_CUT_DCD);
    EXPECT_EQ(ep.be->status(ep.be->priv), all & ~CHAR_COM_DCD);
    serial_cut_set(2, SERIAL_CUT_RI);
    EXPECT_EQ(ep.be->status(ep.be->priv), all & ~CHAR_COM_RI);

    /* Another port's wires are its own. */
    serial_cut_set(2, 0);
    serial_cut_set(1, 0xff);
    EXPECT_EQ(ep.be->status(ep.be->priv), all);
    serial_cut_set(1, 0);

    com_ports[2].ep = nullptr;
}

TEST(SerialBackend, ActivityOutOfRangeIsEmpty)
{
    uint64_t tx = 1, rx = 1;

    EXPECT_EQ(serial_activity_take(-1, &tx, &rx), 0u);
    EXPECT_EQ(serial_activity_take(SERIAL_MAX, &tx, &rx), 0u);
}
