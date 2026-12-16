/* emit_header.c - --emit-header=FILE: the C header of a program's @export
 * functions (emit.h "M6", §4.10 "Using ArnoldC from C").
 *
 * The header is self-contained C11 that is also C23 and C++11 (and later)
 * clean (HDR_COMPAT_BEGIN; exports are inside extern "C"): an include
 * guard, <stdint.h>,
 * <stddef.h> and <stdbool.h>, every type reachable by value or pointer from
 * the exported signatures with the SAME names the object uses (the typedef
 * section of emit_types.c, built from a synthetic LProgram whose only
 * functions are the exports, so the names, the dependency order and the
 * layout assertions are exactly the object's), one `#define` per enum member,
 * and one prototype per export. `str` and `[]str` are the runtime's ar_str /
 * ar_str_slice (the object's own spelling), defined here when an exported
 * signature reaches them. The runtime header is not pasted: its
 * attribute macros (AR_PACKED, AR_ALIGNED(n), AR_PACKED_BEGIN / _END) are
 * rewritten to the GNU attributes they stand for.
 *
 * Several headers in one C translation unit (the headers of two objects
 * linked into one program): the include guard carries a hash of the
 * header's contents (two `api.h` of different objects do not shadow each
 * other); the array, slice and fn wrappers have STRUCTURAL names
 * (emit_types.c: the same shape has the same name in every object, other
 * shapes never share one); and every type definition sits in its own
 * definition guard (emit_header_guarded), so a type both headers reach - a
 * record of a module both objects import, a wrapper of the same shape - is
 * defined once, and two different definitions of one name (two root files
 * with the same stem declaring different records of one name) are a precise
 * #error instead of a redefinition or a silent mix-up.
 */
#include "emit/emit.h"

#include <ctype.h>
#include <inttypes.h>
#include <string.h>

#include "compiler.h"
#include "sema/types.h"
#include "util/map.h"
#include "util/path.h"
#include "util/vec.h"

/* "x.h" + the contents -> ARNOLDC_X_H_<16 hex> (emit.h "M6"): headers with
 * one basename (a/api.h, b/api.h) or names that map to the same macro
 * (a-b.h, a_b.h) but different contents get different guards. */
static const char *guard_name(Compiler *c, const char *path, const StrBuf *body) {
    const char *base = path_basename(path && *path ? path : "arnoldc.h");
    StrBuf sb;
    strbuf_init(&sb, &c->arena);
    strbuf_puts(&sb, "ARNOLDC_");
    for (; *base; base++) {
        unsigned char ch = (unsigned char)*base;
        strbuf_push(&sb, (char)(isalnum(ch) && ch < 0x80 ? toupper(ch) : '_'));
    }
    strbuf_printf(&sb, "_%016llx", (unsigned long long)hash_bytes(body->data ? body->data : "", body->len));
    return strbuf_cstr(&sb);
}

void emit_header_guarded(Compiler *c, StrBuf *out, const char *name, const char *body) {
    unsigned long long h = (unsigned long long)hash_bytes(body, strlen(body));
    (void)c;
    strbuf_printf(out, "#ifndef ARNOLDC_DEF_%s\n#define ARNOLDC_DEF_%s 0x%016llxu\n", name, name, h);
    strbuf_puts(out, body);
    strbuf_printf(out,
                  "#elif ARNOLDC_DEF_%s != 0x%016llxu\n"
                  "#error \"%s is defined differently by another ArnoldC header (two modules with the same "
                  "module path, e.g. root files with the same name): use the headers in separate translation units "
                  "or rename one module\"\n"
                  "#endif\n",
                  name, h, name);
}

/* The runtime's str / []str (arnold_rt_api.h, same layout and names). */
static const char AR_STR_DEF[] = "typedef struct ar_str {\n    const uint8_t *ptr;\n    size_t len;\n} ar_str;\n";
static const char AR_STR_SLICE_DEF[] = "typedef struct ar_str_slice {\n    ar_str *ptr;\n    size_t len;\n} ar_str_slice;\n";

/* C and C++ (M6): the header compiles as C11 (and C23) and as C++11 or
 * later, -Wall -Wextra -Wpedantic -Werror, with clang and gcc. The C11
 * spellings the type section uses are not C++ (clang++ -Wpedantic:
 * "_Static_assert is a C11 extension"), and an anonymous struct member is
 * not ISO C++ (it is GNU C++, accepted without a warning after
 * `__extension__`): the type section uses these macros instead, defined
 * here and #undef'd at the end of the header. M9 review: the prototype of a
 * @noreturn export keeps its promise for the host (-Wreturn-type after a
 * call to it): ARNOLDC_H_NORETURN_ is C11's `_Noreturn` (still a keyword in
 * C23) or C++11's `[[noreturn]]`; both go before the declaration. */
static const char HDR_COMPAT_BEGIN[] =
    "#ifdef __cplusplus\n"
    "#define ARNOLDC_H_ASSERT_(e, m) static_assert(e, m)\n"
    "#define ARNOLDC_H_ALIGNOF_(t) alignof(t)\n"
    "#define ARNOLDC_H_ANON_ __extension__\n"
    "#define ARNOLDC_H_NORETURN_ [[noreturn]]\n"
    "#else\n"
    "#define ARNOLDC_H_ASSERT_(e, m) _Static_assert(e, m)\n"
    "#define ARNOLDC_H_ALIGNOF_(t) _Alignof(t)\n"
    "#define ARNOLDC_H_ANON_\n"
    "#define ARNOLDC_H_NORETURN_ _Noreturn\n"
    "#endif\n\n";
static const char HDR_COMPAT_END[] =
    "#undef ARNOLDC_H_ASSERT_\n#undef ARNOLDC_H_ALIGNOF_\n#undef ARNOLDC_H_ANON_\n#undef ARNOLDC_H_NORETURN_\n\n";

/* The typedef section with the runtime's attribute macros spelled out, and
 * the C11-only spellings replaced by HDR_COMPAT_BEGIN's macros. */
static void put_without_rt_macros(StrBuf *out, const char *s) {
    static const char packed_begin[] = "AR_PACKED_BEGIN\n";
    static const char packed_end[] = "AR_PACKED_END\n";
    static const char packed[] = "AR_PACKED ";
    static const char aligned[] = "AR_ALIGNED(";
    static const char sassert[] = "_Static_assert(";
    static const char alignof_[] = "_Alignof(";
    static const char anon_struct[] = "struct {\n";
    static const char anon_union[] = "union {\n";
    bool line_start = true;
    while (*s) {
        if (line_start) {
            /* an anonymous member: `<indent>struct {` / `<indent>union {` */
            const char *t = s;
            while (*t == ' ') t++;
            if (t > s && (strncmp(t, anon_struct, sizeof anon_struct - 1) == 0 ||
                          strncmp(t, anon_union, sizeof anon_union - 1) == 0)) {
                strbuf_append(out, s, (size_t)(t - s));
                strbuf_puts(out, "ARNOLDC_H_ANON_ ");
                s = t;
            }
            line_start = false;
        }
        if (strncmp(s, sassert, sizeof sassert - 1) == 0) {
            strbuf_puts(out, "ARNOLDC_H_ASSERT_(");
            s += sizeof sassert - 1;
        } else if (strncmp(s, alignof_, sizeof alignof_ - 1) == 0) {
            strbuf_puts(out, "ARNOLDC_H_ALIGNOF_(");
            s += sizeof alignof_ - 1;
        } else if (strncmp(s, packed_begin, sizeof packed_begin - 1) == 0) {
            strbuf_puts(out, "#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8\n"
                             "#pragma GCC diagnostic push\n"
                             "#pragma GCC diagnostic ignored \"-Wpacked-not-aligned\"\n"
                             "#endif\n");
            s += sizeof packed_begin - 1;
        } else if (strncmp(s, packed_end, sizeof packed_end - 1) == 0) {
            strbuf_puts(out, "#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8\n"
                             "#pragma GCC diagnostic pop\n"
                             "#endif\n");
            s += sizeof packed_end - 1;
        } else if (strncmp(s, packed, sizeof packed - 1) == 0) {
            strbuf_puts(out, "__attribute__((packed)) ");
            s += sizeof packed - 1;
        } else if (strncmp(s, aligned, sizeof aligned - 1) == 0) {
            const char *close = strchr(s, ')');
            if (!close) break;
            s += sizeof aligned - 1;
            strbuf_puts(out, "__attribute__((aligned(");
            strbuf_append(out, s, (size_t)(close - s));
            strbuf_puts(out, ")))");
            s = close + 1;
        } else {
            line_start = *s == '\n';
            strbuf_push(out, *s++);
            continue;
        }
        /* a replacement may end a line (the pragma blocks) */
        line_start = out->len && out->data[out->len - 1] == '\n';
    }
}

/* Every enum type reachable from t (pointers, arrays, record fields at any
 * depth, fn parameters and results), iteratively; *uses_str / *uses_strs
 * when str / []str is reachable. */
static void collect_enums(Compiler *c, Map *seen, const Type ***todo, const Type ***enums, const Type *t,
                          bool *uses_str, bool *uses_strs) {
    if (t) vec_push(&c->arena, *todo, t);
    while (vec_len(*todo)) {
        const Type *u = type_unqual((*todo)[vec_len(*todo) - 1]);
        uint32_t i;
        vec_truncate(*todo, vec_len(*todo) - 1);
        if (!u || map_has(seen, u)) continue;
        map_put(seen, u, (void *)1);
        switch (u->kind) {
        case TY_ENUM: vec_push(&c->arena, *enums, u); break;
        case TY_STR: *uses_str = true; break;
        case TY_SLICE:
            if (u->elem && type_unqual(u->elem)->kind == TY_STR) *uses_strs = true;
            vec_push(&c->arena, *todo, u->elem);
            break;
        case TY_PTR: case TY_ARRAY: vec_push(&c->arena, *todo, u->elem); break;
        case TY_STRUCT: case TY_UNION:
            for (i = 0; u->rec && i < u->rec->nfields; i++) vec_push(&c->arena, *todo, u->rec->fields[i].type);
            break;
        case TY_FN:
            for (i = 0; i < u->nparams; i++) vec_push(&c->arena, *todo, u->params[i]);
            vec_push(&c->arena, *todo, u->elem);
            break;
        default: break;
        }
    }
}

static bool c_identifier(const char *s) {
    if (!s || !*s || isdigit((unsigned char)*s)) return false;
    for (; *s; s++)
        if (!(isalnum((unsigned char)*s) || *s == '_') || (unsigned char)*s >= 0x80) return false;
    return true;
}

/* `#define <typedef>_<MEMBER> ((<typedef>)V)` for every member (decision:
 * macros, a C enum constant must fit `int`). */
static void emit_enum_macros(Compiler *c, StrBuf *out, const Type *e) {
    const char *tn = emit_c_type(c, e);
    const Type *base = e->elem;
    uint32_t i;
    if (!e->enm) return;
    for (i = 0; i < e->enm->nmembers; i++) {
        const EnumMemberInfo *m = &e->enm->members[i];
        uint64_t b = m->bits;
        if (!c_identifier(m->name)) {
            strbuf_printf(out, "/* member %u of %s has no C name */\n", (unsigned)i, tn);
            continue;
        }
        strbuf_printf(out, "#define %s_%s ((%s)", tn, m->name, tn);
        if (type_is_signed(base)) {
            unsigned w = type_bits(base);
            int64_t v;
            if (w && w < 64 && ((b >> (w - 1)) & 1)) b |= ~((UINT64_C(1) << w) - 1);
            memcpy(&v, &b, sizeof v);
            if (v == INT64_MIN) strbuf_puts(out, "(-9223372036854775807LL - 1)");
            else if (v < 0) strbuf_printf(out, "(%" PRId64 "LL)", v);
            else strbuf_printf(out, "%" PRId64 "LL", v);
        } else {
            strbuf_printf(out, "%" PRIu64 "ULL", b);
        }
        strbuf_puts(out, ")\n");
    }
}

/* `R c_name(P...)` with the exact C spellings of the signature (M9 review:
 * after ARNOLDC_H_NORETURN_ for a @noreturn export). */
static void emit_proto(Compiler *c, StrBuf *out, const LFunc *f) {
    const FuncSig *sig = f->sig;
    uint32_t i;
    const Type *r = sig ? type_unqual(sig->ret) : NULL;
    if (f->noreturn) strbuf_puts(out, "ARNOLDC_H_NORETURN_ ");
    strbuf_printf(out, "%s %s(", !r || r->kind == TY_VOID ? "void" : emit_c_type(c, r),
                  f->c_name ? f->c_name : f->name ? f->name : "?");
    if (!sig || sig->nparams == 0) strbuf_puts(out, "void");
    for (i = 0; sig && i < sig->nparams; i++) {
        if (i) strbuf_puts(out, ", ");
        strbuf_puts(out, emit_c_type(c, type_unqual(sig->params[i])));
    }
    if (sig && sig->variadic && sig->nparams) strbuf_puts(out, ", ...");
    strbuf_puts(out, ");\n");
}

bool emit_header(Compiler *c, const LProgram *p, const char *header_path, StrBuf *out) {
    const char *guard;
    LProgram syn;
    StrBuf types, body;
    Map seen;
    bool uses_str = false, uses_strs = false;
    const Type **todo = NULL, **enums = NULL;
    size_t i, k, nexp = 0;
    /* a synthetic program: the exports' signatures as the only roots of
     * the type section */
    memset(&syn, 0, sizeof syn);
    syn.module_path = "";
    syn.src = p->src;
    map_init(&seen, &c->arena);
    for (i = 0; i < vec_len(p->funcs); i++) {
        const LFunc *f = p->funcs[i];
        LFunc *g;
        if (f->linkage != LLINK_EXPORT || !f->sig) continue;
        nexp++;
        g = ARENA_NEW(&c->arena, LFunc);
        g->name = f->name;
        g->linkage = LLINK_EXTERN; /* types from its signature (emit_types_section) */
        g->sig = f->sig;
        g->ret = f->ret;
        g->ret_sty = f->ret_sty;
        vec_push(&c->arena, syn.funcs, g);
        collect_enums(c, &seen, &todo, &enums, f->sig->ret, &uses_str, &uses_strs);
        for (k = 0; k < f->sig->nparams; k++)
            collect_enums(c, &seen, &todo, &enums, f->sig->params[k], &uses_str, &uses_strs);
    }
    strbuf_init(&types, &c->arena);
    emit_types_section_guarded(c, &syn, &types);

    /* everything below the include guard, then the guard from its hash */
    strbuf_init(&body, &c->arena);
    strbuf_puts(&body, "#include <stdint.h>\n#include <stddef.h>\n#include <stdbool.h>\n\n");
    strbuf_puts(&body, HDR_COMPAT_BEGIN);
    if (uses_str || uses_strs) {
        emit_header_guarded(c, &body, "ar_str", AR_STR_DEF);
        if (uses_strs) emit_header_guarded(c, &body, "ar_str_slice", AR_STR_SLICE_DEF);
        strbuf_push(&body, '\n');
    }
    if (types.len) {
        put_without_rt_macros(&body, strbuf_cstr(&types));
        strbuf_push(&body, '\n');
    }
    if (vec_len(enums)) {
        /* by Type.id: deterministic */
        for (i = 1; i < vec_len(enums); i++)
            for (k = i; k > 0 && enums[k - 1]->id > enums[k]->id; k--) {
                const Type *t = enums[k];
                enums[k] = enums[k - 1];
                enums[k - 1] = t;
            }
        for (i = 0; i < vec_len(enums); i++) {
            StrBuf mb;
            strbuf_init(&mb, &c->arena);
            emit_enum_macros(c, &mb, enums[i]);
            if (mb.len)
                emit_header_guarded(c, &body, arena_printf(&c->arena, "%s_MEMBERS", emit_c_type(c, enums[i])),
                                    strbuf_cstr(&mb));
        }
        strbuf_push(&body, '\n');
    }
    /* C linkage for C++ hosts: exports are plain C symbols */
    if (nexp) strbuf_puts(&body, "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n");
    for (i = 0; i < vec_len(p->funcs); i++)
        if (p->funcs[i]->linkage == LLINK_EXPORT && p->funcs[i]->sig) emit_proto(c, &body, p->funcs[i]);
    if (nexp) strbuf_puts(&body, "\n#ifdef __cplusplus\n}\n#endif\n\n");
    strbuf_puts(&body, HDR_COMPAT_END);
    guard = guard_name(c, header_path, &body);

    strbuf_puts(out, "/* Generated by arnoldc " ARNOLDC_VERSION " (--emit-header). Do not edit.\n");
    strbuf_puts(out, " * Link the object with the ArnoldC runtime: cc host.c prog.o -L<dir> -larnold_rt -lm\n");
    strbuf_puts(out, " * (`arnoldc --print-runtime` prints the path of libarnold_rt.a). */\n");
    strbuf_printf(out, "#ifndef %s\n#define %s\n\n", guard, guard);
    strbuf_append(out, body.data ? body.data : "", body.len);
    strbuf_printf(out, "#endif /* %s */\n", guard);
    return true;
}
