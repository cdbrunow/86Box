/*
 * 86Box    A hypervisor and IBM PC system emulator.
 *
 *          Modem dial string helpers.
 *
 *          What `ATD` takes out of a telephone number before it looks the
 *          number up in the phonebook. See
 *          doc/specifications/modem-listen-and-dial.md.
 */
#ifndef EMU_MODEM_DIAL_NUMBER_H
#define EMU_MODEM_DIAL_NUMBER_H

#include <stdbool.h>

/* Dial modifiers that pick tone, pulse or a wait for dial tone. */
#define MODEM_DIAL_NUMBER_MODIFIERS   "TtPpWw"
/* Punctuation a Hayes modem ignored in a number: `555-0142`, `(555) 0142`. */
#define MODEM_DIAL_NUMBER_PUNCTUATION "-() "

/* Whether a dial string is a telephone number rather than a host: at least
   one digit, and only digits, the dial modifiers `+*#,TtPpWw@!` and the
   punctuation `()-` and space. */
bool modem_dial_number_is_phone(const char *number);

/* Removes every character found in `chars` from `number`, in place. */
void modem_dial_number_remove(char *number, const char *chars);

#endif
