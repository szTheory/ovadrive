#define _POSIX_C_SOURCE 200809L

#include "pcfx_disc.h"

#include "ovadrive_portability.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Bounded cue parsing: the whole cue is at most 64 KiB, a line at most 512
 * bytes and a token at most 256 bytes. A one-track cue is the only accepted
 * shape. */
#define CUE_MAX_SIZE 65536U
#define CUE_MAX_LINE 512U
#define CUE_MAX_TOKEN 256U
#define CUE_MAX_TOKENS 8U
#define CUE_PATH_SIZE 4096U

struct cue_state {
    bool have_file;
    char bin_token[CUE_MAX_TOKEN + 1U];
    bool have_track;
    uint8_t mode;
    bool have_index;
    uint32_t index01_file_sector;
    unsigned track_count;
};

const char *pcfx_disc_refusal_token(enum pcfx_disc_refusal reason)
{
    switch (reason) {
    case PCFX_DISC_OK: return "ok";
    case PCFX_DISC_REFUSED_MISSING: return "missing";
    case PCFX_DISC_REFUSED_UNREADABLE: return "unreadable";
    case PCFX_DISC_REFUSED_NOT_REGULAR: return "not-regular";
    case PCFX_DISC_REFUSED_OVERSIZED: return "disc-oversized";
    case PCFX_DISC_REFUSED_EMPTY: return "disc-empty";
    case PCFX_DISC_REFUSED_MALFORMED: return "disc-malformed";
    case PCFX_DISC_REFUSED_LINE: return "disc-line";
    case PCFX_DISC_REFUSED_TOKEN: return "disc-token";
    case PCFX_DISC_REFUSED_MODE: return "disc-mode";
    case PCFX_DISC_REFUSED_MODE_2048: return "disc-mode-2048";
    case PCFX_DISC_REFUSED_MODE_2336: return "disc-mode-2336";
    case PCFX_DISC_REFUSED_MODE_2324: return "disc-mode-2324";
    case PCFX_DISC_REFUSED_MODE_AUDIO: return "disc-mode-audio";
    case PCFX_DISC_REFUSED_MULTITRACK: return "disc-multitrack";
    case PCFX_DISC_REFUSED_NO_INDEX: return "disc-no-index";
    case PCFX_DISC_REFUSED_FORM2: return "disc-form2";
    case PCFX_DISC_REFUSED_MODE_MISMATCH: return "disc-mode-mismatch";
    case PCFX_DISC_REFUSED_PATH: return "disc-path";
    case PCFX_DISC_REFUSED_SYMLINK: return "disc-symlink";
    case PCFX_DISC_REFUSED_BIN_MISSING: return "disc-bin-missing";
    case PCFX_DISC_REFUSED_BIN_UNREADABLE: return "disc-bin-unreadable";
    case PCFX_DISC_REFUSED_BIN_NOT_REGULAR: return "disc-bin-not-regular";
    case PCFX_DISC_REFUSED_NOT_2352: return "disc-not-2352-multiple";
    case PCFX_DISC_REFUSED_NOT_CUE: return "disc-not-cue";
    case PCFX_DISC_REFUSED_NULL: return "disc-null";
    }
    return "disc-malformed";
}

/* pread exactly size bytes at offset, retrying a short read. */
static bool pread_exact(int fd, uint8_t *buffer, size_t size, uint64_t offset)
{
    size_t got = 0;

    while (got < size) {
        ssize_t count = ovadrive_pread(fd, buffer + got, size - got,
                              (off_t)(offset + (uint64_t)got));
        if (count <= 0) {
            return false;
        }
        got += (size_t)count;
    }
    return true;
}

/* Read the whole bounded cue into text. A file that grows past the bounded
 * size after open is refused by the trailing one-byte read. */
static enum pcfx_disc_refusal read_cue(const char *cue_path,
                                       char *text,
                                       size_t *length)
{
    struct stat info;
    size_t want;
    size_t got = 0;
    uint8_t extra;
    int fd = open(cue_path, OVADRIVE_OPEN_READ);

    if (fd < 0) {
        return errno == ENOENT ? PCFX_DISC_REFUSED_MISSING
                               : PCFX_DISC_REFUSED_UNREADABLE;
    }
    if (fstat(fd, &info) != 0) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_UNREADABLE;
    }
    if (!S_ISREG(info.st_mode)) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_NOT_REGULAR;
    }
    if (info.st_size <= 0) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_EMPTY;
    }
    if ((uint64_t)info.st_size > CUE_MAX_SIZE) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_OVERSIZED;
    }
    want = (size_t)info.st_size;
    while (got < want) {
        ssize_t count = read(fd, text + got, want - got);
        if (count <= 0) {
            (void)close(fd);
            return PCFX_DISC_REFUSED_UNREADABLE;
        }
        got += (size_t)count;
    }
    if (read(fd, &extra, 1U) != 0) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_OVERSIZED;
    }
    (void)close(fd);
    text[got] = '\0';
    *length = got;
    return PCFX_DISC_OK;
}

static enum pcfx_disc_refusal tokenize(char *line,
                                       char *tokens[CUE_MAX_TOKENS],
                                       size_t *count)
{
    size_t found = 0;
    char *at = line;

    while (*at != '\0') {
        while (*at == ' ' || *at == '\t') {
            ++at;
        }
        if (*at == '\0') {
            break;
        }
        if (found >= CUE_MAX_TOKENS) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        tokens[found] = at;
        while (*at != '\0' && *at != ' ' && *at != '\t') {
            ++at;
        }
        if ((size_t)(at - tokens[found]) > CUE_MAX_TOKEN) {
            return PCFX_DISC_REFUSED_TOKEN;
        }
        ++found;
        if (*at != '\0') {
            *at = '\0';
            ++at;
        }
    }
    *count = found;
    return PCFX_DISC_OK;
}

/* A single path component under the cue's directory. Separators, wildcards, a
 * drive colon, a parent component and an absolute prefix are all refused before
 * any path is built. */
static bool bin_token_allowed(const char *name, size_t length)
{
    size_t index;

    if (length == 0U) {
        return false;
    }
    for (index = 0; index < length; ++index) {
        char c = name[index];
        if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' ||
            c == '[' || c == ']') {
            return false;
        }
    }
    return strstr(name, "..") == NULL;
}

static enum pcfx_disc_refusal parse_file(char *tokens[],
                                         size_t count,
                                         struct cue_state *state)
{
    const char *name;
    size_t length;

    if (state->have_file || count != 3U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (strcmp(tokens[2], "BINARY") != 0) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    name = tokens[1];
    length = strlen(name);
    if (length >= 2U && name[0] == '"' && name[length - 1U] == '"') {
        ++name;
        length -= 2U;
    } else if (name[0] == '"' || name[length - 1U] == '"') {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (length > CUE_MAX_TOKEN) {
        return PCFX_DISC_REFUSED_TOKEN;
    }
    if (!bin_token_allowed(name, length)) {
        return PCFX_DISC_REFUSED_PATH;
    }
    memcpy(state->bin_token, name, length);
    state->bin_token[length] = '\0';
    state->have_file = true;
    return PCFX_DISC_OK;
}

static enum pcfx_disc_refusal parse_track(char *tokens[],
                                          size_t count,
                                          struct cue_state *state)
{
    const char *mode;

    if (count != 3U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    ++state->track_count;
    if (state->track_count > 1U) {
        return PCFX_DISC_REFUSED_MULTITRACK;
    }
    if (strcmp(tokens[1], "01") != 0) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    mode = tokens[2];
    if (strcmp(mode, "MODE1/2352") == 0) {
        state->mode = 1U;
    } else if (strcmp(mode, "MODE2/2352") == 0) {
        state->mode = 2U;
    } else if (strstr(mode, "2048") != NULL) {
        return PCFX_DISC_REFUSED_MODE_2048;
    } else if (strstr(mode, "2336") != NULL) {
        return PCFX_DISC_REFUSED_MODE_2336;
    } else if (strstr(mode, "2324") != NULL) {
        return PCFX_DISC_REFUSED_MODE_2324;
    } else if (strncmp(mode, "AUDIO", 5U) == 0) {
        return PCFX_DISC_REFUSED_MODE_AUDIO;
    } else {
        return PCFX_DISC_REFUSED_MODE;
    }
    state->have_track = true;
    return PCFX_DISC_OK;
}

static bool parse_two(const char *text, unsigned *value)
{
    if (text[0] < '0' || text[0] > '9' || text[1] < '0' || text[1] > '9') {
        return false;
    }
    *value = (unsigned)(text[0] - '0') * 10U + (unsigned)(text[1] - '0');
    return true;
}

static enum pcfx_disc_refusal parse_index(char *tokens[],
                                          size_t count,
                                          struct cue_state *state)
{
    const char *msf;
    unsigned minutes;
    unsigned seconds;
    unsigned frames;
    uint64_t sector;

    if (count != 3U || strcmp(tokens[1], "01") != 0 || state->have_index) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    msf = tokens[2];
    if (strlen(msf) != 8U || msf[2] != ':' || msf[5] != ':') {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (!parse_two(msf, &minutes) || !parse_two(msf + 3, &seconds) ||
        !parse_two(msf + 6, &frames)) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (seconds >= 60U || frames >= 75U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    sector = (uint64_t)minutes * 60U * 75U + (uint64_t)seconds * 75U + frames;
    if (sector > UINT32_MAX) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    state->index01_file_sector = (uint32_t)sector;
    state->have_index = true;
    return PCFX_DISC_OK;
}

static enum pcfx_disc_refusal parse_line(char *line, struct cue_state *state)
{
    char *tokens[CUE_MAX_TOKENS];
    size_t count = 0;
    enum pcfx_disc_refusal reason = tokenize(line, tokens, &count);

    if (reason != PCFX_DISC_OK) {
        return reason;
    }
    if (count == 0U) {
        return PCFX_DISC_OK;
    }
    if (strcmp(tokens[0], "FILE") == 0) {
        return parse_file(tokens, count, state);
    }
    if (strcmp(tokens[0], "TRACK") == 0) {
        return parse_track(tokens, count, state);
    }
    if (strcmp(tokens[0], "INDEX") == 0) {
        return parse_index(tokens, count, state);
    }
    return PCFX_DISC_REFUSED_MALFORMED;
}

static enum pcfx_disc_refusal parse_cue(char *text,
                                        size_t length,
                                        struct cue_state *state)
{
    size_t start = 0;

    while (start < length) {
        size_t end = start;
        size_t line_length;
        enum pcfx_disc_refusal reason;

        while (end < length && text[end] != '\n') {
            if (end - start >= CUE_MAX_LINE) {
                return PCFX_DISC_REFUSED_LINE;
            }
            ++end;
        }
        text[end] = '\0';
        line_length = end - start;
        if (line_length > 0U && text[start + line_length - 1U] == '\r') {
            text[start + line_length - 1U] = '\0';
        }
        reason = parse_line(text + start, state);
        if (reason != PCFX_DISC_OK) {
            return reason;
        }
        start = end + 1U;
    }
    return PCFX_DISC_OK;
}

/* Verify the first two logical sectors the way the reference does at admission:
 * the raw mode byte at offset 15 matches the track mode, and a Mode 2 sector is
 * Form 1 (raw offset 18 bit 5 clear). A Mode 1 user byte 2 bit 5 is user data
 * and is never consulted. */
static enum pcfx_disc_refusal admit_sectors(struct pcfx_disc_view *view)
{
    uint64_t logical = (uint64_t)view->sector_count - view->index01_file_sector;
    uint64_t check = logical < 2U ? logical : 2U;
    uint64_t index;

    for (index = 0; index < check; ++index) {
        uint8_t raw[PCFX_DISC_SECTOR_SIZE];
        uint64_t file_sector =
            (uint64_t)view->index01_file_sector + index;
        uint64_t offset = view->image_offset +
                          file_sector * PCFX_DISC_SECTOR_SIZE;

        if (!pread_exact(view->fd, raw, sizeof(raw), offset)) {
            return PCFX_DISC_REFUSED_BIN_UNREADABLE;
        }
        if (raw[15] != view->mode) {
            return PCFX_DISC_REFUSED_MODE_MISMATCH;
        }
        if (view->mode == 2U && (raw[18] & 0x20U) != 0U) {
            return PCFX_DISC_REFUSED_FORM2;
        }
    }
    return PCFX_DISC_OK;
}

/* Resolve the .bin as one component under the cue's own directory. A final
 * symlink or any non-regular file is refused before it is opened; the open and
 * fstat then confirm what was actually opened. */
static enum pcfx_disc_refusal open_bin(const char *cue_path,
                                       const struct cue_state *state,
                                       struct pcfx_disc_view *view)
{
    char path[CUE_PATH_SIZE];
    const char *slash = strrchr(cue_path, '/');
    struct stat info;
    enum pcfx_disc_refusal reason;
    int printed;
    int flags = OVADRIVE_OPEN_READ;
    int fd;
    uint64_t size;
    uint64_t sectors;

    if (slash == NULL) {
        printed = snprintf(path, sizeof(path), "./%s", state->bin_token);
    } else {
        size_t directory_length = (size_t)(slash - cue_path);
        if (directory_length == 0U) {
            directory_length = 1U;
        }
        printed = snprintf(path, sizeof(path), "%.*s%s%s",
                           (int)directory_length, cue_path,
                           (directory_length == 1U && cue_path[0] == '/')
                               ? ""
                               : "/",
                           state->bin_token);
    }
    if (printed < 0 || (size_t)printed >= sizeof(path)) {
        return PCFX_DISC_REFUSED_PATH;
    }
    if (ovadrive_path_is_link(path)) {
        return PCFX_DISC_REFUSED_SYMLINK;
    }
    if (stat(path, &info) != 0) {
        return errno == ENOENT ? PCFX_DISC_REFUSED_BIN_MISSING
                               : PCFX_DISC_REFUSED_BIN_UNREADABLE;
    }
    if (!S_ISREG(info.st_mode)) {
        return PCFX_DISC_REFUSED_BIN_NOT_REGULAR;
    }
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    fd = open(path, flags);
    if (fd < 0) {
        return PCFX_DISC_REFUSED_BIN_UNREADABLE;
    }
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode)) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_BIN_NOT_REGULAR;
    }
    if (info.st_size <= 0) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_EMPTY;
    }
    size = (uint64_t)info.st_size;
    if (size % PCFX_DISC_SECTOR_SIZE != 0U) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_NOT_2352;
    }
    sectors = size / PCFX_DISC_SECTOR_SIZE;
    if (sectors > UINT32_MAX) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_OVERSIZED;
    }
    if ((uint64_t)state->index01_file_sector >= sectors) {
        (void)close(fd);
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    view->fd = fd;
    view->image_size = size;
    view->image_offset = 0;
    view->sector_count = (uint32_t)sectors;
    view->index01_file_sector = state->index01_file_sector;
    view->mode = state->mode;
    view->present = true;
    reason = admit_sectors(view);
    if (reason != PCFX_DISC_OK) {
        (void)close(fd);
        view->fd = -1;
        view->present = false;
        return reason;
    }
    return PCFX_DISC_OK;
}

bool pcfx_disc_open_cue(const char *cue_path,
                        struct pcfx_disc_view *view,
                        enum pcfx_disc_refusal *reason)
{
    enum pcfx_disc_refusal local_reason;
    struct cue_state state;
    char *text;
    size_t length = 0;
    enum pcfx_disc_refusal result;

    if (reason == NULL) {
        reason = &local_reason;
    }
    *reason = PCFX_DISC_OK;
    if (view == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    view->fd = -1;
    view->image_size = 0;
    view->image_offset = 0;
    view->sector_count = 0;
    view->index01_file_sector = 0;
    view->mode = 0;
    view->present = false;
    if (cue_path == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    memset(&state, 0, sizeof(state));
    text = malloc(CUE_MAX_SIZE + 1U);
    if (text == NULL) {
        *reason = PCFX_DISC_REFUSED_UNREADABLE;
        return false;
    }
    result = read_cue(cue_path, text, &length);
    if (result == PCFX_DISC_OK) {
        result = parse_cue(text, length, &state);
    }
    free(text);
    if (result == PCFX_DISC_OK && (!state.have_file || !state.have_track)) {
        result = PCFX_DISC_REFUSED_MALFORMED;
    }
    if (result == PCFX_DISC_OK && !state.have_index) {
        result = PCFX_DISC_REFUSED_NO_INDEX;
    }
    if (result == PCFX_DISC_OK) {
        result = open_bin(cue_path, &state, view);
    }
    if (result != PCFX_DISC_OK) {
        if (view->fd >= 0) {
            (void)close(view->fd);
            view->fd = -1;
        }
        view->present = false;
        *reason = result;
        return false;
    }
    *reason = PCFX_DISC_OK;
    return true;
}

bool pcfx_disc_read_logical_sector(const struct pcfx_disc_view *view,
                                   uint32_t lba,
                                   uint8_t out[PCFX_DISC_USER_SIZE])
{
    uint8_t raw[PCFX_DISC_SECTOR_SIZE];
    uint64_t file_sector;
    uint64_t offset;
    uint64_t image_end;
    size_t user_offset = 16U;

    if (view == NULL || out == NULL || !view->present || view->fd < 0) {
        return false;
    }
    if (view->image_size < PCFX_DISC_SECTOR_SIZE ||
        view->image_offset > UINT64_MAX - view->image_size) {
        return false;
    }
    /* The image may sit at a non-zero offset (the OVABOOT1 container puts it
     * after the header and the loader ROM), so the end bound includes it. */
    image_end = view->image_offset + view->image_size;
    file_sector = (uint64_t)view->index01_file_sector + (uint64_t)lba;
    if (file_sector >
        (view->image_size - PCFX_DISC_SECTOR_SIZE) / PCFX_DISC_SECTOR_SIZE) {
        return false;
    }
    offset = view->image_offset + file_sector * PCFX_DISC_SECTOR_SIZE;
    if (offset > image_end - PCFX_DISC_SECTOR_SIZE) {
        return false;
    }
    if (!pread_exact(view->fd, raw, sizeof(raw), offset)) {
        return false;
    }
    if (raw[15] != view->mode) {
        return false;
    }
    if (view->mode == 2U) {
        if ((raw[18] & 0x20U) != 0U) {
            return false;
        }
        user_offset = 24U;
    }
    memcpy(out, raw + user_offset, PCFX_DISC_USER_SIZE);
    return true;
}
