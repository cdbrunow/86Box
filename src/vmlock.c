/*
 * 86Box    A hypervisor and IBM PC system emulator that specializes in
 *          running old operating systems and software designed for IBM
 *          PC systems and compatibles from 1981 through fairly recent
 *          system designs based on the PCI bus.
 *
 *          This file is part of the 86Box distribution.
 *
 *          Exclusive lock on a VM directory.
 *
 *          On Windows the lock covers one byte far past the end of the
 *          file, so the text in it stays readable while it is held.
 *
 * Authors: 86Box contributors.
 *
 *          Copyright 2026 86Box contributors.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#    define WIN32_LEAN_AND_MEAN
#    include <windows.h>
#else
#    include <errno.h>
#    include <fcntl.h>
#    include <sys/file.h>
#    include <unistd.h>
#endif
#include <86box/vmlock.h>

#ifdef _WIN32
typedef HANDLE lock_fd_t;
#    define LOCK_FD_NONE INVALID_HANDLE_VALUE
#else
typedef int lock_fd_t;
#    define LOCK_FD_NONE (-1)
#endif

/* Held until the process exits; never closed. */
static lock_fd_t held_fd = LOCK_FD_NONE;

static void
lock_path(char *out, size_t size, const char *dir)
{
    size_t len = strlen(dir);
    int    sep = (len > 0) && ((dir[len - 1] == '/') || (dir[len - 1] == '\\'));

    snprintf(out, size, "%s%s%s", dir, sep ? "" : "/", VM_LOCK_FILE);
}

#ifdef _WIN32
static HANDLE
lock_open(const char *path, int create)
{
    wchar_t wpath[1024];

    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, sizeof(wpath) / sizeof(wpath[0])))
        return INVALID_HANDLE_VALUE;
    return CreateFileW(wpath, GENERIC_READ | (create ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, create ? OPEN_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
}

/* 1: locked, 0: held by someone else, -1: error. */
static int
lock_try(HANDLE h)
{
    OVERLAPPED ov = { 0 };

    ov.Offset     = 0xfffffffe;
    ov.OffsetHigh = 0x7fffffff;
    if (LockFileEx(h, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &ov))
        return 1;
    return (GetLastError() == ERROR_LOCK_VIOLATION) ? 0 : -1;
}

static void
lock_close(HANDLE h)
{
    CloseHandle(h);
}

static int
lock_read(HANDLE h, char *buf, size_t size)
{
    DWORD n = 0;

    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    if (!ReadFile(h, buf, (DWORD) (size - 1), &n, NULL))
        n = 0;
    buf[n] = '\0';
    return (int) n;
}

static int
lock_write(HANDLE h, const char *text)
{
    DWORD n = 0;

    SetFilePointer(h, 0, NULL, FILE_BEGIN);
    if (!SetEndOfFile(h))
        return 0;
    return WriteFile(h, text, (DWORD) strlen(text), &n, NULL) && (n == strlen(text));
}

static long
my_pid(void)
{
    return (long) GetCurrentProcessId();
}

static int
lock_missing(void)
{
    return (GetLastError() == ERROR_FILE_NOT_FOUND) || (GetLastError() == ERROR_PATH_NOT_FOUND);
}
#else
static int
lock_open(const char *path, int create)
{
    return open(path, (create ? (O_RDWR | O_CREAT) : O_RDONLY) | O_CLOEXEC, 0644);
}

static int
lock_try(int fd)
{
    while (flock(fd, LOCK_EX | LOCK_NB) < 0) {
        if (errno == EINTR)
            continue;
        return (errno == EWOULDBLOCK) ? 0 : -1;
    }
    return 1;
}

static void
lock_close(int fd)
{
    close(fd);
}

static int
lock_read(int fd, char *buf, size_t size)
{
    ssize_t n = pread(fd, buf, size - 1, 0);

    if (n < 0)
        n = 0;
    buf[n] = '\0';
    return (int) n;
}

static int
lock_write(int fd, const char *text)
{
    size_t len = strlen(text);

    if (ftruncate(fd, 0) < 0)
        return 0;
    return pwrite(fd, text, len, 0) == (ssize_t) len;
}

static long
my_pid(void)
{
    return (long) getpid();
}

static int
lock_missing(void)
{
    return (errno == ENOENT) || (errno == ENOTDIR);
}
#endif

static long
holder_pid(lock_fd_t fd)
{
    char        buf[512];
    const char *p;

    lock_read(fd, buf, sizeof(buf));
    p = strstr(buf, "pid=");
    return p ? strtol(p + 4, NULL, 10) : 0;
}

int
vm_lock_acquire(const char *dir, const char *automation)
{
    char      path[1024];
    char      text[1200];
    lock_fd_t fd;
    int       r;

    if (held_fd != LOCK_FD_NONE)
        return VM_LOCK_OK;

    lock_path(path, sizeof(path), dir);
    fd = lock_open(path, 1);
    if (fd == LOCK_FD_NONE)
        return VM_LOCK_ERROR;

    r = lock_try(fd);
    if (r <= 0) {
        lock_close(fd);
        return r ? VM_LOCK_ERROR : VM_LOCK_BUSY;
    }

    snprintf(text, sizeof(text), "pid=%ld\nstarted=%lld\nautomation=%s\n", my_pid(), (long long) time(NULL),
             (automation && automation[0]) ? automation : "none");
    lock_write(fd, text);

    held_fd = fd;
    return VM_LOCK_OK;
}

int
vm_lock_check(const char *dir, long *pid)
{
    char      path[1024];
    lock_fd_t fd;
    int       r;

    *pid = 0;
    lock_path(path, sizeof(path), dir);
    fd = lock_open(path, 0);
    if (fd == LOCK_FD_NONE) /* no lock file: nobody has run it with a lock yet */
        return lock_missing() ? VM_LOCK_OK : VM_LOCK_ERROR;

    r = lock_try(fd);
    if (!r)
        *pid = holder_pid(fd);
    /* Closing drops a lock taken just now. */
    lock_close(fd);

    return (r > 0) ? VM_LOCK_OK : (r ? VM_LOCK_ERROR : VM_LOCK_BUSY);
}
