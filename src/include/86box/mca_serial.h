/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Definitions for IBM's serial cards for the Micro Channel.
 */
#ifndef EMU_MCA_SERIAL_H
#define EMU_MCA_SERIAL_H

#define MCA_SERIAL_MAX 2 /* [Ports (COM & LPT)] mca_serial_1 and mca_serial_2 */

extern int mca_serial_current[MCA_SERIAL_MAX];

extern const device_t *mca_serial_get_device(int card);
extern const char     *mca_serial_get_internal_name(int card);

/* -1 if there is no such card. */
extern int mca_serial_get_from_internal_name(const char *s);

/* Makes the configured cards, on a machine with the bus. They take the COM
   ports after the machine's own, so before serial_standalone_init(). */
extern void mca_serial_cards_init(void);

extern const device_t ibm_mca_dual_async_device;
extern const device_t ibm_mca_modem_device;

#endif /*EMU_MCA_SERIAL_H*/
