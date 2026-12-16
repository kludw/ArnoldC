# The ArnoldC 2 Language Specification, version 2.0

> IT'S SHOWTIME

**Status: frozen.** This is version 2.0 of the specification of ArnoldC 2,
implemented by `arnoldc` 2.0.0. Within 2.x the language only grows; see
[Stability](#stability) for the exact promise and
[CHANGELOG.md](../CHANGELOG.md) for what each release changed.

This specification covers the lexical structure, the complete grammar, the
types and conversions, the meaning of every expression and statement, and
the run-time guarantees. It
is written from the compiler's actual parser (`src/front/parse*.c` and the
grammar comments in `src/front/parse.h` and `src/front/parse_expr.h`);
where [REWRITE_PLAN.md](REWRITE_PLAN.md) says something else, the parser
wins and the difference is listed in
[Differences from the plan](#differences-from-the-plan).

Companion documents: [KEYWORDS.md](KEYWORDS.md) lists every phrase (it is
generated from `src/front/keywords.def`), [DIAGNOSTICS.md](DIAGNOSTICS.md)
every error and warning (`arnoldc explain CODE` prints the explanation of
one), [STD.md](STD.md) the standard library, [MIGRATION.md](MIGRATION.md)
what changed since the 1.x jar, and [DEBUGGING.md](DEBUGGING.md) how to
debug the programs.

Every complete example in this file is a test: `make test-docs` compiles
and runs each `arnoldc` block (the `// EXPECT-...` comments at the end of
a block are the expected results, see `tests/runner.c`).

## Stability

**Versions.** Four version numbers are involved, and they are kept apart:

| Name | What it is |
|---|---|
| ArnoldC 1.x | the original language and its JVM compiler (`ArnoldC.jar`); `arnoldc --std=t1` accepts exactly it |
| ArnoldC 2 | the language this document specifies: 1.x plus everything new since the rewrite |
| specification 2.0 | this document, frozen |
| `arnoldc` 2.0.0 | the compiler release that implements specification 2.0 (`arnoldc --version`, git tag `v2.0.0`) |

The rewrite plan ([REWRITE_PLAN.md](REWRITE_PLAN.md), milestone M9) calls
this release "1.0": it is the first stable release of the new compiler,
numbered 2.0.0 so that it follows the 1.x jar. A 2.x compiler implements
specification 2.x; a patch release (2.0.1) fixes bugs and changes no part
of the language.

**The promise.** For every 2.x release:

- **No keyword phrase is removed or changes meaning.** A phrase keeps its
  exact spelling, its syntactic role (block opener, statement, operator,
  type alias, ...), its dialect, and its meaning: the operator it is, with
  its symbol, precedence and associativity, or the type it names. The same
  holds for the intrinsics (`@name`) and for the diagnostic codes: a code's
  number, its severity, its `-W` flag and its meaning never change (its
  wording may improve), and a number is never reused.
- **No accepted program changes meaning.** A program that a 2.x compiler
  accepts is accepted by every later 2.x compiler, prints the same output
  and exits with the same status. The one exception is a compiler bug,
  where the compiler disagreed with this specification: it is fixed to
  follow the specification and listed in the changelog.
- **New things arrive only additively:** new phrases, intrinsics, types,
  diagnostic codes, compiler options and standard-library functions. A new
  phrase never changes how an accepted program lexes (no new single-word
  keywords, and no phrase that extends or shadows an existing one; the
  lexer's phrase-prefix tests check every pair).
- **Deprecation happens only through warnings.** Something may become a
  warning in 2.x, and can only go away in a 3.0. New warnings may appear in
  any release, so a build with `-Werror` opts into failing on them.
- **`--std=t1` is frozen too**: it keeps accepting exactly the 1.x
  language, with the 1.x behaviour it reproduces today.

Not covered by the promise: the exact text of messages, the generated C and
its symbol names (only `@export`ed names are stable), the `--emit=tokens`,
`ast` and `lir` dumps, the speed of the compiler, and the names of
standard-library members that start with `_`.

**How it is enforced.** `tools/keywords.lock` records every phrase
(`THERE IS NO BATHROOM` included) with its exact spelling, role and
dialect; for the operator and type phrases also their meaning (the symbol,
precedence and associativity of an operator, the type an alias names);
every contextual word (`FROM`, `UNTIL`, `BY`, `IN`, `AS`, `const`,
`volatile`, `fn`) with the construct that reads it; every intrinsic with
its role; and every code with its severity and `-W` flag. `make test` runs
`make check-keyword-freeze`, which fails when `keywords.def`,
`operators.def`, `codes.def` or the contextual-word table of
`tools/gen_docs.c` removes or changes anything the lock records. An
addition passes the check, and `make freeze-keywords` records it in the
lock. A new statement- or block-level phrase (any class other than the
operators, types, `@` literals and comments, which are grouped by their
class) must also be given its concept group in `GROUP_OF` in
`tools/gen_docs.c`, the table KEYWORDS.md is generated from; until it is,
the check fails with "has no concept group". What a statement or block phrase does is not a field of the lock: it
is fixed by this specification and checked by the test suite (`tests/`,
the doc tests and the 89 legacy programs), which every 2.x release passes.

## Contents

1. [A first program](#1-a-first-program)
2. [Lexical structure](#2-lexical-structure)
3. [Grammar](#3-grammar)
4. [Types](#4-types)
5. [Expressions](#5-expressions)
6. [Statements](#6-statements)
7. [Functions](#7-functions)
8. [Records, unions, enums and typedefs](#8-records-unions-enums-and-typedefs)
9. [Pointers, arrays, slices, strings and the heap](#9-pointers-arrays-slices-strings-and-the-heap)
10. [Modules](#10-modules)
11. [Talking to C](#11-talking-to-c)
12. [Compile-time if](#12-compile-time-if)
13. [Run-time behaviour](#13-run-time-behaviour)
14. [Dialects](#14-dialects)
15. [Differences from the plan](#differences-from-the-plan)

## 1. A first program

```arnoldc
LISTEN TO ME VERY CAREFULLY gcd(a: i64, b: i64) GIVE THESE PEOPLE AIR i64
    STICK AROUND b IT'S NOT A TUMOR 0
        HEY CHRISTMAS TREE t: i64 YOU SET US UP a I LET HIM GO b
        GET TO THE CHOPPER a HERE IS MY INVITATION b
        GET TO THE CHOPPER b HERE IS MY INVITATION t
    CHILL
    I'LL BE BACK a
HASTA LA VISTA, BABY

IT'S SHOWTIME
TALK TO THE HAND "gcd(1071, 462) = ", gcd(1071, 462)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: gcd(1071, 462) = 21
```

A program is a list of top-level declarations: functions, at most one
`IT'S SHOWTIME` block (the main program), globals, constants, types,
imports and externs, in any order. Statements live inside functions and
main. One line is one statement.

Every ArnoldC 1.x program is still an ArnoldC 2 program and means what it
meant (the few accidents of the 1.x jar are listed in
[MIGRATION.md](MIGRATION.md)):

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE x
YOU SET US UP 2
GET TO THE CHOPPER x
HERE IS MY INVITATION x
GET UP 3
YOU'RE FIRED 4
ENOUGH TALK
TALK TO THE HAND x
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 20
```

## 2. Lexical structure

### 2.1 Source text

A source file is bytes, normally UTF-8. A leading UTF-8 byte order mark is
skipped, CRLF line endings are accepted like LF (except inside a string
literal that spans lines, which keeps its bytes as written), and the last
line needs no newline. Bytes of 0x80 and above may appear only inside
string and character literals and comments (elsewhere: E0003); invalid
UTF-8 there is warning W0004, so Latin-1 files from 1.x still compile.
Spaces, tabs and the other horizontal blanks separate tokens; indentation
has no meaning.

### 2.2 Lines

One statement per line. The end of a line is a token (written `EOL` in the
grammar): the newline itself, the end of the file, or a comment followed by
either. Blank lines are ignored. Inside `( )`, `[ ]` and `{ }` newlines are
not tokens, so a call, a cast or a literal may span lines; a line that
starts with a statement or block phrase closes any bracket left open, so
one stray `(` cannot swallow the rest of the file.

### 2.3 Phrases

Keywords are ALL CAPS phrases from the films, listed in
[KEYWORDS.md](KEYWORDS.md). The lexer matches them whole word by whole
word, greedily, through a trie: `GET TO THE CHOPPER` is one token, and so
is `I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM
ANSWERED IMMEDIATELY`. The rules:

- The words are separated by any run of spaces and tabs, but must be on one
  line, in exact upper case. A carriage return, vertical tab or form feed
  between them does not separate them (error E0110); between other tokens
  it counts as a blank.
- An apostrophe between letters belongs to its word (`I'LL`, `DON'T`); a
  word with an apostrophe is never an identifier.
- The comma of `HASTA LA VISTA, BABY` and the `!` of `DILLON! YOU SON OF A
  BITCH` belong to their phrases. Written without them, the phrase is still
  recognised, with warning W0002 and a fix-it.
- A run of words that does not complete a phrase falls back to
  identifiers: a 1.x variable may be called `GET`, `DO` or `YOU`. A run of
  ALL CAPS words where a phrase was expected and that is close to one is
  error E0110 with a suggestion (`GET TO THE CHOPPA`).
- **Single-name slots.** The name after `HEY CHRISTMAS TREE`, `GET TO THE
  CHOPPER`, `GET YOUR ASS TO MARS`, `LISTEN TO ME VERY CAREFULLY` and `I
  NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE` accepts any single
  word, the soft keywords included.
- **Legacy argument lists.** In `DO IT NOW f a b`, every phrase after
  `DO IT NOW` is split back into the identifiers it is made of, as 1.x read
  them, with warning W0001: `DO IT NOW f TRUE LIES` passes the variables
  `TRUE` and `LIES`. A phrase containing a word that cannot be an
  identifier (`YOU'RE FIRED`) is error E0011, as in 1.x.

```arnoldc
LISTEN TO ME VERY CAREFULLY show
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b
    TALK TO THE HAND a GET UP b
HASTA LA VISTA, BABY

IT'S SHOWTIME
HEY CHRISTMAS TREE GET
YOU SET US UP 40
HEY CHRISTMAS TREE UP
YOU SET US UP 2
DO IT NOW show GET UP
YOU HAVE BEEN TERMINATED
// EXPECT-WARNING W0001 @12:16
// EXPECT-STDOUT: 42
```

### 2.4 Soft keywords

`BULLSHIT` (else) and `CHILL` (end of a loop) are the only single-word
keywords, and both were variable names in 1.x programs. They are keywords
only at the start of a statement, and `BULLSHIT` also as the separator of
an open ternary; everywhere else they are identifiers.

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE CHILL
YOU SET US UP 1
STICK AROUND CHILL
    TALK TO THE HAND CHILL
    GET TO THE CHOPPER CHILL
    HERE IS MY INVITATION 0
    ENOUGH TALK
CHILL
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 1
```

### 2.5 Contextual words

Some identifiers are words of one construct and plain names everywhere
else:

- `FROM`, `UNTIL`, `BY` and `IN` in a `TWO WEEKS` loop header. There, an
  operand spelled like one of them must be parenthesised:
  `TWO WEEKS i FROM (UNTIL) UNTIL n` (the loop variable right after
  `TWO WEEKS` may have any name).
- `AS` after the path string of `COME WITH ME IF YOU WANT TO LIVE`.
- `const`, `volatile` and `fn` (directly followed by `(`) at the start of
  a type, and the four words `THERE IS NO BATHROOM` (`void`) in a type.
- The builtin type names (`i32`, `str`, `c_int`, ...), which are looked up
  only in type position: a 1.x variable called `int` or `str` still works.

### 2.6 Identifiers

`[A-Za-z_][A-Za-z0-9_]*`. Identifiers are case-sensitive. Names that
collide with C keywords or libc (`int`, `default`, `printf`, `main`) are
fine: every name is mangled in the generated C. A name starting with `_` is
private to its module. Lowercase or camelCase names can never collide with
a phrase, so they are the recommended style for new code.

### 2.7 Literals

| Literal | Examples | Type |
|---|---|---|
| decimal, hex, binary integer | `42`, `0xFF`, `0b1010`, `1_000_000` | untyped integer constant |
| floating point | `3.25`, `1e9`, `2.5e-3`, `1_000.5` | untyped float constant |
| character | `'A'`, `'\n'`, `'\x41'` | `u8` |
| string | `"text\n"`, adjacent literals concatenate | `str` (or `*const u8`) |
| boolean | `@NO PROBLEMO`, `@I LIED` | `bool` (1 and 0 in integer contexts) |
| zero value | `@PLAIN ZERO` | whatever the context needs |

`_` may separate digits (never lead, trail or double). Leading zeros are
decimal (`007` is 7); there are no octal or hexadecimal float literals, and
`1.` / `.5` are errors (write `1.0` / `0.5`). Escapes in strings and
characters are C's: `\n \t \r \a \b \f \v \\ \" \' \? \ooo \xHH \uXXXX
\UXXXXXXXX` (a character literal must be one byte). A string may contain raw
newlines. 1.x strings could not contain a backslash, so escapes changed no
1.x program.

```arnoldc
IT'S SHOWTIME
TALK TO THE HAND 0xFF, " ", 0b1010, " ", 1_000_000, " ", 007, " ", 'A'
TALK TO THE HAND "I'll be " "back", "\x21", " ", 2.5e-3
TALK TO THE HAND @NO PROBLEMO, @I LIED
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 255 10 1000000 7 65
// EXPECT-STDOUT: I'll be back! 0.0025
// EXPECT-STDOUT: 10
```

### 2.8 Comments

`//` runs to the end of the line. The phrase `SHUT UP` does the same, at
the start of a statement, on a line of its own or after a complete
statement (inside a legacy argument list it is split into two identifiers
like every other phrase, so `//` is the safe choice there).

### 2.9 The minus rule

`-` is always its own token. Before a number it may be part of the
literal: a prefix `-` (or `GET DOWN`) applied directly to an integer or
float literal is folded into it, so `-2147483648` is a valid `i32`. In a
legacy argument list a `-` that follows a blank and is directly followed by
digits starts a negative argument: `DO IT NOW f a -1` passes two arguments,
as in 1.x. Everywhere else `a -1`, `a - 1` and `a-1` all subtract.

### 2.10 Intrinsics and punctuation

`@` followed by a lowercase name is an intrinsic (`@min`, `@offset_of`,
`@os`, ...; the table is in [KEYWORDS.md](KEYWORDS.md#intrinsics)). They
live in their own namespace. Punctuation is structure only: `( ) [ ] { }
, . : ...`. Every operator is a phrase or its C symbol (section 5).

## 3. Grammar

### 3.1 Notation

```ebnf
rule      = definition ;            (* a production *)
"PHRASE"                            (* a keyword phrase (KEYWORDS.md) *)
'x'                                 (* punctuation, a symbol or a contextual word *)
[ x ]     { x }     x | y     ( x ) (* optional, repeated, alternative, group *)
IDENT INT FLOAT CHAR STRING         (* token classes, section 2 *)
PHRASE_WORD                         (* the first word of a phrase, split off it *)
EOL                                 (* end of a logical line, section 2.2 *)
name      = IDENT | "BULLSHIT" | "CHILL" ;   (* plus, in a single-name slot,
                                                one word split from a phrase *)
(*t2*)                              (* not accepted under --std=t1 (E0109) *)
```

`--std=t1` accepts exactly the 1.x subset: the forms below without a
`(*t2*)` mark, with `atom` in every operand position. The default dialect
accepts everything.

### 3.2 Programs and declarations

```ebnf
program       = { EOL | top_item } ;          (* nothing at all: E0108 *)
top_item      = main | function
              | global | constant | static_assert          (*t2*)
              | record | opaque_record | enum | typedef    (*t2*)
              | import | extern_fn | extern_var            (*t2*)
              | attribute_line | comptime_if ;             (*t2*)

main          = "IT'S SHOWTIME" EOL [ main_line ] [ main_line ]
                { statement } "YOU HAVE BEEN TERMINATED" EOL ;
main_line     = "GIVE THESE PEOPLE AIR" [ type ] EOL                      (*t2*)
              | "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE"
                name [ ':' type ] EOL ;                                   (*t2*)

function      = "LISTEN TO ME VERY CAREFULLY" name
                ( compact_header | legacy_header )
                { statement } "HASTA LA VISTA, BABY" EOL ;
compact_header = '(' [ param { ',' param } [ ',' '...' ] ] ')'
                 [ "GIVE THESE PEOPLE AIR" [ type ] ] EOL ;               (*t2*)
legacy_header = EOL { "I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE"
                      name [ ':' type (*t2*) ] EOL }
                [ "GIVE THESE PEOPLE AIR" [ type (*t2*) ] EOL ] ;
param         = name [ ':' type ] ;

global        = var_decl ;                                                (*t2*)
constant      = "IT CAN'T BE BARGAINED WITH" name [ ':' type ]                         (*t2*)
                ( "YOU SET US UP" expr EOL | EOL "YOU SET US UP" expr EOL ) ;
var_decl      = [ align_line ] "HEY CHRISTMAS TREE" name [ ':' type (*t2*) ]
                ( "YOU SET US UP" expr EOL                                (*t2*)
                | EOL [ "YOU SET US UP" operand EOL ] ) ;   (* t1: the second
                                                               line is required *)
static_assert = "TRUST ME" expr [ ',' expr ] EOL ;                        (*t2*)
```

The order of top-level items never matters: every top-level name is
visible in the whole module.

### 3.3 Statements

```ebnf
statement     = EOL | var_decl | constant | static_local
              | assignment | incdec | print | call | return
              | if | while | for | for_in | do_while | switch
              | loop_label | label | break | continue | goto
              | exit | free | defer | assert | panic ;
              (* all but var_decl, assignment's chain form, print, call,
                 return, if and while are t2 only *)

static_local  = [ align_line ] "STAY HERE" var_decl ;
assignment    = "GET TO THE CHOPPER" lvalue
                ( EOL chain
                | "HERE IS MY INVITATION" expr EOL                        (*t2*)
                | compound_op expr EOL ) ;                                (*t2*)
chain         = "HERE IS MY INVITATION" operand EOL
                { infix_op operand EOL }       (* t1: the nine 1.x phrases *)
                "ENOUGH TALK" EOL ;
incdec        = ( "IT'S TURBO TIME" | "HE'LL LIVE" ) lvalue EOL ;
print         = ( "TALK TO THE HAND" | "WHISPER TO THE HAND"
                | "DILLON! YOU SON OF A BITCH" ) expr { ',' expr } EOL ;
                (* t1: TALK TO THE HAND ( STRING | atom ) EOL *)

call          = [ "GET YOUR ASS TO MARS" lvalue EOL ] "DO IT NOW"
                ( name { atom } EOL                     (* legacy argument list *)
                | name '(' [ expr { ',' expr } ] ')' EOL                  (*t2*)
                | postfix EOL                (*t2*) (* must end in a call *)
                | EOL "I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT
                       TO HAVE THEM ANSWERED IMMEDIATELY" EOL ) ;
return        = "I'LL BE BACK" [ expr ] EOL ;
exit          = "I WON'T BE BACK" [ expr ] EOL ;

if            = "BECAUSE I'M GOING TO SAY PLEASE" expr EOL { statement }
                { "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE" expr EOL     (*t2*)
                  { statement } }
                [ "BULLSHIT" EOL { statement } ]
                "YOU HAVE NO RESPECT FOR LOGIC" EOL ;
while         = "STICK AROUND" expr [ "ONE MORE REP" step (*t2*) ] EOL
                { statement } "CHILL" EOL ;
step          = lvalue "HERE IS MY INVITATION" expr
              | lvalue compound_op expr
              | ( "IT'S TURBO TIME" | "HE'LL LIVE" ) lvalue ;
for           = "TWO WEEKS" name [ ':' type ] 'FROM' expr 'UNTIL' expr
                [ 'BY' expr ] EOL { statement } "CHILL" EOL ;
for_in        = "TWO WEEKS" [ name ',' ] [ '&' | "SARAH CONNOR" ] name
                [ ':' type ] 'IN' expr EOL { statement } "CHILL" EOL ;
do_while      = "COME ON DO IT" EOL { statement } "DO IT AGAIN" expr EOL ;
switch        = "WHO IS YOUR DADDY AND WHAT DOES HE DO" expr EOL
                { case } "STOP WHINING" EOL ;
case          = "MY DAD IS" expr { ',' expr } EOL { statement }
              | "YOU LACK DISCIPLINE" EOL { statement } ;
loop_label    = "LET'S PARTY" name EOL { EOL } ( while | for | for_in | do_while ) ;
label         = "LET'S PARTY" name EOL ;     (* not followed by a loop *)
break         = "GET OUT" [ name ] EOL ;
continue      = "DON'T DISTURB MY FRIEND HE'S DEAD TIRED" [ name ] EOL ;
goto          = "SEE YOU AT THE PARTY" name EOL ;
free          = "YOU'VE JUST BEEN ERASED" lvalue EOL ;
defer         = "REMEMBER WHEN I SAID I'D KILL YOU LAST" simple_statement ;
simple_statement = call (* without GET YOUR ASS TO MARS *) | assignment
                   (* not a chain *) | incdec | print | free | assert
                   | panic | exit ;
assert        = "TRUST ME" expr [ ',' expr ] EOL ;
panic         = "WHAT THE FUCK DID I DO WRONG" [ expr ] EOL ;

lvalue        = { "OPEN YOUR MIND" | '*' } ( name | '(' expr ')' )
                { '[' index ']' | '.' member | '(' [ args ] ')' } ;
operand       = expr (*t2*) | atom ;           (* t1: atom only *)
atom          = INT | '-' INT | name | "@NO PROBLEMO" | "@I LIED"
              | FLOAT | '-' FLOAT | CHAR | "@PLAIN ZERO" ;  (* last four: t2 *)
compound_op   = "GET UP" | '+' | "GET DOWN" | '-' | "YOU'RE FIRED" | '*'
              | "HE HAD TO SPLIT" | '/' | "I LET HIM GO" | '%'
              | "THEY WERE ALL BAD" | '&' | "COOL PARTY" | '|'
              | "ONLY THEIR MOTHER CAN TELL THEM APART" | '^'
              | "WHAT A HOTHEAD" | '<<' | "EVERYBODY CHILL" | '>>' ;
```

The statement after `GET TO THE CHOPPER lvalue` is decided by one token:
the end of the line starts a chain, `HERE IS MY INVITATION` a one-line
assignment, an arithmetic, bitwise or shift operator a compound assignment;
a comparison or logical operator there is E0115.

### 3.4 Expressions

```ebnf
expr          = ternary | binary ;
ternary       = "IF IT BLEEDS" expr "WE CAN KILL IT" expr "BULLSHIT" expr ;
binary        = unary { infix_op unary } ;     (* precedence climbing, 5.1 *)
unary         = prefix_op unary | postfix ;
prefix_op     = "GET DOWN" | '-' | "NOT TO BE" | '!'
              | "TONIGHT HELL FREEZES OVER" | '~'
              | "SARAH CONNOR" | '&' | "OPEN YOUR MIND" | '*' ;
infix_op      = compound_op
              | "YOU HIT LIKE A VEGETARIAN" | '<' | "I'M AN OBSOLETE DESIGN" | '<='
              | "LET OFF SOME STEAM BENNET" | '>' | "I'M OLD NOT OBSOLETE" | '>='
              | "YOU ARE NOT YOU YOU ARE ME" | '==' | "IT'S NOT A TUMOR" | '!='
              | "KNOCK KNOCK" | '&&' | "CONSIDER THAT A DIVORCE" | '||' ;
postfix       = primary { '(' [ args ] ')' | '[' index ']' | '.' member } ;
args          = expr { ',' expr } ;
index         = expr | [ expr ] ':' [ expr ] ;
member        = IDENT | "BULLSHIT" | "CHILL" | PHRASE_WORD ;
primary       = INT | FLOAT | CHAR | STRING { STRING }
              | "@NO PROBLEMO" | "@I LIED" | "@PLAIN ZERO"
              | name | name '{' [ elems ] '}' | name '.' IDENT '{' [ elems ] '}'
              | '{' [ elems ] '}'
              | '(' expr ')'
              | "I'M A COP YOU IDIOT" '(' type ',' expr ')'
              | "PUMPING IRON" '(' type ')'
              | "REMEMBER IT FOR YOU WHOLESALE" '(' type [ ',' expr ] ')'
              | intrinsic ;
elems         = elem { ',' elem } [ ',' ] ;
elem          = expr | name ':' expr ;         (* all positional or all named *)
intrinsic     = ( '@min' | '@max' | '@align_of' | '@va_arg' ) '(' type ')'
              | '@offset_of' '(' type ',' member { '.' member } ')'
              | '@va_rest' '(' ')' | '@os' | '@arch' | '@debug'
              | ( '@flag' | '@has_flag' ) '(' STRING { STRING } ')' ;
```

The `{` of a composite literal `T{...}` must be on the line of the type
name. A prefix operator binds looser than postfix: `*p[i]` is `*(p[i])`.
Expressions nest at most 1000 levels deep (E0111). Every operator of an
unparenthesised chain nests its left side one level deeper (`a + b + c`
is `(a + b) + c`), so a chain of more than 1000 operators is E0111 too;
group it (`(a + b) + (c + d)`) or split it with variables.

### 3.5 Types

```ebnf
type          = { 'const' | 'volatile' | "EVERYTHING FREEZES" } ctor ;
ctor          = ( '*' | "POINT BLANK" ) type
              | '[' ']' type
              | '[' expr ']' type
              | "PHASED PLASMA RIFLE IN THE" expr "WATT RANGE" type
              | base ;
base          = IDENT | name '.' IDENT
              | "MILK IS FOR BABIES" | "YOU'RE ONE UGLY MOTHERFUCKER"
              | "BIG MISTAKE" | "TRUE LIES" | "THE ICE AGE"
              | 'THERE' 'IS' 'NO' 'BATHROOM'
              | 'fn' '(' [ type { ',' type } [ ',' '...' ] ] ')' type ;
```

The result type of `fn(...)` is mandatory (`fn(*void) void`), so a type is
never followed by an optional part that could swallow an expression.

### 3.6 Records, enums, typedefs, modules, C and attributes

```ebnf
record        = struct_open name EOL { member_line } "LIVING TISSUE OVER A METAL ENDOSKELETON" EOL
              | "WE'RE TWINS" name EOL { member_line } "WE'RE BASICALLY THE SAME" EOL ;
struct_open   = "I'M A CYBERNETIC ORGANISM" ;
member_line   = EOL | [ align_line ] "HEY CHRISTMAS TREE" name ':' type EOL
              | ( struct_open | "WE'RE TWINS" ) EOL { member_line } closer EOL ;
                                               (* nameless: an anonymous member *)
closer        = "LIVING TISSUE OVER A METAL ENDOSKELETON"   (* after struct_open *)
              | "WE'RE BASICALLY THE SAME" ;                    (* after "WE'RE TWINS" *)
opaque_record = "I'M A FRIEND OF SARAH CONNOR" ( struct_open | "WE'RE TWINS" ) name EOL ;
enum          = "CRUSH YOUR ENEMIES" name [ ':' type ] EOL
                { EOL | member_word [ "YOU SET US UP" expr ] EOL }
                "HEAR THE LAMENTATION OF THEIR WOMEN" EOL ;
member_word   = member ;              (* as after '.': an IDENT, a soft keyword
                                          or the first word of a phrase *)
typedef       = "IF I'M NOT ME THEN WHO THE HELL AM I" name ':' type EOL ;

import        = "COME WITH ME IF YOU WANT TO LIVE" STRING { STRING } [ 'AS' name ] EOL ;
extern_fn     = "I'M A FRIEND OF SARAH CONNOR" name
                '(' [ name ':' type { ',' name ':' type } [ ',' '...' ] ] ')'
                [ "GIVE THESE PEOPLE AIR" [ type ] ] EOL ;
extern_var    = "I'M A FRIEND OF SARAH CONNOR" name ':' type EOL ;

attribute_line = ( '@packed' | align_line | '@export' [ '(' STRING ')' ]
                 | '@link' '(' STRING ')' | '@inline' | '@noreturn' ) EOL ;
                 (* each on its own line before the declaration it applies to;
                    only blank and comment lines may come between *)
align_line    = '@align' '(' expr ')' EOL ;

comptime_if   = "BECAUSE I'M GOING TO SAY PLEASE" expr EOL { top_item }
                { "BULLSHIT BECAUSE I'M GOING TO SAY PLEASE" expr EOL { top_item } }
                [ "BULLSHIT" EOL { top_item } ]
                "YOU HAVE NO RESPECT FOR LOGIC" EOL ;  (* at the top level only *)
```

`@packed` applies to a record; `@align(n)` to a record, a member line, a
global or a local; `@export` and `@inline` to a function; `@noreturn` to a
function or an extern function; `@link` to an extern. Anything else after
an attribute is E0127 (layout), E0618 (`@export`), E0133 (`@inline`),
E0134 (`@noreturn`) or E0624 (`@link`); an attribute written twice is the
same error. `IT'S SHOWTIME` takes no attribute.

<!-- function attributes (M9): the semantics of @inline and @noreturn -->
**Function attributes.** `@inline` is a hint and never changes what a
program does: the function becomes a C `static inline` function (an
`@export`ed one keeps a real exported symbol that calls the inline body;
a variadic one stays an ordinary exported function). `@noreturn` promises
that the function never returns to its caller:

- its body may not contain `I'LL BE BACK` (E0518), and no path may reach
  its closing line (E0517): every path ends in `I WON'T BE BACK`, a panic,
  a call statement to a `@noreturn` function, or a loop that never ends;
- a call STATEMENT to it by name (`DO IT NOW die(...)`, also qualified
  `DO IT NOW os.exit(1)` and with `GET YOUR ASS TO MARS`) ends the path
  like `I WON'T BE BACK`: no E0501 after it, W0507 for a statement after
  it. A call inside an expression, or through a `fn` value, is an
  ordinary call;
- the defers pending around such a call do not run (the callee leaves the
  process, as `I WON'T BE BACK` does);
- the generated C declares it `_Noreturn`. `std/os.exit` and
  `std/libc/stdlib`'s `exit` and `abort` are `@noreturn`.

```arnoldc
@noreturn
LISTEN TO ME VERY CAREFULLY die(msg: str)
    DILLON! YOU SON OF A BITCH msg
    I WON'T BE BACK 2
HASTA LA VISTA, BABY

@inline
LISTEN TO ME VERY CAREFULLY half(n: i32) GIVE THESE PEOPLE AIR i32
    BECAUSE I'M GOING TO SAY PLEASE n % 2 == 0
        I'LL BE BACK n / 2
    YOU HAVE NO RESPECT FOR LOGIC
    DO IT NOW die("odd")
HASTA LA VISTA, BABY

IT'S SHOWTIME
    TALK TO THE HAND half(84)
    TALK TO THE HAND half(3)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 42
// EXPECT-STDERR: odd
// EXPECT-EXIT 2
// EXPECT-NO-OTHER-WARNINGS
```
<!-- end of the function attributes (M9) -->

## 4. Types

### 4.1 The types

| Kind | Canonical spelling | Arnold alias |
|---|---|---|
| signed integers | `i8 i16 i32 i64 isize` | `MILK IS FOR BABIES` (i8), `YOU'RE ONE UGLY MOTHERFUCKER` (i32), `BIG MISTAKE` (i64) |
| unsigned integers | `u8 u16 u32 u64 usize` | |
| the 1.x integer | `int` = `i32` | |
| floating point | `f32 f64` | `THE ICE AGE` (f64) |
| boolean | `bool` | `TRUE LIES` |
| nothing | `void` (function results and `*void` only) | `THERE IS NO BATHROOM` |
| C interop | `c_char c_schar c_uchar c_short c_ushort c_int c_uint c_long c_ulong c_longlong c_ulonglong c_size c_ssize c_ptrdiff` (distinct), `c_float c_double` (= `f32 f64`), `c_va_list` | |
| pointer | `*T`, `*const T`, `*volatile T`, `*void` | `POINT BLANK T`, `EVERYTHING FREEZES` = `const` |
| array | `[N]T` (a value: it copies) | `PHASED PLASMA RIFLE IN THE N WATT RANGE T` |
| slice | `[]T` = `{ptr: *T, len: usize}` | |
| string | `str` = `{ptr: *const u8, len: usize}`, read-only bytes | |
| function | `fn(A, B) R` | |
| records | structs, unions, enums (nominal), typedefs (transparent) | |

An alias is exactly the type it stands for, in every position where a type
is written:

```arnoldc
I'M A CYBERNETIC ORGANISM Rifle
    HEY CHRISTMAS TREE watts: PHASED PLASMA RIFLE IN THE 4 WATT RANGE BIG MISTAKE
    HEY CHRISTMAS TREE loaded: TRUE LIES
LIVING TISSUE OVER A METAL ENDOSKELETON

LISTEN TO ME VERY CAREFULLY total(r: POINT BLANK Rifle) GIVE THESE PEOPLE AIR i64
    HEY CHRISTMAS TREE sum: BIG MISTAKE YOU SET US UP 0
    TWO WEEKS w IN r.watts
        GET TO THE CHOPPER sum GET UP w
    CHILL
    I'LL BE BACK sum
HASTA LA VISTA, BABY

IT'S SHOWTIME
HEY CHRISTMAS TREE r: Rifle YOU SET US UP Rifle{{10, 20, 30, 40}, @NO PROBLEMO}
HEY CHRISTMAS TREE same: [4]i64 YOU SET US UP r.watts
TALK TO THE HAND total(&r), " ", same[3], " ", PUMPING IRON(PHASED PLASMA RIFLE IN THE 4 WATT RANGE BIG MISTAKE)
TALK TO THE HAND I'M A COP YOU IDIOT(THE ICE AGE, 1) HE HAD TO SPLIT 4.0, " ", @max(MILK IS FOR BABIES)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 100 40 32
// EXPECT-STDOUT: 0.25 127
```

### 4.2 Declarations and inference

`HEY CHRISTMAS TREE x: T YOU SET US UP e` declares `x` of type `T`.
Without `: T` the type is inferred from `e`, except that untyped integer
constants and `@NO PROBLEMO` / `@I LIED` give `int` (the 1.x rule; a typed
expression is never narrowed). With neither type nor initialiser, the
variable is an `int`. Every variable starts zeroed. `IT CAN'T BE BARGAINED WITH` declares
a constant of a `bool`, integer or float type (a `str` constant is E0199 for
now: use a global); its initialiser must be a constant expression, and a
constant may be used wherever one is required (array sizes, case labels,
enum values, other constants).

### 4.3 Untyped constants

Integer and float literals have no type until they meet one:

- **Constant contexts** (constants, global initialisers, array sizes, enum
  values, case labels, compile-time conditions) fold with arbitrary
  precision and range-check the result against the target type (E0310).
- **A single constant converted to a typed target** is range-checked
  wherever it appears: `HEY CHRISTMAS TREE b: u8 YOU SET US UP 300` is
  E0310.
- **Run-time expressions** give each untyped operand the type of the other
  operand (or of the target, `int` without one) and wrap at that width,
  exactly as the JVM did: `HEY CHRISTMAS TREE b: u8 YOU SET US UP 200 GET UP
  100` stores 44. When the compiler can see that such an expression wraps
  it says so with W0311.

### 4.4 Conversions

Conversions are explicit except for the lossless ones. The matrix (one
table in `src/sema/conv.c`, every cell tested):

| From → to | Implicitly | With `I'M A COP YOU IDIOT(T, e)` |
|---|---|---|
| integer → wider integer of the same signedness; unsigned → strictly wider signed | yes | yes |
| `bool` → integer (0 / 1) | yes | yes |
| integer → narrower or other signedness | no | yes: modulo 2^N |
| integer → `bool` | no | yes: `x != 0` |
| integer → float | no (untyped constants: yes) | yes: rounded to nearest |
| float → integer | no | yes: **saturating**, NaN gives 0 |
| `f32` → `f64` | yes | yes |
| `f64` → `f32` | no | yes: rounded to nearest |
| `*T` → `*const T`, `*volatile T`; `*T` ↔ `*void` (keeping qualifiers) | yes | yes |
| `*T` → `*U`, dropping qualifiers | no | yes |
| `*T` ↔ `usize` / `isize` | no | yes |
| `fn(...) R` ↔ `*void` | no | yes |
| `[N]T` place → `[]T` | yes | yes |
| string literal → `str`, `*const u8`, `*const c_char` | yes | yes |
| `[]u8` → `str` | no | yes |
| integer ↔ enum | no | yes (no range check) |
| `@PLAIN ZERO` → any value type | yes | yes |

The `c_*` integer types convert implicitly to and from a fixed-width type
only when the conversion is lossless on every supported target (`c_int` ↔
`i32`, `c_long` → `i64`, `u32` → `c_size`); `c_char` converts implicitly
only from constants. Everything else, `bool` ↔ float and arrays of different
lengths included, does not convert at all (E0302 / E0304).

Binary operators convert their operands the same way: an untyped operand
takes the other operand's type, and the result type is the wider operand's.
There is no promotion to `int`, so `i8 + i8` is an `i8` and wraps at 8 bits.
Mixing signed and unsigned operands is E0315, unless the unsigned one is
strictly narrower (it then widens).

## 5. Expressions

### 5.1 Operators and precedence

Every operator is an Arnold phrase or its C symbol, interchangeable within
one role. A phrase has exactly one role: `YOU'RE FIRED p` is not a
dereference and `a SARAH CONNOR b` is not a bitwise and (E0403); `GET DOWN`,
like `-`, is both subtraction and negation. `*`, `&` and `-` are resolved
by position. This table is generated from `src/front/operators.def`:

<!-- gen_docs: precedence BEGIN -->
| Level | Operators: phrase / symbol | Associativity |
|---|---|---|
| 0 primary | `I'M A COP YOU IDIOT(T, e)` (cast), `PUMPING IRON(T)` (size of T, a `usize`), `REMEMBER IT FOR YOU WHOLESALE(T)` / `REMEMBER IT FOR YOU WHOLESALE(T, n)` (zeroed heap allocation), `( e )` | n/a |
| 1 postfix | call `f(a, b)`, index `a[i]`, slice `a[lo:hi]`, member `s.f` (punctuation only) | left |
| 2 prefix | `GET DOWN` / `-`, `NOT TO BE` / `!`, `TONIGHT HELL FREEZES OVER` / `~`, `SARAH CONNOR` / `&`, `OPEN YOUR MIND` / `*` | right |
| 3 multiplicative | `YOU'RE FIRED` / `*`, `HE HAD TO SPLIT` / `/`, `I LET HIM GO` / `%` | left |
| 4 additive | `GET UP` / `+`, `GET DOWN` / `-` | left |
| 5 shift | `WHAT A HOTHEAD` / `<<`, `EVERYBODY CHILL` / `>>` | left |
| 6 relational | `YOU HIT LIKE A VEGETARIAN` / `<`, `I'M AN OBSOLETE DESIGN` / `<=`, `LET OFF SOME STEAM BENNET` / `>`, `I'M OLD NOT OBSOLETE` / `>=` | non-associative |
| 7 equality | `YOU ARE NOT YOU YOU ARE ME` / `==`, `IT'S NOT A TUMOR` / `!=` | non-associative |
| 8 bitwise and | `THEY WERE ALL BAD` / `&` | left |
| 9 bitwise xor | `ONLY THEIR MOTHER CAN TELL THEM APART` / `^` | left |
| 10 bitwise or | `COOL PARTY` / `\|` | left |
| 11 logical and (short-circuit) | `KNOCK KNOCK` / `&&` | left |
| 12 logical or (short-circuit) | `CONSIDER THAT A DIVORCE` / `\|\|` | left |
| 13 ternary | `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b` (no symbol form) | right |
<!-- gen_docs: precedence END -->

On top of C's table:

- a comparison whose operand is a comparison (`a < b < c`) is E0402;
- a bitwise operator with an unparenthesised comparison operand
  (`a & b == c`) is E0405, with a fix-it;
- mixing `&&` and `||` without parentheses is warning W0406;
- a ternary as the operand of an operator must be parenthesised (E0408).
  The ternary's else branch extends to the end of the enclosing expression:
  `IF IT BLEEDS c WE CAN KILL IT a BULLSHIT b GET UP 1` is `c ? a : (b + 1)`;
- assignment is a statement, never an expression.

**One line is one expression with C precedence; a legacy chain is a
sequence of lines folded strictly top to bottom.**

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE x
GET TO THE CHOPPER x HERE IS MY INVITATION 2 GET UP 3 YOU'RE FIRED 4
TALK TO THE HAND x
GET TO THE CHOPPER x
HERE IS MY INVITATION 2
GET UP 3
YOU'RE FIRED 4
ENOUGH TALK
TALK TO THE HAND x
TALK TO THE HAND IF IT BLEEDS x LET OFF SOME STEAM BENNET 10 WE CAN KILL IT "big" BULLSHIT "small"
TALK TO THE HAND (x THEY WERE ALL BAD 4) YOU ARE NOT YOU YOU ARE ME 4, " ", NOT TO BE x, " ", TONIGHT HELL FREEZES OVER 0
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 14
// EXPECT-STDOUT: 20
// EXPECT-STDOUT: big
// EXPECT-STDOUT: 1 0 -1
```

A step line of a chain whose operand mixes operators gets warning W0407,
which shows the grouping that is computed (`acc * (3 + 1)`).

### 5.2 Arithmetic

- Integers are two's complement and wrap at their width; there is no
  undefined overflow.
- `/` and `%` truncate toward zero, and `%` takes the sign of the dividend
  (as on the JVM). An integer division or modulo by zero always panics,
  whatever the `-O` level; `INT_MIN / -1` is `INT_MIN` and `INT_MIN % -1`
  is 0.
- Shift counts are masked to the width of the left operand, `<<` of a
  negative value is defined (`-1 << 3` is -8), and `>>` of a signed value
  is arithmetic.
- Floats are IEEE 754: `1.0 / 0.0` is infinity, `0.0 / 0.0` NaN, and float
  `%` is C's `fmod`. A float converts to an integer saturating.
- Pointer `+` / `-` an integer moves by elements; `p - q` gives an `isize`.

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE big: i32 YOU SET US UP @max(i32)
HEY CHRISTMAS TREE small: i8 YOU SET US UP 100
TALK TO THE HAND big GET UP 1, " ", small GET UP small, " ", -7 / 2, " ", -7 % 2
TALK TO THE HAND -1 << 3, " ", -16 >> 2, " ", 1 << 33
TALK TO THE HAND I'M A COP YOU IDIOT(u8, 300.5), " ", I'M A COP YOU IDIOT(i32, -1.5), " ", 1.0 / 0.0
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: -2147483648 -56 -3 -1
// EXPECT-STDOUT: -8 -4 2
// EXPECT-STDOUT: 255 -1 inf
```

### 5.3 Logic and conditions

Conditions (`if`, loops, `DO IT AGAIN`, `TRUST ME`, the ternary) and the
operands of `KNOCK KNOCK`, `CONSIDER THAT A DIVORCE` and `NOT TO BE` accept
a `bool`, an integer or a pointer, with C's truthiness (1.x programs need
it). `&&` and `||` short-circuit and give a `bool`. Comparisons give a
`bool`, and a `bool` prints as `1` or `0`.

### 5.4 Evaluation order

Evaluation is strictly left to right, function arguments included. An
assignment evaluates the target's address first (the base, then each
index, left to right), then the right-hand side, then stores. A compound
assignment computes the address once. `GET YOUR ASS TO MARS r` computes the
address of `r` before the call's arguments.

```arnoldc
LISTEN TO ME VERY CAREFULLY say(x: i32) GIVE THESE PEOPLE AIR i32
    WHISPER TO THE HAND x, " "
    I'LL BE BACK x
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY add(a: i32, b: i32) GIVE THESE PEOPLE AIR i32
    I'LL BE BACK a GET UP b
HASTA LA VISTA, BABY

IT'S SHOWTIME
HEY CHRISTMAS TREE a: [3]i32
GET TO THE CHOPPER a[say(1)] HERE IS MY INVITATION add(say(2), say(0))
TALK TO THE HAND "-> ", a[1]
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 1 2 0 -> 2
```

## 6. Statements

### 6.1 Assignment

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE kills: i32 YOU SET US UP 2
GET TO THE CHOPPER kills HERE IS MY INVITATION kills YOU'RE FIRED 10
GET TO THE CHOPPER kills GET UP 1
GET TO THE CHOPPER kills COOL PARTY 0x100
IT'S TURBO TIME kills
HE'LL LIVE kills
HE'LL LIVE kills
TALK TO THE HAND kills
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 276
```

A compound assignment's right-hand side is one whole expression, as in C:
`GET TO THE CHOPPER x YOU'RE FIRED c GET UP 1` is `x *= c + 1`, and warning
W0411 says so whenever the right-hand side contains a lower-precedence
operator.

### 6.2 Printing and reading

`TALK TO THE HAND a, b, c` prints its arguments by their static types, with
no separator, then a newline; `WHISPER TO THE HAND` prints without the
newline; `DILLON! YOU SON OF A BITCH` prints a line to stderr. Integers
print in decimal (`u8` and character literals too), `bool` as `1` / `0`,
`str` as its bytes, pointers as hexadecimal (a C string pointer gets warning
W0409), floats in the shortest form that reads back exactly (`0.1`, `100`,
`1e+21`, `-0`, `nan`, `inf`).

The legacy read-int reads one integer token from stdin: blanks are skipped,
then an optional sign and digits up to a blank or the end of the input.
Anything else, a value outside `i32` or the end of the input panics with
"bad numeric input". The delimiter is not consumed, so consecutive reads
continue where the previous one stopped.

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE a
HEY CHRISTMAS TREE b
GET YOUR ASS TO MARS a
DO IT NOW
I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY
GET YOUR ASS TO MARS b
DO IT NOW
I WANT TO ASK YOU A BUNCH OF QUESTIONS AND I WANT TO HAVE THEM ANSWERED IMMEDIATELY
WHISPER TO THE HAND a GET UP b, " "
TALK TO THE HAND 0.1, " ", 1e21, " ", @I LIED
YOU HAVE BEEN TERMINATED
// STDIN: 40 2
// EXPECT-STDOUT: 42 0.1 1e+21 0
```

### 6.3 Conditionals

`BECAUSE I'M GOING TO SAY PLEASE` / `BULLSHIT BECAUSE I'M GOING TO SAY
PLEASE` (else-if, on one line) / `BULLSHIT` / `YOU HAVE NO RESPECT FOR
LOGIC`. Every branch is a scope (`--std=t1` restores 1.x's function-wide
scoping).

### 6.4 Loops

- `STICK AROUND cond` ... `CHILL`: a while loop. An optional `ONE MORE REP
  <step>` on the header line is run after every iteration and on
  `DON'T DISTURB MY FRIEND HE'S DEAD TIRED` (continue), as in a C `for`.
- `TWO WEEKS i[: T] FROM a UNTIL b [BY s]` ... `CHILL`: counts from `a` up
  to but excluding `b` (down when `s` is negative). `a`, `b` and `s` are
  evaluated once, left to right; the trip count is computed first, so the
  loop never runs forever near a type's maximum. A constant `BY 0` is
  E0410 and a run-time zero step panics. `i` is a fresh variable of the
  integer type `T`, or without `: T` of the common type of `a` and `b`
  (`int` when both are untyped constants); assigning to it in the body does
  not change the trip count.
- `TWO WEEKS x IN xs`, `TWO WEEKS i, x IN xs`, `TWO WEEKS &x IN xs`: for-in
  over an array, a pointer to an array, a slice or a `str` (`u8` bytes). `i`
  is a `usize` index; `&x` makes `x` a pointer to the element. `xs` is
  evaluated once.
- `COME ON DO IT` ... `DO IT AGAIN cond`: a do-while.
- `GET OUT` (break) and `DON'T DISTURB MY FRIEND HE'S DEAD TIRED`
  (continue) always target the innermost loop, never a switch, or the loop
  named by a `LET'S PARTY name` on the line before it.

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE i: i32 YOU SET US UP 0
STICK AROUND i < 10 ONE MORE REP IT'S TURBO TIME i
    BECAUSE I'M GOING TO SAY PLEASE i I LET HIM GO 2 == 0
        DON'T DISTURB MY FRIEND HE'S DEAD TIRED
    YOU HAVE NO RESPECT FOR LOGIC
    WHISPER TO THE HAND i, " "
CHILL
TALK TO THE HAND ""
TWO WEEKS k FROM 10 UNTIL 0 BY -3
    WHISPER TO THE HAND k, " "
CHILL
TALK TO THE HAND ""
HEY CHRISTMAS TREE names: [3]str YOU SET US UP {"Dutch", "Dillon", "Mac"}
LET'S PARTY outer
TWO WEEKS n, name IN names
    TWO WEEKS c IN name
        BECAUSE I'M GOING TO SAY PLEASE c == 'M'
            GET OUT outer
        YOU HAVE NO RESPECT FOR LOGIC
    CHILL
    TALK TO THE HAND n, ": ", name
CHILL
COME ON DO IT
    HE'LL LIVE i
DO IT AGAIN i > 7
TALK TO THE HAND i
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 1 3 5 7 9 
// EXPECT-STDOUT: 10 7 4 1 
// EXPECT-STDOUT: 0: Dutch
// EXPECT-STDOUT: 1: Dillon
// EXPECT-STDOUT: 7
```

### 6.5 Switch

`WHO IS YOUR DADDY AND WHAT DOES HE DO expr` / `MY DAD IS c1, c2` /
`YOU LACK DISCIPLINE` / `STOP WHINING`. The labels are constants
(duplicates are E0415), there is no fallthrough and no break: each case
ends at the next case. Every case is a scope.

```arnoldc
LISTEN TO ME VERY CAREFULLY describe(n: i32) GIVE THESE PEOPLE AIR str
    WHO IS YOUR DADDY AND WHAT DOES HE DO n
    MY DAD IS 1, 2
        I'LL BE BACK "a few"
    MY DAD IS 3
        I'LL BE BACK "three"
    YOU LACK DISCIPLINE
        I'LL BE BACK "lots"
    STOP WHINING
HASTA LA VISTA, BABY

IT'S SHOWTIME
TALK TO THE HAND describe(2), " ", describe(3), " ", describe(99)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: a few three lots
```

### 6.6 Goto and labels

`LET'S PARTY name` is a label (before a loop it also names the loop);
`SEE YOU AT THE PARTY name` jumps to it. The label must be in the same or
an enclosing block: jumping into a block (E0512), forward over a variable
declaration (E0513) or over a defer (E0514) is refused. Defers of the scopes
the jump leaves run. A backward jump to a label above a defer of the same
block leaves that defer's scope as well, so the defer runs on every such
jump (each pass registers it again):

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE n: i32 YOU SET US UP 0
LET'S PARTY again
IT'S TURBO TIME n
REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND "bye ", n
BECAUSE I'M GOING TO SAY PLEASE n < 3
    SEE YOU AT THE PARTY again
YOU HAVE NO RESPECT FOR LOGIC
TALK TO THE HAND "end"
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT-BEGIN
// bye 1
// bye 2
// end
// bye 3
// EXPECT-STDOUT-END
```

### 6.7 Defer, assert, panic, statics, exit

- `REMEMBER WHEN I SAID I'D KILL YOU LAST <statement>` defers one simple
  statement (a call, an assignment, a print, a free, an assertion, a panic
  or an exit) to every exit of the enclosing block: its end, `I'LL BE BACK`
  (after the return value is computed), `GET OUT`, `DON'T DISTURB` and gotos
  that leave it. Defers run last registered first and evaluate everything
  when they run.
- `TRUST ME cond[, msg]` checks `cond` at every `-O` level. At the top
  level it is a static assertion, checked at compile time after layout
  (E0418 when false, with the values of a failed comparison).
- `WHAT THE FUCK DID I DO WRONG [msg]` panics.
- `STAY HERE HEY CHRISTMAS TREE x[: T] [YOU SET US UP const]` declares a
  static local: one object for the whole run, initialised once.
- `I WON'T BE BACK [code]` exits the process (status 0 by default) after
  flushing stdout.

Panics and exits skip pending defers: when the process is terminated,
nobody cleans up.

```arnoldc
LISTEN TO ME VERY CAREFULLY count() GIVE THESE PEOPLE AIR i32
    STAY HERE HEY CHRISTMAS TREE calls: i32
    IT'S TURBO TIME calls
    I'LL BE BACK calls
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY mission(n: i32)
    REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND "extract ", n
    REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND "regroup ", n
    BECAUSE I'M GOING TO SAY PLEASE n == 2
        I'LL BE BACK
    YOU HAVE NO RESPECT FOR LOGIC
    TALK TO THE HAND "engage ", n
HASTA LA VISTA, BABY

TRUST ME PUMPING IRON(i64) == 8, "64-bit integers"

IT'S SHOWTIME
DO IT NOW mission(1)
DO IT NOW mission(2)
DO IT NOW count()
DO IT NOW count()
TALK TO THE HAND "calls: ", count()
TRUST ME count() == 4, "counting is hard"
REMEMBER WHEN I SAID I'D KILL YOU LAST TALK TO THE HAND "never printed"
WHAT THE FUCK DID I DO WRONG "Skynet became self-aware"
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT-BEGIN
// engage 1
// regroup 1
// extract 1
// regroup 2
// extract 2
// calls: 3
// EXPECT-STDOUT-END
// EXPECT-EXIT 1
// EXPECT-STDERR-CONTAINS: WHAT THE FUCK DID I DO WRONG: Skynet became self-aware (
```

## 7. Functions

A compact header lists typed parameters and the result type:
`LISTEN TO ME VERY CAREFULLY gcd(a: i64, b: i64) GIVE THESE PEOPLE AIR
i64`. The legacy header puts each parameter on an `I NEED YOUR CLOTHES
YOUR BOOTS AND YOUR MOTORCYCLE` line; an untyped parameter is an `int`.
Without `GIVE THESE PEOPLE AIR` the function returns nothing; a bare `GIVE
THESE PEOPLE AIR` returns an `int`. Functions may be declared in any order
and call each other recursively. Parameters are values: assigning to one
changes the local copy.

- **The 1.x return rule.** A function whose header is entirely untyped and
  which returns an `int` returns **1** when it falls off its end, as the
  JVM did, with warning W0502. A typed function that can fall off its end
  is error E0501.
- **Calls.** Inside expressions a call is `f(a, b)`; as a statement it is
  `DO IT NOW f(a, b)`, or the legacy `DO IT NOW f a b`. `GET YOUR ASS TO
  MARS r` on the line before a `DO IT NOW` stores the result in `r`. The
  legacy forms look `f` up among the functions first (1.x kept methods and
  variables apart; W0205 points out a variable with a function's name).
- **Functions are values** of type `fn(A, B) R` and may be stored, passed
  and called through.
- **Variadic functions** end their parameter list with `...` and read the
  rest with `@va_arg(T)`; `@va_rest()` hands the rest to a C function that
  takes a `c_va_list`.
- **main.** `IT'S SHOWTIME` may be followed by `GIVE THESE PEOPLE AIR i32`
  (then `I'LL BE BACK n` sets the exit status) and `I NEED YOUR CLOTHES
  YOUR BOOTS AND YOUR MOTORCYCLE args: []str` (the command line, the
  program's path first), in either order. A program without `IT'S
  SHOWTIME` compiles into a program that does nothing (or into a library
  with `-c`); when it declares at least one method, the compiler warns
  (W0504), and a file of only globals, constants and types builds without
  a warning.

```arnoldc
LISTEN TO ME VERY CAREFULLY legacyAdd
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE a
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE b
GIVE THESE PEOPLE AIR
BECAUSE I'M GOING TO SAY PLEASE a LET OFF SOME STEAM BENNET 0
I'LL BE BACK a GET UP b
YOU HAVE NO RESPECT FOR LOGIC
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY twice(f: fn(i32) i32, x: i32) GIVE THESE PEOPLE AIR i32
    I'LL BE BACK f(f(x))
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY inc(x: i32) GIVE THESE PEOPLE AIR i32
    I'LL BE BACK x + 1
HASTA LA VISTA, BABY

IT'S SHOWTIME
I NEED YOUR CLOTHES YOUR BOOTS AND YOUR MOTORCYCLE args: []str
GIVE THESE PEOPLE AIR i32
HEY CHRISTMAS TREE r
GET YOUR ASS TO MARS r
DO IT NOW legacyAdd 40 2
TALK TO THE HAND r, " ", legacyAdd(-5, 2), " ", twice(inc, 40)
I'LL BE BACK I'M A COP YOU IDIOT(i32, args.len)
YOU HAVE BEEN TERMINATED
// ARGS: I'll be back
// EXPECT-WARNING W0502 @8:1
// EXPECT-STDOUT: 42 1 42
// EXPECT-EXIT 4
```

## 8. Records, unions, enums and typedefs

```arnoldc
I'M A CYBERNETIC ORGANISM Target
    HEY CHRISTMAS TREE name: str
    HEY CHRISTMAS TREE threat: u8
    HEY CHRISTMAS TREE next: *Target
LIVING TISSUE OVER A METAL ENDOSKELETON

WE'RE TWINS Bits
    HEY CHRISTMAS TREE f: f32
    HEY CHRISTMAS TREE u: u32
WE'RE BASICALLY THE SAME

CRUSH YOUR ENEMIES Mood: u8
    CALM
    ANGRY YOU SET US UP 10
    CHILL
HEAR THE LAMENTATION OF THEIR WOMEN

IF I'M NOT ME THEN WHO THE HELL AM I Hunter: fn(*Target) void

LISTEN TO ME VERY CAREFULLY report(t: *Target)
    TALK TO THE HAND t.name, " ", t.threat
HASTA LA VISTA, BABY

IT'S SHOWTIME
HEY CHRISTMAS TREE sarah: Target YOU SET US UP Target{name: "Sarah", threat: 2}
HEY CHRISTMAS TREE john: Target YOU SET US UP Target{"John", 9, &sarah}
HEY CHRISTMAS TREE hunt: Hunter YOU SET US UP report
DO IT NOW hunt(&john)
DO IT NOW hunt(john.next)
HEY CHRISTMAS TREE b: Bits
GET TO THE CHOPPER b.f HERE IS MY INVITATION 1.0
TALK TO THE HAND b.u, " ", I'M A COP YOU IDIOT(u8, Mood.CHILL), " ", Mood.ANGRY YOU ARE NOT YOU YOU ARE ME Mood.ANGRY
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: John 9
// EXPECT-STDOUT: Sarah 2
// EXPECT-STDOUT: 1065353216 11 1
```

- Records use C's layout (they are emitted as C structs), copy by value,
  and may nest nameless (anonymous) records. A record without members is
  E0321; a record that contains itself by value is E0320.
- `.` reaches through one pointer, so there is no `->`.
- `I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE` declares an
  opaque record, usable only behind pointers (E0322 otherwise).
- Enum members are scoped (`Mood.ANGRY`), may be named after soft keywords
  or the first word of a phrase, count up from 0 (or the previous value + 1),
  and convert to and from integers only through a cast. An enum is emitted
  as its base integer type.
- A typedef is transparent: the name and its type are the same type.
- `@packed` and `@align(n)` on the line before a record change its layout;
  `@offset_of(T, field)` and `@align_of(T)` report it.

## 9. Pointers, arrays, slices, strings and the heap

- `SARAH CONNOR x` / `&x` takes an address, `OPEN YOUR MIND p` / `*p`
  dereferences (also as an assignment target). `@PLAIN ZERO` is the null
  pointer. Pointer arithmetic, `p[i]` and `p[lo:hi]` on pointers are
  unchecked, as in C.
- `[N]T` is a value: it copies on assignment, passing and returning.
  `{1, 2, 3}` and `@PLAIN ZERO` initialise arrays, `a.len` is a constant,
  and an array converts to a slice of itself.
- `[]T` and `str` are a pointer and a length (`.ptr`, `.len`); `a[lo:hi]`
  slices (either bound may be left out). String literals are static and
  NUL-terminated; `str` bytes are read-only.
- Indexing and slicing of arrays, slices and strings, and null
  dereferences, are checked under `--checked` (the default at `-O0`) and
  panic when they fail; constant out-of-range indexes are compile errors.
- `REMEMBER IT FOR YOU WHOLESALE(T)` allocates one zeroed `T` and gives a
  `*T`; `REMEMBER IT FOR YOU WHOLESALE(T, n)` gives a zeroed `[]T` of `n`
  elements. Running out of memory panics. `YOU'VE JUST BEEN ERASED p` frees
  a pointer or a slice's buffer and then sets `p` to `@PLAIN ZERO`.
  `PUMPING IRON(T)` is the size of `T` in bytes.

```arnoldc
LISTEN TO ME VERY CAREFULLY swap(a: *i32, b: *i32)
    HEY CHRISTMAS TREE t: i32 YOU SET US UP OPEN YOUR MIND a
    GET TO THE CHOPPER OPEN YOUR MIND a HERE IS MY INVITATION *b
    GET TO THE CHOPPER *b HERE IS MY INVITATION t
HASTA LA VISTA, BABY

IT'S SHOWTIME
HEY CHRISTMAS TREE x: i32 YOU SET US UP 1
HEY CHRISTMAS TREE y: i32 YOU SET US UP 2
DO IT NOW swap(SARAH CONNOR x, &y)
HEY CHRISTMAS TREE a: [5]i32 YOU SET US UP {1, 2, 3, 4, 5}
HEY CHRISTMAS TREE copy: [5]i32 YOU SET US UP a
GET TO THE CHOPPER copy[0] HERE IS MY INVITATION 99
HEY CHRISTMAS TREE mid: []i32 YOU SET US UP a[1:4]
HEY CHRISTMAS TREE heap: []u8 YOU SET US UP REMEMBER IT FOR YOU WHOLESALE(u8, 3)
REMEMBER WHEN I SAID I'D KILL YOU LAST YOU'VE JUST BEEN ERASED heap
HEY CHRISTMAS TREE s: str YOU SET US UP "Hasta la vista"
TALK TO THE HAND x, y, " ", a[0], " ", copy[0], " ", mid.len, " ", mid[0], " ", heap.len, heap[2]
TALK TO THE HAND s[0:5], " ", s.len, " ", PUMPING IRON([5]i32)
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: 21 1 99 3 2 30
// EXPECT-STDOUT: Hasta 14 20
```

## 10. Modules

`COME WITH ME IF YOU WANT TO LIVE "path" [AS name]` imports a module (a
top-level line). The path is resolved relative to the importing file, then
against each `-I` directory, then `$ARNOLDC_PATH`, then (for `std/...`) the
standard library embedded in the compiler; `.arnoldc` is appended. A module
is loaded once whatever the spelling of its path, and import cycles are
allowed. Its names are reached through its qualifier, the `AS` name or the
last component of the path: `io.writeln(...)`, `str.Builder`. Names starting
with `_` are private to their module (E0607). There is no import-all.

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/io"
COME WITH ME IF YOU WANT TO LIVE "std/str" AS s

IT'S SHOWTIME
HEY CHRISTMAS TREE b: s.Builder YOU SET US UP s.new()
REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW s.free(&b)
DO IT NOW s.append(&b, "GET TO THE CHOPPER x")
DO IT NOW s.append_int(&b, 3)
DO IT NOW io.writeln(s.to_str(&b))
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: GET TO THE CHOPPER x3
```

## 11. Talking to C

`I'M A FRIEND OF SARAH CONNOR name(params) [GIVE THESE PEOPLE AIR T]`
declares a C function, `I'M A FRIEND OF SARAH CONNOR name: T` a C variable;
both keep their C names. `@link("m")` on the line before an extern links
`-lm` when the extern's module is part of the program. The `c_*` types spell
C's types exactly, and calls to C variadic functions apply C's default
argument promotions. `@export` (or `@export("cname")`) on the line before a
function gives it an external C symbol; `arnoldc -c` builds an object and
`--emit-header=x.h` its C header. The standard library ships bindings for
parts of libc (`std/libc/*`, see [STD.md](STD.md)).

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/libc/stdio"

I'M A FRIEND OF SARAH CONNOR strlen(s: *const c_char) GIVE THESE PEOPLE AIR c_size
@link("m")
I'M A FRIEND OF SARAH CONNOR sqrt(x: f64) GIVE THESE PEOPLE AIR f64

IT'S SHOWTIME
DO IT NOW stdio.printf("%s has %d letters, sqrt(16) = %g\n", "SKYNET", I'M A COP YOU IDIOT(c_int, strlen("SKYNET")), sqrt(16.0))
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: SKYNET has 6 letters, sqrt(16) = 4
```

## 12. Compile-time if

A `BECAUSE I'M GOING TO SAY PLEASE` at the top level is evaluated at
compile time, and only declarations may stand in its arms (E0626). Its
condition may use literals, `@os`, `@arch`, `@debug`, `@flag("NAME")` and
`@has_flag("NAME")` (from `-D NAME[=VALUE]`) and operators on them, but no
declared names (E0412): it is evaluated while the module is loaded, before
its imports are followed, so an import inside it is conditional.

```arnoldc
BECAUSE I'M GOING TO SAY PLEASE @os == "macos"
    HEY CHRISTMAS TREE home: str YOU SET US UP "/Users"
BULLSHIT BECAUSE I'M GOING TO SAY PLEASE @os == "linux"
    HEY CHRISTMAS TREE home: str YOU SET US UP "/home"
BULLSHIT
    HEY CHRISTMAS TREE home: str YOU SET US UP "?"
YOU HAVE NO RESPECT FOR LOGIC

BECAUSE I'M GOING TO SAY PLEASE @has_flag("LOUD")
    IT CAN'T BE BARGAINED WITH VOLUME: i32 YOU SET US UP 11
BULLSHIT
    IT CAN'T BE BARGAINED WITH VOLUME: i32 YOU SET US UP 1
YOU HAVE NO RESPECT FOR LOGIC

IT'S SHOWTIME
TALK TO THE HAND VOLUME, " ", home.len YOU HIT LIKE A VEGETARIAN 7
YOU HAVE BEEN TERMINATED
// FLAGS: -D LOUD
// EXPECT-STDOUT: 11 1
```

## 13. Run-time behaviour

### 13.1 Panics

Every run-time failure prints one line to stderr and exits with status 1
(the status of the JVM's uncaught exception), after flushing stdout:

```text
WHAT THE FUCK DID I DO WRONG: <what happened> (<file>:<line>:<column>)
```

The position is the failing operator or statement. The failures are:
division or modulo by zero (`HE HAD TO SPLIT BY ZERO`, `I LET HIM GO BY
ZERO`), an index or slice out of bounds, a null dereference, a failed
`TRUST ME` (`assertion failed: <condition as written>[: <message>]`), the
panic statement, a zero `TWO WEEKS` step, running out of memory, bad numeric
input, and a segmentation fault or stack overflow (reported by a signal
handler; unbounded recursion therefore ends with status 1 too). A failure
caught by the signal handler (a stack overflow, a segmentation fault, a
null dereference that `--unchecked` let reach the hardware) prints only
`WHAT THE FUCK DID I DO WRONG: <what happened>`, with no position: the
handler cannot know which statement was running. Pending defers do not
run. `ARNOLDC_PANIC=abort` makes a panic call `abort()`
instead, for a core dump or a debugger ([DEBUGGING.md](DEBUGGING.md)).

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE targets: [3]i32 YOU SET US UP {1, 2, 3}
HEY CHRISTMAS TREE i: i32 YOU SET US UP 3
TALK TO THE HAND "before"
TALK TO THE HAND targets[i]
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: before
// EXPECT-EXIT 1
// EXPECT-STDERR-CONTAINS: WHAT THE FUCK DID I DO WRONG: index out of bounds: index 3, length 3 (
// EXPECT-STDERR-CONTAINS: LANGUAGE.arnoldc:5:25)
```

### 13.2 Checks and optimisation

`-O0` (the default), `-O1` and `-O2` are passed to the C compiler. Index,
slice and null checks (`--checked`) are on by default at `-O0` and off
(`--unchecked`) at `-O1` and `-O2`; either flag overrides the default.
Integer division by zero is checked in every mode. `@debug` is true when the
checks are on.

### 13.3 What is never undefined

The generated C is compiled with `-fwrapv -fno-strict-aliasing
-fno-delete-null-pointer-checks`, and everything C leaves undefined that an
ArnoldC program can reach without a pointer cast or C code is defined:
signed overflow wraps; division, modulo and shifts go through helpers with
the semantics of section 5.2; float-to-integer conversions saturate; the
evaluation order is fixed (section 5.4); locals start zeroed; out-of-bounds
indexes and null dereferences panic when checked. What stays C's is
unchecked pointer arithmetic, indexing through raw pointers, and anything
done through externs.

## 14. Dialects

The default dialect is ArnoldC 2, a superset of 1.x: a program's meaning
depends on the shape of each construct (a chain or a one-line expression,
an untyped or a typed function), never on a mode. `--std=t1` accepts only
the 1.x language (every ArnoldC 2 form is error E0109) and reproduces the
1.x accidents that can be reproduced: 16-bit integer literals in statement
slots and function-wide variable scoping. The list of differences is in
[MIGRATION.md](MIGRATION.md). `arnoldc fmt --migrate` rewrites 1.x forms
into modern ArnoldC 2 that behaves identically.

```arnoldc
IT'S SHOWTIME
HEY CHRISTMAS TREE x: i32 YOU SET US UP 1
YOU HAVE BEEN TERMINATED
// FLAGS: --std=t1
// EXPECT-ERROR E0109 @2:21
```

## Differences from the plan

Where [REWRITE_PLAN.md](REWRITE_PLAN.md) and the parser disagree, this
reference follows the parser:

- `THERE IS NO BATHROOM` is not a phrase token: the type parser matches its
  four words on identifiers, so 1.x variables named `THERE`, `IS`, `NO` or
  `BATHROOM` keep working everywhere.
- The binding powers of the expression parser are generated from
  `src/front/operators.def`, not from `keywords.def` (operator rows need a
  role, a precedence, an associativity and an opcode, and the symbols have
  no phrase entry).
- The missing `!` of `DILLON! YOU SON OF A BITCH` is accepted with W0002,
  like the missing comma of `HASTA LA VISTA, BABY`.
- `SHUT UP` comments are accepted at the start of a statement, on a line of
  their own (also at the top level) and after a complete statement.
- `IT'S SHOWTIME`'s two header lines (`GIVE THESE PEOPLE AIR i32` and the
  `args` parameter) may come in either order.
- An attribute line may be separated from its declaration by blank and
  comment lines.
- A `LET'S PARTY` label may stand before any statement or at the end of a
  block, not only before a loop; before a loop it also names the loop.
- The for-in loop also takes the element by pointer (`TWO WEEKS &x IN xs`,
  or `SARAH CONNOR x`).
- `@inline` and `@noreturn` (in no milestone's deliverables in the plan;
  error E0199 through M8) are function attribute lines since M9 (§3.6).
- The M9 quote audit ([QUOTES.md](QUOTES.md)) renamed three phrases of the
  plan's §5 before the freeze, each to a line the film really has:
  `ICE TO SEE YOU` (constant) is `IT CAN'T BE BARGAINED WITH`,
  `SEPARATED AT BIRTH` (end of a union) is `WE'RE BASICALLY THE SAME`, and
  `MY DADDY IS` (switch case) is `MY DAD IS`. The M5 alias
  `I'M CYBERNETIC ORGANISM` was removed: the film says
  `I'M A CYBERNETIC ORGANISM`, the only struct opener.
