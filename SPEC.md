# The extension-io Specification

> **Linking this extension moves standard input.** Read §1.5 first.

## Related Documents

| Document | Purpose |
|----------|---------|
| [README.md](README.md) | What the extension is, how to build, test and release it |
| [silica.bom](silica.bom) | The bill of materials |
| Silica language specification (`silica spec --path`) | The language itself, cited as "Silica §N.M" |
| FFI wrapper specification (`silica_ffi_wrapper_specification.md` in `silica spec --path`) | Cited as "FFI §N.M" |

Signatures are written as Silica declares them. A call from another module is qualified with `@`: `io@text(r.body)`. `Reply` and `Description` stand for the inline record types of §3.3 and §3.4; Silica has no type aliases, so write the full type.

---

## 1. Introduction

### 1.1 Overview

`extension-io` gives Silica programs streams: open a file for reading, read it in bounded chunks, write bytes, copy one descriptor to another, ask the user a question, and find out what a descriptor is. Silica has no built-in for any of them that is safe for pipes and binary data.

- **`io`**: the client: send a request, decode the reply. Pure Silica.
- **`dangerous_io`**: the FFI worker that runs the C wrapper.

File metadata and folders are `extension-path`'s; creating and changing files is not in scope.

### 1.2 Design Principles

- **No decisions in C.** The wrapper makes system calls and says what happened.
- **Streaming.** A read returns as soon as there is anything, at most 1 MiB, so pipes and terminals work and memory stays bounded.
- **Binary safe.** Bytes are never escaped, decoded or cut at NUL.
- **Fail soft.** A system error is a reply with `ok: false` and a portable name (§3.5). A broken pipe still ends the program by `SIGPIPE`, as Unix filters do (unless the signal is ignored, when it is `EPIPE`).

### 1.3 Supported Compilers and Targets

Compiler release 999888 or later; `macos-applesilicon`, `linux-aarch64`, `linux-x86_64`. Not for boards. No dependencies.

### 1.4 Installation

`silica install io` unpacks into `ext/io/`. The CLI builds the C wrapper. A project must not have modules of its own named `io` or `dangerous_io`.

### 1.5 Standard Input

Silica's `wait_for_exit` reads descriptor 0: it consumes the program's input, and ends the program on a line `exit`. So in every program that includes `dangerous_io`, a C constructor runs before `main` and

1. moves standard input to another descriptor, closed on `exec`, and
2. opens `/dev/null` as descriptor 0.

`wait_for_exit` then meets the end of its input at once and goes on waiting for `cast_exit`, using no processor time.

| Consequence | What to do |
|-------------|------------|
| Read standard input through `:stdin`, whose reply's `value` is its descriptor | `io@request(:stdin, me, id, 0, 0, "")`, then `:read` from it |
| A line `exit` no longer ends the program | `cast_exit` |
| `/dev/stdin`, `/dev/fd/0` and `/proc/self/fd/0` would be `/dev/null` | `:open` knows these names and opens the real one. When something else is to open such a path (`io@is_stdin_name`), give it `io@fd_path(value of :stdin)` |
| Standard input was closed when the program started | `:stdin`, `:ask` and `:open` of those names fail with `EBADF` |

**To get this and nothing else**, write `use dangerous_io;` in the program. Nothing need be called and no worker spawned. A program that has the extension in `ext/` but does not use `dangerous_io` is not affected; neither is one that only uses `io`.

Do not `:close` the descriptor `:stdin` gives, unless nothing will read it again. The descriptor an `:open` of `/dev/stdin` gives is a copy, to be closed as usual.

---

## 2. Modules

| Module | Exports |
|--------|---------|
| `io` | `request/6`, `decode/1`, `text/1`, `description/1`, `ahead/1`, `same_file/2`, `reads_own_output/2`, `is_stdin_name/1`, `fd_path/1` |
| `dangerous_io` | `worker/2` |

---

## 3. The Worker Protocol

### 3.1 Installing the Worker

Once, registered as `:dangerous_io_worker`, after `register_failure_reporter`:

```silica
_w: dangerous_actor_ref <- spawn_dangerous_registered(0, dangerous_io@worker, :dangerous_io_worker, stack_policy(0, :keep_high_water), state_policy(:keep_state_area));
```

The worker answers requests in order, one at a time. A read of a pipe, a terminal or a prompt keeps it, and every request after it, until input arrives.

### 3.2 Requests

```silica
io@request(op, reply_to, id, a, b, text)   // (:io_request, op, reply_to, id, a, b, text)
```

`id` is yours and comes back in the reply. Pass `0` and `""` for what an op does not use.

| `op` | `a` | `b` | `text` | `value` on success | `body` | Read `body` with |
|------|-----|-----|--------|--------------------|--------|------------------|
| `:stdin` | | | | the descriptor of standard input (§1.5) | its description | `description/1` |
| `:open` | | bytes to read ahead, or 0 | a path | a new descriptor, for reading | its description; then, if `b` > 0 and it is a regular file, the result of a first read of up to `b` bytes | `description/1`, `ahead/1` |
| `:read` | descriptor | the most bytes to read: 1 or more, over 1048576 counts as 1048576 | | the number of bytes, **0 at the end** | the bytes | `text/1` |
| `:write` | descriptor | | the bytes | their number: all are written | | |
| `:copy` | from | to | | the number of bytes copied: all until the end of `from` | | |
| `:close` | descriptor | | | 0 | | |
| `:describe` | descriptor | | | 0 | its description | `description/1` |
| `:ask` | | | a question | 1, or 0 when input ended with nothing on the line | the line typed, without its newline (its first 64 KiB) | `text/1` |

- `:open` succeeds for folders (kind `:dir`); reading one fails with `EISDIR`. Opening a fifo waits for a writer. An empty `ahead` from a regular file means it is empty.
- `:ask` writes the question to standard error as it is, and reads standard input a byte at a time, so that whatever follows the line is left for the next reader. Whether to ask is the program's business: `:stdin`'s description has `terminal`.
- When `:copy` fails, `ok` is `false` and `value` is **1 when reading failed, 2 when writing did**.
- Any other op is answered with `ok: false`, `op: :unknown`, `error_name: "EBADOP"`.

### 3.3 Replies

`(:io_reply, raw)`, cast to `reply_to`. `raw` is external-danger-touched: re-create it in the handler that receives it, then decode it.

```silica
rc: (:ok, string) | (:rejected, atom) <- recreate(raw, { max_bytes: 1049600 });
```

`1049600` covers the largest reply there is. `io@decode` gives a `Reply`:

```silica
{ id: int64, op: atom, ok: boolean, error_code: int64, error_name: string, error_text: string, value: int64, body: string }
```

### 3.4 Descriptions

```silica
{ kind: atom, dev: int64, inode: int64, size: int64, position: int64, append: boolean, terminal: boolean }
```

| Field | Meaning |
|-------|---------|
| `kind` | `:file`, `:dir`, `:fifo`, `:socket`, `:char_device`, `:block_device` or `:unknown` |
| `dev`, `inode` | the file's identity (compare with `same_file/2`). `device` is a reserved word of Silica |
| `size` | in bytes |
| `position` | where the next read or write is; `-1` when it has none |
| `append` | writes go to the end (`>>`) |
| `terminal` | it is a terminal |

### 3.5 Errors

`error_name` is the errno's name, the same on every system (`"ENOENT"`), `"OTHER"` for one this extension does not list, and `""` on success. `error_text` is the system's text for it. `error_code` is the number, which differs between systems: do not compare it. Two codes are the wrapper's own: `"EBADOP"` (100001, unknown op) and `"ENUL"` (100002, a path with a NUL byte). A string that is not a reply decodes to `id: -1`, `ok: false`, `error_code: -1`.

### 3.6 Wire Format

For reference. A reply is a run of fields, `<decimal length>:<bytes>`: `id op tag value error_code error_name error_text`, then the body: seven fields for a description (`kind` as one letter), one for bytes.

---

## 4. Functions

| Function | Result |
|----------|--------|
| `fn request(op: atom, reply_to: actor_ref, id: int64, a: int64, b: int64, text: string) -> boolean` | Queues a request (§3.2). Raises `actor_not_found` when no worker is registered |
| `fn decode(raw: string) -> Reply` | The reply, once re-created |
| `fn text(body: string) -> string` | The bytes of a `:read`, the line of an `:ask` |
| `fn description(body: string) -> Description` | For `:stdin`, `:open`, `:describe` |
| `fn ahead(body: string) -> string` | What an `:open` read ahead, or `""` |
| `fn same_file(a: Description, b: Description) -> boolean` | The same file, however it was opened |
| `fn reads_own_output(from: Description, to: Description) -> boolean` | Reading `from` would read back what is written to `to`: one regular file, with `from` standing before the place of the next write. Copying would never end (`cat f >> f`) |
| `fn is_stdin_name(name: string) -> boolean` | `/dev/stdin`, `/dev/fd/0` or `/proc/self/fd/0`; not `-`, which is a convention of commands |
| `fn fd_path(fd: int64) -> string` | `/dev/fd/<fd>` |
| `fn worker(msg: (:io_request, atom, actor_ref, int64, int64, int64, string), state: int64) -> (:no_reply, int64)` | In `dangerous_io`. Spawn it; never call it |

None of them can fail otherwise.

---

## 5. Foreign Code

`dangerous_io` binds `silica_io_op` and `silica_io_take`, from `dangerous_exposure_source/io/silica_io.c`; the compiler prints warning `W4001` for each. A module that uses `dangerous_io` must be named `dangerous_*`, up to the program's root module (FFI §3.1). `io` has no such rule.

---

## 6. Anti-Patterns (Must Not)

| Must not | Instead |
|----------|---------|
| Print, store or forward `raw` | `recreate` it first, in the handler that received it |
| Read descriptor 0 | `:stdin` (§1.5) |
| Take a short read for the end | Only `value` 0 is the end |
| Read `body` or `value` without checking `ok` | Branch on `ok` |
| Compare `error_code` | Compare `error_name` |
| Pass `utf8: true` to `recreate` | Data may hold any bytes |
| Ask for `:ahead` bytes of a pipe | Only regular files are read ahead; use `:read` |
| Put two `use` lines on one line | One per line, or the `silica` CLI does not see the second |

---

## 7. Versioning

Releases are `vMAJOR.MINOR.PATCH`. Removing or changing an export, op or shape raises MAJOR; adding one raises MINOR.

| Version | Change |
|---------|--------|
| 0.1.0 | First release |
