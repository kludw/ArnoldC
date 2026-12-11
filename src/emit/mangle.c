/* mangle.c - injective C names (§4.9). See mangle.h for the scheme. */
#include "emit/mangle.h"

#include <stdint.h>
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

bool mangle_is_reserved_c_name(const char *name) {
    size_t i;
    if (!name) return true;
    if (strncmp(name, "ar_", 3) == 0 || strncmp(name, "a_", 2) == 0 || strncmp(name, "v_", 2) == 0 ||
        strncmp(name, "f_", 2) == 0 || strncmp(name, "t_", 2) == 0)
        return true;
    for (i = 0; i < sizeof RESERVED_C_NAMES / sizeof RESERVED_C_NAMES[0]; i++)
        if (strcmp(name, RESERVED_C_NAMES[i]) == 0) return true;
    return false;
}
