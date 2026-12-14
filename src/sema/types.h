/* types.h - hash-consed types (§3.2 sema/types.{c,h}, §4.2). Owner: sema (P3).
 *
 * Types are canonical: one Type object per distinct type per Compiler, so
 * type equality is pointer equality. Scalar types are singletons created
 * with the table; structural types (pointers, arrays, slices, fn types:
 * M4/M5) will be hash-consed through the same TypeTable. Every Type lives
 * in c->arena and is never freed. No globals: the table hangs off the
 * Compiler (types_get(c) builds it lazily, like trie_get).
 *
 * M2 KINDS
 *   TY_VOID                      `void` (no values; function results, M3)
 *   TY_BOOL                      `bool` / TRUE LIES: 1 byte, prints 1/0
 *   TY_I8 .. TY_I64, TY_ISIZE    signed integers (isize = ptrdiff_t)
 *   TY_U8 .. TY_U64, TY_USIZE    unsigned integers (usize = size_t)
 *   `int` is NOT a kind: the name `int` (and YOU'RE ONE UGLY MOTHERFUCKER)
 *   resolves to the TY_I32 singleton. Messages print `i32`.
 *
 * M3 KINDS
 *   TY_F32, TY_F64               IEEE-754 binary32 / binary64 (`f32`, `f64`,
 *                                THE ICE AGE = f64). Concrete scalar types
 *                                like the integers (conv.h rows 'W' f32->f64,
 *                                'R', 'S', 'I'); NOT truth-testable (a float
 *                                condition is E0306), no bitwise operators.
 *   TY_VOID                      now nameable as `void`, but only as a
 *                                function's return type (E0307 elsewhere);
 *                                also the type of a call to a void function
 *                                (sema.h S13) and FuncSig.ret of one.
 *   Universe names added in M3: f32, f64, void. (THE ICE AGE maps to "f64"
 *   through its keywords.def doc, like the M2 alias phrases.)
 *
 * PSEUDO TYPES (never the type of a variable, never reach lowering)
 *   TY_UNTYPED_INT   an integer literal (not a char literal) before sema
 *                    gives it a type; also an operator whose operands are
 *                    all untyped. Converts implicitly to every integer type
 *                    if the value fits (E0310 otherwise); defaults to int.
 *   TY_UNTYPED_BOOL  @NO PROBLEMO / @I LIED. Converts implicitly to bool and
 *                    (as 1/0) to every integer type; defaults to int
 *                    (§4.2 inference: `YOU SET US UP @NO PROBLEMO` is int).
 *   TY_UNTYPED_FLOAT (M3) a floating-point literal (1.5, 1e9) before sema
 *                    gives it a type; also an operator whose operands are
 *                    all untyped and at least one is a float constant
 *                    (`1.5 GET UP 2`). Its exact value is a double
 *                    (ExprConst.f; untyped float arithmetic is folded in
 *                    double). Converts implicitly to f32 and f64 (to f32:
 *                    E0310 when the value is finite but rounds to +-inf in
 *                    f32); never implicitly to an integer or bool (E0302);
 *                    defaults to f64. An untyped INT constant also converts
 *                    implicitly to f32/f64 (always in range: rounded to
 *                    nearest when the integer has more than 24/53 bits).
 *   TY_UNTYPED_STR   a string literal: printable only (str is M4)
 *   TY_POISON        the type of an expression that already produced an
 *                    error; every check accepts it silently so one cause
 *                    produces one error (§7 recovery)
 *
 * M4 KINDS ("POINT BLANK"; constructors below, all hash-consed: two calls
 * with equal arguments return the SAME Type, so `==` is type equality, and
 * types are created bottom-up, so Type.id order is a dependency order: an
 * element / pointee always has a smaller id than its array / slice /
 * pointer)
 *   TY_PTR      *T (elem = T: any type except a pseudo type, possibly
 *               qualified (*const T), possibly void (*void)); size 8,
 *               align 8. Spelled "*i32", "*const u8", "*void", "**i32".
 *   TY_ARRAY    [N]T (elem = T, count = N >= 1; T is a value type: not
 *               void, not qualified (sema E0340), any other kind incl.
 *               arrays, pointers, slices, str); size N * size(T) (the C
 *               wrapper `struct { T a[N]; }` adds no padding: size(T) is a
 *               multiple of align(T)), align(T). Spelled "[3]i32",
 *               "[2][3]u8".
 *   TY_SLICE    []T (elem = T as for arrays) = {ptr: *T, len: usize};
 *               size 16, align 8. Spelled "[]i32".
 *   TY_STR      str = {ptr: *const u8, len: usize}: ONE singleton (universe
 *               name "str"); size 16, align 8. Its .ptr is *const u8 and its
 *               bytes are read-only. elem NULL.
 *   QUALIFIED   a Type with quals != 0 (TQ_CONST / TQ_VOLATILE, ast.h) is
 *               the qualified version of `unqual` (same kind, size, align,
 *               elem, count). Qualified types appear ONLY as the pointee of
 *               a TY_PTR (*const T) and as the declared type of an object
 *               (Symbol.type of a `const T` / `volatile T` variable,
 *               parameter or global; TypeExpr.type). Expr.type is NEVER
 *               qualified (sema.h S26: reading an object drops its
 *               qualifiers, as C's lvalue conversion does; the place's
 *               qualifiers are Expr.place). Spelled "const i32",
 *               "volatile u32", "const volatile i64".
 *   TY_UNTYPED_ZERO (pseudo) @PLAIN ZERO before sema gives it its target
 *               type: converts implicitly to EVERY value type (conv.h 'Z':
 *               the zero value: null, empty slice / str, all-zero array, 0,
 *               false, +0.0); has no default (an untyped context is E0332).
 *   String literals keep TY_UNTYPED_STR until they meet a target (conv.h
 *   'L' str, 'P' *const u8, 'N' [N]u8 initialiser); untyped they default
 *   to str (conv_default).
 *
 * NAMES of structural types are built at construction from the element's
 * name and are BOUNDED (TYPE_NAME_MAX bytes): a longer spelling keeps its
 * start and end around "...", so a 10^4-deep `[2][2]...i32` costs O(1) per
 * type and messages stay readable. Equality never uses names.
 *
 * LAYOUT (LP64, both supported targets): pointers 8/8, slices and str
 * 16/8, arrays as above; total object size at most TYPE_MAX_OBJECT_SIZE
 * (E0330 beyond). PUMPING IRON(T) is Type.size; emit_types.c emits a
 * _Static_assert(sizeof(...) == size) for every array typedef, so the C
 * compiler checks this table on every build (decision (j)).
 *
 * TARGETS. Both supported targets (macOS arm64, Linux x86-64) are LP64:
 * isize/usize are 64 bits (TYPE_PTR_BITS). The conversion rules in conv.h
 * nevertheless treat isize/usize as "at least 32, at most 64 bits", so
 * that code stays portable (i64 -> isize needs a cast).
 *
 * M5 KINDS ("I'M A CYBERNETIC ORGANISM"; constructors and layout below)
 *   TY_STRUCT / TY_UNION  NOMINAL records: type_record_new creates a FRESH
 *               Type for every declaration (two records with the same
 *               fields are different types). Type.rec holds the fields and
 *               the layout. A record is complete (usable by value, size >
 *               0) only after type_record_layout; an OPAQUE record
 *               (rec->opaque) never is: it can only be a pointee (E0322
 *               elsewhere, sema). Anonymous members are nameless records
 *               (rec->name NULL, rec->parent = the enclosing record) used
 *               as the type of a nameless Field. Spelled by name ("Point");
 *               an anonymous one "struct <anonymous in Outer>".
 *   TY_ENUM     NOMINAL: type_enum_new creates a fresh Type; Type.elem is
 *               the BASE integer type (i32 by default); size and align are
 *               the base's (so PUMPING IRON(Mood) == PUMPING IRON(u8));
 *               Type.enm holds the members and their values. Not an
 *               integer type (type_is_integer is false): it converts to
 *               and from integers only by cast (conv.h "M5"). Spelled by
 *               name ("Mood").
 *   TY_FN       STRUCTURAL and hash-consed (type_fn): Type.params /
 *               Type.nparams are the parameter types (unqualified value
 *               types; records by value allowed, incomplete ones included,
 *               as in a C prototype), Type.elem is the RESULT (void
 *               included). Size 8, align 8 (a C function pointer). Spelled
 *               "fn(i32, *u8) void" (bounded like every structural name).
 *   (M5 had a TY_C_INT placeholder here; M6 replaced it by the kinds below.)
 * DEPENDENCY ORDER (amends M4): Type.id order is still a dependency order
 * among structural types built over non-record types, but records are
 * created BEFORE their field types (a record may point to itself), so
 * emit_types.c orders records, arrays and fn types itself (emit.h "M5").
 * type_array never builds an array over an incomplete element (size 0:
 * NULL, as in M4), so sema completes records in by-value dependency order
 * (sema.h "M5 PASSES") before it resolves `[N]Rec`.
 *
 * M5 LAYOUT CONTRACT (type_record_layout; exactly C's on LP64 with the
 * gcc / clang rules, which tests/gen/gen_layout.c checks against sizeof /
 * _Alignof / offsetof on arm64 and, by static assertions, x86-64):
 *   placement alignment of a field f in record R:
 *       R packed:     f.align_attr if set, else 1
 *       otherwise:    max(align(f.type), f.align_attr)
 *     (gcc / clang: `packed` gives every member alignment 1 unless the
 *     member has its own aligned attribute; @align(n) on a field below
 *     the natural alignment is E0342 outside packed records, sema)
 *   struct: fields in declaration order, each at the next multiple of its
 *       placement alignment after the previous field's end
 *   union:  every field at offset 0
 *   align(R) = max(1, every placement alignment, R.align_attr)
 *   size(R)  = (struct: end of the last field; union: the largest field
 *       size) rounded up to align(R)
 *   an anonymous member is a nameless record laid out on its own (NOT
 *       packed even inside a packed record: C does not propagate the
 *       attribute; gen_layout confirms it) and placed like any field
 *   a record with no field is never laid out (E0321, sema)
 *   enums: the base's size and alignment; fn: 8 / 8; bool 1 / 1; slices
 *   and str 16 / 8; arrays N * size / align of the element (M4).
 */
/*
 * M6 KINDS ("I'M A FRIEND OF SARAH CONNOR"; §4.2 "C interop types"). Owner
 * of the data below: the M6 contract (types.h / types.c CTypeInfo table);
 * of the rules built on it: sema (P2).
 *   TY_C_CHAR ... TY_C_PTRDIFF   DISTINCT integer primitives, scalar
 *               singletons like i32 (types_get creates them; universe names
 *               c_char c_schar c_uchar c_short c_ushort c_int c_uint c_long
 *               c_ulong c_longlong c_ulonglong c_size c_ssize c_ptrdiff).
 *               They ARE integers: type_is_integer / type_is_signed /
 *               type_is_unsigned / type_bits / type_min_bits /
 *               type_max_bits / type_wrap_bits all answer for them from
 *               the HOST row of the per-target table (type_c_info), so
 *               arithmetic, comparisons, shifts, casts, printing, folding
 *               and switch work unchanged. What differs is CONVERSION
 *               (conv.h "M6": implicit only when lossless on EVERY
 *               supported target; c_char never implicitly except from an
 *               untyped constant / char literal in 0..127) and the C
 *               SPELLING (CTypeInfo.c_spelling, exact: "char", "signed
 *               char", "long", "size_t", "ptrdiff_t", c_ssize "long", ...),
 *               which emit uses for every declaration, prototype, cast and
 *               pointee, so `*c_long` is `long *`, never `int64_t *`.
 *               Spelled by their names ("c_int").
 *   c_float / c_double   NOT kinds: universe names of the f32 / f64
 *               singletons (transparent aliases, like `int` for i32).
 *   TY_C_VA_LIST  `c_va_list`: an OPAQUE scalar singleton (size 0, align 1:
 *               never laid out, never a field, local, global, result,
 *               element or ArnoldC parameter: E0621). It may appear only as
 *               the type of an EXTERN function parameter (and inside fn
 *               types used only for such externs is E0621 too); its only
 *               value is `@va_rest()` written directly as that argument. C
 *               spelling "va_list" (<stdarg.h>, pasted by arnold_rt_api.h).
 *               type_is_integer is false; type_is_value is false.
 *
 * PER-TARGET TABLE (CTypeInfo, types.c c_type_table). Supported targets
 * (all LP64): macOS arm64, Linux arm64, Linux x86-64, macOS x86-64.
 *                 bits  signed           C spelling
 *   c_char           8  target-defined:  "char"  (signed on macOS arm64,
 *                                         x86-64 Linux and macOS; UNSIGNED
 *                                         on Linux arm64)
 *   c_schar          8  yes              "signed char"
 *   c_uchar          8  no               "unsigned char"
 *   c_short         16  yes              "short"
 *   c_ushort        16  no               "unsigned short"
 *   c_int           32  yes              "int"
 *   c_uint          32  no               "unsigned int"
 *   c_long          64  yes              "long"
 *   c_ulong         64  no               "unsigned long"
 *   c_longlong      64  yes              "long long"
 *   c_ulonglong     64  no               "unsigned long long"
 *   c_size          64  no               "size_t"
 *   c_ssize         64  yes              "long" (ssize_t on both libcs; the
 *                                         user TU never includes
 *                                         <sys/types.h>)
 *   c_ptrdiff       64  yes              "ptrdiff_t"
 * For the conversion rule the fixed-width types are rows of the same table
 * (i8..i64, u8..u64: their width everywhere; isize / usize: pointer width,
 * 64 on every supported target). The compiler TARGETS THE HOST (no
 * cross-compilation in M6): the host row (c_char's signedness from the
 * compiler's own CHAR_MIN, which is the host C ABI's) types folding and
 * printing; the all-target rows decide implicit conversions
 * (type_c_lossless).
 *
 * M6 FUNCTION TYPES: TY_FN gains `variadic` (Type.variadic): `fn(*const
 * c_char, ...) c_int`, hash-consed WITH the bit (type_fn_v), spelled
 * "fn(*const c_char, ...) c_int". type_fn(...) is type_fn_v(..., false).
 * FuncSig gains `variadic` (a definition or extern with a final `...`);
 * sig->fn_type is then a variadic fn type. A variadic fn type needs at
 * least one fixed parameter (E0616).
 *
 * M6 MODULES: records and enums carry the MANGLING module path of their
 * declaring module (RecordInfo.module_path / EnumInfo.module_path, set by
 * sema from Decl.module->mangle_path; "" for single-module programs built
 * without the loader), which emit_types.c passes to mangle_user_type.
 */
#ifndef ARNOLDC_SEMA_TYPES_H
#define ARNOLDC_SEMA_TYPES_H

#include <limits.h> /* CHAR_MIN (TYPE_HOST_CHAR_SIGNED) */
#include <stdbool.h>
#include <stdint.h>

#include "front/ast.h" /* TypeQual (TQ_*) */
#include "util/intern.h"
#include "util/map.h"
#include "util/strbuf.h"

struct Compiler;

#define TYPE_PTR_BITS 64u

typedef enum TypeKind {
    TY_VOID,
    TY_BOOL,
    TY_I8, TY_I16, TY_I32, TY_I64, TY_ISIZE,
    TY_U8, TY_U16, TY_U32, TY_U64, TY_USIZE,
    TY_F32, TY_F64,                             /* M3 */
    /* M6: C interop integer primitives (see "M6 KINDS"); keep this order:
     * it is the order of the CTypeInfo table and of the universe names */
    TY_C_CHAR, TY_C_SCHAR, TY_C_UCHAR, TY_C_SHORT, TY_C_USHORT, TY_C_INT, TY_C_UINT,
    TY_C_LONG, TY_C_ULONG, TY_C_LONGLONG, TY_C_ULONGLONG, TY_C_SIZE, TY_C_SSIZE, TY_C_PTRDIFF,
    TY_C_VA_LIST,                               /* M6: opaque c_va_list */
    /* pseudo types */
    TY_UNTYPED_INT,
    TY_UNTYPED_BOOL,
    TY_UNTYPED_FLOAT,                           /* M3 */
    TY_UNTYPED_STR,
    TY_UNTYPED_ZERO,                            /* M4: @PLAIN ZERO */
    TY_POISON,
    /* structural kinds (M4; not singletons except TY_STR) */
    TY_PTR, TY_ARRAY, TY_SLICE, TY_STR,         /* M4 */
    /* later milestones (placeholders: no Type of these kinds exists in M4) */
    TY_STRUCT, TY_UNION, TY_ENUM, TY_FN,        /* M5 */
    TY_KIND_COUNT_
} TypeKind;

/* Kinds TY_VOID .. TY_POISON are singletons, stored in TypeTable.scalars. */
#define TY_SCALAR_COUNT ((unsigned)TY_POISON + 1u)

typedef struct Type {
    TypeKind kind;
    StrId name;          /* canonical spelling for messages: "i32", "bool",
                            "untyped integer constant", ... (interned); M4:
                            "*const u8", "[3]i32", "[]str", "const i32"
                            (bounded, see NAMES above) */
    uint64_t size;       /* bytes (bool 1, i8 1, ..., isize 8, f32 4, f64 8; M4:
                            pointers 8, slices / str 16, arrays N * size(T));
                            0 for void and pseudo types. (uint64_t since M4:
                            arrays may exceed 4 GiB.) */
    uint32_t align;      /* bytes */
    uint32_t id;         /* unique per TypeTable, in creation order (deterministic
                            ordering, hash-consing keys; M4: a dependency order
                            of structural types) */
    /* M4 structural fields */
    uint8_t quals;       /* TQ_* of this type itself (0: unqualified) */
    const struct Type *unqual; /* the unqualified version (== this type when
                            quals == 0; every Type has it set) */
    const struct Type *elem;   /* TY_PTR: the pointee (maybe qualified, maybe
                            void); TY_ARRAY / TY_SLICE: the element; NULL
                            otherwise (TY_STR included). M5: TY_ENUM: the
                            base integer type; TY_FN: the result type */
    uint64_t count;      /* TY_ARRAY: N >= 1; 0 otherwise */
    /* M5 */
    struct RecordInfo *rec;    /* TY_STRUCT / TY_UNION: fields and layout
                            (shared by the qualified versions); NULL
                            otherwise. Mutable only through the
                            type_record_* functions below. */
    struct EnumInfo *enm;      /* TY_ENUM: members; NULL otherwise */
    const struct Type *const *params; /* TY_FN: nparams parameter types */
    uint32_t nparams;
    /* M6 */
    bool variadic;       /* TY_FN: a final `...` after the nparams fixed
                            parameters (part of the hash-consing key) */
} Type;

/* ---- M5: records ------------------------------------------------------------ */

/* One member of a record. */
typedef struct Field {
    StrId name;          /* NULL: an anonymous member */
    const Type *type;    /* an UNQUALIFIED value type (sema: E0340 for a
                            qualifier, E0307 void, E0322 an opaque record);
                            an anonymous member: its nameless record */
    uint64_t offset;     /* [layout] from the start of the record that
                            DIRECTLY contains this field (0 in a union) */
    uint32_t align;      /* [layout] its placement alignment (LAYOUT
                            CONTRACT above) */
    uint32_t align_attr; /* @align(n) written on the field, 0: none */
    uint32_t index;      /* position in RecordInfo.fields */
    Span span;           /* the field name (anonymous: the opener phrase) */
    const Type *record;  /* the record that directly contains it */
} Field;

/* A field reachable from a record without a dot: a direct named field, or
 * (recursively) a field of an anonymous member. */
typedef struct FieldHit {
    const Field *field;  /* the leaf field (never anonymous) */
    uint64_t offset;     /* from the start of the record looked in */
    uint32_t depth;      /* anonymous members crossed (0: a direct field) */
} FieldHit;

typedef enum RecordState {
    REC_DECLARED,        /* created; fields not set */
    REC_FIELDS,          /* type_record_set_fields done; not laid out */
    REC_VISITING,        /* sema's by-value cycle walk is inside it (free for
                            sema to use; types.c never sets it) */
    REC_COMPLETE,        /* laid out: size, align, offsets, by_name valid */
    REC_ERROR            /* layout failed or the declaration is invalid
                            (E0320 / E0321 / E0330 / E0215 reported): sema
                            treats values of it as poison */
} RecordState;

typedef struct RecordInfo {
    StrId name;          /* NULL: an anonymous member's record */
    bool is_union;       /* TY_UNION */
    bool opaque;         /* I'M A FRIEND OF SARAH CONNOR ...: never complete */
    bool packed;         /* @packed */
    uint32_t align_attr; /* @align(n) on the record, 0: none */
    Field *fields;       /* nfields entries, declaration order */
    uint32_t nfields;
    RecordState state;
    const Type *parent;  /* anonymous member: the record containing it */
    Span span;           /* the declared name (anonymous: the opener phrase) */
    const struct RecordDecl *decl; /* its AST declaration (sema sets it) */
    const char *module_path; /* M6 [sema]: the declaring module's MANGLING
                            path (AstModule.mangle_path; NULL / "" for a
                            single-module program): emit_types.c spells the
                            record mangle_user_type(module_path, name) */
    /* [layout] */
    FieldHit *flat;      /* every FieldHit in declaration order, anonymous
                            members expanded in place */
    uint32_t nflat;
    Map by_name;         /* StrId -> FieldHit* (into flat) */
} RecordInfo;

/* ---- M5: enums -------------------------------------------------------------- */

typedef struct EnumMemberInfo {
    StrId name;
    uint64_t bits;       /* the value at the base type (ExprConst.bits form) */
    Span span;           /* the member name at its declaration */
} EnumMemberInfo;

typedef struct EnumInfo {
    StrId name;
    EnumMemberInfo *members; /* nmembers entries, declaration order */
    uint32_t nmembers;
    bool complete;       /* type_enum_set_members done */
    Span span;
    const struct EnumDecl *decl; /* its AST declaration (sema sets it) */
    Map by_name;         /* StrId -> (uintptr_t)(index + 1) */
    const char *module_path; /* M6 [sema]: as RecordInfo.module_path */
} EnumInfo;

/* M5: hard limit of @align(n) (E0342; MAX_ANON_DEPTH is the parser's, in
 * parse_expr.h). */
#define TYPE_MAX_ALIGN 4096u

typedef struct TypeTable {
    Type scalars[TY_SCALAR_COUNT]; /* indexed by kind */
    Map by_name;         /* StrId -> const Type*: the universe scope of type
                            names (i8 ... usize, int, bool; M3: f32, f64,
                            void; M4: str). Type names live in
                            their own namespace: a variable named `int` (legal
                            in legacy code) never hides the type `int`. */
    uint32_t next_id;
    /* M4 */
    Map structural;      /* hash-consing: interned key ("P<id>", "A<n>:<id>",
                            "S<id>", "Q<quals>:<id>") -> const Type* */
    const Type *str;     /* the TY_STR singleton */
} TypeTable;

/* M4 limits. */
#define TYPE_NAME_MAX 200u                            /* bytes of a structural name */
#define TYPE_MAX_OBJECT_SIZE ((UINT64_C(1) << 47) - 1) /* E0330 beyond (128 TiB) */
/* Static storage: all global variables together at most 1 GiB (E0341
 * beyond). Globals live in .bss / .data, which both targets' default small
 * code model must reach with 32-bit PC-relative relocations (arm64 ADRP:
 * +-4 GiB; x86-64: code and data within 2 GiB): a larger global passed
 * sema and then failed to link. Bigger data belongs on the heap. */
#define TYPE_MAX_STATIC_SIZE (UINT64_C(1) << 30)

/* The Compiler's table, built on first use in c->arena (types.c). */
const TypeTable *types_get(struct Compiler *c);

/* The singleton of a scalar or pseudo kind (kind <= TY_POISON). */
const Type *type_scalar(const TypeTable *tt, TypeKind kind);

/* ---- M4 constructors (hash-consed; c->types is built if needed) ------------- */
/* *T. pointee: any non-pseudo type (void and qualified types included). */
const Type *type_ptr(struct Compiler *c, const Type *pointee);
/* [count]elem. NULL when count == 0 or count * elem->size exceeds
 * TYPE_MAX_OBJECT_SIZE (the caller reports E0321 / E0330). elem must be an
 * unqualified, non-void, non-pseudo type (sema checks first: E0340 /
 * E0307). */
const Type *type_array(struct Compiler *c, const Type *elem, uint64_t count);
/* []elem (elem as for type_array). */
const Type *type_slice(struct Compiler *c, const Type *elem);
/* The TY_STR singleton. */
const Type *type_str(struct Compiler *c);
/* base with `quals` added (quals |= base->quals); quals == 0 returns base
 * itself; type_qualified(c, t, 0) == t. Never qualifies a pseudo type
 * (returns it unchanged). */
const Type *type_qualified(struct Compiler *c, const Type *base, unsigned quals);
/* M4 (test and tool hook): the type spelled exactly as type_name prints it
 * ("*const i32", "[3][]str", "const volatile u8", "*void", "[]u8"; the
 * spellings "int" and the M2 names are accepted too), built through the
 * constructors above; NULL for anything else. Iterative. Used by
 * tests/unit/test_conv.c to instantiate the rows of conv.c's reference
 * table, so test and table share one notation. */
const Type *type_from_spelling(struct Compiler *c, const char *spelling);
/* Universe lookup: "i8" ... "usize", "int" (== i32), "bool". NULL if unknown
 * (the caller reports E0305). Alias phrases are mapped to these names by the
 * parser (TypeExpr.name), so this is the only lookup sema needs. */
const Type *type_lookup(const TypeTable *tt, StrId name);

/* ---- M5 constructors (types.c) ------------------------------------------------
 * Records and enums are NOMINAL: every call creates a new Type (fresh id). */

/* A new record of kind TY_STRUCT or TY_UNION, state REC_DECLARED, size 0.
 * name NULL for an anonymous member's record (then `parent` names the
 * enclosing record for messages); opaque records stay incomplete forever.
 * Type.name is `name`, or "struct <anonymous in P>" / "union <anonymous in
 * P>" for an anonymous one. */
Type *type_record_new(struct Compiler *c, TypeKind kind, StrId name, bool opaque, const Type *parent, Span span);
/* Give rec its fields (an arena array of n Fields with name, type, span and
 * align_attr filled in; index and record are set here) and its record
 * attributes. state -> REC_FIELDS. n may be 0 (sema reports E0321 and never
 * lays it out). */
void type_record_set_fields(Type *rec, Field *fields, uint32_t n, bool packed, uint32_t align_attr);

typedef enum LayoutResult {
    LAYOUT_OK,           /* state REC_COMPLETE */
    LAYOUT_EMPTY,        /* no field (E0321) */
    LAYOUT_INCOMPLETE,   /* a field type has size 0 (an incomplete record: a
                            sema ordering bug, or an opaque record: E0322) */
    LAYOUT_TOO_LARGE,    /* size beyond TYPE_MAX_OBJECT_SIZE (E0330) */
    LAYOUT_DUP_FIELD     /* two fields reachable without a dot have one name
                            (E0215; *dup_first / *dup_second say which) */
} LayoutResult;
/* Compute offsets, size, align, flat and by_name per the LAYOUT CONTRACT
 * (lays out anonymous member records first: their nesting is bounded by
 * MAX_ANON_DEPTH, so the recursion is too). Precondition: every NAMED field
 * type is complete (records in it laid out: sema's order). On failure the
 * state is REC_ERROR. dup_first / dup_second may be NULL. */
LayoutResult type_record_layout(struct Compiler *c, Type *rec, const Field **dup_first, const Field **dup_second);
/* The field `name` reachable from record rec without a dot (anonymous
 * members included), or NULL; requires REC_COMPLETE. */
const FieldHit *type_record_lookup(const Type *rec, StrId name);

/* A new enum with base integer type `base` (i8 ... usize), no members yet. */
Type *type_enum_new(struct Compiler *c, StrId name, const Type *base, Span span);
/* Give it its members (arena array, values folded by sema). Builds by_name
 * keeping the FIRST of duplicate names (sema reports E0216). */
void type_enum_set_members(Type *e, EnumMemberInfo *members, uint32_t n);
/* M5: an enum's base type, set after every type name is known (sema: a
 * base written through typedefs declared later); before its members. */
void type_enum_set_base(Type *e, const Type *base);
/* The member `name` of enum e (index in *index, may be NULL), or NULL. */
const EnumMemberInfo *type_enum_lookup(const Type *e, StrId name, uint32_t *index);

/* fn(params...) result, hash-consed: equal parameter and result types give
 * the same Type. params are unqualified value types (records by value,
 * incomplete ones included); result any of those or void. NULL if a
 * pointer argument is NULL. */
const Type *type_fn(struct Compiler *c, const Type *const *params, uint32_t nparams, const Type *result);
/* M6: the same with the variadic bit (`fn(A, ...) R`; nparams >= 1 when
 * variadic, else NULL). type_fn(c, p, n, r) == type_fn_v(c, p, n, r, false). */
const Type *type_fn_v(struct Compiler *c, const Type *const *params, uint32_t nparams, const Type *result,
                      bool variadic);

/* "Name (aka T)" for a typedef name and its target (messages, §7); just T
 * when alias is NULL. Arena string. */
const char *type_name_aka(struct Compiler *c, StrId alias, const Type *t);

/* M5 test and tool hook: type_from_spelling extended with "fn(A, B) R"
 * (", " between parameters, exactly as type_name prints) and with user type
 * names looked up in `user` (StrId -> const Type*; may be NULL). Used by
 * test_conv.c with the conv.h fixtures (conv_ref_fixtures). */
const Type *type_from_spelling_in(struct Compiler *c, const char *spelling, const Map *user);

/* ---- queries (all accept NULL and return false / 0) ------------------------ */
static inline bool type_is_bool(const Type *t) { return t && t->kind == TY_BOOL; }
/* M6: one of the fourteen C interop integer kinds (not c_va_list). */
static inline bool type_is_c_int(const Type *t) { return t && t->kind >= TY_C_CHAR && t->kind <= TY_C_PTRDIFF; }
static inline bool type_is_c_va_list(const Type *t) { return t && t->kind == TY_C_VA_LIST; }
/* M6: c_char's signedness on the host (the compiler's own char: the host C
 * ABI's, which the generated code is compiled for). */
#define TYPE_HOST_CHAR_SIGNED (CHAR_MIN < 0)
static inline bool type_c_kind_signed(TypeKind k) {
    switch (k) {
    case TY_C_CHAR: return TYPE_HOST_CHAR_SIGNED;
    case TY_C_SCHAR: case TY_C_SHORT: case TY_C_INT: case TY_C_LONG: case TY_C_LONGLONG: case TY_C_SSIZE:
    case TY_C_PTRDIFF: return true;
    default: return false;
    }
}
static inline bool type_is_signed(const Type *t) {
    return t && ((t->kind >= TY_I8 && t->kind <= TY_ISIZE) || (type_is_c_int(t) && type_c_kind_signed(t->kind)));
}
static inline bool type_is_unsigned(const Type *t) {
    return t && ((t->kind >= TY_U8 && t->kind <= TY_USIZE) || (type_is_c_int(t) && !type_c_kind_signed(t->kind)));
}
/* A concrete integer type (not bool, not untyped). */
static inline bool type_is_integer(const Type *t) { return type_is_signed(t) || type_is_unsigned(t); }
/* M3: f32 or f64 (concrete). */
static inline bool type_is_float(const Type *t) { return t && (t->kind == TY_F32 || t->kind == TY_F64); }
/* M3: a concrete integer or float type (not bool). */
static inline bool type_is_numeric(const Type *t) { return type_is_integer(t) || type_is_float(t); }
static inline bool type_is_void(const Type *t) { return t && t->kind == TY_VOID; }
static inline bool type_is_untyped(const Type *t) {
    return t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL || t->kind == TY_UNTYPED_FLOAT ||
                 t->kind == TY_UNTYPED_STR || t->kind == TY_UNTYPED_ZERO);
}
/* ---- M4 queries (all accept NULL and return false / NULL / 0) --------------- */
static inline const Type *type_unqual(const Type *t) { return t && t->unqual ? t->unqual : t; }
static inline unsigned type_quals(const Type *t) { return t ? t->quals : 0u; }
static inline bool type_is_ptr(const Type *t) { return t && t->kind == TY_PTR; }
static inline bool type_is_array(const Type *t) { return t && t->kind == TY_ARRAY; }
static inline bool type_is_slice(const Type *t) { return t && t->kind == TY_SLICE; }
static inline bool type_is_str(const Type *t) { return t && t->kind == TY_STR; }
/* *void, *const void, ... (the pointee's unqualified type is void). */
static inline bool type_is_void_ptr(const Type *t) {
    return type_is_ptr(t) && t->elem && type_unqual(t->elem)->kind == TY_VOID;
}
/* Values passed and copied as C structs: [N]T, []T, str; M5: records. */
static inline bool type_is_aggregate(const Type *t) {
    return t && (t->kind == TY_ARRAY || t->kind == TY_SLICE || t->kind == TY_STR || t->kind == TY_STRUCT ||
                 t->kind == TY_UNION);
}
/* ---- M5 queries ---- */
static inline bool type_is_record(const Type *t) { return t && (t->kind == TY_STRUCT || t->kind == TY_UNION); }
static inline bool type_is_struct(const Type *t) { return t && t->kind == TY_STRUCT; }
static inline bool type_is_union(const Type *t) { return t && t->kind == TY_UNION; }
static inline bool type_is_enum(const Type *t) { return t && t->kind == TY_ENUM; }
static inline bool type_is_fn(const Type *t) { return t && t->kind == TY_FN; }
static inline bool type_is_opaque(const Type *t) { return type_is_record(t) && t->rec && t->rec->opaque; }
/* The base integer type of an enum, else NULL. */
static inline const Type *type_enum_base(const Type *t) { return type_is_enum(t) ? t->elem : NULL; }
/* A complete record (laid out). */
static inline bool type_record_complete(const Type *t) {
    return type_is_record(t) && t->rec && t->rec->state == REC_COMPLETE;
}
/* The pointee of a pointer (maybe qualified), else NULL. */
static inline const Type *type_pointee(const Type *t) { return type_is_ptr(t) ? t->elem : NULL; }
/* The element of an array or slice (u8 for str is NOT returned: NULL). */
static inline const Type *type_elem(const Type *t) {
    return t && (t->kind == TY_ARRAY || t->kind == TY_SLICE) ? t->elem : NULL;
}
/* A concrete value type: not void, not a pseudo type (bool, integers,
 * floats, pointers, arrays, slices, str; qualified or not). M5: also
 * records, enums and fn types, but NOT an opaque record (it has no values:
 * E0322). An incomplete non-opaque record (during sema's ordering) still
 * counts; use type_record_complete where the size matters. */
static inline bool type_is_value(const Type *t) {
    const Type *u = type_unqual(t);
    return u && u->kind != TY_VOID && (u->kind < TY_UNTYPED_INT || u->kind > TY_POISON) && !type_is_opaque(u);
}
static inline bool type_is_poison(const Type *t) { return t && t->kind == TY_POISON; }
/* bool, a concrete integer type, or an untyped int/bool constant (M2
 * meaning, unchanged: floats are NOT included; use type_is_float). */
static inline bool type_is_scalar_value(const Type *t) {
    return type_is_bool(t) || type_is_integer(t) || (t && (t->kind == TY_UNTYPED_INT || t->kind == TY_UNTYPED_BOOL));
}

/* ---- M6: the per-target C integer table ("M6 KINDS") ------------------------ */
typedef enum CTarget {
    CTARGET_MACOS_ARM64,
    CTARGET_LINUX_ARM64,
    CTARGET_LINUX_X86_64,
    CTARGET_MACOS_X86_64,
    CTARGET_COUNT_
} CTarget;
/* One integer type (fixed-width, isize / usize, or c_*) on every target. */
typedef struct CTypeInfo {
    TypeKind kind;
    const char *name;        /* "c_long", "i64", ... (the universe name) */
    const char *c_spelling;  /* exact C spelling: "long", "int64_t", "size_t" */
    uint8_t bits[CTARGET_COUNT_];
    bool is_signed[CTARGET_COUNT_];
} CTypeInfo;
/* The row of an integer kind (TY_I8..TY_USIZE, TY_C_CHAR..TY_C_PTRDIFF), or
 * NULL for any other kind. types.c. */
const CTypeInfo *type_c_info(TypeKind kind);
/* The target the compiler runs on (and generates code for). */
CTarget type_host_target(void);
/* M6 conversion rule: is every value of integer type `from` representable
 * in integer type `to` on EVERY supported target (bits and signedness of
 * both rows, per target)? False when either is not an integer kind of the
 * table. c_char is NOT special here (conv.c applies the c_char rule). */
bool type_c_lossless(TypeKind from, TypeKind to);

/* Width in bits on the current targets: bool 8 (its storage; values are
 * 0/1), i8/u8 8, ..., isize/usize TYPE_PTR_BITS; 0 for anything else
 * (floats included: integer helpers below must not see them; use
 * type_float_bits). */
unsigned type_bits(const Type *t);
/* M3: 32 for f32, 64 for f64, 0 otherwise. */
unsigned type_float_bits(const Type *t);
/* M3: the largest finite value of f32 / f64 (FLT_MAX / DBL_MAX) as a double;
 * @max(T) is this, @min(T) its negation (§4.2 Limits: the finite extremes,
 * not +-inf and not the smallest subnormal). 0 for other types. */
double type_float_max(const Type *t);
/* M3: v (a double) converted to float type t: f64 -> v; f32 -> (double)(float)v
 * (round to nearest even). */
double type_float_round(const Type *t, double v);
/* M3: E0310 check for an untyped float constant converted to float type t:
 * false iff v is finite and type_float_round(t, v) is +-inf (a finite
 * constant overflowing f32). NaN and +-inf (from folding, e.g. 1.0 / 0.0)
 * always fit: IEEE values, not range errors. Always true for f64. */
bool floatconst_fits(double v, const Type *t);
/* Limits of a concrete integer type, as two's complement bits (see
 * ExprConst.bits in ast.h: sign-extended for signed types). bool: 0 / 1. */
uint64_t type_min_bits(const Type *t);
uint64_t type_max_bits(const Type *t);

/* ---- exact integer constants -------------------------------------------------
 * The value of an untyped integer constant (a literal, possibly with a folded
 * minus): sign and magnitude, so the whole range [-(2^64-1), 2^64-1] of
 * written literals is representable (`-0` is normalised to 0). */
typedef struct IntConst {
    uint64_t mag;
    bool neg;
} IntConst;

static inline IntConst intconst_make(uint64_t mag, bool neg) {
    IntConst v;
    v.mag = mag;
    v.neg = neg && mag != 0;
    return v;
}
/* Does v lie within the range of the concrete integer type t (bool: 0 or 1)?
 * This is the E0310 check for a single untyped constant (§4.2 rule 2). */
bool intconst_fits(IntConst v, const Type *t);
/* v converted to t with wrapping (two's complement), in ExprConst.bits form. */
uint64_t intconst_bits(IntConst v, const Type *t);
/* Normalise raw bits to t's width: truncate, then sign- or zero-extend (the
 * ExprConst.bits form). */
uint64_t type_wrap_bits(const Type *t, uint64_t bits);

/* ---- function signatures (M3; internal. M5: the user-visible fn type of a
 * function is type_fn(c, sig->params (unqualified), sig->nparams, sig->ret),
 * which sema stores in FuncSig.fn_type) ------------------------------------------
 * Built by sema's collection pass for every DECL_FUNC (and for main) after
 * its header types are resolved, and hung on Symbol.sig (SYM_FUNC) and
 * FuncDecl.sig. Arena-allocated, never hash-consed (no type equality on
 * signatures is needed before fn types exist). */
typedef struct FuncSig {
    const Type *ret;            /* TY_VOID singleton for a void function (no
                                   GIVE THESE PEOPLE AIR, or `... AIR void`);
                                   i32 for a bare GIVE THESE PEOPLE AIR */
    const Type *const *params;  /* nparams entries, in order; an untyped
                                   parameter is i32; poison after E0305 /
                                   E0307 */
    uint32_t nparams;
    bool legacy;                /* "legacy shape" (§4.6): multi-line header,
                                   every parameter untyped and no return
                                   type written. Falling off the end of a
                                   value-returning legacy function returns 1
                                   with W0502; any other function returning
                                   a value gets E0501 instead. Main without a
                                   GIVE THESE PEOPLE AIR line is legacy too. */
    const Type *fn_type;        /* M5 [sema]: the TY_FN of this function's
                                   values (parameter types unqualified); NULL
                                   for main (never a value) */
    /* M6 */
    bool variadic;              /* a final `...` (variadic definition or
                                   extern); params are the FIXED ones;
                                   fn_type is then variadic too */
} FuncSig;

/* "i32", "bool", "untyped integer constant", ... (for messages: callers add
 * the backticks). */
const char *type_name(const Type *t);
void type_print(StrBuf *sb, const Type *t);

#endif
