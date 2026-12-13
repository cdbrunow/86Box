/*
 * 86Box    A hypervisor and IBM PC system emulator.
 *
 *          Modem dial string helper tests.
 */
#include <gtest/gtest.h>
#include <string>

extern "C" {
#include <86box/modem/modem_dial_number.h>
}

static std::string
removed(const char *number, const char *chars)
{
    char buffer[64];
    snprintf(buffer, sizeof(buffer), "%s", number);
    modem_dial_number_remove(buffer, chars);
    return buffer;
}

/* What ATD looks up in the phonebook after the number as typed. */
static std::string
phonebook_key(const char *number)
{
    std::string key = removed(number, MODEM_DIAL_NUMBER_MODIFIERS);
    return removed(key.c_str(), MODEM_DIAL_NUMBER_PUNCTUATION);
}

TEST(ModemDialNumber, TelephoneNumbers)
{
    for (const char *phone : { "5550142", "555-0142", "(555) 0142", "1 (800) 555-0142", "T555-0142",
                               "W9,555-0142", "*70,5550142", "#31#5550142", "+1 555 0142", "!5550142@",
                               "1270000000012323", "0" })
        EXPECT_TRUE(modem_dial_number_is_phone(phone)) << phone;
}

TEST(ModemDialNumber, HostsAreNotTelephoneNumbers)
{
    for (const char *host : { "", "-", "()", "TPW", " ", "127.0.0.1", "127.0.0.1:2323", "localhost:2323",
                              "bbs.example.com", "555-0142:23", "555.0142", "5550142a", "555_0142",
                              "555/0142", "0.0.0.0" })
        EXPECT_FALSE(modem_dial_number_is_phone(host)) << host;
    EXPECT_FALSE(modem_dial_number_is_phone(nullptr));
}

TEST(ModemDialNumber, PunctuationIsNotPartOfTheNumber)
{
    EXPECT_EQ(phonebook_key("555-0142"), "5550142");
    EXPECT_EQ(phonebook_key("(555) 0142"), "5550142");
    EXPECT_EQ(phonebook_key("555 0142"), "5550142");
    EXPECT_EQ(phonebook_key("1 (800) 555-0142"), "18005550142");
    EXPECT_EQ(phonebook_key("T555-P0142W"), "5550142");
    EXPECT_EQ(phonebook_key("9,555-0142"), "9,5550142");
    EXPECT_EQ(phonebook_key("*70,(555) 0142"), "*70,5550142");
    EXPECT_EQ(phonebook_key("5550142"), "5550142");
}

TEST(ModemDialNumber, ModifiersAloneKeepPunctuation)
{
    /* The string dialled when no entry matches keeps its punctuation. */
    EXPECT_EQ(removed("T555-0142", MODEM_DIAL_NUMBER_MODIFIERS), "555-0142");
    EXPECT_EQ(removed("(555) w0142", MODEM_DIAL_NUMBER_MODIFIERS), "(555) 0142");
    EXPECT_EQ(removed("tTpPwW", MODEM_DIAL_NUMBER_MODIFIERS), "");
}

TEST(ModemDialNumber, RemoveLeavesOtherCharacters)
{
    EXPECT_EQ(removed("127.0.0.1:2323", MODEM_DIAL_NUMBER_PUNCTUATION), "127.0.0.1:2323");
    EXPECT_EQ(removed("", MODEM_DIAL_NUMBER_PUNCTUATION), "");
    EXPECT_EQ(removed("---", MODEM_DIAL_NUMBER_PUNCTUATION), "");
    EXPECT_EQ(removed("5550142", ""), "5550142");
    modem_dial_number_remove(nullptr, MODEM_DIAL_NUMBER_PUNCTUATION);
}
