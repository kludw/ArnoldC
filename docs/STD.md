# The ArnoldC 2 standard library

> "I'll be back." The standard library is how you come back with something
> useful.

Status: **ArnoldC 2.0, frozen** (`arnoldc` 2.0.0; built in M7, REWRITE_PLAN
§4.8, §4.11, §8 M7, decision (h) of the M7 section in docs/MIGRATION.md; M9
marked the exit-like functions `@noreturn`). The names and signatures below
are the public API, and the stability promise of the language covers them
([LANGUAGE.md](LANGUAGE.md#stability)): within 2.x no documented function
is removed or changes its meaning, and new ones arrive only additively. The
std modules, their tests (`tests/std/<module>/*.arnoldc`), the examples and
the README use exactly these names. Names starting with `_` are
module-private helpers. Each module's header comment repeats its part of
this reference next to the code.

## Modules

| Import path | Qualifier | What |
|---|---|---|
| `std/io` | `io` | stdout / stderr writes, stdin bytes and lines |
| `std/str` | `str` | `str` helpers and the growable `str.Builder` |
| `std/mem` | `mem` | raw memory: copy, move, set, compare, alloc, resize |
| `std/math` | `math` | f64 math over libm, constants, i64 / f64 helpers |
| `std/os` | `os` | arguments, environment, exit, clocks, running programs |
| `std/fs` | `fs` | whole-file read / write / append, lines, exists, remove |
| `std/vec` | `vec` | growable array of fixed-size elements (`vec.Vec`) |
| `std/map` | `map` | `str`-keyed hash map of fixed-size values (`map.Map`) |
| `std/arena` | `arena` | bump allocator (`arena.Arena`) |
| `std/libc/stdio` | `stdio` | M6: `<stdio.h>` |
| `std/libc/stdlib` | `stdlib` | M6: `<stdlib.h>` (M9: `exit` and `abort` are `@noreturn`) |
| `std/libc/string` | `string` | M6: `<string.h>` |
| `std/libc/math` | `math` | M6: `<math.h>` (import it `AS cmath` next to `std/math`: E0602) |
| `std/libc/errno` | `errno` | M6: `errno` |
| `std/libc/posix` | `posix` | M7: the POSIX subset std/os and std/fs need |

Every module is written in ArnoldC (`lib/std/*.arnoldc`), embedded in the
compiler (`tools/embed.c`) and overridable with `ARNOLDC_STD=dir`. A module's
qualifier lives in its own namespace (§4.9), so `str` the type and `str` the
module coexist: `HEY CHRISTMAS TREE b: str.Builder` is the record type of
module `str`, `HEY CHRISTMAS TREE s: str` the primitive.

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/io"
COME WITH ME IF YOU WANT TO LIVE "std/str"

IT'S SHOWTIME
HEY CHRISTMAS TREE b: str.Builder YOU SET US UP str.new()
REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW str.free(&b)
DO IT NOW str.append(&b, "GET TO THE CHOPPER ")
DO IT NOW str.append_int(&b, 3)
DO IT NOW io.writeln(str.to_str(&b))
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: GET TO THE CHOPPER 3
```

## Conventions

- **Notation.** `name(a: A, b: B) R` below is the compact header
  `LISTEN TO ME VERY CAREFULLY name(a: A, b: B) GIVE THESE PEOPLE AIR R`; no
  `R` means the function returns nothing. Call them as `q.name(...)` with
  the module's qualifier.
- **Ownership.** A function documented **heap** returns memory the CALLER
  owns and must release: a `[]T` with `YOU'VE JUST BEEN ERASED v`, a `str`
  with `str.free_str(s)` (a `str` cannot be erased directly: E0338), a
  `*c_char` with `YOU'VE JUST BEEN ERASED p`, the lines of `fs.lines` with
  `fs.free_lines`. A **view** points into memory the function did not
  allocate (its argument, the environment, argv) and must not be freed;
  it lives as long as that memory. Records (`str.Builder`, `vec.Vec`,
  `map.Map`, `arena.Arena`) own their buffers until their `free`.
- **Allocation** goes through ArnoldC's own heap (zeroed, overflow-checked),
  so out of memory always **panics** ("out of memory"); no std function
  returns null for a failed allocation. All memory std allocates can be
  released with `YOU'VE JUST BEEN ERASED` / `mem.free` / `stdlib.free`
  interchangeably (they are all C `free`).
- **Errors.** I/O and process failures are reported by a `bool` (or a
  negative status), never by a panic. Programming errors (an index out of
  range, an element size of 0, an alignment that is not a power of two) panic
  in EVERY build mode (`-O2 --unchecked` too), with the panic message
  given below, positioned in the std module's source (std has no way to
  name its caller's line: there is no caller-location attribute). The text
  carries the details (`vec.get` reports the index and the length, like a
  slice index); to find the calling line, run a `-g` build under a debugger
  with `ARNOLDC_PANIC=abort`, which makes every panic `abort()` after its
  message, and read the backtrace.
- **Bytes.** `str` is a byte view: no UTF-8 validation anywhere, UTF-8 bytes
  pass through untouched, case mapping and whitespace are ASCII only.
- **Defers.** Std never registers anything that must run at process exit;
  `os.exit`, like `I WON'T BE BACK`, flushes stdout and skips pending
  defers.
- **Strictness.** Std code is clean under `--strict-c` with clang and gcc,
  ASan / UBSan clean, and passes the x86-64 `-fsyntax-only` check. A C
  function with undefined behaviour for empty arguments (`memcpy(NULL, NULL,
  0)`) is never called with them: std tests `n == 0` first.
- **Complexity.** Unless a row says otherwise, a function is O(1) or linear
  in the bytes it reads or writes; growable containers double, so n
  appends / pushes / puts cost O(n) in total.

## std/io

| Function | |
|---|---|
| `write(s: str)` | the bytes of `s` to stdout (the same stdio buffer as `TALK TO THE HAND`, so output interleaves) |
| `writeln(s: str)` | `s` then `"\n"` |
| `write_bytes(b: []u8)` | the bytes of `b` to stdout |
| `ewrite(s: str)` | to stderr (flushes stdout first, like `DILLON! YOU SON OF A BITCH`) |
| `ewriteln(s: str)` | to stderr, then `"\n"` |
| `flush()` | flush stdout |
| `read_byte() i32` | the next byte of stdin (0..255), or -1 at end of input (or on a read error) |
| `read_line(b: *str.Builder) bool` | CLEARS `b`, then appends the next line of stdin WITHOUT its `"\n"`; false only at end of input with nothing read (a last line without `"\n"` is returned, true). A `"\r"` before the `"\n"` is kept (CRLF stays as bytes). Lines of any length |
| `read_all() []u8` | **heap**: stdin to end of input (len 0 for empty input). A read error ends the input like end of file (the bytes before it are returned); use `read_all_into` to tell them apart |
| `read_all_into(out: *[]u8) bool` | as `read_all`, into `*out`: true at end of input; false on a read error (stdin is a directory, EIO, ...) with `*out` unchanged, nothing allocated and `errno` the read's error (for `strerror`) |

Write errors are ignored, as for the print statements. Mixing `read_byte` /
`read_line` / `read_all` with the legacy read-int statement is allowed (both
read stdin through stdio).

## std/str

| Function | |
|---|---|
| `eq(a: str, b: str) bool` | same length and bytes |
| `cmp(a: str, b: str) i32` | -1, 0 or 1: byte-wise unsigned comparison, a proper prefix sorts first |
| `starts_with(s: str, prefix: str) bool` | |
| `ends_with(s: str, suffix: str) bool` | |
| `find(s: str, needle: str) isize` | index of the first occurrence, -1 when absent; an empty needle is found at 0 |
| `find_byte(s: str, b: u8) isize` | index of the first `b`, -1 when absent |
| `contains(s: str, needle: str) bool` | `find(s, needle) >= 0` |
| `split(s: str, sep: str) []str` | **heap** slice of **views** into `s`: the parts between the occurrences of `sep`, left to right, empty parts kept, so k occurrences give k + 1 parts (`""` gives one empty part); an empty `sep` gives one part, `s`. Free the slice with `YOU'VE JUST BEEN ERASED`, not the parts |
| `trim(s: str) str` | **view** without leading and trailing ASCII whitespace (space, `\t`, `\n`, `\v`, `\f`, `\r`) |
| `from_int(v: i64) str` | **heap** decimal text (`-9223372036854775808` included) |
| `from_c(p: *const c_char) str` | **view** of a NUL-terminated C string, NUL excluded; null gives the empty str |
| `from_c_u8(p: *const u8) str` | the same for `*const u8` |
| `to_c(s: str) *c_char` | **heap** NUL-terminated copy (an embedded NUL ends it early in C's eyes) |
| `parse_int(s: str, out: *i64) bool` | the whole of `s` is an optional `+` / `-` and 1+ ASCII digits whose value fits `i64`: `*out` = the value, true; anything else (empty, blanks, `12x`, overflow) false and `*out` unchanged |
| `concat(a: str, b: str) str` | **heap** `a` followed by `b` |
| `lower(s: str) str` / `upper(s: str) str` | **heap** ASCII case-mapped copy (other bytes unchanged) |
| `free_str(s: str)` | release a **heap** str of this module (`from_int`, `concat`, `lower`, `upper`, `take`); the empty str is a no-op |

**`str.Builder`** (record `{data: *u8, size: usize, cap: usize}`, fields
private; `@PLAIN ZERO` and `str.new()` are the empty builder; the capacity
doubles, at least 16 bytes and at least what is needed, so appends are
amortised O(1); growing past `usize` panics "out of memory"):

| Function | |
|---|---|
| `new() Builder` | the empty builder (no allocation) |
| `init(b: *Builder)` | reset `*b` to empty WITHOUT freeing (for fresh memory) |
| `append(b: *Builder, s: str)` | `s` may be a view of `b` itself: `append(&b, to_str(&b))` doubles the contents even when the buffer has to grow |
| `append_byte(b: *Builder, c: u8)` | |
| `append_int(b: *Builder, v: i64)` | decimal, as `from_int` |
| `len(b: *const Builder) usize` | bytes so far |
| `to_str(b: *const Builder) str` | **view** of the contents, valid until the next append / clear / take / free |
| `take(b: *Builder) str` | **heap** str of the contents, owned by the caller; `*b` is empty afterwards (its buffer moved into the result) |
| `clear(b: *Builder)` | length 0, capacity kept |
| `free(b: *Builder)` | release the buffer; `*b` is empty and reusable |

## std/mem

| Function | |
|---|---|
| `copy(dst: *void, src: *const void, n: usize)` | `memcpy` (the ranges must not overlap); n == 0 does nothing |
| `move(dst: *void, src: *const void, n: usize)` | `memmove` (overlap allowed) |
| `set(dst: *void, byte: u8, n: usize)` | `memset` |
| `zero(dst: *void, n: usize)` | `set(dst, 0, n)` |
| `compare(a: *const void, b: *const void, n: usize) i32` | -1, 0 or 1 (`memcmp`'s sign) |
| `alloc(size: usize) *void` | **heap** zeroed bytes, never null (size 0 too); out of memory panics |
| `free(p: *void)` | release; null is a no-op |
| `resize(p: *void, old_size: usize, new_size: usize) *void` | `realloc` that zero-fills the growth `[old_size, new_size)`; p null means a fresh allocation (old_size 0); new_size 0 frees `p` and returns null; out of memory - also a new_size above PTRDIFF_MAX, refused before `realloc` is called - panics ("out of memory") and leaves `p` valid. O(new_size) at worst (realloc may move the block) |

## std/math

Constants (`f64`): `PI`, `E`, `TAU` (2 PI). Functions:

| Function | |
|---|---|
| `inf() f64` / `nan() f64` | +infinity / a quiet NaN |
| `is_nan(x: f64) bool` / `is_inf(x: f64) bool` | (`is_inf` is true for both infinities) |
| `sqrt pow(x, y) sin cos tan atan2(y, x) exp log floor ceil round trunc fmod(x, y) hypot(x, y)` | `f64 -> f64` (two arguments where shown), exactly the libm functions (`@link("m")` through std/libc/math); `round` rounds half away from zero |
| `fabs(x: f64) f64` / `abs_f(x: f64) f64` | absolute value (the same function twice, for C and ArnoldC spellers) |
| `min_f(a: f64, b: f64) f64` / `max_f(a: f64, b: f64) f64` | `fmin` / `fmax` (a NaN operand yields the other) |
| `clamp_f(x: f64, lo: f64, hi: f64) f64` | `max_f(lo, min_f(x, hi))` |
| `abs(x: i64) i64` | `-x` for negative x; `abs(@min(i64))` is `@min(i64)` (wraps, documented) |
| `min(a: i64, b: i64) i64` / `max(a: i64, b: i64) i64` | |
| `clamp(x: i64, lo: i64, hi: i64) i64` | `max(lo, min(x, hi))` |

## std/os

| Function | |
|---|---|
| `args() []str` | **view**: the program's arguments, `args()[0]` the program path, exactly main's `args: []str` (the runtime keeps argv, ar_args_ptr / ar_args_len); an empty slice in a `-c` object whose host never ran the generated C main |
| `env(name: str, out: *str) bool` | the variable's value as a **view** into the environment: true and `*out` set when it is set (possibly to the empty str), false when unset (`*out` unchanged) |
| `exit(code: i32)` | flush stdout, end the process with `code`; pending defers do NOT run (like `I WON'T BE BACK`). `@noreturn` (M9): a call to it ends the flow of control, so a typed function may end with it and a statement after it is unreachable (W0507) |
| `now_ns() i64` | a monotonic clock in nanoseconds (CLOCK_MONOTONIC; only differences mean anything) |
| `time_s() i64` | wall-clock seconds since the Unix epoch (CLOCK_REALTIME) |
| `run(argv: []str) i32` | run the program `argv[0]` (searched in `PATH`, `posix_spawnp`, NO shell) with arguments `argv[1..]`, inheriting stdin / stdout / stderr and the environment, and wait: its exit status 0..255 when it exited; `-1` when it could not be started (empty argv, a NUL byte in an argument, a spawn failure such as a missing program); `-2` when waiting failed (`EINTR` is retried); `-(256 + s)` when it was killed by signal s. stdout and stderr are flushed before the spawn. Some libcs start a missing program successfully and report exit status 127 instead of -1; tests accept both |

The exit status is decoded in ArnoldC from the `waitpid` status word with
the layout macOS and glibc share: exited iff `(st & 0x7f) == 0`, exit code
`(st >> 8) & 0xff`; killed iff `(st & 0x7f) != 0` and `(st & 0x7f) !=
0x7f`, signal `st & 0x7f`.

Because `os.exit` is `@noreturn`, a function that returns a value may end
with it (without it, the end of `pick` would be error E0501, "missing
return"). The same holds for `stdlib.exit` and `stdlib.abort` from
`std/libc/stdlib`. C's `_Exit` is not bound there (a name starting with `_`
would be private to the module); declare it yourself when you need it:
`@noreturn` on the line before `I'M A FRIEND OF SARAH CONNOR _Exit(status:
c_int)`, as `tests/lang/m9/attrs/noreturn_externs.arnoldc` does.

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/os"

LISTEN TO ME VERY CAREFULLY pick(n: i32) GIVE THESE PEOPLE AIR i32
    BECAUSE I'M GOING TO SAY PLEASE n YOU ARE NOT YOU YOU ARE ME 1
        I'LL BE BACK 10
    YOU HAVE NO RESPECT FOR LOGIC
    DO IT NOW os.exit(3)
HASTA LA VISTA, BABY

IT'S SHOWTIME
TALK TO THE HAND pick(1)
TALK TO THE HAND pick(2)
TALK TO THE HAND "never printed"
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 10
// EXPECT-EXIT 3
```

## std/fs

| Function | |
|---|---|
| `read_all(path: str, out: *[]u8) bool` | the whole file as a **heap** `[]u8` (len 0 for an empty file): true; a missing or unreadable file (or a directory) false, `*out` unchanged |
| `write_all(path: str, data: []u8) bool` | create or truncate, write every byte, close: true iff all of it was written and closed (what `read_all` / `io.read_all` return writes straight back) |
| `append(path: str, data: []u8) bool` | create if missing, append, close |
| `write_str(path: str, s: str) bool` | `write_all` for the bytes of a `str` (string literals included) |
| `append_str(path: str, s: str) bool` | `append` for the bytes of a `str` |
| `exists(path: str) bool` | the path names an existing file or directory (`access(F_OK)`) |
| `remove(path: str) bool` | delete a file (C `remove`); false when it fails |
| `lines(path: str, out: *[]str) bool` | the file split on `"\n"`: a **heap** `[]str` of views into ONE heap copy of the file; empty lines kept, a final line without `"\n"` counts, a final `"\n"` does not start an extra empty line, `"\r"` kept; an empty file gives 0 lines. Release with `fs.free_lines` |
| `free_lines(ls: []str)` | release what `lines` returned (the copy and the slice); an empty slice is a no-op |

Paths are `str` (not NUL-terminated); std makes the C string itself. A path
containing a NUL byte fails (false).

## std/vec

`vec.Vec` is a record `{data: *u8, len: usize, cap: usize, elem: usize}`
(read `len` freely; treat the rest as private). Elements are copied in and
out by size; pointers returned by `get` are valid until the next push /
reserve / free, but may be passed TO `push` and `set` (`push(&v, get(&v, 0))`
copies element 0 even when the push grows the buffer). Growth doubles, starting at 8 elements (amortised O(1)).
`@PLAIN ZERO` is not a usable Vec (its element size is 0: pushing into it
panics); start from `vec.init`.

| Function | |
|---|---|
| `init(elem_size: usize) Vec` | an empty vector of elements of `elem_size` bytes (no allocation); 0 panics ("vec.init: element size 0") |
| `push(v: *Vec, p: *const void)` | append a copy of the `elem` bytes at `p` |
| `pop(v: *Vec, out: *void) bool` | remove the last element, copying it to `out` (null: discard); false when empty |
| `get(v: *Vec, i: usize) *void` | address of element i; `i >= len` panics with the slice-index text "index out of bounds: index I, length N" in EVERY build mode |
| `set(v: *Vec, i: usize, p: *const void)` | overwrite element i (checked as `get`) |
| `len(v: *const Vec) usize` | |
| `clear(v: *Vec)` | length 0, capacity kept |
| `reserve(v: *Vec, n: usize)` | capacity for at least n elements in total (exactly n when it grows; never shrinks); a byte size past `usize` panics "out of memory" |
| `free(v: *Vec)` | release the buffer; `*v` is empty (same `elem`) and reusable |

## std/map

`map.Map` maps `str` keys (bytes; the map keeps its own heap copy of every
key) to values of a fixed size, by open addressing - linear probing over a
power-of-two table - with FNV-1a 64 hashing (the full hash is kept per slot,
so a probe compares keys only on a hash match). The table doubles (initial
capacity 16) before an insert would make `len * 4 > cap * 3` (load factor
0.75). Removal is **backward-shift deletion**: the entries after the removed
one in its probe run move back into the hole, so there are no tombstones and
lookups stay correct and short under any churn. Record `{slots, vals, len,
cap, elem}` (read `len`; the rest is private); `@PLAIN ZERO` is not a usable
Map (element size 0); start from `map.init`. Iteration order is unspecified;
a `put` that overwrites an existing key never grows the table, so it is fine
during iteration; an insert of a new key or a remove invalidates iterators.
Value pointers are valid until the next insert, remove or free, but may be
passed TO `put` (`put(&m, "b", get(&m, "a"))` copies a's value even when the
insert grows the table); a key may likewise be a view of one of the map's
own keys (from `next`). put / get /
has / remove are O(1) expected (O(len(key)) for hashing and comparing).

| Function | |
|---|---|
| `init(elem_size: usize) Map` | empty, no allocation; 0 panics ("map.init: element size 0") |
| `put(m: *Map, key: str, val: *const void)` | insert or overwrite, copying the key bytes and `elem` value bytes |
| `get(m: *Map, key: str) *void` | the value's address, null (`@PLAIN ZERO`) when absent |
| `has(m: *Map, key: str) bool` | |
| `remove(m: *Map, key: str) bool` | true when the key was there |
| `len(m: *const Map) usize` | |
| `iter(m: *Map) Iter` | an iterator (`map.Iter` record) at the start |
| `next(it: *Iter, key: *str, val: **void) bool` | the next entry: `*key` a view of the map's copy of the key, `*val` the value's address; false when done |
| `free(m: *Map)` | release everything; `*m` is empty (same `elem`) and reusable |

## std/arena

`arena.Arena` hands out zeroed memory from chunks and frees it all at once
(record `{first, cur, last, chunk}`, fields private; `@PLAIN ZERO` is a
usable arena with 64 KiB chunks). Allocations go into the current chunk; one
that does not fit moves on to the next kept chunk that fits (after a
`reset`) or to a new chunk of `max(chunk_size, size + align)` bytes. Never
pass an arena allocation to `YOU'VE JUST BEEN ERASED` / `mem.free`.

| Function | |
|---|---|
| `init(chunk_size: usize) Arena` | no allocation yet; chunk_size 0 means 64 KiB |
| `alloc(a: *Arena, size: usize, align: usize) *void` | zeroed, aligned to `align` (a power of two up to 4096, else a panic "arena.alloc: bad alignment"), never null (size 0 too); a request larger than a chunk gets a chunk of its own |
| `alloc_str(a: *Arena, s: str) str` | a copy of `s` in the arena |
| `reset(a: *Arena)` | forget every allocation; memory is kept for reuse (and zeroed again when handed out) |
| `free(a: *Arena)` | release every chunk; `*a` is empty and reusable |

## std/libc/posix

Bindings with the exact C prototypes (checked by `make test-headers`
against `<spawn.h>`, `<sys/wait.h>`, `<time.h>`, `<unistd.h>` on macOS and
glibc; opaque records and `timespec` mapped to the real C types like `FILE`;
where a C type differs between the libcs - `posix_spawn_file_actions_t` is
`void *` on macOS and a struct on glibc, `clockid_t` an enum on macOS - the
binding picks its ArnoldC spelling with a compile-time if on `@os`, and only
the spellings below the qualifier `posix.` are fixed):

- `posix_spawnp(pid: *c_int, file: *const c_char, file_actions: *const posix_spawn_file_actions_t, attrp: *const posix_spawnattr_t, argv: *const *c_char, envp: *const *c_char) c_int`
  (std passes null file actions and attributes; `pid_t` is `int` on both)
- `waitpid(pid: c_int, status: *c_int, options: c_int) c_int`
- `environ: **c_char` (the environment for `posix_spawnp`)
- `timespec` record `{tv_sec: c_long, tv_nsec: c_long}` and
  `clock_gettime(clk: clockid, ts: *timespec) c_int`, with `CLOCK_REALTIME`
  (0) and `CLOCK_MONOTONIC` (macOS 6, Linux 1) chosen by a compile-time if
  on `@os`. Pitfall: `clockid_t` is `int` on glibc but an enum on macOS
  (compatible with `unsigned int`), so the parameter type is picked per
  `@os` too (a typedef `clockid`).
- `getpid() c_int`, `access(path: *const c_char, mode: c_int) c_int` with
  `F_OK` (0), `X_OK` (1), `W_OK` (2), `R_OK` (4), `unlink(path: *const
  c_char) c_int`, and `WNOHANG` (1) for `waitpid`.
- `make test-headers` maps `timespec` to the real `struct timespec` and
  checks its size, alignment, every field offset and every field's C type
  (`_Generic`), besides every prototype and constant.

## Tests

Each module has its own tests written in ArnoldC under
`tests/std/<module>/*.arnoldc` (`tests/std/libc/` for the posix bindings),
run by `make test` (the runner walks `tests/`) and by `make test-std`,
using `TRUST ME` assertions plus `// EXPECT-STDOUT:` (and `.in` / `.out`
sidecars where the bytes cannot be written in a directive). They cover
empty inputs, UTF-8 and NUL bytes, huge growth (10^6 pushes, a Builder with
10^6 appends, a buffer resized up to 10^6 bytes), map churn (insert /
remove 10^5 keys against an array model), fs on missing files, empty files,
directories, CRLF files and files without a final newline, os.run of `true`
/ `false` / a missing program / a program reading its arguments / a killed
one, env unset vs empty, `os.args()` in a `-c` object, and every documented
panic (with its position in the std module) at `-O0 --checked` and `-O2
--unchecked`. The clone programs `examples/wc.arnoldc`, `cat.arnoldc` and
`grep_lite.arnoldc` exercise io, fs and str against the system tools
(`make test-clones`).
