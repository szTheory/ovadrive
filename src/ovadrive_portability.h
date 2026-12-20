/* Portable read-only open flags, positioned reads and link checks for the
 * tracked C sources.
 *
 * O_NONBLOCK keeps the open from blocking on a FIFO before the caller can
 * fstat it; on a regular file it is a no-op. Where the host does not define
 * it (MinGW), zero leaves the flags unchanged. O_BINARY is needed where the
 * host distinguishes text and binary mode (MinGW); elsewhere it is zero.
 *
 * pread is POSIX-only; MinGW provides no declaration. ovadrive_pread keeps
 * one call shape at the call sites: a seek plus read on Windows, the native
 * call elsewhere. The reads are small and sequential on one descriptor.
 *
 * Windows has no POSIX symlink mode bits; a link is a reparse point, so the
 * link check uses the file attributes there and lstat/S_ISLNK elsewhere. */
#ifndef OVADRIVE_PORTABILITY_H
#define OVADRIVE_PORTABILITY_H

#include <fcntl.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

#if defined(_WIN32)
#include <io.h>
#include <stdio.h>
#include <windows.h>
#endif

#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define OVADRIVE_OPEN_READ (O_RDONLY | O_NONBLOCK | O_BINARY)

#if defined(_WIN32)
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

#if defined(_WIN32)
static inline bool ovadrive_path_is_link(const char *path)
{
    DWORD attributes = GetFileAttributesA(path);

    return attributes != INVALID_FILE_ATTRIBUTES &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U;
}
#else
static inline bool ovadrive_path_is_link(const char *path)
{
    struct stat info;

    return lstat(path, &info) == 0 && S_ISLNK(info.st_mode);
}
#endif

#endif /* OVADRIVE_PORTABILITY_H */
