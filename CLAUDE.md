# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this is

Galvinise is a C11 templating library and CLI (`galv`) that embeds Lua. `galv foo.gvz` writes `foo` (the `.gvz` is removed from anywhere in the name; names without `.gvz` get `.out` appended). `-o <file>` sets the output for the next input file, and `-d/-D NAME=value` defines a value. `-M` prints a make rule (`out: in includes...`) per input to stdout and writes no output; `-MD` writes the output and puts the rule in `<outfile>.d`; `-MP` (with either) adds an empty rule for each dependency, as gcc does. Dependencies are files read by `include`, `includeraw` and Lua `require`. All of these work by rendering the template, because the names come from Lua.

Dependencies: talloc, Lua 5.3 or newer (5.5 preferred), and `check` (unit tests). Onion (HTTP output) is optional.

## Build and test

There are two parallel build systems. Keep both in sync when you add source files (`src/Makefile` `srcs-y` and `src/CMakeLists.txt` `add_library`).

**Make (main path, also used by Travis):**
```
./configure        # writes config.mk (USE_ONION, LUA_VERSION)
make               # builds src/libgalv.a and src/galv
make test          # builds src/check and runs it from src/
USE_ONION=y make   # build with onion support
```
`./configure` picks the newest Lua pkg-config knows about (5.5 → 5.4 → 5.3); re-run it after changing Lua installs, then `make clean`, because objects built against another Lua's headers crash at runtime. `make install` installs to `PREFIX=${HOME}` (bin/, include/, lib/).

**CMake (GitHub Actions):**
```
cmake -S . -B build && cmake --build build
(cd build && ctest --output-on-failure)
```
CMake builds the `check` test binary only if pkg-config finds `check`. `ctest` runs it with `src/` as the working directory.

**Tests:**
- `src/check` is a libcheck runner (`src/check.c`) that runs the `blam_suite` (`blam_check.c`) and `galv_suite` (`galv_check.c`). It must run from `src/` because the golden tests `chdir("../tests")`.
- Golden tests: every `tests/testNNN.gvz` is rendered to `tests/tmp` and diffed against `testNNN.expect`. To add one, add a `.gvz`/`.expect` pair; it is found automatically. Numbering: `0xx` general features, `1xx` CSS colour module, `2xx` bug reports.
- Run one test with libcheck env vars, for example `cd src && CK_RUN_SUITE=Galv CK_RUN_CASE=Buf ./check`.
- `tests/errors/*.gvz` are CTest-only checks (`PASS_REGULAR_EXPRESSION` in `src/CMakeLists.txt`) on error message text.
- `tests/runtests.sh` (run from `tests/`) is an older shell runner that uses `../src/galv`.

## Architecture

- `src/galv.c` is the core. It holds one global `lua_State *L` (created in `galvinise_init`). `process_internal` scans the input for `$` and `{`:
  - `{{ lua }}` → `eval_lua`. `find_block_end` finds the closing `}}` by skipping Lua strings, long strings/comments and balanced `{ }`; a `}}` in a `--` line comment still ends the block: the result, if any, is written to the output.
  - `{-{ ... }-}` → comment (`slurp_comment`).
  - `$name` / `$a.b.c` → `eval_symbol` (`walk_symbol` walks dotted tables); `$f(args)` → `eval_inline`; `$$` or `$` + whitespace → literal `$`.
  - Dependency listing: when the global `FILE *galvinise_deps` is set, `process_file` (input and `include`), `includeraw` and `require` write ` <name>` to it for each file they read. `require` is wrapped by `galv_lua_require`, which finds the file with `package.searchpath`. `main.c` collects the names in an `open_memstream` buffer, and `write_deps` writes the rule (repeated files removed, `-MP` rules added).
  - Lua builtins registered from C: `include`, `includeraw`, `Oraw` (see `methods[]`). Predefined symbols (`GALVINISE`, `GALVINISE_VERSION`, `PANTS`) come from `init_symbols`.
  - Errors: `struct galv_source` (a stack, one per file being processed, so includes can be reported) maps pointers to file:line. `eval_chunk` loads every Lua snippet with chunkname `@<file>` and pads it with newlines so Lua's line numbers equal template lines; `lua_error_handler` adds a traceback.
  - Public entry points (in `galvinise.h`): `galvinise(struct galv_file *)` (file list → files), `galvinise_buf` (buffer → talloc string), `galvinise_onion`.
- **blam** (`blam.h`) is the output abstraction: a struct of function pointers (`write`, `write_string`, `flush`, `close`, `write_file`). Backends: `blam_direct.c` (file, the default `blam_init`), `blam_null.c` (discards output; `galvinise()` uses it when `outfile` is NULL), `blam_writev.c` (batched writev), `blam_buf.c` (in-memory, used by `galvinise_buf` and the tests), and `blam_onion.c` (HTTP response, only when `USE_ONION`). New output targets go here.
- `src/diskslurp.c` reads input files into memory.
- `src/modules/css/colours.c` is a Lua module (`rgb`, `rgba`, colour manipulation) registered by `colours_init(L)` in `galvinise_init`. Its user documentation is in `colours.md`.
- Memory is managed with talloc contexts throughout.

## Known rough edges (from todo.txt / code FIXMEs)

- A Lua error in `{{ }}` or `$f()`, an undefined `$symbol`, or an unclosed `{{` is reported via `report_error` and then calls `exit(1)` from inside the library.
- An unclosed `$f(` still scans past the end of the buffer (`extract_symbol`).
- `-l` and `-v` are parsed but not implemented.
