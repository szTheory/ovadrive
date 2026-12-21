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
 * bytes and a token at most 256 bytes. A cue names at most thirty-two files
 * and at most thirty-two tracks, each track numbered from one without a gap. */
#define CUE_MAX_SIZE 65536U
#define CUE_MAX_LINE 512U
#define CUE_MAX_TOKEN 256U
#define CUE_MAX_TOKENS 8U
#define CUE_MAX_TRACKS 32U
/* A FILE is admitted only when a track references it, and every track names
 * exactly one FILE, so the number of FILEs can never exceed the track bound.
 * A real multi-track cue may carry one FILE per track. */
#define CUE_MAX_FILES CUE_MAX_TRACKS
#define CUE_PATH_SIZE 4096U

/* One FILE entry: the path component and the sector count the host resolved
 * from a stat. Only the selected track's file is opened for reading; every
 * other file is stat-only. */
struct cue_file {
    char token[CUE_MAX_TOKEN + 1U];
    uint32_t sectors;
};

/* One TRACK entry. A track belongs to the most recent FILE. The derived fields
 * are filled once every file's sector count is known. */
struct cue_track {
    unsigned number;
    uint8_t mode; /* 1 or 2 for a data track, 0 for audio */
    bool is_data;
    unsigned file_index;
    bool have_index00;
    uint32_t index00_file_sector;
    bool have_index01;
    uint32_t index01_file_sector;
    bool have_pregap;
    uint32_t pregap_sectors;
    bool have_postgap;
    uint32_t postgap_sectors;
    uint32_t pregap;
    uint32_t postgap;
    uint32_t user_sectors;
    uint64_t start_lba;
};

struct cue_state {
    struct cue_file files[CUE_MAX_FILES];
    unsigned file_count;
    struct cue_track tracks[CUE_MAX_TRACKS];
    unsigned track_count;
    unsigned current_file;
    bool have_file;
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
    case PCFX_DISC_REFUSED_UNKNOWN_DIRECTIVE: return "disc-unknown-directive";
    case PCFX_DISC_REFUSED_READ_BELOW_TRACK: return "disc-read-below-track";
    case PCFX_DISC_REFUSED_READ_PAST_TRACK: return "disc-read-past-track";
    case PCFX_DISC_REFUSED_SYNC_MISMATCH: return "disc-sync-mismatch";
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

/* A case-insensitive ASCII prefix comparison, so a metadata keyword matches
 * without the POSIX strncasecmp and stays portable to the Windows build. */
static bool prefix_equals_ci(const char *text, const char *word, size_t length)
{
    size_t index;

    for (index = 0; index < length; ++index) {
        char left = text[index];
        char right = word[index];
        if (left >= 'A' && left <= 'Z') {
            left = (char)(left - 'A' + 'a');
        }
        if (right >= 'A' && right <= 'Z') {
            right = (char)(right - 'A' + 'a');
        }
        if (left != right) {
            return false;
        }
    }
    return true;
}

static size_t first_word_length(const char *line)
{
    size_t length = 0;

    while (line[length] != '\0' && line[length] != ' ' &&
           line[length] != '\t') {
        ++length;
    }
    return length;
}

/* The metadata allowlist, matched on the first word by prefix and
 * case-insensitively. Leading whitespace is skipped, as the other directives
 * tolerate it. The rest of a metadata line is ignored without being
 * tokenized. */
static bool is_metadata_line(const char *line)
{
    static const char *const directives[] = {
        "CATALOG", "REM", "TITLE", "PERFORMER",
        "SONGWRITER", "ISRC", "CDTEXTFILE", "FLAGS"
    };
    const char *at = line;
    size_t length;
    size_t index;

    while (*at == ' ' || *at == '\t') {
        ++at;
    }
    length = first_word_length(at);
    if (length == 0U) {
        return false;
    }
    for (index = 0; index < sizeof(directives) / sizeof(directives[0]);
         ++index) {
        size_t directive_length = strlen(directives[index]);
        if (length >= directive_length &&
            prefix_equals_ci(at, directives[index], directive_length)) {
            return true;
        }
    }
    return false;
}

/* A quote-aware scanner: a double-quoted token is one token and may contain
 * spaces. An unterminated quote, or text directly after a closing quote, is
 * malformed. The 256-byte token bound still applies. */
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
        if (*at == '"') {
            char *start = at + 1;
            at = start;
            while (*at != '\0' && *at != '"') {
                ++at;
            }
            if (*at != '"') {
                return PCFX_DISC_REFUSED_MALFORMED;
            }
            *at = '\0';
            tokens[found] = start;
            ++at;
            if (*at != '\0' && *at != ' ' && *at != '\t') {
                return PCFX_DISC_REFUSED_MALFORMED;
            }
            if ((size_t)(at - 1 - start) > CUE_MAX_TOKEN) {
                return PCFX_DISC_REFUSED_TOKEN;
            }
        } else {
            tokens[found] = at;
            while (*at != '\0' && *at != ' ' && *at != '\t') {
                ++at;
            }
            if ((size_t)(at - tokens[found]) > CUE_MAX_TOKEN) {
                return PCFX_DISC_REFUSED_TOKEN;
            }
            if (*at != '\0') {
                *at = '\0';
                ++at;
            }
        }
        ++found;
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
    struct cue_file *file;

    if (count != 3U || strcmp(tokens[2], "BINARY") != 0) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (state->file_count >= CUE_MAX_FILES) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    name = tokens[1];
    length = strlen(name);
    if (length > CUE_MAX_TOKEN) {
        return PCFX_DISC_REFUSED_TOKEN;
    }
    if (!bin_token_allowed(name, length)) {
        return PCFX_DISC_REFUSED_PATH;
    }
    file = &state->files[state->file_count];
    memcpy(file->token, name, length);
    file->token[length] = '\0';
    file->sectors = 0;
    state->current_file = state->file_count;
    ++state->file_count;
    state->have_file = true;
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

static enum pcfx_disc_refusal parse_track(char *tokens[],
                                          size_t count,
                                          struct cue_state *state)
{
    const char *mode;
    unsigned number;
    struct cue_track *track;

    if (count != 3U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (!state->have_file || state->track_count >= CUE_MAX_TRACKS) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (!parse_two(tokens[1], &number) ||
        number != state->track_count + 1U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    track = &state->tracks[state->track_count];
    memset(track, 0, sizeof(*track));
    track->number = number;
    track->file_index = state->current_file;
    mode = tokens[2];
    if (strcmp(mode, "MODE1/2352") == 0) {
        track->mode = 1U;
        track->is_data = true;
    } else if (strcmp(mode, "MODE2/2352") == 0) {
        track->mode = 2U;
        track->is_data = true;
    } else if (strcmp(mode, "AUDIO") == 0) {
        track->mode = 0U;
        track->is_data = false;
    } else if (strstr(mode, "2048") != NULL) {
        return PCFX_DISC_REFUSED_MODE_2048;
    } else if (strstr(mode, "2336") != NULL) {
        return PCFX_DISC_REFUSED_MODE_2336;
    } else if (strstr(mode, "2324") != NULL) {
        return PCFX_DISC_REFUSED_MODE_2324;
    } else {
        return PCFX_DISC_REFUSED_MODE;
    }
    ++state->track_count;
    return PCFX_DISC_OK;
}

/* Parse one mm:ss:ff field into a file sector, with two-digit fields, a second
 * below 60, a frame below 75 and a checked uint64_t sum. */
static enum pcfx_disc_refusal parse_msf(const char *msf, uint32_t *sector)
{
    unsigned minutes;
    unsigned seconds;
    unsigned frames;
    uint64_t value;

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
    value = (uint64_t)minutes * 60U * 75U + (uint64_t)seconds * 75U + frames;
    if (value > UINT32_MAX) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    *sector = (uint32_t)value;
    return PCFX_DISC_OK;
}

static enum pcfx_disc_refusal parse_index(char *tokens[],
                                          size_t count,
                                          struct cue_state *state)
{
    unsigned index;
    struct cue_track *track;
    uint32_t sector;
    enum pcfx_disc_refusal reason;

    if (count != 3U || state->track_count == 0U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    if (!parse_two(tokens[1], &index)) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    reason = parse_msf(tokens[2], &sector);
    if (reason != PCFX_DISC_OK) {
        return reason;
    }
    track = &state->tracks[state->track_count - 1U];
    if (index == 0U) {
        if (track->have_index00 || track->have_index01) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        track->index00_file_sector = sector;
        track->have_index00 = true;
    } else if (index == 1U) {
        if (track->have_index01) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        track->index01_file_sector = sector;
        track->have_index01 = true;
    }
    /* INDEX 02 and higher are accepted and ignored for mapping. */
    return PCFX_DISC_OK;
}

/* PREGAP and POSTGAP take one mm:ss:ff field and belong to the most recent
 * track. A duplicate of either, or a PREGAP on a track that also carries an
 * in-file INDEX 00, is malformed. */
static enum pcfx_disc_refusal parse_gap(char *tokens[],
                                        size_t count,
                                        struct cue_state *state,
                                        bool post)
{
    uint32_t sectors;
    struct cue_track *track;
    enum pcfx_disc_refusal reason;

    if (count != 2U || state->track_count == 0U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    reason = parse_msf(tokens[1], &sectors);
    if (reason != PCFX_DISC_OK) {
        return reason;
    }
    track = &state->tracks[state->track_count - 1U];
    if (post) {
        if (track->have_postgap) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        track->postgap_sectors = sectors;
        track->have_postgap = true;
    } else {
        if (track->have_pregap) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        track->pregap_sectors = sectors;
        track->have_pregap = true;
    }
    return PCFX_DISC_OK;
}

static enum pcfx_disc_refusal parse_line(char *line, struct cue_state *state)
{
    char *tokens[CUE_MAX_TOKENS];
    size_t count = 0;
    enum pcfx_disc_refusal reason;

    if (is_metadata_line(line)) {
        return PCFX_DISC_OK;
    }
    reason = tokenize(line, tokens, &count);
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
    if (strcmp(tokens[0], "PREGAP") == 0) {
        return parse_gap(tokens, count, state, false);
    }
    if (strcmp(tokens[0], "POSTGAP") == 0) {
        return parse_gap(tokens, count, state, true);
    }
    return PCFX_DISC_REFUSED_UNKNOWN_DIRECTIVE;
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

/* Every file owns at least one track, every track has an INDEX 01, and an
 * in-file INDEX 00 cannot follow its INDEX 01. */
static enum pcfx_disc_refusal validate_cue(const struct cue_state *state)
{
    unsigned file_index;
    unsigned track_index;

    if (!state->have_file || state->track_count == 0U) {
        return PCFX_DISC_REFUSED_MALFORMED;
    }
    for (file_index = 0; file_index < state->file_count; ++file_index) {
        bool used = false;
        for (track_index = 0; track_index < state->track_count;
             ++track_index) {
            if (state->tracks[track_index].file_index == file_index) {
                used = true;
            }
        }
        if (!used) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
    }
    for (track_index = 0; track_index < state->track_count; ++track_index) {
        const struct cue_track *track = &state->tracks[track_index];
        if (!track->have_index01) {
            return PCFX_DISC_REFUSED_NO_INDEX;
        }
        if (track->have_index00 &&
            track->index00_file_sector > track->index01_file_sector) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
    }
    return PCFX_DISC_OK;
}

/* The first data track by track number, or -1 when the cue is audio-only. */
static int select_data_track(const struct cue_state *state)
{
    unsigned track_index;

    for (track_index = 0; track_index < state->track_count; ++track_index) {
        if (state->tracks[track_index].is_data) {
            return (int)track_index;
        }
    }
    return -1;
}

/* The last path separator in the cue path. Under Windows both '/' and '\' are
 * separators; on POSIX a '\' is an ordinary filename character. */
static const char *last_path_separator(const char *path)
{
    const char *slash = strrchr(path, '/');

#ifdef _WIN32
    const char *backslash = strrchr(path, '\\');
    if (backslash != NULL && (slash == NULL || backslash > slash)) {
        slash = backslash;
    }
#endif
    return slash;
}

/* Resolve a FILE token as one component under the cue's own directory. */
static enum pcfx_disc_refusal resolve_file_path(const char *cue_path,
                                                const char *token,
                                                char *path,
                                                size_t size)
{
    const char *slash = last_path_separator(cue_path);
    int printed;

    if (slash == NULL) {
        printed = snprintf(path, size, "./%s", token);
    } else {
        size_t directory_length = (size_t)(slash - cue_path);
        if (directory_length == 0U) {
            directory_length = 1U;
        }
        printed = snprintf(path, size, "%.*s%s%s",
                           (int)directory_length, cue_path,
                           (directory_length == 1U && cue_path[0] == '/')
                               ? ""
                               : "/",
                           token);
    }
    if (printed < 0 || (size_t)printed >= size) {
        return PCFX_DISC_REFUSED_PATH;
    }
    return PCFX_DISC_OK;
}

/* Stat-only admission for a file the cue references but the read path never
 * opens: a final symlink, a missing or unreadable path, a non-regular file, an
 * empty file and a non-2352 length are all refused. */
static enum pcfx_disc_refusal stat_file(const char *cue_path,
                                        struct cue_file *file)
{
    char path[CUE_PATH_SIZE];
    struct stat info;
    enum pcfx_disc_refusal reason;
    uint64_t size;
    uint64_t sectors;

    reason = resolve_file_path(cue_path, file->token, path, sizeof(path));
    if (reason != PCFX_DISC_OK) {
        return reason;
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
    if (info.st_size <= 0) {
        return PCFX_DISC_REFUSED_EMPTY;
    }
    size = (uint64_t)info.st_size;
    if (size % PCFX_DISC_SECTOR_SIZE != 0U) {
        return PCFX_DISC_REFUSED_NOT_2352;
    }
    sectors = size / PCFX_DISC_SECTOR_SIZE;
    if (sectors > UINT32_MAX) {
        return PCFX_DISC_REFUSED_OVERSIZED;
    }
    file->sectors = (uint32_t)sectors;
    return PCFX_DISC_OK;
}

/* Derive each track's user-sector count, pregap, postgap and absolute start.
 * The end of a track is the next track's INDEX 00 or INDEX 01 in the same
 * file, or the file's sector count. Track 1 starts at 0 with its pregap before
 * LBA 0; a later track starts after the previous track's user sectors, its
 * postgap and this track's own pregap. Every sum is checked in uint64_t. */
static enum pcfx_disc_refusal map_tracks(struct cue_state *state)
{
    unsigned track_index;

    for (track_index = 0; track_index < state->track_count; ++track_index) {
        struct cue_track *track = &state->tracks[track_index];
        const struct cue_file *file = &state->files[track->file_index];
        uint64_t end = 0;
        uint64_t user;
        bool found = false;
        unsigned later;

        if (track->index01_file_sector >= file->sectors) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        if (track->have_index00 &&
            track->index00_file_sector >= file->sectors) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        for (later = track_index + 1U; later < state->track_count; ++later) {
            if (state->tracks[later].file_index == track->file_index) {
                end = state->tracks[later].have_index00
                          ? state->tracks[later].index00_file_sector
                          : state->tracks[later].index01_file_sector;
                found = true;
                break;
            }
        }
        if (!found) {
            end = file->sectors;
        }
        if (end < track->index01_file_sector) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        user = end - track->index01_file_sector;
        if (user > UINT32_MAX) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
        track->user_sectors = (uint32_t)user;
        if (track->have_index00) {
            if (track->have_pregap) {
                return PCFX_DISC_REFUSED_MALFORMED;
            }
            track->pregap =
                track->index01_file_sector - track->index00_file_sector;
        } else if (track->have_pregap) {
            track->pregap = track->pregap_sectors;
        } else {
            track->pregap = 0U;
        }
        track->postgap = track->have_postgap ? track->postgap_sectors : 0U;
        if (track_index == 0U) {
            track->start_lba = 0U;
        } else {
            const struct cue_track *previous = &state->tracks[track_index - 1U];
            uint64_t start = previous->start_lba +
                             (uint64_t)previous->user_sectors +
                             (uint64_t)previous->postgap +
                             (uint64_t)track->pregap;
            if (start > UINT32_MAX) {
                return PCFX_DISC_REFUSED_MALFORMED;
            }
            track->start_lba = start;
        }
        /* The absolute LBA space is 32-bit: a track whose end passes
         * UINT32_MAX has no representable leadout, so the cue is refused. */
        if (track->start_lba + (uint64_t)track->user_sectors > UINT32_MAX) {
            return PCFX_DISC_REFUSED_MALFORMED;
        }
    }
    return PCFX_DISC_OK;
}

/* The 12-byte raw sync pattern every Mode 1 and Mode 2 Form 1 sector carries
 * at raw offset 0. Admission and every read compare it before serving user
 * bytes, so a shifted or corrupted sector is refused rather than mapped. */
static const uint8_t disc_sync[12] = {
    0x00U, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU,
    0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0x00U
};

static bool disc_sync_matches(const uint8_t raw[PCFX_DISC_SECTOR_SIZE])
{
    return memcmp(raw, disc_sync, sizeof(disc_sync)) == 0;
}

/* Verify the first two logical sectors the way the reference does at admission:
 * the raw sync pattern, the raw mode byte at offset 15 matching the track mode,
 * and a Mode 2 sector is Form 1 (raw offset 18 bit 5 clear). A Mode 1 user byte
 * 2 bit 5 is user data and is never consulted. */
static enum pcfx_disc_refusal admit_sectors(struct pcfx_disc_view *view)
{
    uint64_t check = view->track_user_sectors < 2U
                         ? (uint64_t)view->track_user_sectors
                         : 2U;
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
        if (!disc_sync_matches(raw)) {
            return PCFX_DISC_REFUSED_SYNC_MISMATCH;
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

/* Open the selected track's file once and fill the view. Every other file was
 * stat-only. */
static enum pcfx_disc_refusal open_selected(const char *cue_path,
                                            const struct cue_state *state,
                                            unsigned selected,
                                            struct pcfx_disc_view *view)
{
    const struct cue_track *track = &state->tracks[selected];
    char path[CUE_PATH_SIZE];
    struct stat info;
    enum pcfx_disc_refusal reason;
    int flags = OVADRIVE_OPEN_READ;
    int fd;
    uint64_t size;
    uint64_t sectors;

    reason = resolve_file_path(cue_path,
                               state->files[track->file_index].token,
                               path, sizeof(path));
    if (reason != PCFX_DISC_OK) {
        return reason;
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
    view->fd = fd;
    view->image_size = size;
    view->image_offset = 0;
    view->sector_count = (uint32_t)sectors;
    view->index01_file_sector = track->index01_file_sector;
    view->track_start_lba = (uint32_t)track->start_lba;
    view->track_user_sectors = track->user_sectors;
    view->mode = track->mode;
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
    int selected = -1;
    unsigned file_index;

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
    view->track_start_lba = 0;
    view->track_user_sectors = 0;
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
    if (result == PCFX_DISC_OK) {
        result = validate_cue(&state);
    }
    if (result == PCFX_DISC_OK) {
        selected = select_data_track(&state);
        if (selected < 0) {
            result = PCFX_DISC_REFUSED_MODE_AUDIO;
        }
    }
    if (result == PCFX_DISC_OK) {
        for (file_index = 0; file_index < state.file_count; ++file_index) {
            result = stat_file(cue_path, &state.files[file_index]);
            if (result != PCFX_DISC_OK) {
                break;
            }
        }
    }
    if (result == PCFX_DISC_OK) {
        result = map_tracks(&state);
    }
    if (result == PCFX_DISC_OK &&
        state.tracks[selected].user_sectors == 0U) {
        result = PCFX_DISC_REFUSED_MALFORMED;
    }
    if (result == PCFX_DISC_OK) {
        result = open_selected(cue_path, &state, (unsigned)selected, view);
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

bool pcfx_disc_read_logical_sector_checked(const struct pcfx_disc_view *view,
                                           uint32_t lba,
                                           uint8_t out[PCFX_DISC_USER_SIZE],
                                           enum pcfx_disc_refusal *reason)
{
    enum pcfx_disc_refusal local_reason = PCFX_DISC_OK;
    uint8_t raw[PCFX_DISC_SECTOR_SIZE];
    uint64_t file_sector;
    uint64_t offset;
    uint64_t image_end;
    uint32_t within;
    size_t user_offset = 16U;

    if (reason == NULL) {
        reason = &local_reason;
    }
    *reason = PCFX_DISC_OK;
    if (view == NULL || out == NULL) {
        *reason = PCFX_DISC_REFUSED_NULL;
        return false;
    }
    if (!view->present || view->fd < 0) {
        *reason = PCFX_DISC_REFUSED_MISSING;
        return false;
    }
    /* The absolute data-track coordinate: a read below the track's start or at
     * or past its user-sector count serves no bytes, so no pregap, postgap,
     * neighbouring audio or later data track is ever reachable. */
    if (lba < view->track_start_lba) {
        *reason = PCFX_DISC_REFUSED_READ_BELOW_TRACK;
        return false;
    }
    within = lba - view->track_start_lba;
    if (within >= view->track_user_sectors) {
        *reason = PCFX_DISC_REFUSED_READ_PAST_TRACK;
        return false;
    }
    file_sector = (uint64_t)view->index01_file_sector + (uint64_t)within;
    /* The image may sit at a non-zero offset (the OVABOOT1 container puts it
     * after the header and the loader ROM), so the end bound includes it. A
     * file sector past the image is the same past-track refusal. */
    if (view->image_size < PCFX_DISC_SECTOR_SIZE ||
        view->image_offset > UINT64_MAX - view->image_size ||
        file_sector >
            (view->image_size - PCFX_DISC_SECTOR_SIZE) /
                PCFX_DISC_SECTOR_SIZE) {
        *reason = PCFX_DISC_REFUSED_READ_PAST_TRACK;
        return false;
    }
    image_end = view->image_offset + view->image_size;
    offset = view->image_offset + file_sector * PCFX_DISC_SECTOR_SIZE;
    if (offset > image_end - PCFX_DISC_SECTOR_SIZE) {
        *reason = PCFX_DISC_REFUSED_READ_PAST_TRACK;
        return false;
    }
    if (!pread_exact(view->fd, raw, sizeof(raw), offset)) {
        *reason = PCFX_DISC_REFUSED_BIN_UNREADABLE;
        return false;
    }
    if (!disc_sync_matches(raw)) {
        *reason = PCFX_DISC_REFUSED_SYNC_MISMATCH;
        return false;
    }
    if (raw[15] != view->mode) {
        *reason = PCFX_DISC_REFUSED_MODE_MISMATCH;
        return false;
    }
    if (view->mode == 2U) {
        if ((raw[18] & 0x20U) != 0U) {
            *reason = PCFX_DISC_REFUSED_FORM2;
            return false;
        }
        user_offset = 24U;
    }
    memcpy(out, raw + user_offset, PCFX_DISC_USER_SIZE);
    return true;
}

bool pcfx_disc_read_logical_sector(const struct pcfx_disc_view *view,
                                   uint32_t lba,
                                   uint8_t out[PCFX_DISC_USER_SIZE])
{
    return pcfx_disc_read_logical_sector_checked(view, lba, out, NULL);
}
