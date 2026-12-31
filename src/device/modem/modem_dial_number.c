/*
 * 86Box    A hypervisor and IBM PC system emulator.
 *
 *          Modem dial string helpers.
 */
#include <stdbool.h>
#include <string.h>
#include <86box/modem/modem_dial_number.h>

bool
modem_dial_number_is_phone(const char *number)
{
    bool has_digit = false;

    if (!number)
        return false;

    for (const char *p = number; *p; p++) {
        if (!strchr("0123456789 +*#,TtPpWw@!()-", *p))
            return false;
        if (*p >= '0' && *p <= '9')
            has_digit = true;
    }

    return has_digit;
}

void
modem_dial_number_remove(char *number, const char *chars)
{
    char *w = number;

    if (!number || !chars)
        return;

    for (const char *r = number; *r; r++) {
        if (!strchr(chars, *r))
            *w++ = *r;
    }
    *w = '\0';
}
