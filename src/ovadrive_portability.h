/* Portable read-only open flags for the tracked C sources.
 *
 * O_NONBLOCK keeps the open from blocking on a FIFO before the caller can
 * fstat it; on a regular file it is a no-op. Where the host does not define
 * it (MinGW), zero leaves the flags unchanged. O_BINARY is needed where the
 * host distinguishes text and binary mode (MinGW); elsewhere it is zero. */
#ifndef OVADRIVE_PORTABILITY_H
#define OVADRIVE_PORTABILITY_H

#include <fcntl.h>

#ifndef O_NONBLOCK
#define O_NONBLOCK 0
#endif

#ifndef O_BINARY
#define O_BINARY 0
#endif

#define OVADRIVE_OPEN_READ (O_RDONLY | O_NONBLOCK | O_BINARY)

#endif /* OVADRIVE_PORTABILITY_H */
