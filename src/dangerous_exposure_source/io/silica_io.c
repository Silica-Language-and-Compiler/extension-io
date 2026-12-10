/*
   Copyright 2026 extension-io contributors

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
*/

/* The C wrapper of extension-io.

     silica_io_op(op, a, b, text_ptr, text_len)   runs one operation and keeps its answer
     silica_io_take(id)                           returns the answer as a string

   LINKING THIS FILE MOVES STANDARD INPUT. Before main, a constructor moves descriptor 0 to a
   descriptor of its own, and puts /dev/null in its place: Silica's wait_for_exit reads
   descriptor 0, and would take the program's data. See move_input.

   The operations (a and b are numbers; text is a path or bytes):

     1 stdin      value: the descriptor of the real standard input (EBADF when it was closed)
                  payload: its description
     2 open       opens the file text for reading. value: its descriptor. payload: its
                  description, then, when b > 0 and it is a regular file, one field of what a
                  first read of at most b bytes gives. The names of standard input (/dev/stdin
                  and so on) open the real one.
     3 read       one read of descriptor a, of at most b bytes. value: the number of bytes, 0 at
                  the end. payload: one field, the bytes
     4 write      writes all of text to descriptor a. value: the number of bytes
     5 copy       copies descriptor a to descriptor b until its end. value: the number of bytes;
                  on an error, 1 when reading failed and 2 when writing did
     6 close      closes descriptor a
     7 describe   payload: the description of descriptor a
     8 ask        writes text to standard error, then reads one line of the real standard input,
                  byte by byte so that nothing after it is taken. value: 1, or 0 at the end of
                  input. payload: one field, the line without its newline

   A description is seven fields: kind (f d l p s c b u, as in extension-path), device, inode,
   size, position ("-1" when it has none), "1" if writes go to the end (O_APPEND) else "0", and
   "1" if it is a terminal else "0".

   THE REPLY is a run of fields, each <decimal length>:<bytes>: a header of seven, id, op, tag
   (0 ok, 1 error), value, error_code, error_name, error_text; then the payload. The answer is
   kept per thread; an FFI worker actor runs on a thread of its own. */

#define _GNU_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>

/* Wrapper error codes, beside errno values (which are all positive and small). */
#define SILICA_IO_EBADOP 100001    /* an op number this wrapper does not know */
#define SILICA_IO_ENUL 100002      /* the path holds a NUL byte */

#define CHUNK 65536                /* what copy reads at a time */
#define MAX_READ 1048576           /* the most one read gives */
#define MAX_LINE 65536             /* the most of a line that ask keeps */
#define HEAD 32                    /* room for a field's "<length>:" */

typedef struct silica_io_tagged {
    int64_t tag;
    int64_t value;
    int64_t error_code;
} silica_io_tagged;

typedef struct silica_io_bytes {
    int64_t tag;
    const uint8_t *text_ptr;
    uint64_t text_len;
    int64_t error_code;
} silica_io_bytes;

/* ---- standard input ---- */

static int input = -1;

__attribute__((constructor)) static void move_input(void) {
    int null;
    input = fcntl(0, F_DUPFD_CLOEXEC, 3);
    null = open("/dev/null", O_RDONLY);
    if (null > 0) {
        dup2(null, 0);
        close(null);
    }
}

static int names_input(const char *path) {
    return strcmp(path, "/dev/stdin") == 0 || strcmp(path, "/dev/fd/0") == 0
        || strcmp(path, "/proc/self/fd/0") == 0;
}

/* ---- the answer ---- */

static __thread char *answer = 0;
static __thread size_t answer_len = 0;
static __thread size_t answer_cap = 0;
static __thread int64_t last_op = 0, last_tag = 0, last_value = 0, last_error = 0;

static int room(size_t n) {
    char *grown;
    if (n <= answer_cap - answer_len) return 1;
    grown = (char *)realloc(answer, answer_len + n);
    if (grown == 0) return 0;
    answer = grown;
    answer_cap = answer_len + n;
    return 1;
}

static void ok(int64_t value) {
    last_tag = 0;
    last_value = value;
    last_error = 0;
}

static void fail(int64_t code) {
    answer_len = 0;
    last_tag = 1;
    last_value = 0;
    last_error = code;
}

static void field_int(int64_t v) {
    char text[32];
    int n = snprintf(text, sizeof text, "%lld", (long long)v);
    if (!room(HEAD + sizeof text)) return;
    answer_len += (size_t)snprintf(answer + answer_len, HEAD + sizeof text, "%d:%s", n, text);
}

/* Puts "<n>:" before the n bytes that were left HEAD bytes past the answer's end. */
static void frame(size_t n) {
    char head[HEAD];
    size_t h = (size_t)snprintf(head, sizeof head, "%zu:", n);
    memcpy(answer + answer_len, head, h);
    memmove(answer + answer_len + h, answer + answer_len + HEAD, n);
    answer_len += h + n;
}

/* ---- the operations ---- */

static ssize_t read_some(int fd, char *to, size_t most) {
    ssize_t n;
    do n = read(fd, to, most); while (n < 0 && errno == EINTR);
    return n;
}

static int write_all(int fd, const char *p, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w >= 0) { p += w; n -= (size_t)w; }
        else if (errno != EINTR) return -1;
    }
    return 0;
}

/* One read, as a field. The number of bytes, or -1 (and the failure is recorded). */
static ssize_t read_field(int fd, int64_t most) {
    ssize_t n;
    if (most <= 0) { fail(EINVAL); return -1; }
    if (most > MAX_READ) most = MAX_READ;
    if (!room(HEAD + (size_t)most)) { fail(ENOMEM); return -1; }
    n = read_some(fd, answer + answer_len + HEAD, (size_t)most);
    if (n < 0) { fail(errno); return -1; }
    frame((size_t)n);
    return n;
}

static void do_describe(int fd, int64_t value, int64_t ahead) {
    struct stat st;
    const char *kind = "u";
    int flags;
    if (fstat(fd, &st) != 0) { fail(errno); return; }
    if (S_ISREG(st.st_mode)) kind = "f";
    else if (S_ISDIR(st.st_mode)) kind = "d";
    else if (S_ISFIFO(st.st_mode)) kind = "p";
    else if (S_ISSOCK(st.st_mode)) kind = "s";
    else if (S_ISCHR(st.st_mode)) kind = "c";
    else if (S_ISBLK(st.st_mode)) kind = "b";
    flags = fcntl(fd, F_GETFL);
    if (!room(HEAD)) { fail(ENOMEM); return; }
    answer_len += (size_t)snprintf(answer + answer_len, HEAD, "1:%s", kind);
    field_int((int64_t)st.st_dev);
    field_int((int64_t)st.st_ino);
    field_int((int64_t)st.st_size);
    /* A position only of what can be read again from it: macOS gives a terminal one too. */
    field_int(S_ISREG(st.st_mode) || S_ISBLK(st.st_mode) ? (int64_t)lseek(fd, 0, SEEK_CUR) : -1);
    field_int(flags >= 0 && (flags & O_APPEND) ? 1 : 0);
    field_int(isatty(fd) ? 1 : 0);
    ok(value);
    if (ahead > 0 && S_ISREG(st.st_mode)) read_field(fd, ahead);
}

static void do_stdin(void) {
    if (input < 0) fail(EBADF);
    else do_describe(input, input, 0);
}

static void do_open(const char *path, int64_t ahead) {
    int fd;
    errno = EBADF;
    if (!names_input(path)) fd = open(path, O_RDONLY | O_NOCTTY | O_CLOEXEC);
    else fd = input < 0 ? -1 : fcntl(input, F_DUPFD_CLOEXEC, 3);
    if (fd < 0) { fail(errno); return; }
    do_describe(fd, fd, ahead);
    if (last_tag != 0) close(fd);
}

static void do_copy(int from, int to) {
    static __thread char bytes[CHUNK];
    int64_t total = 0;
    for (;;) {
        ssize_t n = read_some(from, bytes, CHUNK);
        if (n < 0) { fail(errno); last_value = 1; return; }
        if (n == 0) { ok(total); return; }
        if (write_all(to, bytes, (size_t)n) != 0) { fail(errno); last_value = 2; return; }
        total += n;
    }
}

static void do_close(int fd) {
    if (close(fd) != 0) { fail(errno); return; }
    if (fd == input) input = -1;
    ok(0);
}

static void do_ask(const char *text, size_t n) {
    size_t count = 0;
    int some = 0;
    char c;
    write_all(2, text, n);
    if (input < 0) { fail(EBADF); return; }
    if (!room(HEAD + MAX_LINE)) { fail(ENOMEM); return; }
    for (;;) {
        ssize_t r = read_some(input, &c, 1);
        if (r < 0) { fail(errno); return; }
        if (r == 0) break;
        some = 1;
        if (c == '\n') break;
        if (count < MAX_LINE) answer[answer_len + HEAD + count++] = c;
    }
    frame(count);
    ok(some);
}

silica_io_tagged silica_io_op(int64_t op, int64_t a, int64_t b,
                              const uint8_t *text_ptr, uint64_t text_len) {
    silica_io_tagged r = { 0, 0, 0 };
    const char *text = (const char *)text_ptr;
    size_t n = (size_t)text_len;
    answer_len = 0;
    last_op = op;
    ok(0);
    switch (op) {
    case 1: do_stdin(); break;
    case 2: {
        /* The path arrives as bytes with a length; open wants a trailing NUL. */
        char *path = (char *)malloc(n + 1);
        if (path == 0) { fail(ENOMEM); break; }
        if (n > 0) memcpy(path, text, n);
        path[n] = 0;
        if (strlen(path) != n) fail(SILICA_IO_ENUL);
        else do_open(path, b);
        free(path);
        break;
    }
    case 3: {
        ssize_t got = read_field((int)a, b);
        if (got >= 0) ok(got);
        break;
    }
    case 4:
        if (write_all((int)a, text, n) == 0) ok((int64_t)n);
        else fail(errno);
        break;
    case 5: do_copy((int)a, (int)b); break;
    case 6: do_close((int)a); break;
    case 7: do_describe((int)a, 0, 0); break;
    case 8: do_ask(text, n); break;
    default: fail(SILICA_IO_EBADOP); break;
    }
    r.tag = last_tag;
    r.value = last_value;
    r.error_code = last_error;
    return r;
}

/* ---- the reply ---- */

static const char *error_name(int64_t code) {
    switch (code) {
    case 0: return "";
    case SILICA_IO_EBADOP: return "EBADOP";
    case SILICA_IO_ENUL: return "ENUL";
    case EACCES: return "EACCES";
    case EAGAIN: return "EAGAIN";
    case EBADF: return "EBADF";
    case EBUSY: return "EBUSY";
    case EDQUOT: return "EDQUOT";
    case EEXIST: return "EEXIST";
    case EFAULT: return "EFAULT";
    case EFBIG: return "EFBIG";
    case EINTR: return "EINTR";
    case EINVAL: return "EINVAL";
    case EIO: return "EIO";
    case EISDIR: return "EISDIR";
    case ELOOP: return "ELOOP";
    case EMFILE: return "EMFILE";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case ENFILE: return "ENFILE";
    case ENODEV: return "ENODEV";
    case ENOENT: return "ENOENT";
    case ENOMEM: return "ENOMEM";
    case ENOSPC: return "ENOSPC";
    case ENOTCONN: return "ENOTCONN";
    case ENOTDIR: return "ENOTDIR";
    case ENOTTY: return "ENOTTY";
    case ENXIO: return "ENXIO";
    case EOPNOTSUPP: return "EOPNOTSUPP";
    case EOVERFLOW: return "EOVERFLOW";
    case EPERM: return "EPERM";
    case EPIPE: return "EPIPE";
    case EROFS: return "EROFS";
    case ESPIPE: return "ESPIPE";
    case ESTALE: return "ESTALE";
    case ETIMEDOUT: return "ETIMEDOUT";
    case ETXTBSY: return "ETXTBSY";
    default: return "OTHER";
    }
}

static const char *error_text(int64_t code) {
    switch (code) {
    case 0: return "";
    case SILICA_IO_EBADOP: return "unknown io operation";
    case SILICA_IO_ENUL: return "path contains a NUL byte";
    default: return strerror((int)code);
    }
}

static size_t head_field(char *to, size_t size, const char *text) {
    return (size_t)snprintf(to, size, "%zu:%s", strlen(text), text);
}

static size_t head_int(char *to, size_t size, int64_t v) {
    char text[32];
    snprintf(text, sizeof text, "%lld", (long long)v);
    return head_field(to, size, text);
}

/* The Silica runtime copies the malloc'd span into a Silica string, zeroes it and frees it. */
silica_io_bytes silica_io_take(int64_t id) {
    silica_io_bytes r = { 0, 0, 0, 0 };
    char head[512], text[256];
    size_t h = 0;
    uint8_t *span;
    snprintf(text, sizeof text, "%s", error_text(last_error));
    h += head_int(head + h, sizeof head - h, id);
    h += head_int(head + h, sizeof head - h, last_op);
    h += head_int(head + h, sizeof head - h, last_tag);
    h += head_int(head + h, sizeof head - h, last_value);
    h += head_int(head + h, sizeof head - h, last_error);
    h += head_field(head + h, sizeof head - h, error_name(last_error));
    h += head_field(head + h, sizeof head - h, text);
    span = (uint8_t *)malloc(h + answer_len);
    if (span == 0) { r.tag = 1; r.error_code = ENOMEM; return r; }
    memcpy(span, head, h);
    if (answer_len > 0) memcpy(span + h, answer, answer_len);
    r.text_ptr = span;
    r.text_len = (uint64_t)(h + answer_len);
    answer_len = 0;
    return r;
}
