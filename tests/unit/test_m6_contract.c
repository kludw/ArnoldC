/* test_m6_contract.c - the M6 contract ("I'M A FRIEND OF SARAH CONNOR"):
 * every new shared header compiles, and the pieces the contract implements
 * behave as documented: the import phrase (keywords.def "M6 PHRASES"), the
 * c_* type table and its conversion rule (types.h "M6 KINDS", conv.h "M6"),
 * variadic fn types, the reserved-name predicate and module-path
 * disambiguation (mangle.h "M6"), -D parsing and the build configuration
 * (compiler.h), the import qualifier rule (sema/module.h) and the program
 * helpers (ast.h). The packages extend their own unit tests; this file
 * stays the contract's smoke test (any package may add checks here). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "compiler.h"
#include "driver/cc.h"
#include "driver/driver.h"
#include "driver/loader.h"
#include "driver/rtcache.h"
#include "emit/emit.h"
#include "emit/mangle.h"
#include "front/ast.h"
#include "front/lexer.h"
#include "front/parse.h"
#include "lir/lir.h"
#include "sema/comptime.h"
#include "sema/conv.h"
#include "sema/module.h"
#include "sema/sema.h"
#include "sema/types.h"
#include "util/vec.h"

typedef struct TestState {
    int checks;
    int failures;
} TestState;

#define CHECK(ts, cond)                                                              \
    do {                                                                             \
        (ts)->checks++;                                                              \
        if (!(cond)) {                                                               \
            (ts)->failures++;                                                        \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
        }                                                                            \
    } while (0)

static void new_compiler(Compiler *c, const char *const *defines, size_t ndefines) {
    Options o;
    options_init(&o);
    o.plain = true;
    o.color = COLOR_NEVER;
    o.error_limit = 0;
    o.defines = (const char **)defines;
    o.ndefines = ndefines;
    compiler_init(c, &o);
}

static Token *lex_all(Compiler *c, const char *text) {
    const SourceFile *f = source_add(&c->sources, "t.arnoldc", text, strlen(text));
    Lexer lx;
    Token *v = NULL;
    lexer_init(&lx, c, f);
    for (;;) {
        Token t = lexer_next(&lx);
        vec_push(&c->arena, v, t);
        if (t.kind == TK_EOF) break;
    }
    return v;
}

static void test_import_phrase(TestState *ts) {
    Compiler c;
    Token *v;
    new_compiler(&c, NULL, 0);
    v = lex_all(&c, "COME WITH ME IF YOU WANT TO LIVE \"std/libc/stdio\" AS io\n");
    CHECK(ts, v[0].kind == TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE && v[0].nwords == 8);
    CHECK(ts, v[1].kind == TK_STRING);
    CHECK(ts, v[2].kind == TK_IDENT && strcmp(v[2].v.s, "AS") == 0); /* contextual */
    CHECK(ts, v[3].kind == TK_IDENT);
    v = lex_all(&c, "COME ON DO IT\nCOME WITH ME\n");
    CHECK(ts, v[0].kind == TK_COME_ON_DO_IT);
    CHECK(ts, v[1].kind == TK_NEWLINE);
    CHECK(ts, v[2].kind == TK_IDENT && v[3].kind == TK_IDENT && v[4].kind == TK_IDENT); /* partial: idents */
    v = lex_all(&c, "f(a, ...)\n");
    CHECK(ts, v[4].kind == TK_ELLIPSIS);
    CHECK(ts, keyword_info(TK_COME_WITH_ME_IF_YOU_WANT_TO_LIVE)->since == SINCE_T2);
    CHECK(ts, c.diag.error_count == 0 && c.diag.warning_count == 0);
    compiler_free(&c);
}

static void test_c_types(TestState *ts) {
    Compiler c;
    const TypeTable *tt;
    const Type *ci, *cl, *cc, *cs, *i32, *i64, *u32, *usize, *f32, *f64;
    unsigned k;
    new_compiler(&c, NULL, 0);
    tt = types_get(&c);
    ci = type_lookup(tt, compiler_intern(&c, "c_int", 5));
    cl = type_lookup(tt, compiler_intern(&c, "c_long", 6));
    cc = type_lookup(tt, compiler_intern(&c, "c_char", 6));
    cs = type_lookup(tt, compiler_intern(&c, "c_size", 6));
    i32 = type_scalar(tt, TY_I32);
    i64 = type_scalar(tt, TY_I64);
    u32 = type_scalar(tt, TY_U32);
    usize = type_scalar(tt, TY_USIZE);
    f32 = type_scalar(tt, TY_F32);
    f64 = type_scalar(tt, TY_F64);
    CHECK(ts, ci && ci->kind == TY_C_INT && ci != i32 && ci->size == 4);
    CHECK(ts, cl && cl->kind == TY_C_LONG && cl->size == 8 && type_is_signed(cl));
    CHECK(ts, cs && type_is_unsigned(cs) && type_bits(cs) == 64);
    CHECK(ts, cc && type_is_integer(cc) && type_bits(cc) == 8);
    CHECK(ts, type_is_signed(cc) == (CHAR_MIN < 0));
    CHECK(ts, type_lookup(tt, compiler_intern(&c, "c_float", 7)) == f32);
    CHECK(ts, type_lookup(tt, compiler_intern(&c, "c_double", 8)) == f64);
    CHECK(ts, type_is_c_va_list(type_lookup(tt, compiler_intern(&c, "c_va_list", 9))));
    for (k = TY_C_CHAR; k <= TY_C_PTRDIFF; k++) {
        const CTypeInfo *info = type_c_info((TypeKind)k);
        CHECK(ts, info && info->kind == (TypeKind)k && info->c_spelling && *info->c_spelling);
    }
    CHECK(ts, strcmp(type_c_info(TY_C_SSIZE)->c_spelling, "long") == 0);
    CHECK(ts, strcmp(type_c_info(TY_C_SIZE)->c_spelling, "size_t") == 0);
    CHECK(ts, type_c_info(TY_C_CHAR)->is_signed[CTARGET_LINUX_ARM64] == false);
    /* the conversion rule (conv.h "M6") */
    CHECK(ts, conv_cell(ci, i32) == CONV_WIDEN && conv_cell(i32, ci) == CONV_WIDEN);
    CHECK(ts, conv_cell(cl, i64) == CONV_WIDEN && conv_cell(i64, cl) == CONV_WIDEN);
    CHECK(ts, conv_cell(u32, cs) == CONV_WIDEN && conv_cell(cs, u32) == CONV_NUMERIC);
    CHECK(ts, conv_cell(cs, usize) == CONV_WIDEN);
    CHECK(ts, conv_cell(cc, i64) == CONV_NUMERIC && conv_cell(i32, cc) == CONV_NUMERIC);
    CHECK(ts, conv_implicit(ci, i32) && !conv_implicit(cc, i32) && conv_cast_ok(cc, i32));
    {
        DiagCode err = DIAG_E0699;
        CHECK(ts, conv_common(tt, ci, i32, &err) == i32 && conv_common(tt, i32, ci, &err) == i32);
        CHECK(ts, conv_common(tt, ci, i64, &err) == i64);
        CHECK(ts, conv_common(tt, cc, i32, &err) == NULL && err == DIAG_E0313);
        CHECK(ts, conv_common(tt, cl, type_scalar(tt, TY_U64), &err) == NULL && err == DIAG_E0315);
    }
    {
        IntConst v127 = intconst_make(127, false), v128 = intconst_make(128, false), m1 = intconst_make(1, true);
        CHECK(ts, intconst_fits(v127, cc) && !intconst_fits(v128, cc) && !intconst_fits(m1, cc));
    }
    /* every conv_c_rows row holds (conv_cell_any) */
    {
        size_t n, i;
        const ConvRefRow *rows = conv_c_rules(&n);
        CHECK(ts, n > 50);
        for (i = 0; i < n; i++) {
            const Type *a = type_from_spelling(&c, rows[i].from), *b = type_from_spelling(&c, rows[i].to);
            int ok = a && b && (char)conv_cell_any(a, b) == rows[i].cell;
            if (!ok) fprintf(stderr, "conv_c_rows: %s -> %s: want '%c'\n", rows[i].from, rows[i].to, rows[i].cell);
            CHECK(ts, ok);
        }
    }
    /* every pair of the per-target table: 'W' iff lossless everywhere */
    {
        unsigned a, b;
        for (a = TY_I8; a <= TY_C_PTRDIFF; a++) {
            for (b = TY_I8; b <= TY_C_PTRDIFF; b++) {
                const Type *ta = type_scalar(tt, (TypeKind)a), *tb = type_scalar(tt, (TypeKind)b);
                ConvCell cell;
                if (!type_is_integer(ta) || !type_is_integer(tb) || (!type_is_c_int(ta) && !type_is_c_int(tb)))
                    continue;
                cell = conv_cell(ta, tb);
                if (a == b) CHECK(ts, cell == CONV_IDENTITY);
                else if (a == TY_C_CHAR || b == TY_C_CHAR) CHECK(ts, cell == CONV_NUMERIC);
                else CHECK(ts, cell == (type_c_lossless((TypeKind)a, (TypeKind)b) ? CONV_WIDEN : CONV_NUMERIC));
            }
        }
    }
    /* variadic fn types are hash-consed with the bit */
    {
        const Type *pc = type_ptr(&c, type_qualified(&c, cc, TQ_CONST));
        const Type *fv = type_fn_v(&c, &pc, 1, ci, true), *fn = type_fn(&c, &pc, 1, ci);
        CHECK(ts, fv && fn && fv != fn && fv->variadic && !fn->variadic);
        CHECK(ts, fv == type_fn_v(&c, &pc, 1, ci, true));
        CHECK(ts, strcmp(type_name(fv), "fn(*const c_char, ...) c_int") == 0);
        CHECK(ts, type_from_spelling_in(&c, "fn(*const c_char, ...) c_int", NULL) == fv);
        CHECK(ts, type_fn_v(&c, NULL, 0, ci, true) == NULL);
    }
    compiler_free(&c);
}

static void test_reserved_and_paths(TestState *ts) {
    Arena a;
    const char *paths[6];
    arena_init(&a, 0);
    CHECK(ts, mangle_reserved_c_name_reason("printf", false) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("ar_stdout", false) != NULL);
    CHECK(ts, mangle_reserved_c_name_reason("ar_stdout", true) == NULL);
    CHECK(ts, mangle_reserved_c_name_reason("a_x", true) != NULL);
    CHECK(ts, mangle_reserved_c_name_reason("AR_EXPORT", true) != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("int", false), "keyword") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("main", false), "main") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("bool", false), "stdbool") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("NULL", false), "stddef") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("va_list", false), "stdarg") != NULL);
    CHECK(ts, strstr(mangle_reserved_c_name_reason("int32_t", false), "stdint") != NULL);
    paths[0] = "main";
    paths[1] = "util";
    paths[2] = "net/proto";
    paths[3] = "util";
    paths[4] = "main";
    paths[5] = "util";
    mangle_disambiguate_module_paths(&a, paths, 6);
    CHECK(ts, strcmp(paths[0], "main") == 0 && strcmp(paths[1], "util") == 0);
    CHECK(ts, strcmp(paths[3], "util/.") == 0 && strcmp(paths[5], "util/./.") == 0);
    CHECK(ts, strcmp(paths[4], "main/.") == 0 && strcmp(paths[2], "net/proto") == 0);
    {
        /* injective: every function name differs */
        size_t i, j;
        for (i = 0; i < 6; i++)
            for (j = i + 1; j < 6; j++)
                CHECK(ts, strcmp(mangle_global(&a, paths[i], "f"), mangle_global(&a, paths[j], "f")) != 0);
    }
    arena_free(&a);
}

static void test_defines(TestState *ts) {
    static const char *const defs[] = {"FAST", "LEVEL=3", "NEG=-0x10", "ON=false", "NAME=hello world",
                                       "EMPTY=", "LEVEL=4"};
    Compiler c;
    const BuildConfig *b;
    const DefineFlag *f;
    const char *why = NULL;
    CHECK(ts, define_check("A_1=x", &why));
    CHECK(ts, !define_check("1A", &why) && why);
    CHECK(ts, !define_check("A-B=1", &why));
    CHECK(ts, !define_check("BIG=99999999999999999999", &why));
    CHECK(ts, define_check("S=1_000x", &why)); /* not integer-shaped: a string */
    new_compiler(&c, defs, sizeof defs / sizeof defs[0]);
    b = compiler_build_config(&c);
    CHECK(ts, b == compiler_build_config(&c));
    CHECK(ts, (strcmp(b->os, "macos") == 0 || strcmp(b->os, "linux") == 0));
    CHECK(ts, (strcmp(b->arch, "arm64") == 0 || strcmp(b->arch, "x86_64") == 0));
    CHECK(ts, b->debug); /* -O0 default: checked */
    CHECK(ts, vec_len(b->flags) == 6);
    f = build_config_flag(b, compiler_intern(&c, "FAST", 4));
    CHECK(ts, f && f->kind == FLAG_BOOL && f->b);
    f = build_config_flag(b, compiler_intern(&c, "LEVEL", 5));
    CHECK(ts, f && f->kind == FLAG_INT && f->mag == 4 && !f->neg); /* the last wins */
    f = build_config_flag(b, compiler_intern(&c, "NEG", 3));
    CHECK(ts, f && f->kind == FLAG_INT && f->mag == 16 && f->neg);
    f = build_config_flag(b, compiler_intern(&c, "ON", 2));
    CHECK(ts, f && f->kind == FLAG_BOOL && !f->b);
    f = build_config_flag(b, compiler_intern(&c, "NAME", 4));
    CHECK(ts, f && f->kind == FLAG_STR && f->len == 11);
    f = build_config_flag(b, compiler_intern(&c, "EMPTY", 5));
    CHECK(ts, f && f->kind == FLAG_STR && f->len == 0);
    CHECK(ts, build_config_flag(b, compiler_intern(&c, "NOPE", 4)) == NULL);
    compiler_free(&c);
}

static void test_modules(TestState *ts) {
    Compiler c;
    ImportDecl imp;
    AstModule *m;
    AstProgram *p;
    Decl *d;
    new_compiler(&c, NULL, 0);
    memset(&imp, 0, sizeof imp);
    imp.path = compiler_intern(&c, "std/libc/stdio", 14);
    CHECK(ts, strcmp(module_import_qualifier(&c, &imp), "stdio") == 0);
    imp.path = compiler_intern(&c, "net/proto.arnoldc", 17);
    CHECK(ts, strcmp(module_import_qualifier(&c, &imp), "proto") == 0);
    imp.path = compiler_intern(&c, "net/proto-v2", 12);
    CHECK(ts, module_import_qualifier(&c, &imp) == NULL); /* E0604 */
    imp.as_name.name = compiler_intern(&c, "p", 1);
    CHECK(ts, strcmp(module_import_qualifier(&c, &imp), "p") == 0);
    CHECK(ts, module_name_is_private("_x") && !module_name_is_private("x"));
    /* programs */
    m = ARENA_NEW(&c.arena, AstModule);
    d = ast_new_decl(&c.arena, DECL_FUNC, span_none());
    vec_push(&c.arena, m->decls, d);
    d = ast_new_decl(&c.arena, DECL_EXTERN_FUNC, span_none());
    vec_push(&c.arena, m->externs, d);
    p = ast_program_single(&c.arena, m);
    CHECK(ts, p->root == m && m->is_root && vec_len(p->modules) == 1);
    CHECK(ts, vec_len(p->funcs) == 1 && p->funcs[0]->module == m && vec_len(p->externs) == 1);
    compiler_free(&c);
}

int main(void) {
    TestState ts = {0, 0};
    test_import_phrase(&ts);
    test_c_types(&ts);
    test_reserved_and_paths(&ts);
    test_defines(&ts);
    test_modules(&ts);
    printf("test_m6_contract: %d checks, %d failures\n", ts.checks, ts.failures);
    return ts.failures ? 1 : 0;
}
