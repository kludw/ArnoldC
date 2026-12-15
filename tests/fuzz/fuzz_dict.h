/* fuzz_dict.h - the fuzzing dictionary (M8, decision (j)): every phrase of
 * src/front/keywords.def, every @intrinsic, every symbol token of
 * src/front/lexer.h, the primitive type names and a few literal edge cases.
 *
 * Used by tests/fuzz/standalone.c (dictionary insertion mutations) and
 * printed in libFuzzer's -dict format by tests/fuzz/print_dict.c, which
 * `make fuzz` feeds to libFuzzer. The phrases come straight from
 * keywords.def, so a new phrase is fuzzed without touching this file.
 */
#ifndef ARNOLDC_TESTS_FUZZ_DICT_H
#define ARNOLDC_TESTS_FUZZ_DICT_H

#include <stddef.h>

static const char *const fuzz_dict[] = {
/* phrases (keywords.def) */
#define X(tok, phrase, cls, since, conf, doc) phrase,
#include "front/keywords.def"
#undef X
/* intrinsics (keywords.def, INTRINSIC section) */
#define X(tok, phrase, cls, since, conf, doc)
#define INTRINSIC(name, role, ms, doc) "@" #name,
#include "front/keywords.def"
#undef INTRINSIC
#undef X
    /* symbols (lexer.h TK_LPAREN ... TK_OROR) and other punctuation */
    "(", ")", "[", "]", "{", "}", ",", ".", ":", "...", "+", "-", "*", "/", "%", "&", "|", "^", "~", "!",
    "==", "!=", "<", "<=", ">", ">=", "<<", ">>", "&&", "||", "=", "->", "//", "\"", "'", "@", "\\",
    "\n", "\r\n", "\r", "\t", " ", "\xef\xbb\xbf", "\xff", "\xc3\xa9", "\xf0\x9f\x92\xaa",
    /* type names and contextual words */
    "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "isize", "usize", "f32", "f64", "bool", "str",
    "void", "c_char", "c_int", "c_long", "c_va_list", "AS", "main", "x", "_", "fn",
    /* literals */
    "0", "1", "-1", "32767", "32768", "-32768", "2147483647", "2147483648", "-2147483648", "4294967295",
    "4294967296", "9223372036854775807", "9223372036854775808", "18446744073709551615",
    "18446744073709551616", "0x", "0xFFFFFFFF", "0b", "0b1010", "1_000", "1e308", "1e309", "1e-400",
    "0.5", "1.5e10", "'a'", "'\\n'", "'\\x41'", "'\\0'", "\"\"", "\"%d\"", "\"\\n\"", "\"\\x00\"",
    "\"\\u{1F600}\"", "\"std/io\"", "\"std/math\"", "\"./x\"",
};

#define FUZZ_DICT_COUNT (sizeof fuzz_dict / sizeof fuzz_dict[0])

#endif
