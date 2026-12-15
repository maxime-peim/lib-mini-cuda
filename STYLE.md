# Code style

The rules for libmc's C and CUDA sources. The tools enforce most of them, so the
build fails on what clang-format, the lints and the compiler can see. Review keeps the
rest. They are tokframe's rules, adapted to a shared library over a private driver
interface.

## Checking and formatting

`.clang-format` holds the layout. Each clang-format release lays some code out
differently, so the targets pin one (`MC_CLANG_FORMAT_VERSION` in `CMakeLists.txt`,
23.1.5): an installed `clang-format` of that version, or `uvx` fetching it:

```sh
cmake --build build --target format        # rewrite every C/CUDA source
cmake --build build --target format-check  # fail if any file differs or breaks a rule below
```

`format-check` also runs the lints for the rules clang-format cannot express
(`cmake/includes.cmake`, `cmake/style.cmake`, `cmake/names.cmake`), and checks that
every `mc_`/`mc__`/`MC_` name, and every upper-case name in a code span, that the
documentation mentions exists in the sources (`cmake/docnames.cmake`). The
`include-rules`, `style-rules`, `name-rules` and `doc-names` tests run the same lints
under `ctest`. The generated kernel headers (`mc/experimental/arch/*/*_sass.h`,
`mc/arch/*/*_cubin.h`) are left as `tools/gen_kernel_sass.sh` and
`tools/gen_kernel_cubin.sh` write them.

## Naming

A name says how far it reaches.

| What | Name | Example |
|---|---|---|
| Function in a public header (`mc/include/mc/`) | `mc_<object>_<verb>` | `mc_memcpy` |
| Function of the raw driver tier (`<mc/mcl.h>`) | `mcl_<object>_<verb>` | `mcl_rm_alloc` |
| Library function other files use, inline helpers in internal headers included | `mc__<module>_<verb>` | `mc__rm_alloc` |
| File-local function | `static`, no prefix | `next_handle` |
| Struct and enum, public or internal | `mc_<name>_t` | `mc_arch_desc_t` |
| Macro in a header | `MC_` (`MCL_` in `mcl.h`) | `MC_DEBUG_LOG` |
| Macro in a source file | no prefix | `CHECK` |

- The version script (written from `mc/api.tsv` and `mc/libmc.map.in`) hides every internal symbol, so internal
  names never reach a consumer's linker. The double underscore, as libuv's `uv__`,
  tells a call site that the function is not API.
- Types keep `mc_` in both tiers: they never reach the linker, and the header that
  defines one says whether it is public.
- `cmake/names.cmake` (the `name-rules` test) enforces the split in `mc/`: every
  function with external linkage is public or `mc__`, the public headers never
  mention `mc__`, and internal-header macros start with `MC_`.

## Files and headers

- A source file is named after the one subject it implements (the RM wrappers, the VA
  pool, a backend's ops), never `api`, `util` or `misc`.
- An `mc__` function a source defines is declared in the header named after it: next
  to it (`hal/methods.c`, `hal/methods.h`) or after its folder (`gpu/init.c` may
  declare in `gpu/gpu.h`). `cmake/names.cmake` checks it.
- Every header compiles on its own: it includes what it uses.

## Layout

- LLVM-based, four-space indentation, attached braces, a 100-column limit.
- Each variable or member is declared on its own line; `style-rules` checks it.
- No assignment inside a condition, and no `||`, `&&` or `?:` whose value is returned or
  tested to decide whether a later call runs, as in
  `return rc != MC_OK ? rc : mc__channel_wait(...)` or `if (compute && open_arena(...))`:
  make the call, then test its result. A chain of calls that all fail the same way, as
  in `if (open_a(&a) || open_b(&b))`, stays, and so does a `?:` that picks between two
  values or lookups without side effects.
- Blank lines separate definitions, and the logical phases inside a function.
- A blank line follows the `}` that ends a block inside a function, unless the next line
  closes a block too, is a `case` label or is a preprocessor line, and no blank line
  follows an opening `{`. The `format` target places both, and `style-rules` checks them.
- Code stays flat: at most three control statements nest in a function. Rewrite the
  code before splitting it: return or `continue` early, test the opposite condition.
  A part becomes its own function when it is a unit of work worth a name. A series of
  calls that each check their result jumps to a cleanup label with `goto` instead of
  nesting one `if` per call.
- A documented function declaration is followed by a blank line before the next
  comment.

## Braces

Every control statement's body takes braces, one statement on one line included, so
adding a line to a body never changes what the condition governs. clang-format
inserts them (`InsertBraces`), and `style-rules` checks them. An empty body, such as a
spin loop's, is an empty block.

```c
if (pb == nullptr) {
    return MC_ETIMEOUT;
}

for (s = 0; s < MC_POLL_SPIN_ITERATIONS; s++) {
}
```

## Comments

- Every function a header declares has a comment above its declaration: what it
  does, what it returns or how it fails, and who releases what it hands out. One
  comment may cover the declarations that follow it up to the next blank line, such
  as an init and fini pair. `cmake/names.cmake` (the `name-rules` test) checks it.
  A `static` function takes one only when its name and code leave the why unsaid.
- Comments explain what the code does not show.
- `/* */` only, never `//`.
- A trailing comment closes on its own line. Trailing comments on consecutive lines
  start in the same column. A comment too long for that goes on its own line, above
  the code it describes.

## Headers and includes

- A header's guard is its path from its include root, upper-cased with every other
  character turned into `_`, behind an `MC_` it does not repeat: `mc/context/context.h`
  uses `MC_CONTEXT_CONTEXT_H`, `<mc/mcl.h>` `MC_MCL_H` and `<mc/mc.h>` `MC_H`.
- Includes come in sorted groups, most specific first:
  1. the file's own header;
  2. internal headers, quoted, as a path from `mc/` (or the test's own directory);
  3. public `<mc/...>` headers;
  4. the NVIDIA driver headers, `<nvtypes.h>` first, since the others assume its
     types;
  5. the C, POSIX and compiler headers.
- Library sources and internal headers are C23. The public headers stay C11 and C++:
  they wrap their declarations in `extern "C"` and use only syntax both languages
  share, so any consumer can include them.
- C files use the C23 spellings: `nullptr`, `bool` without `<stdbool.h>`,
  `static_assert`, `thread_local`, `alignas` and `alignof`, attributes as
  `[[gnu::...]]` or `[[maybe_unused]]`, `{}` to zero an object, and `ckd_add`/`ckd_mul`
  from `<stdckdint.h>` for a size or offset that could overflow, above all one read from
  caller-supplied data such as a cubin. The `style-rules`
  lint rejects the older spellings outside the public headers.
- Each directory includes only what its layer may see (`cmake/includes.cmake`): the
  library sees `mc/`, the integration programs their helpers, the unit tests the
  library and their own directory. Within `mc/` the directories are layered,
  `base < driver < hal < arch < gpu < context < memory < channel < stream < module`:
  a file includes from its own directory or a lower one. `experimental/` ranks above
  them all: it may include any of them, and none may include it.
  `context/`'s sources, which create and destroy a context and all it owns, rank
  above every directory. No include goes up: the lint's `upward` list is empty, and
  must stay so.

## Runtime conventions

CLAUDE.md's implementation invariants (submission order, the Paper-F1 VA invariant,
driver-release probes confined to `mc/driver/`) are the library's runtime rules.
Review keeps them; `check-compat` checks the last.

## Compiler warnings

Our targets build as C23 without extensions, with `_POSIX_C_SOURCE=200809L`, and with
`-Wall -Wextra -Wpedantic -Wmissing-prototypes -Wstrict-prototypes`. `MC_WERROR`
(on by default) makes them errors. A function with external linkage needs a prototype
in a header. Everything else is `static`. A file that needs a GNU extension defines
`_GNU_SOURCE` before any include and says why.

## Files

Every source, build and script file opens with an SPDX license header:

```c
/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 Cisco and/or its affiliates.
 * SPDX-License-Identifier: MIT
 */
```

`.editorconfig` sets UTF-8 with LF line endings, four spaces for code, and two spaces
for CMake and JSON.
