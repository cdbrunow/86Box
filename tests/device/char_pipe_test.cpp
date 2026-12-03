/* Named Pipe (COM) handshake lines: the .ctl.out/.ctl.in FIFOs. */
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>

extern "C" {
#define HAVE_STDARG_H
#include <86box/86box.h>
#include <86box/device.h>
#include <86box/char.h>
}

namespace {
std::map<std::string, int>         config_int;
std::map<std::string, std::string> config_str;
char_port_t                        test_port;
uint32_t                           ticks = 100000;
int                                status_updates;
}

extern "C" {
int
device_get_config_int(const char *name)
{
    return config_int[name];
}

const char *
device_get_config_string(const char *name)
{
    return config_str[name].c_str();
}

char_port_t *
char_attach(uint32_t flags, size_t (*read)(uint8_t *, size_t, void *), size_t (*write)(uint8_t *, size_t, void *),
            uint32_t (*status)(void *), void (*control)(uint32_t, void *), void (*port_config)(void *), void *priv)
{
    test_port.chardev = { flags, priv, read, write, status, control, port_config };
    test_port.attached = 1;
    return &test_port;
}

void
char_update_status(char_port_t *)
{
    status_updates++;
}

void *
char_log_open(char_port_t *, char *)
{
    return nullptr;
}

void
log_close(void *)
{
}

void
log_out(void *, const char *, va_list)
{
}

uint32_t
plat_get_ticks(void)
{
    return ticks;
}

char *
plat_get_string(int)
{
    return const_cast<char *>("%s %s %s");
}

int
ui_msgbox(int, char *message)
{
    ADD_FAILURE() << "unexpected message box: " << message;
    return 0;
}
}

namespace {
class CharPipeLines : public ::testing::Test {
protected:
    std::string dir;
    std::string base;
    void       *dev = nullptr;

    void SetUp() override
    {
        char tmpl[] = "/tmp/char_pipe_test.XXXXXX";
        ASSERT_NE(mkdtemp(tmpl), nullptr);
        dir  = tmpl;
        base = dir + "/pipe";
        config_int.clear();
        config_str.clear();
        config_str["path"]     = base;
        config_int["mode"]     = CHAR_PIPE_MODE_SERVER;
        config_int["reconnect"] = 1;
        test_port      = {};
        status_updates = 0;
        snprintf(test_port.name, sizeof(test_port.name), "COM1");
    }

    void TearDown() override
    {
        if (dev)
            char_pipe_com_device.close(dev);
        for (const char *ext : { ".in", ".out", ".ctl.in", ".ctl.out" })
            unlink((base + ext).c_str());
        rmdir(dir.c_str());
    }

    void start(int lines)
    {
        config_int["lines"] = lines;
        dev = char_pipe_com_device.init(&char_pipe_com_device);
        ASSERT_NE(dev, nullptr);
    }

    uint32_t status()
    {
        ticks += 600; /* past both the reconnect and the poll rate limits */
        return test_port.chardev.status(test_port.chardev.priv);
    }

    bool exists(const char *ext)
    {
        struct stat st;
        return !stat((base + ext).c_str(), &st);
    }

    static int read_last(int fd, int *count = nullptr)
    {
        uint8_t buf[64];
        ssize_t n;
        int     last = -1;
        int     total = 0;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            last = buf[n - 1];
            total += n;
        }
        if (count)
            *count = total;
        return last;
    }
};

constexpr uint32_t LINES = CHAR_COM_CTS | CHAR_COM_DSR | CHAR_COM_RI | CHAR_COM_DCD;
}

TEST_F(CharPipeLines, OffChangesNothing)
{
    start(0);
    EXPECT_EQ(test_port.chardev.control, nullptr);
    EXPECT_FALSE(exists(".ctl.in"));
    EXPECT_FALSE(exists(".ctl.out"));

    /* As before: DSR and DCD while .in is open, CTS once someone reads .out. */
    uint32_t st = status();
    EXPECT_EQ(st & LINES, uint32_t(CHAR_COM_DSR | CHAR_COM_DCD));
    EXPECT_TRUE(st & CHAR_TX_DISCONNECTED);
    EXPECT_FALSE(st & CHAR_RX_DISCONNECTED);

    int out = open((base + ".out").c_str(), O_RDONLY | O_NONBLOCK);
    ASSERT_GE(out, 0);
    st = status();
    EXPECT_EQ(st & LINES, uint32_t(CHAR_COM_DSR | CHAR_COM_DCD | CHAR_COM_CTS));
    EXPECT_FALSE(st & CHAR_DISCONNECTED);
    EXPECT_FALSE(exists(".ctl.in"));
    EXPECT_FALSE(exists(".ctl.out"));
    close(out);
}

TEST_F(CharPipeLines, CarriesLinesBothWays)
{
    start(1);
    ASSERT_NE(test_port.chardev.control, nullptr);
    EXPECT_TRUE(exists(".ctl.in"));
    EXPECT_TRUE(exists(".ctl.out"));

    /* Nothing from the far end yet: none of the four lines. */
    uint32_t st = status();
    EXPECT_EQ(st & LINES, 0u);
    EXPECT_TRUE(st & CHAR_TX_DISCONNECTED);

    int ctl_in = open((base + ".ctl.in").c_str(), O_WRONLY | O_NONBLOCK);
    ASSERT_GE(ctl_in, 0);
    int ctl_out = open((base + ".ctl.out").c_str(), O_RDONLY | O_NONBLOCK);
    ASSERT_GE(ctl_out, 0);

    /* CTS only counts while .out has a reader. */
    uint8_t b = 0xf0;
    ASSERT_EQ(write(ctl_in, &b, 1), 1);
    st = status();
    EXPECT_EQ(st & LINES, uint32_t(CHAR_COM_DSR | CHAR_COM_DCD | CHAR_COM_RI));
    EXPECT_TRUE(st & CHAR_TX_DISCONNECTED);

    /* .ctl.out got our state (all off) when it connected. */
    EXPECT_EQ(read_last(ctl_out), 0x00);

    int out = open((base + ".out").c_str(), O_RDONLY | O_NONBLOCK);
    ASSERT_GE(out, 0);

    /* Raise DTR and RTS. */
    test_port.chardev.control(CHAR_COM_DTR | CHAR_COM_RTS, test_port.chardev.priv);
    EXPECT_EQ(read_last(ctl_out), 0x03);
    /* The same state again writes nothing. */
    test_port.chardev.control(CHAR_COM_DTR | CHAR_COM_RTS, test_port.chardev.priv);
    int count = 0;
    read_last(ctl_out, &count);
    EXPECT_EQ(count, 0);
    test_port.chardev.control(CHAR_COM_DTR | CHAR_COM_RTS | CHAR_COM_BREAK, test_port.chardev.priv);
    EXPECT_EQ(read_last(ctl_out), 0x43);
    test_port.chardev.control(CHAR_COM_DTR | CHAR_COM_RTS, test_port.chardev.priv);
    EXPECT_EQ(read_last(ctl_out), 0x03);

    /* CTS + DSR + DCD from the far end. */
    b = 0xb0;
    ASSERT_EQ(write(ctl_in, &b, 1), 1);
    int before = status_updates;
    st = status();
    EXPECT_EQ(st & LINES, uint32_t(CHAR_COM_CTS | CHAR_COM_DSR | CHAR_COM_DCD));
    EXPECT_FALSE(st & CHAR_DISCONNECTED);
    EXPECT_GT(status_updates, before);

    /* Only the last of several bytes counts. */
    uint8_t burst[] = { 0x80, 0x20, 0x00 };
    ASSERT_EQ(write(ctl_in, burst, sizeof(burst)), (ssize_t) sizeof(burst));
    before = status_updates;
    st = status();
    EXPECT_EQ(st & LINES, 0u);
    EXPECT_FALSE(st & CHAR_DISCONNECTED);
    EXPECT_GT(status_updates, before);

    /* No change, no update. */
    before = status_updates;
    status();
    EXPECT_EQ(status_updates, before);

    /* The keepalive repeats the state every 2 seconds. */
    read_last(ctl_out);
    ticks += 2000;
    status();
    EXPECT_EQ(read_last(ctl_out), 0x03);

    /* Closing drops our lines first. */
    char_pipe_com_device.close(dev);
    dev = nullptr;
    EXPECT_EQ(read_last(ctl_out), 0x00);
    close(ctl_out);
    close(ctl_in);
    close(out);
}

TEST_F(CharPipeLines, ControlReaderComesAndGoes)
{
    start(1);
    test_port.chardev.control(CHAR_COM_DTR, test_port.chardev.priv); /* nobody reads .ctl.out: kept */

    int ctl_out = open((base + ".ctl.out").c_str(), O_RDONLY | O_NONBLOCK);
    ASSERT_GE(ctl_out, 0);
    status(); /* connects, and sends the state */
    EXPECT_EQ(read_last(ctl_out), 0x01);

    /* The reader leaves: no SIGPIPE, and the next reader is served. */
    close(ctl_out);
    test_port.chardev.control(CHAR_COM_DTR | CHAR_COM_RTS, test_port.chardev.priv);
    ctl_out = open((base + ".ctl.out").c_str(), O_RDONLY | O_NONBLOCK);
    ASSERT_GE(ctl_out, 0);
    status();
    EXPECT_EQ(read_last(ctl_out), 0x03);
    close(ctl_out);
}
