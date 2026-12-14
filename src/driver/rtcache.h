/* rtcache.h - embedded runtime sources and the compiled-runtime cache (§2).
 *
 * runtime/arnold_rt.c and runtime/arnold_rt_api.h are embedded in the
 * compiler binary by tools/embed.c, which generates build/gen/embedded.c
 * defining exactly:
 *
 *     const EmbeddedFile embedded_files[] = { {"runtime/arnold_rt_api.h", data, len}, ... };
 *     const size_t embedded_files_count;
 *
 * (names are the repo-relative paths given on embed's command line; data is
 * NUL-terminated, len excludes the NUL). embedded_find is implemented in
 * rtcache.c.
 *
 * The runtime object is compiled on first use into the cache directory
 * ($XDG_CACHE_HOME/arnoldc, else ~/Library/Caches/arnoldc on macOS,
 * ~/.cache/arnoldc elsewhere), named by a key hashing the compiler version,
 * cc identity (path as run, its realpath, --version), target triple,
 * sanitizer flags, the environment variables the C compiler reads that
 * change its output (M6: MACOSX_DEPLOYMENT_TARGET and the other Apple
 * deployment targets, SDKROOT, DEVELOPER_DIR, CPATH, C_INCLUDE_PATH,
 * CCC_OVERRIDE_OPTIONS, GCC_EXEC_PREFIX, COMPILER_PATH), -g, -O and every
 * other codegen flag. It is written to a temporary file in the same
 * directory and published with rename(2), so concurrent cold builds never see
 * a torn file. A `.arnold_rt-*.tmp-*` file left behind by a killed build
 * (SIGKILL; other signals are cleaned up) is removed by a later cold build
 * once it is an hour old. Without a writable cache the runtime is built into
 * the build's temp dir as <tmp>/rt/arnold_rt.o (warning W0638, off by default:
 * -Wruntime-cache).
 */
#ifndef ARNOLDC_DRIVER_RTCACHE_H
#define ARNOLDC_DRIVER_RTCACHE_H

#include <stddef.h>
#include <stdint.h>

#include "driver/cc.h"

struct Compiler;

typedef struct EmbeddedFile {
    const char *name;  /* "runtime/arnold_rt.c" */
    const char *data;  /* NUL-terminated */
    size_t len;        /* excluding the NUL */
} EmbeddedFile;

extern const EmbeddedFile embedded_files[];
extern const size_t embedded_files_count;

/* NULL if not embedded. */
const EmbeddedFile *embedded_find(const char *name);

/* Cache directory (created if needed), or NULL if none is writable. */
const char *rtcache_dir(struct Compiler *c);
/* Key for the current options + compiler (see above). */
uint64_t rtcache_key(struct Compiler *c, const CcInfo *cc);
/* Path of a compiled arnold_rt.o matching the key: cached, freshly built and
 * atomically published, or built inside tmp_dir as a fallback. NULL (with a
 * diagnostic, E0635) on failure. */
const char *rtcache_runtime_object(struct Compiler *c, const CcInfo *cc, const char *tmp_dir);

/* M6 (§4.10, decision (k); P3): the runtime as a static archive,
 * libarnold_rt.a, built from the same object (key: rtcache_key plus the
 * archive kind) with `ar rcs` (`ar` from the same toolchain directory as
 * cc when present, else $AR, else `ar` in PATH) as
 * <cache>/rt-<key>/libarnold_rt.a (one directory per key, so a host can
 * link `-L<that dir> -larnold_rt`), written to a mkstemp file in that
 * directory and published by the same atomic rename. Without a writable
 * cache: <tmp>/rt/libarnold_rt.a. The driver links
 * executables and -c hosts against it, `arnoldc --print-runtime` prints its
 * path (building it if needed; exit 0), and `make install` installs a copy
 * as $(DESTDIR)$(PREFIX)/lib/libarnold_rt.a. Two ArnoldC objects in one
 * host program share it (the runtime's global state lives only here). NULL
 * (E0635) on failure. */
const char *rtcache_runtime_archive(struct Compiler *c, const CcInfo *cc, const char *tmp_dir);

#endif
