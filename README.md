# extension-io

> [!IMPORTANT]
> **Cryptography: what this extension uses, and where**
>
> - **[Cryptography](contract/cryptography.md)**: every algorithm, protocol, key and certificate.
> - **[Cryptographic bill of materials (CBOM)](contract/cbom.cdx.json)**: the same facts in machine-readable form (CycloneDX 1.6).

Streams for Silica, as an extension a project adds with `silica install io`: read files and
standard input a chunk at a time, write and copy by descriptor, ask the user questions, and tell
what a descriptor is (a terminal, a pipe, the same file as another).

> **Using it moves standard input.** A program that says `use dangerous_io;` has its standard
> input moved off descriptor 0 before `main` starts, and `/dev/null` put there. This is
> deliberate: Silica's `wait_for_exit` reads descriptor 0, so without it a program loses its
> input, or the rest of the `while read` loop it runs in, and an input line `exit` ends it.
> With it, `wait_for_exit` takes nothing. Read standard input with the `:stdin` and `:read`
> operations instead. Two things to know:
>
> - typing `exit` no longer ends the program;
> - code outside this extension that reads descriptor 0 or opens `/dev/stdin` finds it empty
>   (SPEC.md §1.5).

## Use it

```bash
silica install io                     # into ./ext/io/, C wrapper included
```

**Only to keep `wait_for_exit` away from standard input**, one line is enough, and no worker:

```silica
use dangerous_io;                     // the module must be named dangerous_*
```

**To read and write**, spawn the worker once, ask with `io@request`, and re-create each
`(:io_reply, raw)` in the handler that receives it before decoding it with `io`:

```silica
_w: dangerous_actor_ref <- spawn_dangerous_registered(0, dangerous_io@worker, :dangerous_io_worker, stack_policy(0, :keep_high_water), state_policy(:keep_state_area));
_: boolean <- io@request(:open, me, 1, 0, 65536, "notes.txt");
```

[`SPEC.md`](SPEC.md) is the full specification. [`examples/cat`](examples/cat) is a small `cat`
with prompts, and [`examples/keep_stdin`](examples/keep_stdin) the one-line use.

## What is in this repository

| Path | What it is |
|------|------------|
| [`silica.bom`](silica.bom) | The bill of materials: name, version, compilers and targets, exported modules, and what goes into the release |
| [`SPEC.md`](SPEC.md) | The specification. It ships in the release, so users and their AI agents can read how to use every export |
| [`contract/`](contract) | What cryptography the extension uses: the CBOM (`cbom.cdx.json`) and its readable view (`cryptography.md`). Both ship in the release |
| [`src/`](src) | The modules, the C wrapper and its sidecar under `dangerous_exposure_source/io/`, and the tests (`*_test.silica`, kept out of the release) |
| [`examples/`](examples) | Programs that use the extension through `ext/`, the way its users will |
| [`tools/package.sh`](tools/package.sh) | Builds the release zip from `silica.bom` |
| [`tools/check_cbom.py`](tools/check_cbom.py) | Checks that the CBOM is well formed and agrees with the source |
| [`tools/test-streams.sh`](tools/test-streams.sh) | Tests standard input, pipes and prompts with the examples |
| [`.github/workflows/release.yml`](.github/workflows/release.yml) | Tests each pull request on every platform, and releases each merge into `main` |

## Develop

```bash
silica test src                  # io_test (pure), dangerous_io_test (real worker)
tools/package.sh                 # dist/io.zip, as the release builds it
python3 -I tools/check_cbom.py   # the CBOM is well formed and agrees with the source
tools/test-streams.sh            # the examples against that zip
```

The compiler prints warning W4001 for each FFI binding; that is expected.

## Release

Every merge into `main` is released by the [Build and release](.github/workflows/release.yml)
workflow, as `vX.Y.Z`: `io.zip` (the modules, the C wrapper, `SPEC.md`, `silica.bom`, the CBOM and
the files in `[release].include`) and `SPEC.md` on its own. Each release bumps the patch number of
the newest tag. To start a new minor or major version, raise `version` in `silica.bom`.

## License

Apache License 2.0. See [LICENSE](LICENSE).
