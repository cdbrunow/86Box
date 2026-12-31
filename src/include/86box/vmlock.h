/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Exclusive lock on a VM directory, so that two 86Box processes
 *          never run the same machine (and write the same disk images)
 *          at once.
 *
 *          The lock is an OS file lock on <vmdir>/86box.lock, held for
 *          the life of the process. The OS drops it when the process
 *          exits or crashes, so a lock is never left behind. The file
 *          itself says who holds it (pid, start time, automation
 *          endpoint), for the user and for tools; only the OS lock
 *          counts.
 *
 * Authors: 86Box contributors.
 *
 *          Copyright 2026 86Box contributors.
 */
#ifndef EMU_VMLOCK_H
#define EMU_VMLOCK_H

#ifdef __cplusplus
extern "C" {
#endif

#define VM_LOCK_FILE "86box.lock"

/* Exit code when the VM is already running in another process. */
#define VM_LOCK_EXIT_BUSY 3

enum {
    VM_LOCK_OK    = 0, /* locked (or, for vm_lock_check(), free) */
    VM_LOCK_BUSY  = 1, /* another process holds it */
    VM_LOCK_ERROR = 2  /* the lock file could not be opened */
};

/**
 * @brief Takes the lock on a VM directory for the rest of the process.
 *
 * On success, rewrites the lock file with this process's pid, the start
 * time and the automation endpoint (or "none"), and keeps it open.
 *
 * @param dir         The VM directory, with or without a trailing slash.
 * @param automation  The automation endpoint, or NULL or "" for none.
 * @return VM_LOCK_OK, VM_LOCK_BUSY or VM_LOCK_ERROR.
 */
extern int vm_lock_acquire(const char *dir, const char *automation);

/**
 * @brief Says whether a VM directory is locked, without keeping it.
 *
 * Doesn't create the lock file, and doesn't change it.
 *
 * @param dir  The VM directory.
 * @param pid  If busy, the holder's pid from the lock file (0 if unknown).
 * @return VM_LOCK_OK (free), VM_LOCK_BUSY or VM_LOCK_ERROR.
 */
extern int vm_lock_check(const char *dir, long *pid);

#ifdef __cplusplus
}
#endif

#endif /*EMU_VMLOCK_H*/
