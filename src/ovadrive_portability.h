/* Portable read-only open flags and positioned reads for the tracked C
 * sources.
 *
 * O_NONBLOCK keeps the open from blocking on a FIFO before the caller can
 * fstat it; on a regular file it is a no-op. Where the host does not define
 * it (MinGW), zero leaves the flags unchanged. O_BINARY is needed where the
 * host distinguishes text and binary mode (MinGW); elsewhere it is zero.
 *
 * pread is POSIX-only; MinGW provides no declaration. ovadrive_pread keeps
 * one call shape at the call sites: a seek plus read on Windows, the native
 * call elsewhere. The reads are small and sequential on one descriptor. */
#ifndef OVADRIVE_PORTABILITY_H
#define OVADRIVE_PORTABILITY_H

#include <fcntl.h>
#include <stddef.h>
#include <sys/types.h>

#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define OVADRIVE_OPEN_READ (O_RDONLY | O_NONBLOCK | O_BINARY)

#if defined(_WIN32)
#include <io.h>
#include <stdio.h>

static inline ssize_t ovadrive_pread(int fd, void *buffer, size_t count,
                                     long long offset)
{
    if (count > 0x7fffffffU) {
        return (ssize_t)-1;
    }
    if (_lseeki64(fd, offset, SEEK_SET) < 0) {
        return (ssize_t)-1;
    }
    return (ssize_t)_read(fd, buffer, (unsigned)count);
}
#else
#define ovadrive_pread pread
#endif

#endif /* OVADRIVE_PORTABILITY_H */
