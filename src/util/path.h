/* path.h - path joining, normalisation and extension helpers (POSIX '/').
 * All results are allocated from the given arena; pointer-returning helpers
 * without an arena return pointers into their argument. */
#ifndef ARNOLDC_UTIL_PATH_H
#define ARNOLDC_UTIL_PATH_H

#include <stdbool.h>

#include "util/arena.h"

bool path_is_absolute(const char *p);
/* A path made safe to pass as a file argument to another program (cc, or as
 * argv[0] of posix_spawnp): a relative path with no '/' or one starting with
 * '-' gets a "./" prefix, so it is never read as an option and never looked
 * up in $PATH. Other paths are returned unchanged (not copied). */
const char *path_for_argv(Arena *a, const char *p);
/* Join a and b with one '/'. If b is absolute, returns a copy of b. An empty
 * a yields b. Not normalised. */
char *path_join(Arena *a, const char *dir, const char *rel);
/* Lexical normalisation: collapse "//", drop ".", resolve "x/.." pairs;
 * leading ".." of relative paths are kept; "/.." is "/". Never touches the
 * filesystem. "" and "." normalise to ".". A trailing '/' is removed. */
char *path_normalize(Arena *a, const char *p);
/* Last component ("a/b.c" -> "b.c", "a/b/" -> "" ). Pointer into p. */
const char *path_basename(const char *p);
/* Everything before the last '/' ("a/b" -> "a", "b" -> ".", "/b" -> "/"). */
char *path_dirname(Arena *a, const char *p);
/* Extension of the basename including the dot (".arnoldc"), or "" when none.
 * A leading dot of the basename (".profile") is not an extension. Pointer into p. */
const char *path_extension(const char *p);
bool path_has_extension(const char *p, const char *ext);
/* p without its extension ("dir/hello.arnoldc" -> "dir/hello"). */
char *path_strip_extension(Arena *a, const char *p);
/* True if both paths exist and name the same file (same st_dev and st_ino). */
bool path_same_file(const char *a, const char *b);
bool path_exists(const char *p);
bool path_is_dir(const char *p);
/* mkdir -p with mode 0755 (0700 if private_). True if the directory exists
 * afterwards. */
bool path_mkdir_p(Arena *a, const char *p, bool private_);

/* ---- M6 (the module loader, driver/loader.h) ---- */
/* realpath(3) into the arena: the canonical absolute path of an existing
 * file (symlinks, '.' and '..' resolved), or NULL (errno set). */
char *path_realpath(Arena *a, const char *p);
/* What stat(2) says about p (following symlinks): PATH_KIND_NONE when it
 * does not exist (or cannot be examined: *err is errno then), else a
 * regular file, a directory or something else (a FIFO, a device, ...). */
typedef enum PathKind { PATH_KIND_NONE, PATH_KIND_FILE, PATH_KIND_DIR, PATH_KIND_OTHER } PathKind;
PathKind path_kind(const char *p, int *err);

#endif
