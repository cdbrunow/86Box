/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          The health of the hard disks: which sectors can't be read, which
 *          were moved to spares, and what S.M.A.R.T. says. It comes from a
 *          text file for each disk (hdd_NN_health, or automation's `hdd
 *          health`), one item a line:
 *
 *              attr <id> <value> <raw>     a S.M.A.R.T. attribute
 *              bad <sector>                can't be read
 *              weak <sector>               read with a chance of 30 in 100
 *              moved <sector>              in the grown defect list
 *
 *          Empty lines and those that start with # are skipped. A disk
 *          without a file is a whole one.
 */
#include <ctype.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <86box/86box.h>
#include <86box/device.h>
#include <86box/hdd.h>
#include <86box/plat.h>
#include <86box/timer.h>
#include <86box/random.h>
#include <86box/video.h>
#include "cpu.h"

#define HEALTH_SECTORS_MAX 8192
#define HEALTH_ATTRS_MAX   32
#define ATTR_HOURS         0x09
/* A weak sector is read when a random byte is under this: 30 in 100. */
#define WEAK_READS         77

typedef struct health_sector_t {
    uint32_t sector;
    uint32_t weak;
} health_sector_t;

typedef struct health_attr_t {
    uint8_t  id;
    uint8_t  value;
    uint64_t raw;
} health_attr_t;

typedef struct hdd_health_t {
    health_sector_t *unread; /* sorted */
    uint32_t         unread_num;
    uint32_t         weak_num;
    uint32_t        *moved; /* sorted */
    uint32_t         moved_num;
    health_attr_t    attrs[HEALTH_ATTRS_MAX];
    int              attrs_num;
    uint64_t         read_tsc; /* When the file was read */
} hdd_health_t;

static hdd_health_t *health[HDD_NUM];

static int
health_compare_unread(const void *a, const void *b)
{
    const uint32_t x = ((const health_sector_t *) a)->sector;
    const uint32_t y = ((const health_sector_t *) b)->sector;

    return (x > y) - (x < y);
}

static int
health_compare_moved(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *) a;
    const uint32_t y = *(const uint32_t *) b;

    return (x > y) - (x < y);
}

static void
health_free(hdd_health_t *h)
{
    if (h != NULL) {
        free(h->unread);
        free(h->moved);
        free(h);
    }
}

/* The numbers of a line after its word: exactly n, each at most its max. */
static int
health_numbers(const char *s, int n, const uint64_t *max, uint64_t *out)
{
    for (int i = 0; i < n; i++) {
        char *end;

        while ((*s == ' ') || (*s == '\t'))
            s++;
        if (!isdigit((unsigned char) *s))
            return 0;
        out[i] = strtoull(s, &end, 10);
        if (out[i] > max[i])
            return 0;
        s = end;
    }
    while (isspace((unsigned char) *s))
        s++;

    return *s == '\0';
}

static int
health_line(hdd_health_t *h, const char *line)
{
    static const uint64_t attr_max[3]   = { 255, 255, 0xffffffffffffULL };
    static const uint64_t sector_max[1] = { 0xffffffffULL };
    uint64_t              v[3];
    char                  word[8];
    int                   used = 0;

    if ((sscanf(line, "%7s%n", word, &used) != 1) || (word[0] == '#'))
        return 1;
    line += used;

    if (!strcmp(word, "attr")) {
        if ((h->attrs_num == HEALTH_ATTRS_MAX) || !health_numbers(line, 3, attr_max, v))
            return 0;
        h->attrs[h->attrs_num].id    = (uint8_t) v[0];
        h->attrs[h->attrs_num].value = (uint8_t) v[1];
        h->attrs[h->attrs_num].raw   = v[2];
        h->attrs_num++;
        return 1;
    }

    if ((h->unread_num + h->moved_num == HEALTH_SECTORS_MAX) || !health_numbers(line, 1, sector_max, v))
        return 0;
    if (!strcmp(word, "moved"))
        h->moved[h->moved_num++] = (uint32_t) v[0];
    else if (!strcmp(word, "bad") || !strcmp(word, "weak")) {
        const uint32_t weak = (word[0] == 'w');

        h->unread[h->unread_num].sector = (uint32_t) v[0];
        h->unread[h->unread_num].weak   = weak;
        h->unread_num++;
        h->weak_num += weak;
    } else
        return 0;

    return 1;
}

/* Disk c is a whole one from now on. */
void
hdd_health_clear(int c)
{
    if ((c >= 0) && (c < HDD_NUM)) {
        health_free(health[c]);
        health[c] = NULL;
    }
}

/* Disk c is as the file fn says. Returns 0, the disk as it was, when the file
   can't be read or has a line that isn't one of the above; the log says why. */
int
hdd_health_load(int c, const char *fn)
{
    hdd_health_t *h;
    FILE         *fp;
    char          line[128];
    int           number = 0;

    if ((c < 0) || (c >= HDD_NUM))
        return 0;

    fp = plat_dir_check((char *) fn) ? NULL : plat_fopen(fn, "rb");
    if (fp == NULL) {
        always_log("Hard disk %i: %s, its health, could not be opened\n", c + 1, fn);
        return 0;
    }

    h = (hdd_health_t *) calloc(1, sizeof(hdd_health_t));
    if (h != NULL) {
        h->unread = (health_sector_t *) calloc(HEALTH_SECTORS_MAX, sizeof(health_sector_t));
        h->moved  = (uint32_t *) calloc(HEALTH_SECTORS_MAX, sizeof(uint32_t));
    }
    if ((h == NULL) || (h->unread == NULL) || (h->moved == NULL)) {
        fclose(fp);
        health_free(h);
        return 0;
    }

    while (fgets(line, sizeof(line), fp) != NULL) {
        number++;
        /* A line that doesn't fit has no end here. */
        if (((strchr(line, '\n') == NULL) && !feof(fp)) || !health_line(h, line)) {
            always_log("Hard disk %i: %s, its health, has a line %i that says nothing\n", c + 1, fn, number);
            fclose(fp);
            health_free(h);
            return 0;
        }
    }
    fclose(fp);

    qsort(h->unread, h->unread_num, sizeof(health_sector_t), health_compare_unread);
    qsort(h->moved, h->moved_num, sizeof(uint32_t), health_compare_moved);
    h->read_tsc = tsc;

    health_free(health[c]);
    health[c] = h;

    return 1;
}

/* How many sectors of each kind disk c has. */
void
hdd_health_counts(int c, uint32_t *bad, uint32_t *weak, uint32_t *moved)
{
    const hdd_health_t *h = ((c >= 0) && (c < HDD_NUM)) ? health[c] : NULL;

    *weak  = (h == NULL) ? 0 : h->weak_num;
    *bad   = (h == NULL) ? 0 : (h->unread_num - h->weak_num);
    *moved = (h == NULL) ? 0 : h->moved_num;
}

/* Of a read of count sectors from sector on, how many come before the first
   that can't be read this time: count when all can. A weak one has a new chance
   each time it is asked for. */
uint32_t
hdd_health_readable(uint8_t id, uint32_t sector, uint32_t count)
{
    const hdd_health_t *h  = (id < HDD_NUM) ? health[id] : NULL;
    uint32_t            lo = 0;
    uint32_t            hi;

    if ((h == NULL) || (h->unread_num == 0))
        return count;

    hi = h->unread_num;
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;

        if (h->unread[mid].sector < sector)
            lo = mid + 1;
        else
            hi = mid;
    }

    for (; (lo < h->unread_num) && ((h->unread[lo].sector - sector) < count); lo++) {
        if (!h->unread[lo].weak || (random_generate() >= WEAK_READS))
            return h->unread[lo].sector - sector;
    }

    return count;
}

/* What the file says of a S.M.A.R.T. attribute; 0 when it says nothing. */
int
hdd_health_attr(uint8_t id, uint8_t attr, uint8_t *value, uint64_t *raw)
{
    const hdd_health_t *h = (id < HDD_NUM) ? health[id] : NULL;

    for (int i = 0; (h != NULL) && (i < h->attrs_num); i++) {
        if (h->attrs[i].id != attr)
            continue;
        *value = h->attrs[i].value;
        *raw   = h->attrs[i].raw;
        /* The time counter can go back: the guest may write it. */
        if ((attr == ATTR_HOURS) && (cpuclock > 0.0) && (tsc > h->read_tsc))
            *raw += (uint64_t) (((double) (tsc - h->read_tsc) / cpuclock) / 3600.0);
        return 1;
    }

    return 0;
}

/* The sectors that were moved to spares, in order. */
const uint32_t *
hdd_health_moved(uint8_t id, uint32_t *count)
{
    const hdd_health_t *h = (id < HDD_NUM) ? health[id] : NULL;

    *count = (h == NULL) ? 0 : h->moved_num;

    return (h == NULL) ? NULL : h->moved;
}
