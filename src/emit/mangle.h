/* mangle.h - injective C names (§4.9). mangle.c.
 *
 * Global (function/global/const) names:
 *     a_ <seg(module component)>* "__" <seg(name)>
 * where seg(s) = <decimal length of enc(s)> enc(s), and enc doubles every '_'
 * and writes every byte outside [A-Za-z0-9] -- and a leading digit -- as
 * "_x" + two lower-case hex digits. Examples (§4.9, §10):
 *     module "net/proto-v2", name "send_all" -> a_3net11proto_x2dv2__9send__all
 *     module "mod",          name "f"        -> a_3mod__1f
 *     module "" (main file), name "f"        -> a___1f
 * Module paths are split on '/'; empty components are skipped.
 * Because every segment is length-delimited, the mapping is injective and
 * mangle_parse_global inverts it.
 *
 * Other namespaces: locals/params "v_<name>", fields "f_<name>", generated
 * types "t_<...>". The IT'S SHOWTIME function is MANGLE_MAIN_FUNC (cannot
 * collide: after "a_" a global always has a digit or "__"+digit). Extern and
 * @export names are emitted unmangled (validated by sema, E0623).
 */
#ifndef ARNOLDC_EMIT_MANGLE_H
#define ARNOLDC_EMIT_MANGLE_H

#include <stdbool.h>
#include <stddef.h>

#include "util/arena.h"
#include "util/strbuf.h"

#define MANGLE_MAIN_FUNC "a__showtime"

/* Append seg(s) (length prefix + encoding) to sb. */
void mangle_segment(StrBuf *sb, const char *s, size_t len);
/* Full global name; module_path may be NULL or "" for the main file. */
const char *mangle_global(Arena *a, const char *module_path, const char *name);
/* M3: the C name of a global VARIABLE: "a_g" + the same <seg(module
 * component)>* "__" <seg(name)> (module "" name "g" -> a_g__1g). A function
 * and a global may share a source name (W0205 only), so their C names
 * differ; after "a_" a function name has a digit or "__" and the generated
 * temps / labels / renamed locals have "t<digit>", "L<digit>", "l<digit>",
 * so "a_g" + digit-or-"__" collides with nothing. */
const char *mangle_global_var(Arena *a, const char *module_path, const char *name);
/* "v_<name>", "f_<name>", "t_<name>" (name must be a valid identifier). M5:
 * record fields are emitted as mangle_field ("f_x"; anonymous members have
 * no C name at all: C11 anonymous struct / union members). mangle_type is
 * NOT used for user types: "t_" + an arbitrary user name could meet the
 * generated "t_A<id>" names (a record named A12); use mangle_user_type. */
const char *mangle_local(Arena *a, const char *name);
const char *mangle_field(Arena *a, const char *name);
const char *mangle_type(Arena *a, const char *name);
/* M5: the C typedef name of a user record or enum (§4.9 "generated type
 * names use t_"): "t_" <seg(module component)>* "__" <seg(name)>, e.g.
 * module "" name "Point" -> t___5Point. Injective (length-delimited
 * segments) and disjoint from every generated type name, which has a
 * capital letter right after "t_": t_A<id> arrays, t_S<id> slices, t_P<id>
 * pointer-chain cuts, t_F<id> function types (emit.h "M5"). */
const char *mangle_user_type(Arena *a, const char *module_path, const char *name);

/* Inverse of mangle_global, for round-trip tests and debugging.
 * On success *module_path is the '/'-joined components ("" if none) and
 * *name the declared name, both arena strings. Returns false on any input
 * that mangle_global cannot produce. */
bool mangle_parse_global(Arena *a, const char *mangled, const char **module_path, const char **name);

/* True if `name` may NOT be used as an unmangled C symbol (extern or @export
 * name, §4.9, E0623 from M6): it starts with "ar_" (runtime) or one of the
 * generated prefixes "a_", "v_", "f_", "t_", is "main", is a C11 keyword, or
 * is an identifier/macro defined by <stdint.h>, <stddef.h>, <stdbool.h> or
 * <stdarg.h>. */
bool mangle_is_reserved_c_name(const char *name);

#endif
