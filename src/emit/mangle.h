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
 * generated "t_A_<h>" names (a record named A12); use mangle_user_type. */
const char *mangle_local(Arena *a, const char *name);
const char *mangle_field(Arena *a, const char *name);
const char *mangle_type(Arena *a, const char *name);
/* M5: the C typedef name of a user record or enum (§4.9 "generated type
 * names use t_"): "t_" <seg(module component)>* "__" <seg(name)>, e.g.
 * module "" name "Point" -> t___5Point. Injective (length-delimited
 * segments) and disjoint from every generated type name, which has a
 * capital letter right after "t_": t_A_<h> arrays, t_S_<h> slices, t_P_<h>
 * pointer-chain cuts, t_F_<h> function types (emit.h "M5"). */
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
 * <stdarg.h>. M6: also the "AR_" prefix (the attribute and stream macros of
 * arnold_rt_api.h, e.g. AR_EXPORT, would expand inside the prototype).
 * == mangle_reserved_c_name_reason(name, false) != NULL. */
bool mangle_is_reserved_c_name(const char *name);

/* M6 (E0623, shared by sema): why `name` cannot be an unmangled C symbol, as
 * a static phrase for the message ("starts with `ar_`, the runtime's
 * prefix", "is the generated C entry point `main`", "is a C keyword", "is
 * defined by <stdint.h>", ...), or NULL when it can. allow_runtime_prefix:
 * the declaration is in a module loaded from the embedded std (or
 * ARNOLDC_STD; AstModule.is_std), which may bind the runtime's own ar_
 * shims (ar_stdout, ar_errno_get, ...) - exempt from the "ar_" rule ONLY. */
const char *mangle_reserved_c_name_reason(const char *name, bool allow_runtime_prefix);
/* M6 (E0623): the names the C compilers reserve or predefine are part of
 * the rule above as well: C11 _Pragma and the later / vendor `_X` keywords,
 * GNU and clang keywords (`__asm`, `__typeof`, `__int128`, `__weak`, ...),
 * every `__` + upper-case letter name and every `__name__` (predefined
 * macros: __FILE__, __func__, __GNUC__, __clang__, ...), `__..._t` (libc
 * internal typedefs pulled in by <stdint.h>), the prefixes `__builtin_`,
 * `__has_`, `__is_`, `__arm_`, `__sync_`, `__atomic_`, `__c11_atomic_`,
 * `__darwin_` and Apple clang's predefined `TARGET_OS_` / `TARGET_IPHONE_`
 * / `TARGET_CPU_` / `TARGET_RT_` macros. Other `__name` symbols (macOS
 * `__error`, glibc `__errno_location`) stay bindable as externs. */

/* M6 (E0623, decision (e)): also the C23 keywords (alignas alignof
 * constexpr nullptr static_assert thread_local typeof typeof_unqual; bool
 * true false _BitInt _Decimal32/64/128 are in the lists above) and the
 * names C23's <stddef.h> (nullptr_t, unreachable) and <stdint.h> (the
 * *_WIDTH macros) add: the generated C is C11, but the --emit-header
 * header and a host's C may be compiled as C23. mangle_c23_names lists
 * them (unit tests). */
const char *const *mangle_c23_names(size_t *n);

/* M6: is `name` an ASCII C identifier ([A-Za-z_][A-Za-z0-9_]*)? (E0627 for
 * an `@export("name")` string that is not.) */
bool mangle_is_c_identifier(const char *name);

/* M6 (E0623 for an @export C name, which the program DEFINES): the reason
 * of mangle_reserved_c_name_reason(name, false), plus every identifier C11
 * 7.1.3 reserves to the implementation (`__name`, `_Name`), plus every C++
 * keyword and alternative operator spelling (C++20: class, new, delete,
 * template, and, or, not, ...; the header is included by C++ hosts, inside
 * extern "C"; mangle_cxx_keywords lists them). NULL: fine. */
const char *const *mangle_cxx_keywords(size_t *n);
const char *mangle_export_c_name_reason(const char *name);

/* ---- M6: module mangling paths (§4.9, decision (d)) ---------------------------
 * The loader gives every module a NATURAL mangling path: the root module its
 * file stem ("prog" when the stem is empty, "." or ".."), every other
 * module the normalised spelling of the import that first loaded it,
 * without ".arnoldc", without a leading "/" or "./" ("net/proto",
 * "std/libc/stdio", "../shared/util"). Natural paths never contain a "."
 * component (path_normalize removes them; the root stem rule above).
 * Two DIFFERENT modules may get the same natural path (`util` imported
 * relatively from two directories, or the root `main.arnoldc` and an
 * imported `main`), so mangle_disambiguate_module_paths makes them
 * injective deterministically: in load order, the k-th module (k >= 2)
 * whose natural path equals an earlier one's gets k - 1 extra "/."
 * components ("util" -> "util/." -> "util/./."). Since no natural path
 * contains a "." component and mangle_global encodes "." as its own
 * length-prefixed segment (`4_x2e`), the resulting C names are distinct
 * from every natural one and from each other: injective across the whole
 * program (unit-tested in test_mangle.c). */
/* paths[i] (arena strings, load order) are replaced in place. */
void mangle_disambiguate_module_paths(Arena *a, const char **paths, size_t n);

#endif
