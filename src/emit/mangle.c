/* mangle.c - injective C names (§4.9). See mangle.h for the scheme. */
#include "emit/mangle.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static bool is_alpha(unsigned char ch) { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z'); }
static bool is_digit(unsigned char ch) { return ch >= '0' && ch <= '9'; }
static bool is_alnum(unsigned char ch) { return is_alpha(ch) || is_digit(ch); }

static const char HEX[] = "0123456789abcdef";

/* Encoded length of s (without the length prefix). */
static size_t enc_len(const char *s, size_t len) {
    size_t i, n = 0;
    for (i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '_') n += 2;
        else if (is_alnum(ch) && !(i == 0 && is_digit(ch))) n += 1;
        else n += 4;
    }
    return n;
}

static void enc_append(StrBuf *sb, const char *s, size_t len) {
    size_t i;
    for (i = 0; i < len; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch == '_') {
            strbuf_append(sb, "__", 2);
        } else if (is_alnum(ch) && !(i == 0 && is_digit(ch))) {
            strbuf_push(sb, (char)ch);
        } else {
            char esc[4];
            esc[0] = '_';
            esc[1] = 'x';
            esc[2] = HEX[ch >> 4];
            esc[3] = HEX[ch & 15];
            strbuf_append(sb, esc, 4);
        }
    }
}

void mangle_segment(StrBuf *sb, const char *s, size_t len) {
    strbuf_printf(sb, "%zu", enc_len(s, len));
    enc_append(sb, s, len);
}

/* "a_" + kind + seg(module component)* + "__" + seg(name); kind is "" for
 * functions and "g" for global variables (M3). */
static const char *mangle_prefixed_level(Arena *a, const char *prefix, const char *kind, const char *module_path,
                                         const char *name) {
    StrBuf sb;
    strbuf_init(&sb, a);
    strbuf_puts(&sb, prefix);
    strbuf_puts(&sb, kind);
    if (module_path) {
        const char *p = module_path;
        while (*p) {
            const char *slash = strchr(p, '/');
            size_t n = slash ? (size_t)(slash - p) : strlen(p);
            if (n > 0) mangle_segment(&sb, p, n);
            if (!slash) break;
            p = slash + 1;
        }
    }
    strbuf_puts(&sb, "__");
    mangle_segment(&sb, name ? name : "", name ? strlen(name) : 0);
    return strbuf_cstr(&sb);
}

static const char *mangle_module_level(Arena *a, const char *kind, const char *module_path, const char *name) {
    return mangle_prefixed_level(a, "a_", kind, module_path, name);
}

/* M5: "t_" + seg(module component)* + "__" + seg(name). */
const char *mangle_user_type(Arena *a, const char *module_path, const char *name) {
    return mangle_prefixed_level(a, "t_", "", module_path, name);
}

const char *mangle_global(Arena *a, const char *module_path, const char *name) {
    return mangle_module_level(a, "", module_path, name);
}

const char *mangle_global_var(Arena *a, const char *module_path, const char *name) {
    return mangle_module_level(a, "g", module_path, name);
}

static bool is_identifier(const char *s) {
    size_t i;
    if (!s || !*s) return false;
    if (!(is_alpha((unsigned char)s[0]) || s[0] == '_')) return false;
    for (i = 1; s[i]; i++)
        if (!(is_alnum((unsigned char)s[i]) || s[i] == '_')) return false;
    return true;
}

/* "<p>_" + name. Names are identifiers by construction (the lexer and sema
 * guarantee it). Anything else is encoded defensively as "a_<p>_" + seg(name):
 * still a C identifier, and unable to collide with a global (after "a_" a
 * global has a digit or "__") or with any "<p>_<identifier>" name. */
static const char *prefixed(Arena *a, char p, const char *name) {
    StrBuf sb;
    strbuf_init(&sb, a);
    if (is_identifier(name)) {
        strbuf_push(&sb, p);
        strbuf_push(&sb, '_');
        strbuf_puts(&sb, name);
    } else {
        strbuf_puts(&sb, "a_");
        strbuf_push(&sb, p);
        strbuf_push(&sb, '_');
        mangle_segment(&sb, name ? name : "", name ? strlen(name) : 0);
    }
    return strbuf_cstr(&sb);
}

const char *mangle_local(Arena *a, const char *name) { return prefixed(a, 'v', name); }
const char *mangle_field(Arena *a, const char *name) { return prefixed(a, 'f', name); }
const char *mangle_type(Arena *a, const char *name) { return prefixed(a, 't', name); }

/* ---- inverse --------------------------------------------------------------- */

static int hex_val(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1; /* upper case is never produced */
}

/* Parse one segment at *pp: decimal length (no leading zeros unless "0"),
 * then that many encoded bytes, decoded canonically into out. */
static bool parse_segment(const char **pp, StrBuf *out) {
    const char *p = *pp;
    size_t n = 0, start_len;
    const char *end;
    if (!is_digit((unsigned char)*p)) return false;
    if (*p == '0' && is_digit((unsigned char)p[1])) return false; /* leading zero */
    while (is_digit((unsigned char)*p)) {
        if (n > (SIZE_MAX - 9) / 10) return false;
        n = n * 10 + (size_t)(*p - '0');
        p++;
    }
    if (strlen(p) < n) return false;
    end = p + n;
    start_len = out->len;
    while (p < end) {
        unsigned char ch = (unsigned char)*p;
        bool first = out->len == start_len;
        if (ch == '_') {
            if (p + 1 >= end) return false;
            if (p[1] == '_') {
                strbuf_push(out, '_');
                p += 2;
            } else if (p[1] == 'x') {
                int hi, lo;
                unsigned char b;
                if (p + 4 > end) return false;
                hi = hex_val(p[2]);
                lo = hex_val(p[3]);
                if (hi < 0 || lo < 0) return false;
                b = (unsigned char)(hi * 16 + lo);
                /* canonical: only bytes that must be escaped are escaped */
                if (b == '_') return false;
                if (is_alnum(b) && !(first && is_digit(b))) return false;
                strbuf_push(out, (char)b);
                p += 4;
            } else {
                return false;
            }
        } else if (is_alnum(ch)) {
            if (first && is_digit(ch)) return false; /* leading digit must be escaped */
            strbuf_push(out, (char)ch);
            p++;
        } else {
            return false;
        }
    }
    *pp = p;
    return true;
}

bool mangle_parse_global(Arena *a, const char *mangled, const char **module_path, const char **name) {
    const char *p;
    StrBuf mod, nm, seg;
    if (!mangled || strncmp(mangled, "a_", 2) != 0) return false;
    p = mangled + 2;
    strbuf_init(&mod, a);
    strbuf_init(&nm, a);
    strbuf_init(&seg, a);
    while (is_digit((unsigned char)*p)) {
        size_t k;
        strbuf_clear(&seg);
        if (!parse_segment(&p, &seg)) return false;
        if (seg.len == 0) return false; /* empty components are skipped by mangle_global */
        for (k = 0; k < seg.len; k++)
            if (seg.data[k] == '/' || seg.data[k] == '\0') return false;
        if (mod.len) strbuf_push(&mod, '/');
        strbuf_append(&mod, seg.data, seg.len);
    }
    if (p[0] != '_' || p[1] != '_') return false;
    p += 2;
    if (!parse_segment(&p, &nm)) return false;
    if (*p != '\0') return false;
    if (memchr(strbuf_cstr(&nm), '\0', nm.len)) return false; /* not representable as a C string */
    *module_path = strbuf_cstr(&mod);
    *name = strbuf_cstr(&nm);
    return true;
}

/* ---- reserved C names (E0623) ------------------------------------------- */

static const char *const RESERVED_C_NAMES[] = {
    /* C11 keywords */
    "auto", "break", "case", "char", "const", "continue", "default", "do", "double", "else",
    "enum", "extern", "float", "for", "goto", "if", "inline", "int", "long", "register",
    "restrict", "return", "short", "signed", "sizeof", "static", "struct", "switch", "typedef",
    "union", "unsigned", "void", "volatile", "while", "_Alignas", "_Alignof", "_Atomic", "_Bool",
    "_Complex", "_Generic", "_Imaginary", "_Noreturn", "_Static_assert", "_Thread_local",
    /* the generated C entry point */
    "main",
    /* <stdbool.h> */
    "bool", "true", "false", "__bool_true_false_are_defined",
    /* <stddef.h> */
    "NULL", "offsetof", "ptrdiff_t", "size_t", "max_align_t", "wchar_t",
    /* <stdarg.h> */
    "va_list", "va_start", "va_arg", "va_end", "va_copy",
    /* <stdint.h> types */
    "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "int_least8_t", "int_least16_t", "int_least32_t", "int_least64_t",
    "uint_least8_t", "uint_least16_t", "uint_least32_t", "uint_least64_t",
    "int_fast8_t", "int_fast16_t", "int_fast32_t", "int_fast64_t",
    "uint_fast8_t", "uint_fast16_t", "uint_fast32_t", "uint_fast64_t",
    "intptr_t", "uintptr_t", "intmax_t", "uintmax_t",
    /* <stdint.h> macros */
    "INT8_MIN", "INT16_MIN", "INT32_MIN", "INT64_MIN", "INT8_MAX", "INT16_MAX", "INT32_MAX",
    "INT64_MAX", "UINT8_MAX", "UINT16_MAX", "UINT32_MAX", "UINT64_MAX",
    "INT_LEAST8_MIN", "INT_LEAST16_MIN", "INT_LEAST32_MIN", "INT_LEAST64_MIN",
    "INT_LEAST8_MAX", "INT_LEAST16_MAX", "INT_LEAST32_MAX", "INT_LEAST64_MAX",
    "UINT_LEAST8_MAX", "UINT_LEAST16_MAX", "UINT_LEAST32_MAX", "UINT_LEAST64_MAX",
    "INT_FAST8_MIN", "INT_FAST16_MIN", "INT_FAST32_MIN", "INT_FAST64_MIN",
    "INT_FAST8_MAX", "INT_FAST16_MAX", "INT_FAST32_MAX", "INT_FAST64_MAX",
    "UINT_FAST8_MAX", "UINT_FAST16_MAX", "UINT_FAST32_MAX", "UINT_FAST64_MAX",
    "INTPTR_MIN", "INTPTR_MAX", "UINTPTR_MAX", "INTMAX_MIN", "INTMAX_MAX", "UINTMAX_MAX",
    "PTRDIFF_MIN", "PTRDIFF_MAX", "SIG_ATOMIC_MIN", "SIG_ATOMIC_MAX", "SIZE_MAX",
    "WCHAR_MIN", "WCHAR_MAX", "WINT_MIN", "WINT_MAX",
    "INT8_C", "INT16_C", "INT32_C", "INT64_C", "UINT8_C", "UINT16_C", "UINT32_C", "UINT64_C",
    "INTMAX_C", "UINTMAX_C",
};

/* Index of the first name of each group in RESERVED_C_NAMES (for the
 * E0623 reason): keywords, main, stdbool, stddef, stdarg, stdint. */
static const char *reserved_group(size_t i) {
    if (i < 44) return "is a C keyword";
    if (i == 44) return "is the generated C entry point `main`";
    if (i < 49) return "is defined by <stdbool.h>";
    if (i < 55) return "is defined by <stddef.h>";
    if (i < 60) return "is defined by <stdarg.h>";
    return "is defined by <stdint.h>";
}

/* M6: names the C compilers themselves reserve or predefine in -std=c11
 * (checked against `cc -std=c11 -dM -E` of an empty TU on Apple clang and
 * gcc 14 / glibc): keywords beyond C11's list (C11 _Pragma, later and
 * vendor `_X` keywords), GNU / clang keywords spelled with two leading
 * underscores, and the few predefined macros that fit no pattern below. A
 * declaration with such a name breaks the generated C (a macro expands
 * inside the prototype, a keyword is a syntax error), which would otherwise
 * be reported as an internal compiler error. */
static const char *const COMPILER_NAMES[] = {
    "_Pragma", "_BitInt", "_Decimal32", "_Decimal64", "_Decimal128", "_Float16", "_Float32", "_Float64",
    "_Float128", "_Float32x", "_Float64x", "_Float128x", "_Nonnull", "_Nullable", "_Null_unspecified",
    "_Nullable_result", "_Accum", "_Fract", "_Sat", "_LP64", "_ILP32", "_STDC_PREDEF_H",
    "_HAS_BUILTIN_AVAILABLE_FEATS",
    "__asm", "__attribute", "__typeof", "__restrict", "__inline", "__int128", "__int128_t", "__uint128_t",
    "__const", "__volatile", "__signed", "__alignof", "__thread", "__auto_type", "__complex", "__real",
    "__imag", "__fp16", "__bf16", "__float128", "__float80", "__ibm128", "__arm64", "__block", "__nonnull",
    "__null_unspecified", "__nullable", "__strong", "__unsafe_unretained", "__weak", "__autoreleasing",
    "__kindof", "__covariant", "__contravariant", "__linux", "__unix", "__amd64", "__x86_64", "__k8",
    "__i386", "__ptr32", "__ptr64", "__sptr", "__uptr", "__unaligned", "__w64", "__seg_fs", "__seg_gs",
    /* typedefs of the freestanding headers not shaped `__..._t` (glibc, gcc, macOS) */
    "__u_char", "__u_short", "__u_int", "__u_long", "__gnuc_va_list", "__darwin_va_list",
};

/* M6: C23 (and C2x as gcc 15 / clang accept it by default) keywords and the
 * names C23's <stdint.h> / <stddef.h> add. The generated C is compiled with
 * -std=c11, but the --emit-header header, and the C side of a program that
 * binds externs, may be compiled as C23 (gcc 15's default): a symbol
 * spelled like a C23 keyword cannot be declared there. (bool, true, false,
 * _BitInt and _Decimal32/64/128 are in the tables above.) */
static const char *const C23_NAMES[] = {
    /* C23 keywords */
    "alignas", "alignof", "constexpr", "nullptr", "static_assert", "thread_local", "typeof", "typeof_unqual",
    /* C23 <stddef.h> */
    "nullptr_t", "unreachable",
    /* C23 <stdint.h> width macros */
    "INT8_WIDTH", "INT16_WIDTH", "INT32_WIDTH", "INT64_WIDTH", "UINT8_WIDTH", "UINT16_WIDTH", "UINT32_WIDTH",
    "UINT64_WIDTH", "INT_LEAST8_WIDTH", "INT_LEAST16_WIDTH", "INT_LEAST32_WIDTH", "INT_LEAST64_WIDTH",
    "UINT_LEAST8_WIDTH", "UINT_LEAST16_WIDTH", "UINT_LEAST32_WIDTH", "UINT_LEAST64_WIDTH", "INT_FAST8_WIDTH",
    "INT_FAST16_WIDTH", "INT_FAST32_WIDTH", "INT_FAST64_WIDTH", "UINT_FAST8_WIDTH", "UINT_FAST16_WIDTH",
    "UINT_FAST32_WIDTH", "UINT_FAST64_WIDTH", "INTPTR_WIDTH", "UINTPTR_WIDTH", "INTMAX_WIDTH", "UINTMAX_WIDTH",
    "PTRDIFF_WIDTH", "SIG_ATOMIC_WIDTH", "SIZE_WIDTH", "WCHAR_WIDTH", "WINT_WIDTH",
};

/* M6: C++ keywords and alternative operator spellings (C++20, which
 * includes every earlier one): an @export name is declared in the
 * --emit-header header, which C++ hosts include (inside extern "C"). The
 * C keywords and C23 names among them are matched by the tables above
 * first. */
static const char *const CXX_KEYWORDS[] = {
    "and", "and_eq", "asm", "bitand", "bitor", "catch", "char8_t", "char16_t", "char32_t", "class", "compl",
    "concept", "consteval", "constinit", "const_cast", "co_await", "co_return", "co_yield", "decltype", "delete",
    "dynamic_cast", "explicit", "export", "friend", "mutable", "namespace", "new", "noexcept", "not", "not_eq",
    "operator", "or", "or_eq", "private", "protected", "public", "reinterpret_cast", "requires", "static_cast",
    "template", "this", "throw", "try", "typeid", "typename", "using", "virtual", "xor", "xor_eq",
};

const char *const *mangle_c23_names(size_t *n) {
    *n = sizeof C23_NAMES / sizeof C23_NAMES[0];
    return C23_NAMES;
}

const char *const *mangle_cxx_keywords(size_t *n) {
    *n = sizeof CXX_KEYWORDS / sizeof CXX_KEYWORDS[0];
    return CXX_KEYWORDS;
}

/* Prefixes of compiler builtins, operators and target macros. */
static const char *const COMPILER_PREFIXES[] = {
    "__builtin_", "__has_", "__is_", "__arm_", "__sync_", "__atomic_", "__c11_atomic_", "__darwin_",
    "TARGET_OS_", "TARGET_IPHONE_", "TARGET_CPU_", "TARGET_RT_",
};

static bool is_upper(unsigned char ch) { return ch >= 'A' && ch <= 'Z'; }

/* Why the C compiler owns `name` (COMPILER_NAMES above and the shapes of
 * its predefined macros and typedefs), or NULL. */
static const char *compiler_reserved(const char *name) {
    size_t i, n = strlen(name);
    for (i = 0; i < sizeof COMPILER_NAMES / sizeof COMPILER_NAMES[0]; i++)
        if (strcmp(name, COMPILER_NAMES[i]) == 0)
            return "is a keyword or predefined macro of the C compiler";
    for (i = 0; i < sizeof COMPILER_PREFIXES / sizeof COMPILER_PREFIXES[0]; i++)
        if (strncmp(name, COMPILER_PREFIXES[i], strlen(COMPILER_PREFIXES[i])) == 0)
            return "starts with a prefix of the C compiler's builtins and predefined macros";
    if (name[0] == '_' && name[1] == '_') {
        if (is_upper((unsigned char)name[2])) /* __FILE__, __LINE__, __STDC__, __GNUC__, __ARM_ARCH */
            return "is reserved for the C compiler's predefined macros (`__` and an upper-case letter)";
        if (n > 4 && name[n - 1] == '_' && name[n - 2] == '_') /* __func__, __attribute__, __clang__ */
            return "is reserved for the C compiler (`__name__`: its keywords and predefined macros)";
        if (n > 4 && name[n - 2] == '_' && name[n - 1] == 't') /* __int8_t, __uint32_t, __mbstate_t */
            return "is reserved for the C library's internal types (`__..._t`)";
    }
    return NULL;
}

const char *mangle_reserved_c_name_reason(const char *name, bool allow_runtime_prefix) {
    size_t i;
    const char *why;
    if (!name || !*name) return "is empty";
    if (strncmp(name, "ar_", 3) == 0 && !allow_runtime_prefix) return "starts with `ar_`, the runtime's prefix";
    if (strncmp(name, "AR_", 3) == 0) return "starts with `AR_`, the runtime's macro prefix";
    if (strncmp(name, "a_", 2) == 0 || strncmp(name, "v_", 2) == 0 || strncmp(name, "f_", 2) == 0 ||
        strncmp(name, "t_", 2) == 0)
        return "starts with a prefix of generated names (`a_`, `v_`, `f_`, `t_`)";
    for (i = 0; i < sizeof RESERVED_C_NAMES / sizeof RESERVED_C_NAMES[0]; i++)
        if (strcmp(name, RESERVED_C_NAMES[i]) == 0) return reserved_group(i);
    if ((why = compiler_reserved(name)) != NULL) return why;
    for (i = 0; i < sizeof C23_NAMES / sizeof C23_NAMES[0]; i++)
        if (strcmp(name, C23_NAMES[i]) == 0)
            return i < 8 ? "is a C23 keyword (a header or C file compiled as C23 cannot declare it)"
                         : "is defined by C23's <stddef.h> / <stdint.h> (a header or C file compiled as C23 "
                           "cannot declare it)";
    return NULL;
}

bool mangle_is_c_identifier(const char *name) { return is_identifier(name); }

const char *mangle_export_c_name_reason(const char *name) {
    if (!name || !*name) return "is empty";
    if (name[0] == '_' && (name[1] == '_' || is_upper((unsigned char)name[1])))
        return "is reserved to the C implementation (C11 7.1.3: `__name` and `_Name`), so a program may not "
               "define it";
    /* the --emit-header header's own macros (include guard, ARNOLDC_DEF_<type>
     * guards, ARNOLDC_H_* compatibility macros) */
    if (strncmp(name, "ARNOLDC_", 8) == 0)
        return "starts with `ARNOLDC_`, the prefix of the --emit-header header's own macros";
    {
        const char *why = mangle_reserved_c_name_reason(name, false);
        size_t i;
        if (why) return why;
        for (i = 0; i < sizeof CXX_KEYWORDS / sizeof CXX_KEYWORDS[0]; i++)
            if (strcmp(name, CXX_KEYWORDS[i]) == 0)
                return "is a C++ keyword (the --emit-header header declares every @export, and C++ hosts "
                       "include it)";
    }
    return NULL;
}

bool mangle_is_reserved_c_name(const char *name) { return mangle_reserved_c_name_reason(name, false) != NULL; }

/* (natural path, load index) pairs, sorted by path then index (O(n log n):
 * programs may have 10^4 modules). */
typedef struct PathIdx {
    const char *path;
    size_t index;
} PathIdx;

static int path_idx_cmp(const void *x, const void *y) {
    const PathIdx *a = (const PathIdx *)x, *b = (const PathIdx *)y;
    int c = strcmp(a->path, b->path);
    if (c) return c;
    return a->index < b->index ? -1 : a->index > b->index ? 1 : 0;
}

void mangle_disambiguate_module_paths(Arena *a, const char **paths, size_t n) {
    PathIdx *v;
    size_t i, run = 0;
    if (n < 2) return;
    v = ARENA_NEW_ARRAY(a, PathIdx, n);
    for (i = 0; i < n; i++) {
        v[i].path = paths[i] ? paths[i] : "";
        v[i].index = i;
    }
    qsort(v, n, sizeof v[0], path_idx_cmp);
    for (i = 0; i < n; i++) {
        /* run = how many earlier (in load order) modules share this path */
        run = i > 0 && strcmp(v[i].path, v[i - 1].path) == 0 ? run + 1 : 0;
        if (run) {
            StrBuf sb;
            size_t k;
            strbuf_init(&sb, a);
            strbuf_puts(&sb, v[i].path);
            for (k = 0; k < run; k++) strbuf_puts(&sb, "/.");
            paths[v[i].index] = strbuf_cstr(&sb);
        }
    }
}
