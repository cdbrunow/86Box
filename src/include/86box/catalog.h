/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Machine and device catalog, as JSON, for tools that write
 *          configuration files (--dump-catalog).
 *
 * Authors: 86Box contributors.
 *
 *          Copyright 2026 86Box contributors.
 */
#ifndef EMU_CATALOG_H
#define EMU_CATALOG_H

#ifdef __cplusplus
extern "C" {
#endif

/* Version of the catalog's layout; raised when a field changes meaning. */
#define CATALOG_FORMAT 1

/**
 * @brief Writes the catalog of machines, CPUs and devices as JSON.
 *
 * Needs the ROM paths, and nothing else: no machine, no configuration.
 *
 * @param f  Where to write it.
 * @return 0 on success, -1 if writing failed.
 */
extern int catalog_dump(FILE *f);

#ifdef __cplusplus
}
#endif

#endif /*EMU_CATALOG_H*/
