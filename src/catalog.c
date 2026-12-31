/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Machine and device catalog, as JSON (--dump-catalog).
 *
 *          Everything here comes from the same tables and checks the
 *          Settings dialog uses, so that a tool writing a configuration
 *          offers what Settings would, under the names the
 *          configuration file stores.
 *
 * Authors: 86Box contributors.
 *
 *          Copyright 2026 86Box contributors.
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <86box/86box.h>
#include "cpu.h"
#include <86box/device.h>
#include <86box/machine.h>
#include <86box/mem.h>
#include <86box/rom.h>
#include <86box/video.h>
#include <86box/sound.h>
#include <86box/network.h>
#include <86box/hdc.h>
#include <86box/scsi.h>
#include <86box/fdc_ext.h>
#include <86box/char.h>
#include <86box/keyboard.h>
#include <86box/mca_serial.h>
#include <86box/mouse.h>
#include <86box/isartc.h>
#include <86box/version.h>
#include <86box/catalog.h>

/* Bus bits; MACHINE_BUS_* and DEVICE_* share them. */
static const struct {
    uint32_t    bit;
    const char *name;
} bus_names[] = {
    { DEVICE_CASETTE, "cassette" },
    { DEVICE_SIDECAR, "sidecar"  },
    { DEVICE_ISA,     "isa"      },
    { DEVICE_XT_KBC,  "xt_kbc"   },
    { DEVICE_CBUS,    "cbus"     },
    { DEVICE_ISA16,   "isa16"    },
    { DEVICE_AT_KBC,  "at_kbc"   },
    { DEVICE_MCA,     "mca"      },
    { DEVICE_MCA32,   "mca32"    },
    { DEVICE_PS2_KBC, "ps2"      },
    { DEVICE_PCMCIA,  "pcmcia"   },
    { DEVICE_HIL,     "hil"      },
    { DEVICE_EISA,    "eisa"     },
    { DEVICE_AT32,    "at32"     },
    { DEVICE_OLB,     "olb"      },
    { DEVICE_VLB,     "vlb"      },
    { DEVICE_PCI,     "pci"      },
    { DEVICE_CARDBUS, "cardbus"  },
    { DEVICE_USB,     "usb"      },
    { DEVICE_AGP,     "agp"      },
    { DEVICE_AC97,    "ac97"     },
};

/* Distinct bus requirements of the listed devices. */
#define MAX_REQS 128
static uint32_t reqs[MAX_REQS];
static int      reqs_num;

typedef struct category_t {
    const char *name;
    const device_t *(*get_device)(int);
    const char *(*get_internal_name)(int);
    int (*available)(int); /* NULL: device_available() */
    uint32_t only;         /* if set, only devices with one of these flags */
    int      numbered;     /* configuration section is "<name> #<slot>" */
} category_t;

static const char *
char_internal_name(int id)
{
    const device_t *dev = char_get_device(id);

    return dev ? dev->internal_name : NULL;
}

static const category_t categories[] = {
  // clang-format off
    { "video",           video_card_getdevice,  video_get_internal_name,       video_card_available,   0, 1 },
    { "sound",           sound_card_getdevice,  sound_card_get_internal_name,  sound_card_available,   0, 1 },
    { "network",         network_card_getdevice, network_card_get_internal_name, network_card_available, 0, 1 },
    { "hdc",             hdc_get_device,        hdc_get_internal_name,         hdc_available,          0, 1 },
    { "scsi",            scsi_card_getdevice,   scsi_card_get_internal_name,   scsi_card_available,    0, 1 },
    { "fdc",             fdc_card_getdevice,    fdc_card_get_internal_name,    fdc_card_available,     0, 0 },
    { "serial_backends", char_get_device,       char_internal_name,            NULL,                   DEVICE_COM, 1 },
    { "mca_serial",      mca_serial_get_device, mca_serial_get_internal_name,  NULL,                   0, 0 },
    { "keyboard",        keyboard_get_device,   keyboard_get_internal_name,    NULL,                   0, 0 },
    { "mouse",           mouse_get_device,      mouse_get_internal_name,       NULL,                   0, 0 },
    { "isartc",          isartc_get_device,     isartc_get_internal_name,      NULL,                   0, 0 },
  // clang-format on
};

static int
put_str(FILE *f, const char *s)
{
    if (s == NULL)
        return fputs("null", f);

    fputc('"', f);
    for (; *s; s++) {
        unsigned char c = (unsigned char) *s;

        if ((c == '"') || (c == '\\'))
            fprintf(f, "\\%c", c);
        else if (c == '\n')
            fputs("\\n", f);
        else if (c == '\t')
            fputs("\\t", f);
        else if (c < 0x20)
            fprintf(f, "\\u%04x", c);
        else
            fputc(c, f);
    }
    return fputc('"', f);
}

static void
put_bus(FILE *f, uint32_t mask)
{
    int first = 1;

    fputc('[', f);
    for (size_t i = 0; i < sizeof(bus_names) / sizeof(bus_names[0]); i++) {
        if (mask & bus_names[i].bit) {
            fprintf(f, "%s\"%s\"", first ? "" : ",", bus_names[i].name);
            first = 0;
        }
    }
    fputc(']', f);
}

static int
req_index(uint32_t mask)
{
    for (int i = 0; i < reqs_num; i++) {
        if (reqs[i] == mask)
            return i;
    }
    if (reqs_num == MAX_REQS)
        return -1;
    reqs[reqs_num] = mask;
    return reqs_num++;
}

static void
put_requires(FILE *f, const device_t *dev)
{
    uint32_t mask = dev ? (dev->flags & DEVICE_BUS) : 0;
    int      i    = mask ? req_index(mask) : -1;

    if (i < 0)
        fputs(",\"requires\":null", f);
    else
        fprintf(f, ",\"requires\":%d", i);
}

/* The same check as machine_device_available(), for one BIOS. */
static int
bios_available(const device_config_bios_t *bios)
{
    int present = 0;

    if (bios->files_no == -1)
        return 1;
    for (int i = 0; i < bios->files_no; i++)
        present += !!rom_present(bios->files[i]);
    return present == bios->files_no;
}

static const char *
config_type_name(int type)
{
    switch (type) {
        case CONFIG_INT:
            return "int";
        case CONFIG_BINARY:
            return "binary";
        case CONFIG_SELECTION:
            return "selection";
        case CONFIG_MIDI_OUT:
            return "midi_out";
        case CONFIG_SPINNER:
            return "spinner";
        case CONFIG_MIDI_IN:
            return "midi_in";
        case CONFIG_MEMORY:
            return "memory";
        case CONFIG_STRING:
            return "string";
        case CONFIG_STRHEX:
            return "strhex";
        case CONFIG_FNAME:
            return "fname";
        case CONFIG_BIOS:
            return "bios";
        case CONFIG_SERPORT:
            return "serport";
        case CONFIG_KEYCARD:
            return "keycard";
        case CONFIG_HEX16:
            return "hex16";
        case CONFIG_HEX20:
            return "hex20";
        case CONFIG_MAC:
            return "mac";
        default:
            return NULL;
    }
}

/* The options a device's configuration dialog offers, as the
   configuration file stores them under the device's section. */
static void
put_config(FILE *f, const device_t *dev)
{
    const device_config_t *cfg;
    int                    first = 1;

    fputs(",\"config\":[", f);
    for (cfg = dev->config; (cfg != NULL) && (cfg->type != CONFIG_END); cfg++) {
        const int   type = cfg->type & CONFIG_TYPE_MASK;
        const char *name = config_type_name(type);

        /* Headings and pages of the dialog, not options. */
        if ((name == NULL) || (cfg->name == NULL) || (cfg->name[0] == '\0'))
            continue;

        fputs(first ? "{" : ",{", f);
        first = 0;
        fputs("\"name\":", f);
        put_str(f, cfg->name);
        fputs(",\"description\":", f);
        put_str(f, cfg->description);
        fprintf(f, ",\"type\":\"%s\"", name);
        if (cfg->type & CONFIG_DEP)
            fputs(",\"bios_dependent\":true", f);

        if (type & CONFIG_TYPE_STRING) {
            fputs(",\"default\":", f);
            put_str(f, cfg->default_string);
        } else if (type != CONFIG_MAC)
            fprintf(f, ",\"default\":%d", cfg->default_int);

        if (type == CONFIG_SPINNER)
            fprintf(f, ",\"spinner\":{\"min\":%d,\"max\":%d,\"step\":%d}",
                    cfg->spinner.min, cfg->spinner.max, cfg->spinner.step);

        if ((type == CONFIG_FNAME) && (cfg->file_filter != NULL)) {
            fputs(",\"file_filter\":", f);
            put_str(f, cfg->file_filter);
        }

        if ((type == CONFIG_SELECTION) || (type == CONFIG_HEX16) || (type == CONFIG_HEX20) || (type == CONFIG_MEMORY)) {
            const device_config_selection_t *sel = cfg->selection;

            fputs(",\"selection\":[", f);
            for (int i = 0; (i < 64) && (sel[i].description != NULL) && (sel[i].description[0] != '\0'); i++) {
                fputs(i ? ",{\"description\":" : "{\"description\":", f);
                put_str(f, sel[i].description);
                fprintf(f, ",\"value\":%d}", sel[i].value);
            }
            fputc(']', f);
        }

        if (type == CONFIG_BIOS) {
            const device_config_bios_t *bios = cfg->bios;

            fputs(",\"bios\":[", f);
            for (int i = 0; (i < 32) && (bios[i].name != NULL) && (bios[i].internal_name != NULL) && (bios[i].files_no != 0); i++) {
                fputs(i ? ",{\"internal_name\":" : "{\"internal_name\":", f);
                put_str(f, bios[i].internal_name);
                fputs(",\"name\":", f);
                put_str(f, bios[i].name);
                fprintf(f, ",\"available\":%s}", bios_available(&bios[i]) ? "true" : "false");
            }
            fputc(']', f);
        }

        fputc('}', f);
    }
    fputc(']', f);
}

static void
put_device(FILE *f, const device_t *dev, const char *internal_name, int available)
{
    fputs("{\"internal_name\":", f);
    put_str(f, internal_name);
    fputs(",\"name\":", f);
    put_str(f, dev ? dev->name : internal_name);
    fputs(",\"bus\":", f);
    put_bus(f, dev ? (dev->flags & DEVICE_BUS) : 0);
    put_requires(f, dev);
    fprintf(f, ",\"available\":%s", available ? "true" : "false");
    if ((dev != NULL) && device_has_config(dev)) {
        fputs(",\"config_section\":", f);
        put_str(f, device_config_section(dev));
        put_config(f, dev);
    }
    fputc('}', f);
}

static void
put_category(FILE *f, const category_t *cat)
{
    int first = 1;

    fputs("\"", f);
    fputs(cat->name, f);
    fputs("\":[", f);
    for (int c = 0;; c++) {
        const device_t *dev  = cat->get_device(c);
        const char     *name = cat->get_internal_name(c);
        int             available;

        if ((name == NULL) || (name[0] == '\0'))
            break;
        if (cat->only && ((dev == NULL) || !(dev->flags & cat->only)))
            continue;

        if (cat->available != NULL)
            available = cat->available(c);
        else
            available = (dev == NULL) || device_available(dev);

        if (!first)
            fputc(',', f);
        first = 0;
        put_device(f, dev, name, available);
    }
    fputc(']', f);
}

static void
put_onboard(FILE *f, int m)
{
    static const struct {
        const char *name;
        uint64_t    flags;
    } onboard[] = {
        { "video",       MACHINE_VIDEO       },
        { "video_only",  MACHINE_VIDEO_ONLY  },
        { "sound",       MACHINE_SOUND       },
        { "network",     MACHINE_NIC         },
        { "network2",    MACHINE_NIC_SEC     },
        { "hdc",         MACHINE_HDC         },
        { "scsi",        MACHINE_SCSI        },
        { "fdc",         MACHINE_FDC         },
        { "usb",         MACHINE_USB         },
        { "keyboard",    MACHINE_KEYBOARD    },
        { "mouse",       MACHINE_MOUSE       },
        { "gameport",    MACHINE_GAMEPORT    },
        { "cartridge",   MACHINE_CARTRIDGE   },
        { "apm",         MACHINE_APM         },
        { "acpi",        MACHINE_ACPI        },
        { "no_fpu_socket", MACHINE_NO_FPU_SOCKET },
    };
    int first = 1;

    fputs(",\"onboard\":[", f);
    for (size_t i = 0; i < sizeof(onboard) / sizeof(onboard[0]); i++) {
        if (machine_has_flags_64(m, onboard[i].flags)) {
            fprintf(f, "%s\"%s\"", first ? "" : ",", onboard[i].name);
            first = 0;
        }
    }
    fputc(']', f);
}

static void
put_machine_cpus(FILE *f, int m)
{
    int first = 1;

    fputs(",\"cpu_families\":[", f);
    for (int i = 0; cpu_families[i].package != 0; i++) {
        const cpu_family_t *fam = &cpu_families[i];
        int                 n   = 0;

        if (!cpu_family_is_eligible(fam, m))
            continue;

        fputs(first ? "{\"internal_name\":" : ",{\"internal_name\":", f);
        first = 0;
        put_str(f, fam->internal_name);
        fputs(",\"cpus\":[", f);
        for (int c = 0; fam->cpus[c].cpu_type != 0; c++) {
            if (cpu_is_eligible(fam, c, m))
                fprintf(f, "%s%d", n++ ? "," : "", c);
        }
        fputs("]}", f);
    }
    fputc(']', f);
}

static void
put_machine(FILE *f, int m)
{
    const machine_t *mch  = &machines[m];
    const device_t  *dev  = machine_get_device(m);
    int              type = machine_get_type(m);
    device_t         probe;

    fputs("{\"internal_name\":", f);
    put_str(f, mch->internal_name);
    fputs(",\"name\":", f);
    put_str(f, mch->name);
    fprintf(f, ",\"type\":%d", type);
    fprintf(f, ",\"available\":%s", machine_available(m) ? "true" : "false");
    fputs(",\"bus\":", f);
    put_bus(f, (uint32_t) mch->bus_flags);
    fprintf(f, ",\"ram\":{\"min_kb\":%u,\"max_kb\":%u,\"step_kb\":%d}", mch->ram.min, mch->ram.max, mch->ram.step);
    put_onboard(f, m);

    /* Which device bus requirements this machine meets, by the check
       Settings uses. */
    memset(&probe, 0, sizeof(probe));
    fputs(",\"meets\":[", f);
    for (int i = 0, n = 0; i < reqs_num; i++) {
        probe.flags = reqs[i];
        if (device_is_valid(&probe, m))
            fprintf(f, "%s%d", n++ ? "," : "", i);
    }
    fputc(']', f);

    put_machine_cpus(f, m);

    if ((dev != NULL) && device_has_config(dev)) {
        fputs(",\"config_section\":", f);
        put_str(f, device_config_section(dev));
        put_config(f, dev);
    }
    fputc('}', f);
}

static void
put_cpu_families(FILE *f)
{
    fputs("\"cpu_families\":[", f);
    for (int i = 0; cpu_families[i].package != 0; i++) {
        const cpu_family_t *fam = &cpu_families[i];

        fputs(i ? ",{\"internal_name\":" : "{\"internal_name\":", f);
        put_str(f, fam->internal_name);
        fputs(",\"manufacturer\":", f);
        put_str(f, fam->manufacturer);
        fputs(",\"name\":", f);
        put_str(f, fam->name);
        fputs(",\"cpus\":[", f);
        for (int c = 0; fam->cpus[c].cpu_type != 0; c++) {
            const CPU *cpu = &fam->cpus[c];

            fputs(c ? ",{\"name\":" : "{\"name\":", f);
            put_str(f, cpu->name);
            fprintf(f, ",\"speed\":%u,\"multi\":%g,\"fpus\":[", cpu->rspeed, cpu->multi);
            for (int p = 0; (cpu->fpus != NULL) && (cpu->fpus[p].internal_name != NULL); p++) {
                fputs(p ? ",{\"internal_name\":" : "{\"internal_name\":", f);
                put_str(f, cpu->fpus[p].internal_name);
                fputs(",\"name\":", f);
                put_str(f, cpu->fpus[p].name);
                fputc('}', f);
            }
            fputs("]}", f);
        }
        fputs("]}", f);
    }
    fputc(']', f);
}

int
catalog_dump(FILE *f)
{
    const int n_cat = (int) (sizeof(categories) / sizeof(categories[0]));
    int       first;

    reqs_num = 0;

    fputs("{\"format\":", f);
    fprintf(f, "%d", CATALOG_FORMAT);

    fputs(",\"emulator\":{\"name\":", f);
    put_str(f, EMU_NAME);
    fputs(",\"version\":", f);
    put_str(f, EMU_VERSION);
    fputs(",\"version_full\":", f);
    put_str(f, EMU_VERSION_FULL);
    fputs(",\"build\":", f);
#ifdef EMU_BUILD
    put_str(f, EMU_BUILD);
#else
    fputs("null", f);
#endif
    fputs(",\"git_hash\":", f);
#ifdef EMU_GIT_HASH
    put_str(f, EMU_GIT_HASH);
#else
    fputs("null", f);
#endif
#ifdef RELEASE_BUILD
    fputs(",\"release\":true}", f);
#else
    fputs(",\"release\":false}", f);
#endif

    fputs(",\"machine_types\":[", f);
    for (int i = 0; i < MACHINE_TYPE_MAX; i++) {
        fprintf(f, "%s{\"id\":%d,\"name\":", i ? "," : "", i);
        put_str(f, machine_types[i].name);
        fputc('}', f);
    }
    fputc(']', f);

    fputc(',', f);
    put_cpu_families(f);

    /* Devices first in the walk, so that their bus requirements are
       known when the machines are listed; the requirements are written
       after them. */
    fputs(",\"devices\":{", f);
    for (int i = 0; i < n_cat; i++) {
        if (i)
            fputc(',', f);
        put_category(f, &categories[i]);
    }
    fputc('}', f);

    fputs(",\"numbered_sections\":[", f);
    first = 1;
    for (int i = 0; i < n_cat; i++) {
        if (categories[i].numbered) {
            fprintf(f, "%s\"%s\"", first ? "" : ",", categories[i].name);
            first = 0;
        }
    }
    fputc(']', f);

    fputs(",\"bus_requirements\":[", f);
    for (int i = 0; i < reqs_num; i++) {
        if (i)
            fputc(',', f);
        put_bus(f, reqs[i]);
    }
    fputc(']', f);

    fputs(",\"machines\":[", f);
    first = 1;
    for (int m = 0; machine_get_internal_name_ex(m) != NULL; m++) {
        if (!first)
            fputc(',', f);
        first = 0;
        put_machine(f, m);
    }
    fputs("]}\n", f);

    fflush(f);
    return ferror(f) ? -1 : 0;
}
