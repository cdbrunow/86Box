/*
 * 86Box    A hypervisor and IBM PC system emulator.
 *
 *          Modem dial-out allow list and listen address tests.
 */
#include <gtest/gtest.h>
#include <string>

extern "C" {
#include <86box/modem/modem_dial_allow.h>
}

TEST(ModemDialAllow, ParsesStrictDottedQuads)
{
    uint32_t addr = 0;
    ASSERT_TRUE(modem_parse_ipv4_addr("127.0.0.1", &addr));
    EXPECT_EQ(addr, 0x7f000001u);
    ASSERT_TRUE(modem_parse_ipv4_addr("0.0.0.0", &addr));
    EXPECT_EQ(addr, 0u);
    ASSERT_TRUE(modem_parse_ipv4_addr("255.255.255.255", &addr));
    EXPECT_EQ(addr, 0xffffffffu);
    for (const char *bad : { "", "127.0.0", "127.0.0.1.2", "127.0.0.256", "127.0.0.01", "0177.0.0.1",
                             "127.1", "2130706433", "localhost", " 127.0.0.1", "127.0.0.1 ", "127.0.0.-1",
                             "127..0.1", "1234.0.0.1", "::1" })
        EXPECT_FALSE(modem_parse_ipv4_addr(bad, &addr)) << bad;
    EXPECT_FALSE(modem_parse_ipv4_addr(nullptr, &addr));
}

TEST(ModemDialAllow, ParsesTargetsWithDefaultPort)
{
    modem_dial_target_t target = {};
    ASSERT_TRUE(modem_parse_dial_target("127.0.0.1:2323", &target));
    EXPECT_EQ(target.addr, 0x7f000001u);
    EXPECT_EQ(target.port, 2323);
    ASSERT_TRUE(modem_parse_dial_target("10.1.2.3", &target));
    EXPECT_EQ(target.port, MODEM_DIAL_PORT_DEFAULT);
    ASSERT_TRUE(modem_parse_dial_target("10.1.2.3:65535", &target));
    EXPECT_EQ(target.port, 65535);
    for (const char *bad : { "127.0.0.1:", "127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1:23x", "127.0.0.1:+23",
                             ":2323", "localhost:2323", "example.com", "127.0.0.1:23:23", "5550142" })
        EXPECT_FALSE(modem_parse_dial_target(bad, &target)) << bad;
}

TEST(ModemDialAllow, EmptyOrMissingListAllowsEverything)
{
    modem_dial_allow_t allow;
    for (const char *list : { (const char *) nullptr, "" }) {
        EXPECT_EQ(modem_dial_allow_init(&allow, list), 0);
        EXPECT_FALSE(allow.restricted);
        EXPECT_TRUE(modem_dial_allow_permits(&allow, "example.com:80"));
        EXPECT_TRUE(modem_dial_allow_permits(&allow, "127.0.0.1:20000"));
        EXPECT_TRUE(modem_dial_allow_local_ip(&allow));
    }
}

TEST(ModemDialAllow, ListAllowsOnlyItsTargets)
{
    modem_dial_allow_t allow;
    EXPECT_EQ(modem_dial_allow_init(&allow, "127.0.0.1:2323, 127.0.0.1:2324,10.0.0.5"), 0);
    ASSERT_TRUE(allow.restricted);
    EXPECT_EQ(allow.count, 3);
    EXPECT_TRUE(modem_dial_allow_permits(&allow, "127.0.0.1:2323"));
    EXPECT_TRUE(modem_dial_allow_permits(&allow, "127.0.0.1:2324"));
    EXPECT_TRUE(modem_dial_allow_permits(&allow, "10.0.0.5"));
    EXPECT_TRUE(modem_dial_allow_permits(&allow, "10.0.0.5:23"));
    for (const char *refused : { "127.0.0.1", "127.0.0.1:20000", "127.0.0.2:2323", "0.0.0.0:2323",
                                 "localhost:2323", "127.1:2323", "2130706433:2323", "10.0.0.5:2323",
                                 "127.0.0.1:2323 ", "", "0.0.0.0" })
        EXPECT_FALSE(modem_dial_allow_permits(&allow, refused)) << refused;
    EXPECT_FALSE(modem_dial_allow_local_ip(&allow));
}

TEST(ModemDialAllow, BadEntriesAreSkippedAndStillRestrict)
{
    modem_dial_allow_t allow;
    EXPECT_EQ(modem_dial_allow_init(&allow, "localhost:2323,127.0.0.1:2323"), 1);
    EXPECT_TRUE(allow.restricted);
    EXPECT_EQ(allow.count, 1);
    EXPECT_TRUE(modem_dial_allow_permits(&allow, "127.0.0.1:2323"));

    EXPECT_EQ(modem_dial_allow_init(&allow, "nonsense"), 1);
    EXPECT_TRUE(allow.restricted);
    EXPECT_EQ(allow.count, 0);
    EXPECT_FALSE(modem_dial_allow_permits(&allow, "127.0.0.1:2323"));
    EXPECT_FALSE(modem_dial_allow_local_ip(&allow));
}

TEST(ModemDialAllow, SeparatorsAloneStillRestrict)
{
    modem_dial_allow_t allow;
    for (const char *list : { ",", " ", "  ,\t, " }) {
        EXPECT_EQ(modem_dial_allow_init(&allow, list), 0) << list;
        EXPECT_TRUE(allow.restricted) << list;
        EXPECT_EQ(allow.count, 0) << list;
        EXPECT_FALSE(modem_dial_allow_permits(&allow, "127.0.0.1:2323")) << list;
        EXPECT_FALSE(modem_dial_allow_local_ip(&allow)) << list;
    }
}

TEST(ModemDialAllow, KeepsAtMostMaxEntries)
{
    std::string list;
    for (int i = 1; i <= MODEM_DIAL_ALLOW_MAX + 2; i++)
        list += "127.0.0.1:" + std::to_string(2000 + i) + ",";
    modem_dial_allow_t allow;
    EXPECT_EQ(modem_dial_allow_init(&allow, list.c_str()), 2);
    EXPECT_EQ(allow.count, MODEM_DIAL_ALLOW_MAX);
    EXPECT_TRUE(modem_dial_allow_permits(&allow, "127.0.0.1:2001"));
    EXPECT_FALSE(modem_dial_allow_permits(&allow, ("127.0.0.1:" + std::to_string(2000 + MODEM_DIAL_ALLOW_MAX + 1)).c_str()));
}
