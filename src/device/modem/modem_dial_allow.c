/*
 * 86Box    A hypervisor and IBM PC system emulator.
 *
 *          Modem dial-out allow list and listen address parsing.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <86box/modem/modem_dial_allow.h>

bool
modem_parse_ipv4_addr(const char *str, uint32_t *addr)
{
    uint32_t result = 0;
    int      octets = 0;

    if (!str)
        return false;

    while (octets < 4) {
        uint32_t value  = 0;
        int      digits = 0;

        while (str[digits] >= '0' && str[digits] <= '9') {
            value = value * 10 + (uint32_t) (str[digits] - '0');
            if (++digits > 3 || value > 255)
                return false;
        }
        if (digits == 0 || (digits > 1 && str[0] == '0'))
            return false;
        result = (result << 8) | value;
        str += digits;
        octets++;
        if (octets < 4) {
            if (*str != '.')
                return false;
            str++;
        }
    }
    if (*str != '\0')
        return false;

    *addr = result;
    return true;
}

bool
modem_parse_dial_target(const char *str, modem_dial_target_t *target)
{
    char        host[16];
    const char *colon;
    size_t      host_len;
    uint32_t    port = MODEM_DIAL_PORT_DEFAULT;

    if (!str)
        return false;

    colon    = strrchr(str, ':');
    host_len = colon ? (size_t) (colon - str) : strlen(str);
    if (host_len == 0 || host_len >= sizeof(host))
        return false;
    memcpy(host, str, host_len);
    host[host_len] = '\0';

    if (colon) {
        const char *p = colon + 1;

        if (*p == '\0')
            return false;
        port = 0;
        for (; *p; p++) {
            if (*p < '0' || *p > '9')
                return false;
            port = port * 10 + (uint32_t) (*p - '0');
            if (port > 65535)
                return false;
        }
        if (port == 0)
            return false;
    }

    if (!modem_parse_ipv4_addr(host, &target->addr))
        return false;
    target->port = (uint16_t) port;
    return true;
}

int
modem_dial_allow_init(modem_dial_allow_t *allow, const char *list)
{
    static const char separators[] = ", \t";
    int               skipped      = 0;

    memset(allow, 0, sizeof(*allow));
    if (!list || !list[0])
        return 0;
    /* Any value at all restricts dialling, even one with no entry. */
    allow->restricted = true;

    while (*list) {
        size_t len;
        char   entry[32];

        list += strspn(list, separators);
        len = strcspn(list, separators);
        if (len == 0)
            break;
        if (len < sizeof(entry) && allow->count < MODEM_DIAL_ALLOW_MAX) {
            memcpy(entry, list, len);
            entry[len] = '\0';
            if (modem_parse_dial_target(entry, &allow->targets[allow->count]))
                allow->count++;
            else
                skipped++;
        } else
            skipped++;
        list += len;
    }

    return skipped;
}

bool
modem_dial_allow_permits(const modem_dial_allow_t *allow, const char *target)
{
    modem_dial_target_t parsed;

    if (!allow->restricted)
        return true;
    if (!modem_parse_dial_target(target, &parsed))
        return false;
    for (int i = 0; i < allow->count; i++) {
        if (allow->targets[i].addr == parsed.addr && allow->targets[i].port == parsed.port)
            return true;
    }
    return false;
}

bool
modem_dial_allow_local_ip(const modem_dial_allow_t *allow)
{
    return !allow->restricted;
}
