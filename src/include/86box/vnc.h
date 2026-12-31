/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Definitions for the VNC renderer.
 *
 * Authors: Fred N. van Kempen, <decwiz@yahoo.com>
 *
 *          Copyright 2017 Fred N. van Kempen.
 */
#ifndef EMU_VNC_H
#define EMU_VNC_H

#ifdef __cplusplus
extern "C" {
#endif

#define VNC_DEFAULT_PORT 5900

extern int  vnc_port;        /* TCP port to listen on (--vnc-port) */
extern char vnc_listen[256]; /* address to listen on (--vnc-listen) */
extern int  vnc_no_pause;    /* keep running with no client (--vnc-no-pause) */

extern int  vnc_init(void *);
extern void vnc_close(void);
extern void vnc_resize(int x, int y);
extern int  vnc_pause(void);
extern int  vnc_get_port(void); /* the port, or -1 if the server isn't running */

extern void vnc_kbinput(int, int);

extern void vnc_take_screenshot(char *fn);

#ifdef __cplusplus
}
#endif

#endif /*EMU_VNC_H*/
