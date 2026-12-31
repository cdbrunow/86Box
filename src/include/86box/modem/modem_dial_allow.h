/*
 * 86Box    A hypervisor and IBM PC system emulator.
 *
 *          Modem dial-out allow list and listen address parsing.
 *
 *          The `dial_allow` key lists the only TCP targets `ATD` may reach;
 *          the `listen_addr` key picks the IPv4 address the modem's
 *          listening socket binds to. See
 *          doc/specifications/modem-listen-and-dial.md.
 */
#ifndef EMU_MODEM_DIAL_ALLOW_H
#define EMU_MODEM_DIAL_ALLOW_H

#include <stdbool.h>
#include <stdint.h>

#define MODEM_DIAL_ALLOW_MAX  32
#define MODEM_DIAL_PORT_DEFAULT 23

typedef struct modem_dial_target_t {
    uint32_t addr; /* IPv4 address, host byte order. */
    uint16_t port;
} modem_dial_target_t;

typedef struct modem_dial_allow_t {
    bool                restricted; /* The key was set: only the targets below may be dialled. */
    int                 count;
    modem_dial_target_t targets[MODEM_DIAL_ALLOW_MAX];
} modem_dial_allow_t;

/* Parses a strict dotted-quad IPv4 address: four decimal octets 0-255, no
   leading zeros, nothing else. Returns false for anything else. */
bool modem_parse_ipv4_addr(const char *str, uint32_t *addr);

/* Parses "a.b.c.d" or "a.b.c.d:port" (port 1-65535, digits only); a missing
   port is 23, as `ATD` uses. Host names are never accepted or looked up. */
bool modem_parse_dial_target(const char *str, modem_dial_target_t *target);

/* Fills the allow list from the `dial_allow` value: entries separated by
   commas, spaces or tabs. Only an empty or missing value leaves dialling
   unrestricted; any other value restricts it, and entries that don't parse
   are skipped, so a value with no valid entry (`none`, `,`) refuses every
   dial. Returns the number of skipped entries. */
int modem_dial_allow_init(modem_dial_allow_t *allow, const char *list);

/* Whether `ATD` may connect to this dial string (after the phonebook). */
bool modem_dial_allow_permits(const modem_dial_allow_t *allow, const char *target);

/* Whether `ATDT0.0.0.0` may start the built-in virtual ISP. */
bool modem_dial_allow_local_ip(const modem_dial_allow_t *allow);

#endif
