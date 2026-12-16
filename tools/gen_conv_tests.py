#!/usr/bin/env python3
"""gen_conv_tests.py - the conversion-matrix corpus (REWRITE_PLAN §4.2, §8 M2 and M3 exits).

Writes tests/lang/m2/conv/*.arnoldc, one group of tests per ROW of the integer
and bool conversion matrix (src/sema/conv.c, conv_table), so that every cell
(from, to) is exercised in each context:

    implicit_ok_<from>.arnoldc   every cell of the row that converts implicitly
                                 ('=', 'W', 'B'), as an initialiser and as a
                                 one-line assignment, with boundary values;
                                 the program prints the converted values
    implicit_err_<from>.arnoldc  every cell of the row that does not ('c', 'T'):
                                 each initialiser and each assignment is an
                                 EXPECT-ERROR E0302 at the value (§7)
    cast_<from>.arnoldc          every cell of the row through
                                 I'M A COP YOU IDIOT(to, x), with boundary
                                 values (min, max, -1, 0, 1, ...): C's
                                 conversion (truncation modulo 2^N, x != 0 for
                                 bool, 0/1 from bool)
    implicit_use_err_<from>.arnoldc
                                 a failing test for every implicit cell of the
                                 row ('=', 'W', 'B'), about that cell: for
                                 'W' and 'B' cells from -> to, the operand
                                 widening `src GET UP dst` (src: from,
                                 dst: to) succeeds through the cell and its
                                 `to` result cannot be stored back into src
                                 (E0302, the reverse cell is not implicit);
                                 an identity cell cannot fail by itself, so
                                 its failing test is the closest one that
                                 involves only that type: a constant just
                                 outside the type (E0310), and for bool,
                                 bool arithmetic (E0303)
    operand_ok_<a>.arnoldc       a == b and a < b for every b whose common type
                                 with a exists (conv_common; a bool next to
                                 an integer widens to it, 'B')
    operand_err_<a>.arnoldc      a == b for every b with no common type:
                                 E0315 (signed and unsigned mixed); for bool,
                                 the operators that need an integer operand
                                 (`b GET UP b`, `b WHAT A HOTHEAD 1`: E0303)
plus, once:
    cast_err.arnoldc             a string literal cast to each type (E0304) and
                                 a cast to an unknown type name (E0305)
    truthiness.arnoldc           every type as an if / else-if / while /
                                 ternary condition and as an operand of
                                 KNOCK KNOCK, CONSIDER THAT A DIVORCE, NOT TO BE
    truthiness_err.arnoldc       a string literal in each of those positions
                                 (E0306 for conditions, E0303 for operators)

The expected values are computed here, independently of the compiler, from the
rules in §4.2: implicit conversions are lossless widenings (same signedness to
a wider type, unsigned to a strictly wider signed type, isize/usize counting as
32..64 bits) and bool -> integer; casts follow C.

M3 (floats) writes tests/lang/m3/conv/*.arnoldc for the f32 / f64 rows and
columns of the same matrix (cells 'I' integer -> float, 'S' saturating float
-> integer, 'R' f64 -> f32, 'W' f32 -> f64, '-' bool <-> float), leaving the
M2 files untouched:
    implicit_ok_<f>.arnoldc      the implicit cells of a float row (f32 -> f32,
                                 f64; f64 -> f64), as initialiser and as
                                 assignment, with boundary values (NaN, +-inf,
                                 -0, subnormals, FLT_MAX, ...) printed in the
                                 shortest round-trip form (§4.11)
    implicit_err_<f>.arnoldc     every other cell of a float row: E0302
    implicit_err_to_float.arnoldc  every integer / bool row into f32 and f64:
                                 E0302 (only untyped constants convert to a
                                 float implicitly)
    implicit_use_err_<f>.arnoldc a failing test per implicit cell: the 'W'
                                 cell's widened result cannot go back into f32
                                 (E0302); identity: an f32 constant out of
                                 range (E0310), f64 bitwise (E0303)
    cast_<f>.arnoldc             every cell of a float row but bool through a
                                 cast: saturating float -> integer (NaN -> 0,
                                 +-inf and out of range -> the type's
                                 extremes, otherwise truncation toward zero),
                                 f64 -> f32 rounding (overflow -> +-inf)
    cast_to_float.arnoldc        every integer row cast to f32 and f64 (round
                                 to nearest, ties to even)
    cast_err_float.arnoldc       bool <-> float casts and untyped bool / float
                                 constants cast across the '-' cells: E0304
    operand_ok_<f>.arnoldc       == and < between f32 and f64 (the f32
                                 widens), NaN compares unequal
    operand_err_<f>.arnoldc      a float next to every integer type (E0312),
                                 next to a bool (== : E0313, + : E0303), and
                                 the operators floats do not have (E0303)
    truthiness_err_float.arnoldc a float as a condition (E0306) or logical
                                 operand (E0303)
    untyped_float.arnoldc / untyped_float_err.arnoldc
                                 untyped constants with float targets
The float arithmetic is exact: literals are parsed into fractions and rounded
to binary32 / binary64 here (round to nearest, ties to even, with subnormals and
overflow), and the shortest round-trip text of §4.11 is searched digit count by
digit count against that rounding, so nothing depends on the host's strtof.

M4 (pointers, arrays, slices, str, string literals, @PLAIN ZERO) writes
tests/lang/m4/conv/*.arnoldc from the REFERENCE table of src/sema/conv.c
(conv_ref_rows, the enumeration hook conv_ref_rules: one `{"from", "to",
'c'},` row per rule, parsed here). Every row's cell is first recomputed by
ref_cell() below from the rules of conv.h "M4 REFERENCE CONVERSIONS" (an
independent model: a disagreement stops the script). Then, per row NN:
    ref_NN_<from>_to_<to>_ok.arnoldc   every context the cell allows, each
                                 printing an observation of the converted
                                 value (the same address, length, bytes or
                                 elements as the source; null / empty /
                                 zero for @PLAIN ZERO): initialiser,
                                 assignment and argument for the implicit
                                 cells ('=' 'Q' 'V' 'O' 'Z' 'A' 'L' 'P'; 'N'
                                 as an initialiser only), plus the cast
                                 I'M A COP YOU IDIOT(to, src) for every
                                 cell but 'N' and '-'
    ref_NN_<from>_to_<to>_err.arnoldc  every context the cell forbids:
                                 implicit 'X' 'Y' 'U' 'E' '-' (E0302 as an
                                 initialiser and an assignment, E0318 as an
                                 argument), casts of '-' and 'N' (E0304),
                                 'N' outside an initialiser (E0302 / E0318)
                                 or too short (E0333), and for the cells
                                 that allow everything the closest failing
                                 use of that cell: '=' into a const object
                                 (E0325 on assignment), 'Q' back (E0302),
                                 'V' dereferenced (E0327), 'O' source used
                                 in arithmetic (E0303), 'Z' with no target
                                 (E0332), 'A' from a temporary (E0335) or a
                                 const array (E0325), 'L' / 'P' written
                                 through (E0325)
plus truthiness_ptr.arnoldc (pointers in every condition and logical
operand, null false) and truthiness_err_aggregate.arnoldc (arrays, slices
and str there: E0306 / E0303).

M5 (enums, fn types, records) writes tests/lang/m5/conv/*.arnoldc from the
M5 rows of the same table (the rows naming the conv.h "M5 FIXTURES" Mood,
Hue, Point, Pair, Bits, Handle or a fn type; they come last, so the M4 row
numbers do not move). Each program starts with the fixture declarations,
FIXTURE_SOURCE below, which must equal conv_ref_fixture_source() in
src/sema/conv.c. Cells 'K' (enum -> integer), 'M' (integer -> enum),
'F' (fn -> *void) and 'G' (*void -> fn) are cast-only; see the "M5" block
below for the contexts of each cell and the extra truthiness and operator
files.

M6 (the C interop types c_char ... c_ptrdiff) writes tests/lang/m6/conv/*.arnoldc
from conv_c_rows of src/sema/conv.c (a separate table with the same line
format), each row's cell recomputed by an independent model of "lossless on
every supported target" first; see the "M6" block below.

The output is committed; rerun after changing the matrix:
    python3 tools/gen_conv_tests.py            # (re)write tests/lang/m2/conv/ ... m6/conv/
    python3 tools/gen_conv_tests.py --check    # verify the committed files match
The script also parses the table in src/sema/conv.c and stops if it disagrees
with the rules here. Only the standard library is used.
"""

import math
import os
import re
import sys
from fractions import Fraction

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(REPO, "tests", "lang", "m2", "conv")
OUT_DIR_M3 = os.path.join(REPO, "tests", "lang", "m3", "conv")
OUT_DIR_M4 = os.path.join(REPO, "tests", "lang", "m4", "conv")
OUT_DIR_M5 = os.path.join(REPO, "tests", "lang", "m5", "conv")
CONV_C = os.path.join(REPO, "src", "sema", "conv.c")

# name: (bits, signed, (min_bits, max_bits) for the implicit rules)
TYPES = [
    ("bool", 1, False, (1, 1)),
    ("i8", 8, True, (8, 8)),
    ("i16", 16, True, (16, 16)),
    ("i32", 32, True, (32, 32)),
    ("i64", 64, True, (64, 64)),
    ("isize", 64, True, (32, 64)),
    ("u8", 8, False, (8, 8)),
    ("u16", 16, False, (16, 16)),
    ("u32", 32, False, (32, 32)),
    ("u64", 64, False, (64, 64)),
    ("usize", 64, False, (32, 64)),
]
INFO = {t[0]: t for t in TYPES}
NAMES = [t[0] for t in TYPES]
INTS = NAMES[1:]

# The matrix as written in src/sema/conv.c, checked against the rules below
# (a drift between the two is reported, not silently followed). The first 11
# columns are the M2 integer and bool matrix; f32 and f64 joined in M3.
CONV_C_TABLE = [
    "=BBBBBBBBBB--",
    "T=WWWWcccccII",
    "Tc=WWWcccccII",
    "Tcc=WWcccccII",
    "Tccc=ccccccII",
    "TcccW=cccccII",
    "TcWWWW=WWWWII",
    "TccWWWc=WWWII",
    "TcccWccc=WWII",
    "Tcccccccc=cII",
    "TccccccccW=II",
    "-SSSSSSSSSS=W",
    "-SSSSSSSSSSR=",
]
FLOATS = ["f32", "f64"]
NAMES3 = NAMES + FLOATS


def widens(s, t):
    if s == t or s == "bool" or t == "bool":
        return False
    _, _, ss, (smin, smax) = INFO[s]
    _, _, ts, (tmin, tmax) = INFO[t]
    if ss == ts:
        return smax <= tmin
    if not ss and ts:
        return smax < tmin
    return False


def cell(s, t):
    if s == t:
        return "="
    if s == "bool":
        return "B"
    if t == "bool":
        return "T"
    return "W" if widens(s, t) else "c"


def implicit(s, t):
    return cell(s, t) in "=WB"


def common(a, b):
    """Common operand type for ==, or None + error code."""
    if a == b:
        return a, None
    if a == "bool":
        return b, None  # the bool widens ('B', §4.2: binary operators apply the implicit rules)
    if b == "bool":
        return a, None
    if widens(a, b):
        return b, None
    if widens(b, a):
        return a, None
    return None, ("E0315" if INFO[a][2] != INFO[b][2] else "E0313")


def lo(t):
    bits, sgn = INFO[t][1], INFO[t][2]
    if t == "bool":
        return 0
    return -(1 << (bits - 1)) if sgn else 0


def hi(t):
    bits, sgn = INFO[t][1], INFO[t][2]
    if t == "bool":
        return 1
    return (1 << (bits - 1)) - 1 if sgn else (1 << bits) - 1


def conv(v, t):
    """C conversion of the mathematical value v to type t."""
    if t == "bool":
        return 1 if v != 0 else 0
    bits, sgn = INFO[t][1], INFO[t][2]
    v &= (1 << bits) - 1
    if sgn and v >= 1 << (bits - 1):
        v -= 1 << bits
    return v


def values(t):
    """Boundary values of type t."""
    if t == "bool":
        return [1, 0]
    vs = [lo(t), hi(t), 0, 1]
    if INFO[t][2]:
        vs.append(-1)
    vs.append(conv(0x5A5A5A5A5A5A5A5A, t))  # a mixed bit pattern
    vs.append(conv(300, t))
    out = []
    for v in vs:
        if v not in out:
            out.append(v)
    return out


def lit(t, v):
    if t == "bool":
        return "@NO PROBLEMO" if v else "@I LIED"
    return str(v)


HEADER = "// Generated by tools/gen_conv_tests.py - do not edit (rerun the script).\n"


class Prog:
    def __init__(self, title, flags=None):
        self.lines = [HEADER] + ["// " + l + "\n" for l in title]
        if flags:
            self.lines.append("// FLAGS: " + flags + "\n")
        self.out = []
        self.expects = []

    def add(self, line):
        self.lines.append(line + "\n")
        return len(self.lines)  # 1-based line number of this line

    def text(self):
        s = "".join(self.lines)
        for e in self.expects:
            s += e + "\n"
        if self.out:
            s += "// EXPECT-STDOUT-BEGIN\n"
            for o in self.out:
                s += "// " + o + "\n"
            s += "// EXPECT-STDOUT-END\n"
        return s


def decl_sources(p, frm):
    names = []
    for i, v in enumerate(values(frm)):
        n = "src%d" % i
        p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (n, frm, lit(frm, v)))
        names.append((n, v))
    return names


def implicit_ok(frm):
    targets = [t for t in NAMES if implicit(frm, t)]
    p = Prog(["Conversion matrix row `%s`: every implicit conversion it allows" % frm,
              "(cells %s), as an initialiser and as an assignment."
              % ", ".join("%s->%s '%s'" % (frm, t, cell(frm, t)) for t in targets)])
    p.add("IT'S SHOWTIME")
    srcs = decl_sources(p, frm)
    for t in targets:
        d = "dst_%s" % t
        n0, v0 = srcs[0]
        p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (d, t, n0))
        p.add("TALK TO THE HAND \"%s<-%s \", %s" % (t, frm, d))
        p.out.append("%s<-%s %d" % (t, frm, conv(v0, t)))
        for n, v in srcs[1:]:
            p.add("GET TO THE CHOPPER %s HERE IS MY INVITATION %s" % (d, n))
            p.add("TALK TO THE HAND \"%s<-%s \", %s" % (t, frm, d))
            p.out.append("%s<-%s %d" % (t, frm, conv(v, t)))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def implicit_err(frm):
    targets = [t for t in NAMES if not implicit(frm, t)]
    if not targets:
        return None
    p = Prog(["Conversion matrix row `%s`: every cell that needs a cast" % frm,
              "(%s) is E0302 as an initialiser and as an assignment."
              % ", ".join("%s->%s '%s'" % (frm, t, cell(frm, t)) for t in targets)], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE src: %s YOU SET US UP %s" % (frm, lit(frm, 1)))
    for t in targets:
        d = "dst_%s" % t
        line = "HEY CHRISTMAS TREE %s: %s YOU SET US UP src" % (d, t)
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("YOU SET US UP src") + len("YOU SET US UP ") + 1))
        line = "GET TO THE CHOPPER %s HERE IS MY INVITATION src" % d
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("INVITATION src") + len("INVITATION ") + 1))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


ALIASES = {"i8": "MILK IS FOR BABIES", "i32": "YOU'RE ONE UGLY MOTHERFUCKER", "i64": "BIG MISTAKE",
           "bool": "TRUE LIES"}


def cast_row(frm):
    p = Prog(["Conversion matrix row `%s`: every cell through I'M A COP YOU IDIOT(to, x)," % frm,
              "with boundary values (C conversion: modulo 2^N; x != 0 for bool; 0/1 from bool).",
              "Type aliases (BIG MISTAKE, ...) are used for every other cast."])
    p.add("IT'S SHOWTIME")
    srcs = decl_sources(p, frm)
    k = 0
    for t in NAMES:
        for n, v in srcs:
            spell = ALIASES[t] if (t in ALIASES and k % 2) else t
            k += 1
            p.add("TALK TO THE HAND \"%s(%s) \", I'M A COP YOU IDIOT(%s, %s)" % (t, n, spell, n))
            p.out.append("%s(%s) %d" % (t, n, conv(v, t)))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def operand_ok(a):
    others = [b for b in NAMES if common(a, b)[0]]
    p = Prog(["Operand conversions for `%s`: `a == b` (and `a < b` for integers) for every" % a,
              "type b that has a common type with %s: %s." % (a, ", ".join(others)),
              "The narrower operand widens implicitly (value preserved, e.g. u8 255 is not -1)."])
    p.add("IT'S SHOWTIME")
    va = [lo(a), hi(a)] if a != "bool" else [1, 0]
    p.add("HEY CHRISTMAS TREE x0: %s YOU SET US UP %s" % (a, lit(a, va[0])))
    p.add("HEY CHRISTMAS TREE x1: %s YOU SET US UP %s" % (a, lit(a, va[1])))
    for b in others:
        vb = [lo(b), hi(b)] if b != "bool" else [1, 0]
        if b != "bool":
            vb.append(-1 if INFO[b][2] else 255 % (hi(b) + 1))
        for j, v in enumerate(vb):
            p.add("HEY CHRISTMAS TREE y_%s_%d: %s YOU SET US UP %s" % (b, j, b, lit(b, v)))
        for i, x in enumerate(va):
            for j, y in enumerate(vb):
                p.add("TALK TO THE HAND \"x%d==%s_%d \", x%d YOU ARE NOT YOU YOU ARE ME y_%s_%d" % (i, b, j, i, b, j))
                p.out.append("x%d==%s_%d %d" % (i, b, j, 1 if x == y else 0))
                if a != "bool" or b != "bool":
                    p.add("TALK TO THE HAND \"x%d<%s_%d \", x%d YOU HIT LIKE A VEGETARIAN y_%s_%d" % (i, b, j, i, b, j))
                    p.out.append("x%d<%s_%d %d" % (i, b, j, 1 if x < y else 0))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def operand_err(a):
    others = [b for b in NAMES if not common(a, b)[0]]
    if a == "bool":
        # bool has a common type with everything; what fails is an operator
        # that needs an integer operand when no integer is there
        p = Prog(["Operand conversions for `bool`: a bool widens only next to an integer, so",
                  "arithmetic, comparison and shift operators on bools alone are E0303."],
                 flags="--error-limit=0")
        p.add("IT'S SHOWTIME")
        p.add("HEY CHRISTMAS TREE x: bool YOU SET US UP @NO PROBLEMO")
        p.add("HEY CHRISTMAS TREE y: bool YOU SET US UP @I LIED")
        for line in ("TALK TO THE HAND x GET UP y", "TALK TO THE HAND x YOU HIT LIKE A VEGETARIAN y",
                     "TALK TO THE HAND x WHAT A HOTHEAD 1", "TALK TO THE HAND x YOU'RE FIRED y",
                     "TALK TO THE HAND GET DOWN x"):
            ln = p.add(line)
            p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
        p.add("YOU HAVE BEEN TERMINATED")
        return p
    if not others:
        return None
    p = Prog(["Operand conversions for `%s`: `a == b` with no common type:" % a,
              ", ".join("%s (%s)" % (b, common(a, b)[1]) for b in others) + "."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE x: %s YOU SET US UP %s" % (a, lit(a, 1)))
    for b in others:
        p.add("HEY CHRISTMAS TREE y_%s: %s YOU SET US UP %s" % (b, b, lit(b, 1)))
        ln = p.add("TALK TO THE HAND x YOU ARE NOT YOU YOU ARE ME y_%s" % b)
        p.expects.append("// EXPECT-ERROR %s @%d" % (common(a, b)[1], ln))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def implicit_use_err(frm):
    targets = [t for t in NAMES if implicit(frm, t)]
    p = Prog(["Conversion matrix row `%s`: a failing test for every implicit cell" % frm,
              "(%s): a 'W'/'B' cell widens `src GET UP dst` to the column type, which"
              % ", ".join("%s->%s '%s'" % (frm, t, cell(frm, t)) for t in targets),
              "cannot be stored back into `%s` (E0302); the identity cell's test is a value" % frm,
              "just outside `%s` (E0310; bool: bool arithmetic, E0303)." % frm], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE src: %s YOU SET US UP %s" % (frm, lit(frm, 1)))
    for t in targets:
        if t == frm:
            if frm == "bool":
                ln = p.add("TALK TO THE HAND src GET UP src")
                p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
            else:
                outside = hi(frm) + 1 if INFO[frm][2] else -1  # (2^64 would not even lex)
                line = "HEY CHRISTMAS TREE same: %s YOU SET US UP %d" % (frm, outside)
                ln = p.add(line)
                p.expects.append("// EXPECT-ERROR E0310 @%d:%d" % (ln, line.index("UP ") + 4))
            continue
        p.add("HEY CHRISTMAS TREE dst_%s: %s YOU SET US UP %s" % (t, t, lit(t, 1)))
        line = "GET TO THE CHOPPER src HERE IS MY INVITATION src GET UP dst_%s" % t
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("INVITATION src") + len("INVITATION ") + 1))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def cast_err():
    p = Prog(["Casts that are not in the matrix: a string literal to every type (E0304)",
              "and a cast to an unknown type name (E0305)."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    for t in NAMES:
        line = "TALK TO THE HAND I'M A COP YOU IDIOT(%s, \"%s\")" % (t, t)
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0304 @%d" % ln)
    line = "TALK TO THE HAND I'M A COP YOU IDIOT(i33, 1)"
    ln = p.add(line)
    p.expects.append("// EXPECT-ERROR E0305 @%d:%d" % (ln, line.index("i33") + 1))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def truthiness():
    p = Prog(["Conditions accept bool and every integer type with C truthiness (§4.2):",
              "if, else-if, while, the ternary, KNOCK KNOCK, CONSIDER THAT A DIVORCE, NOT TO BE."])
    p.add("IT'S SHOWTIME")
    for t in NAMES:
        for v in ([1, 0] if t == "bool" else [hi(t), 0, lo(t) if INFO[t][2] else 1]):
            n = "c_%s_%s" % (t, "m" if v < 0 else str(v)[:3])
            p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (n, t, lit(t, v)))
            b = 1 if v != 0 else 0
            tag = "%s %d" % (t, v)
            p.add("BECAUSE I'M GOING TO SAY PLEASE %s" % n)
            p.add("TALK TO THE HAND \"if %s\"" % tag)
            p.add("BULLSHIT BECAUSE I'M GOING TO SAY PLEASE NOT TO BE %s" % n)
            p.add("TALK TO THE HAND \"else-if %s\"" % tag)
            p.add("YOU HAVE NO RESPECT FOR LOGIC")
            p.out.append(("if " if b else "else-if ") + tag)
            p.add("TALK TO THE HAND \"? %s \", IF IT BLEEDS %s WE CAN KILL IT 1 BULLSHIT 2" % (tag, n))
            p.out.append("? %s %d" % (tag, 1 if b else 2))
            p.add("TALK TO THE HAND \"&& %s \", %s KNOCK KNOCK @NO PROBLEMO, \" || \", @I LIED CONSIDER THAT A DIVORCE %s, \" ! \", NOT TO BE %s" % (tag, n, n, n))
            p.out.append("&& %s %d || %d ! %d" % (tag, b, b, 1 - b))
            # while: runs once when true (the body clears the condition variable)
            p.add("STICK AROUND %s" % n)
            p.add("TALK TO THE HAND \"while %s\"" % tag)
            p.add("GET TO THE CHOPPER %s HERE IS MY INVITATION I'M A COP YOU IDIOT(%s, 0)" % (n, t))
            p.add("CHILL")
            if b:
                p.out.append("while " + tag)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def truthiness_err():
    p = Prog(["A string literal is not a condition (E0306) nor a logical operand (E0303).",
              "(Parenthesised, so the condition is an expression in both dialects: under",
              "--std=t1 a lone string after BECAUSE I'M GOING TO SAY PLEASE is still the 1.x",
              "syntax error E0106; the default dialect reports it as E0306 too.)"], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    ln = p.add("BECAUSE I'M GOING TO SAY PLEASE (\"yes\")")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    p.add("YOU HAVE NO RESPECT FOR LOGIC")
    ln = p.add("STICK AROUND (\"forever\")")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    p.add("CHILL")
    ln = p.add("TALK TO THE HAND IF IT BLEEDS \"x\" WE CAN KILL IT 1 BULLSHIT 2")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    ln = p.add("TALK TO THE HAND @NO PROBLEMO KNOCK KNOCK \"x\"")
    p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    ln = p.add("TALK TO THE HAND \"x\" CONSIDER THAT A DIVORCE @I LIED")
    p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    ln = p.add("TALK TO THE HAND NOT TO BE \"x\"")
    p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


# ---------------------------------------------------------------------------
# M3: floats (tests/lang/m3/conv)
# ---------------------------------------------------------------------------

def cell3(s, t):
    """The 13x13 matrix (bool, integers, f32, f64) from the M3 rules."""
    if s in NAMES and t in NAMES:
        return cell(s, t)
    if s == t:
        return "="
    if s == "bool" or t == "bool":
        return "-"
    if s in FLOATS and t in FLOATS:
        return "W" if s == "f32" else "R"
    return "I" if t in FLOATS else "S"


def implicit3(s, t):
    return cell3(s, t) in "=WB"


def parse_conv_c():
    """The rows of conv_table in src/sema/conv.c (format documented in conv.h)."""
    try:
        with open(CONV_C, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        return None
    rows = {}
    for m in re.finditer(r'/\*\s*(\w+)\s*\*/\s*"([^"]*)"', text):
        rows[m.group(1)] = m.group(2)
    return rows


INF = float("inf")
NAN = float("nan")

# binary32 / binary64: (precision, minimum normal exponent, maximum exponent)
FMT = {"f32": (24, -126, 127), "f64": (53, -1022, 1023)}


def round_bin(x, t):
    """Round the exact value x (a Fraction) to type t (round to nearest, ties
    to even, subnormals, overflow to +-inf). Returns a Python float, which
    holds every f32 / f64 value exactly. -0.0 is never produced here (callers
    keep track of a negative zero themselves)."""
    p, emin, emax = FMT[t]
    if x == 0:
        return 0.0
    neg = x < 0
    a = -x if neg else x
    e = a.numerator.bit_length() - a.denominator.bit_length()
    if Fraction(2) ** e > a:
        e -= 1
    while Fraction(2) ** (e + 1) <= a:
        e += 1
    e = max(e, emin)
    q = Fraction(2) ** (e - p + 1)
    m = a / q
    n = m.numerator // m.denominator
    rem = m - n
    if rem > Fraction(1, 2) or (rem == Fraction(1, 2) and n % 2 == 1):
        n += 1
    r = n * q
    if r >= Fraction(2) ** (emax + 1):
        return -INF if neg else INF
    v = float(r)  # exact
    return -v if neg else v


def flit(text, t):
    """The value of the float literal `text` (possibly with a leading '-') at
    type t: one rounding from the decimal text (strtof / strtod)."""
    neg = text.startswith("-")
    body = text[1:] if neg else text
    v = round_bin(Fraction(body.replace("_", "")), t)
    return -v if neg else v  # -0.0 for "-0.0"


def to_f32(v):
    """f64 -> f32 ('R'): round to nearest; NaN stays NaN, +-inf stay."""
    if math.isnan(v) or math.isinf(v):
        return v
    if v == 0:
        return v
    return round_bin(Fraction(v), "f32")


def fmt_float(v, t):
    """The runtime's shortest round-trip text (§4.11, arnold_rt_api.h): the
    fewest significant digits that read back as v, and among those the
    decimal closest to v (ties: the even last digit). Exact arithmetic: for
    n = 1, 2, ... the only n-digit candidates are the floor and the ceiling
    of v on the n-digit grid of v's decade (the decimals that read back as v
    form an interval around v)."""
    if math.isnan(v):
        return "nan"
    if math.isinf(v):
        return "inf" if v > 0 else "-inf"
    sign = "-" if math.copysign(1.0, v) < 0 else ""
    a = Fraction(abs(v))
    if a == 0:
        return sign + "0"
    d = 0  # the decade: 10^d <= a < 10^(d+1)
    while Fraction(10) ** (d + 1) <= a:
        d += 1
    while Fraction(10) ** d > a:
        d -= 1
    for n in range(1, (9 if t == "f32" else 17) + 1):
        unit = Fraction(10) ** (d - n + 1)
        lo = (a / unit).numerator // (a / unit).denominator
        cands = [lo] if lo * unit == a else [lo, lo + 1]
        ok = [m for m in cands if round_bin(m * unit, t) == abs(v)]
        if ok:
            break
    else:
        raise AssertionError("no round-trip text for %r" % v)
    if len(ok) == 2:
        dl, dh = a - ok[0] * unit, ok[1] * unit - a
        m = ok[0] if dl < dh or (dl == dh and ok[0] % 2 == 0) else ok[1]
    else:
        m = ok[0]
    digits = str(m)
    e = d - n + 1 + len(digits) - 1  # m may have n + 1 digits (a carry)
    digits = digits.rstrip("0")
    n = len(digits)
    if -6 <= e < 21:
        if e >= n - 1:
            out = digits + "0" * (e - n + 1)
        elif e >= 0:
            out = digits[:e + 1] + "." + digits[e + 1:]
        else:
            out = "0." + "0" * (-e - 1) + digits
    else:
        out = digits[0] + ("." + digits[1:] if n > 1 else "") + "e" + ("-" if e < 0 else "+") + "%02d" % abs(e)
    return sign + out


def f2i(v, t):
    """Saturating float -> integer ('S'): NaN -> 0, out of range -> the
    nearest extreme, otherwise truncation toward zero."""
    if math.isnan(v):
        return 0
    if v >= hi(t) + 1:
        return hi(t)
    if v <= lo(t) - 1:
        return lo(t)
    return int(v)  # truncation toward zero (exact for floats)


def i2f(n, t):
    """Integer -> float ('I'): round to nearest, ties to even."""
    return round_bin(Fraction(n), t)


def fval_text(t, v):
    """Expected print text of a value of type t (integer or float)."""
    if t in FLOATS:
        return fmt_float(v, t)
    return "%d" % v


# Source values of a float row: (label, ArnoldC initialiser, value at f64).
# Special values come from run-time arithmetic on a zero variable (`zero`),
# so no constant folding is involved.
F_SPECIAL = [("nan", "zero HE HAD TO SPLIT zero", NAN),
             ("inf", "1.0 HE HAD TO SPLIT zero", INF),
             ("ninf", "-1.0 HE HAD TO SPLIT zero", -INF)]
F_TEXTS = ["0.0", "-0.0", "0.5", "-0.5", "0.999", "-0.999", "1.5", "-1.5", "2.5", "-2.5", "127.9", "128.0",
           "-128.0", "-129.0", "255.9", "256.0", "-32768.5", "32767.5", "65535.99", "65536.0", "2147483647.0",
           "2147483648.0", "-2147483648.0", "-2147483649.5", "4294967295.0", "4294967296.0",
           "9223372036854775807.0", "-9223372036854775808.0", "9223372036854777856.0", "18446744073709551615.0",
           "18446744073709555712.0", "1e30", "-1e30", "0.1", "16777217.0", "3.4028235e38", "1e39", "1e-40",
           "1e-300", "5e-324", "1.7976931348623157e308"]


def float_sources(t):
    """(name, initialiser, value at t) for the source variables of row t;
    duplicates (after rounding to t) are dropped."""
    out, seen = [], []
    for label, init, v in F_SPECIAL:
        out.append(("s_" + label, init, v))
    k = 0
    for text in F_TEXTS:
        if t == "f32" and abs(Fraction(text.lstrip("-"))) > Fraction("1e39"):
            continue  # an f32 literal out of range is E0310 (untyped_float_err)
        if t == "f32" and text == "1e39":
            continue
        v = flit(text, t)
        key = (v, math.copysign(1.0, v))
        if key in seen:
            continue
        seen.append(key)
        out.append(("s%d" % k, text, v))
        k += 1
    return out


FALIASES = {"f64": "THE ICE AGE"}


def float_decls(p, t, srcs):
    p.add("HEY CHRISTMAS TREE zero: %s" % t)
    for n, init, _ in srcs:
        p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (n, t, init))


def implicit_ok_float(frm):
    targets = [t for t in NAMES3 if implicit3(frm, t)]
    p = Prog(["Conversion matrix row `%s`: every implicit conversion it allows" % frm,
              "(cells %s), as an initialiser and as an assignment, with" %
              ", ".join("%s->%s '%s'" % (frm, t, cell3(frm, t)) for t in targets),
              "boundary values printed in the shortest round-trip form (§4.11)."])
    p.add("IT'S SHOWTIME")
    srcs = float_sources(frm)
    float_decls(p, frm, srcs)
    for t in targets:
        d = "dst_%s" % t
        n0, _, v0 = srcs[0]
        p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (d, t, n0))
        p.add("TALK TO THE HAND \"%s<-%s \", %s" % (t, n0, d))
        p.out.append("%s<-%s %s" % (t, n0, fmt_float(v0, t)))
        for n, _, v in srcs[1:]:
            p.add("GET TO THE CHOPPER %s HERE IS MY INVITATION %s" % (d, n))
            p.add("TALK TO THE HAND \"%s<-%s \", %s" % (t, n, d))
            p.out.append("%s<-%s %s" % (t, n, fmt_float(v, t)))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def implicit_err_float(frm):
    targets = [t for t in NAMES3 if not implicit3(frm, t)]
    p = Prog(["Conversion matrix row `%s`: every cell that is not implicit" % frm,
              "(%s)" % ", ".join("%s->%s '%s'" % (frm, t, cell3(frm, t)) for t in targets),
              "is E0302 as an initialiser and as an assignment."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE src: %s YOU SET US UP 1.5" % frm)
    for t in targets:
        d = "dst_%s" % t
        line = "HEY CHRISTMAS TREE %s: %s YOU SET US UP src" % (d, t)
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("YOU SET US UP src") + len("YOU SET US UP ") + 1))
        line = "GET TO THE CHOPPER %s HERE IS MY INVITATION src" % d
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("INVITATION src") + len("INVITATION ") + 1))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def implicit_err_to_float():
    p = Prog(["Conversion matrix columns f32 and f64: no typed integer or bool converts to a",
              "float implicitly (cells 'I' and '-'): E0302 as an initialiser and as an",
              "assignment (untyped integer constants do convert: untyped_float.arnoldc)."],
             flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    for frm in NAMES:
        p.add("HEY CHRISTMAS TREE src_%s: %s YOU SET US UP %s" % (frm, frm, lit(frm, 1)))
    for t in FLOATS:
        p.add("HEY CHRISTMAS TREE dst_%s: %s" % (t, t))
    for frm in NAMES:
        for t in FLOATS:
            line = "HEY CHRISTMAS TREE d_%s_%s: %s YOU SET US UP src_%s" % (frm, t, t, frm)
            ln = p.add(line)
            p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("UP src_") + 4))
            line = "GET TO THE CHOPPER dst_%s HERE IS MY INVITATION src_%s" % (t, frm)
            ln = p.add(line)
            p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("INVITATION src") + len("INVITATION ") + 1))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def implicit_use_err_float(frm):
    targets = [t for t in NAMES3 if implicit3(frm, t)]
    p = Prog(["Conversion matrix row `%s`: a failing test for every implicit cell" % frm,
              "(%s): the 'W' cell's widened `src GET UP dst` is f64 and cannot be" %
              ", ".join("%s->%s '%s'" % (frm, t, cell3(frm, t)) for t in targets),
              "stored back into an f32 (E0302); the identity cell's test is a constant",
              "outside f32 (E0310), for f64 an operator floats do not have (E0303)."],
             flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE src: %s YOU SET US UP 1.5" % frm)
    for t in targets:
        if t == frm:
            if frm == "f32":
                line = "HEY CHRISTMAS TREE same: f32 YOU SET US UP 1e39"
                ln = p.add(line)
                p.expects.append("// EXPECT-ERROR E0310 @%d:%d" % (ln, line.index("UP ") + 4))
            else:
                ln = p.add("TALK TO THE HAND src THEY WERE ALL BAD src")
                p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
            continue
        p.add("HEY CHRISTMAS TREE dst_%s: %s YOU SET US UP 2.5" % (t, t))
        line = "GET TO THE CHOPPER src HERE IS MY INVITATION src GET UP dst_%s" % t
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0302 @%d:%d" % (ln, line.index("INVITATION src") + len("INVITATION ") + 1))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def cast_float_row(frm):
    targets = [t for t in NAMES3 if cell3(frm, t) != "-"]
    p = Prog(["Conversion matrix row `%s`: every cell but bool ('-') through" % frm,
              "I'M A COP YOU IDIOT(to, x): float -> integer saturates ('S': NaN -> 0, +-inf and",
              "out-of-range values -> the type's extremes, else truncation toward zero, the",
              "same on every platform), f64 -> f32 rounds ('R', overflow -> +-inf),",
              "f32 -> f64 is exact ('W')."])
    p.add("IT'S SHOWTIME")
    srcs = float_sources(frm)
    float_decls(p, frm, srcs)
    k = 0
    for t in targets:
        for n, _, v in srcs:
            spell = FALIASES[t] if (t in FALIASES and k % 2) else (ALIASES[t] if (t in ALIASES and k % 2) else t)
            k += 1
            p.add("TALK TO THE HAND \"%s(%s) \", I'M A COP YOU IDIOT(%s, %s)" % (t, n, spell, n))
            if t in FLOATS:
                r = v if t == frm or t == "f64" else to_f32(v)
            else:
                r = f2i(v, t)
            p.out.append("%s(%s) %s" % (t, n, fval_text(t, r)))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def cast_to_float():
    p = Prog(["Conversion matrix columns f32 and f64: every integer row through",
              "I'M A COP YOU IDIOT(f32 / f64, x) ('I': round to nearest, ties to even), with",
              "boundary values printed in the shortest round-trip form (§4.11)."])
    p.add("IT'S SHOWTIME")
    k = 0
    for frm in INTS:
        vals = values(frm) + [v for v in (16777217, -16777217, 9007199254740993, (1 << 24) + 3)
                              if lo(frm) <= v <= hi(frm)]
        seen = []
        for v in vals:
            if v in seen:
                continue
            seen.append(v)
            n = "%s_%d" % (frm, len(seen) - 1)
            p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %d" % (n, frm, v))
            for t in FLOATS:
                spell = FALIASES[t] if (t in FALIASES and k % 2) else t
                k += 1
                p.add("TALK TO THE HAND \"%s(%s) \", I'M A COP YOU IDIOT(%s, %s)" % (t, n, spell, n))
                p.out.append("%s(%s) %s" % (t, n, fmt_float(i2f(v, t), t)))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def cast_err_float():
    p = Prog(["Casts across the '-' cells of the matrix (bool <-> float) are E0304, for",
              "typed values and for untyped constants (@NO PROBLEMO, 1.5)."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE b: bool YOU SET US UP @NO PROBLEMO")
    for t in FLOATS:
        p.add("HEY CHRISTMAS TREE x_%s: %s YOU SET US UP 1.5" % (t, t))
    for t in FLOATS:
        for line in ("TALK TO THE HAND I'M A COP YOU IDIOT(%s, b)" % t,
                     "TALK TO THE HAND I'M A COP YOU IDIOT(bool, x_%s)" % t,
                     "TALK TO THE HAND I'M A COP YOU IDIOT(%s, @NO PROBLEMO)" % t):
            ln = p.add(line)
            p.expects.append("// EXPECT-ERROR E0304 @%d" % ln)
    ln = p.add("TALK TO THE HAND I'M A COP YOU IDIOT(bool, 1.5)")
    p.expects.append("// EXPECT-ERROR E0304 @%d" % ln)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


F_CMP_TEXTS = ["-1.5", "0.1", "0.5", "16777217.0"]


def operand_ok_float(a):
    others = [b for b in FLOATS]
    p = Prog(["Operand conversions for `%s`: `a == b` and `a < b` for every type b that has a" % a,
              "common type with %s: %s (f32 with f64 widens to f64, exactly)." % (a, ", ".join(others)),
              "f32 0.1 is not f64 0.1; NaN compares unequal to everything, itself included."])
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE zero_%s: %s" % (a, a))
    xs = [(t, flit(t, a)) for t in F_CMP_TEXTS]
    for i, (text, _) in enumerate(xs):
        p.add("HEY CHRISTMAS TREE x%d: %s YOU SET US UP %s" % (i, a, text))
    p.add("HEY CHRISTMAS TREE xnan: %s YOU SET US UP zero_%s HE HAD TO SPLIT zero_%s" % (a, a, a))
    xs.append(("nan", NAN))
    for b in others:
        if b != a:
            p.add("HEY CHRISTMAS TREE zero_%s: %s" % (b, b))
        ys = [(t, flit(t, b)) for t in F_CMP_TEXTS]
        for j, (text, _) in enumerate(ys):
            p.add("HEY CHRISTMAS TREE y_%s_%d: %s YOU SET US UP %s" % (b, j, b, text))
        p.add("HEY CHRISTMAS TREE y_%s_nan: %s YOU SET US UP zero_%s HE HAD TO SPLIT zero_%s" % (b, b, b, b))
        ys.append(("nan", NAN))
        for i, (_, x) in enumerate(xs):
            xn = "x%d" % i if i < len(F_CMP_TEXTS) else "xnan"
            for j, (_, y) in enumerate(ys):
                yn = "y_%s_%s" % (b, j if j < len(F_CMP_TEXTS) else "nan")
                p.add("TALK TO THE HAND \"%s==%s \", %s YOU ARE NOT YOU YOU ARE ME %s, \" < \", %s YOU HIT LIKE A VEGETARIAN %s, \" != \", %s IT'S NOT A TUMOR %s"
                      % (xn, yn, xn, yn, xn, yn, xn, yn))
                p.out.append("%s==%s %d < %d != %d" % (xn, yn, 1 if x == y else 0, 1 if x < y else 0, 1 if x != y else 0))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def operand_err_float(a):
    p = Prog(["Operand conversions for `%s`: a float next to every integer type is E0312" % a,
              "(cast one of them), next to a bool E0313 for == and E0303 for arithmetic;",
              "& | ^ << >> ~ NOT TO BE KNOCK KNOCK CONSIDER THAT A DIVORCE on a float are E0303."],
             flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE x: %s YOU SET US UP 1.5" % a)
    for b in INTS:
        p.add("HEY CHRISTMAS TREE y_%s: %s YOU SET US UP 1" % (b, b))
        ln = p.add("TALK TO THE HAND x YOU ARE NOT YOU YOU ARE ME y_%s" % b)
        p.expects.append("// EXPECT-ERROR E0312 @%d" % ln)
        ln = p.add("TALK TO THE HAND y_%s GET UP x" % b)
        p.expects.append("// EXPECT-ERROR E0312 @%d" % ln)
    p.add("HEY CHRISTMAS TREE y_bool: bool YOU SET US UP @NO PROBLEMO")
    ln = p.add("TALK TO THE HAND x YOU ARE NOT YOU YOU ARE ME y_bool")
    p.expects.append("// EXPECT-ERROR E0313 @%d" % ln)
    ln = p.add("TALK TO THE HAND x GET UP y_bool")
    p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    for line in ("TALK TO THE HAND x THEY WERE ALL BAD x", "TALK TO THE HAND x COOL PARTY x",
                 "TALK TO THE HAND x ONLY THEIR MOTHER CAN TELL THEM APART x", "TALK TO THE HAND x WHAT A HOTHEAD 1",
                 "TALK TO THE HAND x EVERYBODY CHILL 1", "TALK TO THE HAND TONIGHT HELL FREEZES OVER x",
                 "TALK TO THE HAND NOT TO BE x", "TALK TO THE HAND x KNOCK KNOCK @NO PROBLEMO",
                 "TALK TO THE HAND @I LIED CONSIDER THAT A DIVORCE x"):
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def truthiness_err_float():
    p = Prog(["Floats are not truth-testable (§4.2, M3): a float condition (if, else-if, while,",
              "do-while, ternary) is E0306; compare with 0.0 instead."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE x: f64 YOU SET US UP 1.5")
    p.add("HEY CHRISTMAS TREE y: f32 YOU SET US UP 0.0")
    ln = p.add("BECAUSE I'M GOING TO SAY PLEASE x")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    ln = p.add("BULLSHIT BECAUSE I'M GOING TO SAY PLEASE y")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    p.add("YOU HAVE NO RESPECT FOR LOGIC")
    ln = p.add("STICK AROUND y")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    p.add("CHILL")
    p.add("COME ON DO IT")
    ln = p.add("DO IT AGAIN x")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    ln = p.add("TALK TO THE HAND IF IT BLEEDS x WE CAN KILL IT 1 BULLSHIT 2")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    ln = p.add("TALK TO THE HAND IF IT BLEEDS 1.5 WE CAN KILL IT 1 BULLSHIT 2")
    p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def untyped_float():
    p = Prog(["Untyped constants with float targets (§4.2, conv.h): an untyped float",
              "defaults to f64 and converts implicitly to f32 / f64 (one rounding from the",
              "literal text: f32 0.1 prints 0.1); an untyped integer converts implicitly to",
              "a float (rounded to nearest: 16777217 -> f32 16777216); in a cast to an",
              "integer an untyped float saturates like an f64 ('S')."])
    p.add("IT'S SHOWTIME")
    cases = [("f32", "0.1"), ("f64", "0.1"), ("f32", "16777217"), ("f64", "9007199254740993"),
             ("f32", "1e-45"), ("f32", "3.4028235e38"), ("f64", "1.7976931348623157e308"), ("f64", "5e-324"),
             ("f32", "-0.0"), ("f64", "2.5e-3"), ("f64", "1_000.5"), ("f32", "123456789"), ("f64", "1e21"),
             ("f64", "1e-7")]
    for i, (t, text) in enumerate(cases):
        p.add("HEY CHRISTMAS TREE c%d: %s YOU SET US UP %s" % (i, t, text))
        p.add("TALK TO THE HAND \"%s %s \", c%d" % (t, text, i))
        if "." in text or "e" in text:
            v = flit(text, t)
        else:
            v = i2f(int(text), t)
        p.out.append("%s %s %s" % (t, text, fmt_float(v, t)))
    p.add("HEY CHRISTMAS TREE inferred YOU SET US UP 0.1")
    p.add("TALK TO THE HAND \"inferred \", inferred, \" \", inferred GET UP 0.2")
    p.out.append("inferred 0.1 %s" % fmt_float(flit("0.1", "f64") + flit("0.2", "f64"), "f64"))
    p.add("HEY CHRISTMAS TREE h: f32 YOU SET US UP 0.1")
    p.add("TALK TO THE HAND \"h*2 \", h YOU'RE FIRED 2, \" h+0.2 \", h GET UP 0.2")
    h = flit("0.1", "f32")
    p.out.append("h*2 %s h+0.2 %s" % (fmt_float(round_bin(Fraction(h) * 2, "f32"), "f32"),
                                       fmt_float(round_bin(Fraction(h) + Fraction(flit("0.2", "f32")), "f32"), "f32")))
    for t, text in [("u8", "300.5"), ("u8", "-1.5"), ("i32", "-1.5"), ("i32", "1e10"), ("i8", "-1e10"),
                    ("u64", "1e30"), ("i64", "-9.3e18"), ("u32", "4294967295.9")]:
        p.add("TALK TO THE HAND \"%s(%s) \", I'M A COP YOU IDIOT(%s, %s)" % (t, text, t, text))
        p.out.append("%s(%s) %d" % (t, text, f2i(flit(text, "f64"), t)))
    for t, text in [("f32", "0.1"), ("f64", "16777217"), ("f32", "16777217")]:
        p.add("TALK TO THE HAND \"%s(%s) \", I'M A COP YOU IDIOT(%s, %s)" % (t, text, t, text))
        v = flit(text, t) if "." in text else i2f(int(text), t)
        p.out.append("%s(%s) %s" % (t, text, fmt_float(v, t)))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def untyped_float_err():
    p = Prog(["Untyped float constants that do not convert: to an integer or bool target",
              "(E0302, cast instead), a finite f32 constant out of range (E0310), and an",
              "untyped float next to a typed integer (E0312)."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE i: i32 YOU SET US UP 1")
    for line, code in (("HEY CHRISTMAS TREE a: i32 YOU SET US UP 1.5", "E0302"),
                       ("HEY CHRISTMAS TREE b: u8 YOU SET US UP 2.0", "E0302"),
                       ("HEY CHRISTMAS TREE c: bool YOU SET US UP 0.0", "E0302"),
                       ("GET TO THE CHOPPER i HERE IS MY INVITATION 1e3", "E0302"),
                       ("HEY CHRISTMAS TREE d: f32 YOU SET US UP 1e39", "E0310"),
                       ("HEY CHRISTMAS TREE e: f32 YOU SET US UP -3.5e38", "E0310"),
                       ("TALK TO THE HAND i GET UP 1.5", "E0312"),
                       ("TALK TO THE HAND 2.5 YOU'RE FIRED i", "E0312")):
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR %s @%d" % (code, ln))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def m3_files():
    files = {}
    for frm in FLOATS:
        files["implicit_ok_%s.arnoldc" % frm] = implicit_ok_float(frm)
        files["implicit_err_%s.arnoldc" % frm] = implicit_err_float(frm)
        files["implicit_use_err_%s.arnoldc" % frm] = implicit_use_err_float(frm)
        files["cast_%s.arnoldc" % frm] = cast_float_row(frm)
        files["operand_ok_%s.arnoldc" % frm] = operand_ok_float(frm)
        files["operand_err_%s.arnoldc" % frm] = operand_err_float(frm)
    files["implicit_err_to_float.arnoldc"] = implicit_err_to_float()
    files["cast_to_float.arnoldc"] = cast_to_float()
    files["cast_err_float.arnoldc"] = cast_err_float()
    files["truthiness_err_float.arnoldc"] = truthiness_err_float()
    files["untyped_float.arnoldc"] = untyped_float()
    files["untyped_float_err.arnoldc"] = untyped_float_err()
    return {k: v.text() for k, v in files.items()}



# ---------------------------------------------------------------------------
# M4: reference conversions (tests/lang/m4/conv)
# ---------------------------------------------------------------------------

REF_ROW_RE = re.compile(r'^\s*\{\s*"([^"]*)"\s*,\s*"([^"]*)"\s*,\s*\'(.)\'\s*\}\s*,\s*$')


# M5 fixture type names (src/sema/conv.h "M5 FIXTURES"; their ArnoldC
# declarations are conv_ref_fixture_source() in src/sema/conv.c). Rows that
# name one, or a function type `fn(...) R`, are M5 rows.
FIXTURES = ("Mood", "Hue", "Point", "Pair", "Bits", "Handle")
FIXTURE_RE = re.compile(r"\b(%s)\b" % "|".join(FIXTURES))


def uses_fixtures(frm, to):
    return bool(FIXTURE_RE.search(frm) or FIXTURE_RE.search(to) or "fn(" in frm or "fn(" in to)


def parse_ref_rows(include_m5=False):
    """conv_ref_rows of src/sema/conv.c (line format documented there). The
    M5 rows over the fixture types (enums, fn types, records) are left out
    unless include_m5 (m4_files numbers every row and skips them; m5_files
    writes their programs into tests/lang/m5/conv)."""
    try:
        with open(CONV_C, encoding="utf-8") as f:
            lines = f.read().split("\n")
    except OSError:
        return None
    rows, inside = [], False
    for line in lines:
        if "conv_ref_rows[] = {" in line:
            inside = True
            continue
        if inside and line.strip() == "};":
            break
        if inside:
            m = REF_ROW_RE.match(line)
            if m and (include_m5 or not uses_fixtures(m.group(1), m.group(2))):
                rows.append((m.group(1), m.group(2), m.group(3)))
    return rows


SCALARS = set(NAMES) | set(FLOATS) | {"void", "int"}
PSEUDO = {"string literal": ("lit",), "@PLAIN ZERO": ("zero",), "untyped integer constant": ("uint",)}


def parse_ref_type(s):
    """A type_name spelling -> nested tuples: ('ptr', quals, T) with the
    pointee's qualifiers, ('arr', n, T), ('slice', T), ('str',),
    ('scalar', name), pseudo types; top-level qualifiers returned apart."""
    if s in PSEUDO:
        return PSEUDO[s], frozenset()

    def typ(i):
        quals = set()
        while True:
            for q in ("const ", "volatile "):
                if s.startswith(q, i):
                    quals.add(q.strip())
                    i += len(q)
                    break
            else:
                break
        if s.startswith("*", i):
            t, i = typ(i + 1)
            return ("ptr", t), quals, i
        if s.startswith("[]", i):
            t, i = typ(i + 2)
            return ("slice", t), quals, i
        if s.startswith("[", i):
            j = s.index("]", i)
            t, i2 = typ(j + 1)
            return ("arr", int(s[i + 1:j]), t), quals, i2
        name = re.match(r"[a-z_0-9]+", s[i:]).group(0)
        return (("str",) if name == "str" else ("scalar", name)), quals, i + len(name)

    def typ_full(i):
        # (kind..., quals) nesting: pointee qualifiers live in the ptr node
        t, quals, i = typ(i)
        return t, frozenset(quals), i

    # rebuild with qualifiers kept on pointees
    def build(i):
        quals = set()
        while True:
            for q in ("const ", "volatile "):
                if s.startswith(q, i):
                    quals.add(q.strip())
                    i += len(q)
                    break
            else:
                break
        if s.startswith("*", i):
            inner, iq, i = build(i + 1)
            return ("ptr", iq, inner), frozenset(quals), i
        if s.startswith("[]", i):
            inner, iq, i = build(i + 2)
            return ("slice", inner), frozenset(quals), i
        if s.startswith("[", i):
            j = s.index("]", i)
            inner, iq, i2 = build(j + 1)
            return ("arr", int(s[i + 1:j]), inner), frozenset(quals), i2
        if s.startswith("fn(", i):
            # M5: fn(A, B) R (", " between parameters, as type_name prints)
            i += 3
            params = []
            while not s.startswith(")", i):
                if params:
                    assert s.startswith(", ", i), s
                    i += 2
                pt, pq, i = build(i)
                params.append(pt)
            assert s.startswith(") ", i), s
            res, rq, i = build(i + 2)
            return ("fn", tuple(params), res), frozenset(quals), i
        name = re.match(r"[A-Za-z_0-9]+", s[i:]).group(0)
        if name in FIXTURE_KINDS:
            return (FIXTURE_KINDS[name], name), frozenset(quals), i + len(name)
        return (("str",) if name == "str" else ("scalar", name)), frozenset(quals), i + len(name)

    t, q, i = build(0)
    assert i == len(s), s
    return t, q


def ref_cell(frm, to):
    """conv.h "M4 REFERENCE CONVERSIONS", recomputed independently."""
    a, _ = parse_ref_type(frm)
    b, _ = parse_ref_type(to)
    refs = ("ptr", "arr", "slice", "str", "lit", "zero") + M5_KINDS
    if a[0] not in refs and b[0] not in refs:
        return None
    if a == b:
        return "="
    if a[0] == "zero":
        return "Z" if b != ("scalar", "void") and b[0] != "opaque" else "-"
    if a[0] in M5_KINDS or b[0] in M5_KINDS:
        return ref_cell_m5(a, b)
    if a[0] == "lit":
        if b[0] == "str":
            return "L"
        if b[0] == "ptr" and b[2] == ("scalar", "u8") and b[1] == frozenset(["const"]):
            return "P"
        if b[0] == "arr" and b[2] == ("scalar", "u8"):
            return "N"
        return "-"
    if a[0] == "ptr":
        if b[0] == "ptr":
            qa, ta, qb, tb = a[1], a[2], b[1], b[2]
            if qa <= qb:
                if ta == tb:
                    return "=" if qa == qb else "Q"
                if tb == ("scalar", "void") and ta != ("scalar", "void"):
                    return "V"
                if ta == ("scalar", "void") and tb != ("scalar", "void"):
                    return "O"
            return "X"
        return "Y" if b in (("scalar", "usize"), ("scalar", "isize")) else "-"
    if b[0] == "ptr" and (a in (("scalar", "usize"), ("scalar", "isize")) or a[0] == "uint"):
        return "U"
    if a[0] == "arr" and b[0] == "slice" and a[2] == b[1]:
        return "A"
    if a[0] == "slice" and a[1] == ("scalar", "u8") and b[0] == "str":
        return "E"
    return "-"


def strip_top(t):
    for q in ("const ", "volatile "):
        if t.startswith(q):
            return strip_top(t[len(q):])
    return t


def is_const_top(t):
    return t.startswith("const ")


def slug(t):
    if "fn(" in t:
        # M5: fn(A, B) R -> fn_A_B_R (fn() void -> fn_void)
        t = t.replace("fn() ", "fn_").replace("fn(", "fn_").replace(", ", "_").replace(") ", "_")
    for a, b in (("string literal", "lit"), ("@PLAIN ZERO", "zero"), ("untyped integer constant", "untyped_int"),
                 ("const ", "const_"), ("volatile ", "volatile_"), ("*", "p"), ("[]", "s")):
        t = t.replace(a, b)
    return re.sub(r"\[(\d+)\]", r"a\1", t)


X_DECL = "HEY CHRISTMAS TREE x: i32 YOU SET US UP 7"
# from spelling -> (setup lines, source expression, address expression or None)
REF_SOURCES = {
    "*i32": ([X_DECL, "HEY CHRISTMAS TREE src: *i32 YOU SET US UP &x"], "src", "&x"),
    "*const i32": ([X_DECL, "HEY CHRISTMAS TREE src: *const i32 YOU SET US UP &x"], "src", "&x"),
    "*volatile i32": ([X_DECL, "HEY CHRISTMAS TREE src: *volatile i32 YOU SET US UP &x"], "src", "&x"),
    "**i32": ([X_DECL, "HEY CHRISTMAS TREE px: *i32 YOU SET US UP &x",
               "HEY CHRISTMAS TREE src: **i32 YOU SET US UP &px"], "src", "&px"),
    "*void": ([X_DECL, "HEY CHRISTMAS TREE src: *void YOU SET US UP &x"], "src", "&x"),
    "*const void": ([X_DECL, "HEY CHRISTMAS TREE src: *const void YOU SET US UP &x"], "src", "&x"),
    "*[3]i32": (["HEY CHRISTMAS TREE arr: [3]i32 YOU SET US UP {7, 8, 9}",
                 "HEY CHRISTMAS TREE src: *[3]i32 YOU SET US UP &arr"], "src", "&arr"),
    "usize": ([X_DECL, "HEY CHRISTMAS TREE src: usize YOU SET US UP I'M A COP YOU IDIOT(usize, &x)"], "src", "&x"),
    "isize": ([X_DECL, "HEY CHRISTMAS TREE src: isize YOU SET US UP I'M A COP YOU IDIOT(isize, &x)"], "src", "&x"),
    "untyped integer constant": ([], "0", None),
    "u64": (["HEY CHRISTMAS TREE src: u64 YOU SET US UP 7"], "src", None),
    "i64": (["HEY CHRISTMAS TREE src: i64 YOU SET US UP 7"], "src", None),
    "i32": (["HEY CHRISTMAS TREE src: i32 YOU SET US UP 7"], "src", None),
    "bool": (["HEY CHRISTMAS TREE src: bool YOU SET US UP @NO PROBLEMO"], "src", None),
    "[3]i32": (["HEY CHRISTMAS TREE src: [3]i32 YOU SET US UP {7, 8, 9}"], "src", None),
    "[2][3]i32": (["HEY CHRISTMAS TREE src: [2][3]i32 YOU SET US UP {{7, 8, 9}, {1, 2, 3}}"], "src", None),
    "[3]u8": (["HEY CHRISTMAS TREE src: [3]u8 YOU SET US UP {104, 105, 33}"], "src", None),
    "[]i32": (["HEY CHRISTMAS TREE arr: [3]i32 YOU SET US UP {7, 8, 9}",
               "HEY CHRISTMAS TREE src: []i32 YOU SET US UP arr"], "src", None),
    "[]u8": (["HEY CHRISTMAS TREE bytes: [3]u8 YOU SET US UP {104, 105, 33}",
              "HEY CHRISTMAS TREE src: []u8 YOU SET US UP bytes"], "src", None),
    "[]i8": (["HEY CHRISTMAS TREE ib: [3]i8 YOU SET US UP {104, 105, 33}",
              "HEY CHRISTMAS TREE src: []i8 YOU SET US UP ib"], "src", None),
    "str": (["HEY CHRISTMAS TREE src: str YOU SET US UP \"hi!\""], "src", None),
    "string literal": ([], "\"hi!\"", None),
    "@PLAIN ZERO": ([], "@PLAIN ZERO", None),
    "const *i32": ([X_DECL, "HEY CHRISTMAS TREE src: const *i32 YOU SET US UP &x"], "src", "&x"),
    "const [3]i32": (["HEY CHRISTMAS TREE src: const [3]i32 YOU SET US UP {7, 8, 9}"], "src", None),
}


def ref_observe(frm, to, d):
    """(print arguments, expected text) observing the converted value d of type to."""
    t = strip_top(to)
    _, _, addr = REF_SOURCES[frm]
    if t.startswith("*"):
        if frm == "string literal":
            return "%s[0], \" \", %s[2], \" \", %s[3]" % (d, d, d), "104 33 0"
        if addr:
            return "I'M A COP YOU IDIOT(usize, %s) == I'M A COP YOU IDIOT(usize, %s)" % (d, addr), "1"
        return "%s == @PLAIN ZERO" % d, "1"
    if t in ("usize", "isize"):
        return "%s == I'M A COP YOU IDIOT(%s, %s)" % (d, t, addr), "1"
    if t == "str":
        if frm == "@PLAIN ZERO":
            return "\"[\", %s, \"] \", %s.len" % (d, d), "[] 0"
        return "\"[\", %s, \"] \", %s.len" % (d, d), "[hi!] 3"
    if t.startswith("[]"):
        if frm == "@PLAIN ZERO":
            return "%s.len" % d, "0"
        if frm == "[2][3]i32":
            return "%s.len, \" \", %s[1][0]" % (d, d), "2 1"
        return "%s.len, \" \", %s[0], \" \", %s[2]" % (d, d, d), "3 7 9"
    if t.startswith("["):
        if frm == "string literal":
            return "%s[0], \" \", %s[2], \" \", %s[3]" % (d, d, d), "104 33 0"
        if frm == "@PLAIN ZERO":
            return "%s[0], \" \", %s[2]" % (d, d), "0 0"
        return "%s[0], \" \", %s[2]" % (d, d), "7 9"
    if frm == "@PLAIN ZERO":
        return d, "0"
    raise SystemExit("gen_conv_tests: no observation for %s -> %s" % (frm, to))


IMPLICIT_REF = "=QVOZALP"
CAST_REF = "=QVOZALPXYUE"


def ref_prog(idx, frm, to, cell, ok):
    kind = "every context it allows" if ok else "every context it forbids"
    title = ["M4 reference conversion row %d of src/sema/conv.c: %s -> %s, cell '%s' (conv.h" % (idx, frm, to, cell),
             "\"M4 REFERENCE CONVERSIONS\"): %s." % kind]
    if cell == "A" and frm.startswith("const ["):
        # the cell ignores top-level qualifiers (conv.h); the read-only
        # source makes every use E0325, so this row is never allowed
        title += ["The cell ignores the top-level const; 'A' needs an array place that may be written,",
                  "so from a const array every use is E0325 (there is no _ok file for this row)."]
    p = Prog(title, flags=None if ok else "--error-limit=0")
    p.helpers = []
    p.add("IT'S SHOWTIME")
    for line in REF_SOURCES[frm][0]:
        p.add(line)
    return p


def ref_finish(p):
    p.add("YOU HAVE BEEN TERMINATED")
    for h in p.helpers:
        p.add("")
        for line in h:
            p.add(line)


def ref_ok(idx, frm, to, cell):
    _, src, _ = REF_SOURCES[frm]
    t = strip_top(to)
    const_place = frm.startswith("const [")
    implicit_ok = cell in IMPLICIT_REF and not const_place
    if not implicit_ok and cell not in CAST_REF and cell != "N":
        return None
    if const_place:
        return None
    p = ref_prog(idx, frm, to, cell, True)
    if implicit_ok or cell == "N":
        p.add("HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        args, want = ref_observe(frm, to, "d_init")
        p.add("TALK TO THE HAND \"init \", %s" % args)
        p.out.append("init " + want)
    if implicit_ok:
        if not is_const_top(to):
            p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
            p.add("GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
            args, want = ref_observe(frm, to, "d_assign")
            p.add("TALK TO THE HAND \"assign \", %s" % args)
            p.out.append("assign " + want)
        p.add("HEY CHRISTMAS TREE d_arg: %s YOU SET US UP pass(%s)" % (t, src))
        args, want = ref_observe(frm, to, "d_arg")
        p.add("TALK TO THE HAND \"argument \", %s" % args)
        p.out.append("argument " + want)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY pass(v: %s) GIVE THESE PEOPLE AIR %s" % (to, t),
                          "    I'LL BE BACK v", "HASTA LA VISTA, BABY"])
        if REF_SOURCES[frm][0] == []:
            p.add("HEY CHRISTMAS TREE d_ret: %s YOU SET US UP give()" % t)
            args, want = ref_observe(frm, to, "d_ret")
            p.add("TALK TO THE HAND \"return \", %s" % args)
            p.out.append("return " + want)
            p.helpers.append(["LISTEN TO ME VERY CAREFULLY give() GIVE THESE PEOPLE AIR %s" % t,
                              "    I'LL BE BACK %s" % src, "HASTA LA VISTA, BABY"])
    if cell == "N":
        p.add("HEY CHRISTMAS TREE d_elem: [2]%s YOU SET US UP {%s}" % (to, src))
        args, want = ref_observe(frm, to, "d_elem[0]")
        p.add("TALK TO THE HAND \"brace element \", %s" % args)
        p.out.append("brace element " + want)
    if cell in CAST_REF:
        p.add("HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (t, t, src))
        args, want = ref_observe(frm, to, "d_cast")
        p.add("TALK TO THE HAND \"cast \", %s" % args)
        p.out.append("cast " + want)
    ref_finish(p)
    return p


def ref_err(idx, frm, to, cell):
    _, src, addr = REF_SOURCES[frm]
    t = strip_top(to)
    const_place = frm.startswith("const [")
    p = ref_prog(idx, frm, to, cell, False)

    def expect(code, line):
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR %s @%d" % (code, ln))

    if t == "void":
        expect("E0307", "HEY CHRISTMAS TREE d: void YOU SET US UP %s" % src)
        ref_finish(p)
        return p
    if const_place:
        # 'A' from a read-only array place: every use of the cell (E0325)
        expect("E0325", "HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
        expect("E0325", "GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
        expect("E0325", "HEY CHRISTMAS TREE d_arg: %s YOU SET US UP pass(%s)" % (t, src))
        expect("E0325", "HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (t, t, src))
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY pass(v: %s) GIVE THESE PEOPLE AIR %s" % (to, t),
                          "    I'LL BE BACK v", "HASTA LA VISTA, BABY"])
        ref_finish(p)
        return p
    if cell not in IMPLICIT_REF:
        if cell != "N":
            expect("E0302", "HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        if not is_const_top(to):
            p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
            expect("E0302", "GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
        expect("E0318", "DO IT NOW take(%s)" % src)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY take(v: %s)" % to, "HASTA LA VISTA, BABY"])
    if cell not in CAST_REF:
        expect("E0304", "HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (t, t, src))
    # the closest failing use of a cell that allows every context
    if cell == "N":
        expect("E0333", "HEY CHRISTMAS TREE d_short: [2]u8 YOU SET US UP %s" % src)
    elif cell == "=":
        p.add("HEY CHRISTMAS TREE d_const: const %s YOU SET US UP %s" % (t, src))
        expect("E0325", "GET TO THE CHOPPER d_const HERE IS MY INVITATION %s" % src)
    elif cell == "Q":
        p.add("HEY CHRISTMAS TREE d_q: %s YOU SET US UP %s" % (to, src))
        expect("E0302", "HEY CHRISTMAS TREE d_back: %s YOU SET US UP d_q" % strip_top(frm))
    elif cell == "V":
        p.add("HEY CHRISTMAS TREE d_v: %s YOU SET US UP %s" % (to, src))
        expect("E0327", "TALK TO THE HAND *d_v")
    elif cell == "O":
        expect("E0303", "TALK TO THE HAND %s GET UP 1" % src)
    elif cell == "Z":
        expect("E0332", "HEY CHRISTMAS TREE d_untyped YOU SET US UP %s" % src)
    elif cell == "A":
        expect("E0335", "HEY CHRISTMAS TREE d_temp: %s YOU SET US UP make()" % to)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY make() GIVE THESE PEOPLE AIR %s" % strip_top(frm),
                          "    I'LL BE BACK @PLAIN ZERO", "HASTA LA VISTA, BABY"])
    elif cell in "LP":
        p.add("HEY CHRISTMAS TREE d_ro: %s YOU SET US UP %s" % (to, src))
        expect("E0325", "GET TO THE CHOPPER d_ro[0] HERE IS MY INVITATION 1")
    if not p.expects:
        return None
    ref_finish(p)
    return p


def truthiness_ptr():
    p = Prog(["Pointers are conditions and logical operands with C truthiness (§4.2, conv.h",
              "\"M4 TRUTHINESS\"): null is false. Every pointer kind, in if / else-if / while /",
              "ternary conditions and as operands of KNOCK KNOCK, CONSIDER THAT A DIVORCE, NOT TO BE."])
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE x: i32 YOU SET US UP 7")
    p.add("HEY CHRISTMAS TREE arr: [3]i32")
    kinds = [("*i32", "&x"), ("*const i32", "&x"), ("*void", "&x"), ("**i32", "&px"), ("*[3]i32", "&arr"),
             ("*volatile i32", "&x")]
    p.add("HEY CHRISTMAS TREE px: *i32 YOU SET US UP &x")
    for k, (t, a) in enumerate(kinds):
        for set_ in (True, False):
            n = "p%d_%s" % (k, "set" if set_ else "null")
            p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (n, t, a if set_ else "@PLAIN ZERO"))
            b = 1 if set_ else 0
            tag = "%s %s" % (t, "set" if set_ else "null")
            p.add("BECAUSE I'M GOING TO SAY PLEASE %s" % n)
            p.add("TALK TO THE HAND \"if %s\"" % tag)
            p.add("BULLSHIT BECAUSE I'M GOING TO SAY PLEASE NOT TO BE %s" % n)
            p.add("TALK TO THE HAND \"else-if %s\"" % tag)
            p.add("YOU HAVE NO RESPECT FOR LOGIC")
            p.out.append(("if " if b else "else-if ") + tag)
            p.add("TALK TO THE HAND \"? %s \", IF IT BLEEDS %s WE CAN KILL IT 1 BULLSHIT 2" % (tag, n))
            p.out.append("? %s %d" % (tag, 1 if b else 2))
            p.add("TALK TO THE HAND \"&& %s \", %s KNOCK KNOCK @NO PROBLEMO, \" || \", @I LIED CONSIDER THAT A DIVORCE %s, \" ! \", NOT TO BE %s" % (tag, n, n, n))
            p.out.append("&& %s %d || %d ! %d" % (tag, b, b, 1 - b))
            p.add("STICK AROUND %s" % n)
            p.add("TALK TO THE HAND \"while %s\"" % tag)
            p.add("GET TO THE CHOPPER %s HERE IS MY INVITATION @PLAIN ZERO" % n)
            p.add("CHILL")
            if b:
                p.out.append("while " + tag)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def truthiness_err_aggregate():
    p = Prog(["Arrays, slices and str are not conditions (E0306) nor logical operands (E0303)",
              "(conv.h \"M4 TRUTHINESS\")."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE a: [2]i32")
    p.add("HEY CHRISTMAS TREE s: []i32 YOU SET US UP a")
    p.add("HEY CHRISTMAS TREE t: str YOU SET US UP \"x\"")
    for n in ("a", "s", "t"):
        ln = p.add("BECAUSE I'M GOING TO SAY PLEASE %s" % n)
        p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
        p.add("YOU HAVE NO RESPECT FOR LOGIC")
        ln = p.add("STICK AROUND %s" % n)
        p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
        p.add("CHILL")
        ln = p.add("TALK TO THE HAND IF IT BLEEDS %s WE CAN KILL IT 1 BULLSHIT 2" % n)
        p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
        ln = p.add("TALK TO THE HAND @NO PROBLEMO KNOCK KNOCK %s" % n)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
        ln = p.add("TALK TO THE HAND %s CONSIDER THAT A DIVORCE @I LIED" % n)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
        ln = p.add("TALK TO THE HAND NOT TO BE %s" % n)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def m4_files():
    rows = parse_ref_rows(include_m5=True)
    if not rows:
        sys.exit("gen_conv_tests: cannot read conv_ref_rows from %s" % CONV_C)
    files = {}
    for idx, (frm, to, c) in enumerate(rows, 1):
        if uses_fixtures(frm, to):
            continue  # M5 rows: m5_files (the table lists them last, so M4 numbers are unchanged)
        mine = ref_cell(frm, to)
        if mine != c:
            sys.exit("gen_conv_tests: conv_ref_rows row %d %s -> %s is '%s' in src/sema/conv.c, the script's"
                     " rules give '%s'" % (idx, frm, to, c, mine))
        if frm not in REF_SOURCES:
            sys.exit("gen_conv_tests: no source program for type %r (row %d): extend REF_SOURCES" % (frm, idx))
        base = "ref_%02d_%s_to_%s" % (idx, slug(frm), slug(to))
        ok = ref_ok(idx, frm, to, c)
        if ok:
            files[base + "_ok.arnoldc"] = ok
        err = ref_err(idx, frm, to, c)
        if err:
            files[base + "_err.arnoldc"] = err
    files["truthiness_ptr.arnoldc"] = truthiness_ptr()
    files["truthiness_err_aggregate.arnoldc"] = truthiness_err_aggregate()
    return {k: v.text() for k, v in files.items()}


# ---- M5: user types (conv.h "M5 USER-TYPE CONVERSIONS") ----------------------
#
# The M5 rows of conv_ref_rows name the fixture types of conv.h "M5 FIXTURES"
# (Mood: u8 {CALM = 0, ANGRY = 10}, Hue {RED, GREEN}, Point / Pair {x, y: i32},
# Bits union {f: f32, u: u32}, opaque Handle) and fn types. Every program
# starts with conv_ref_fixture_source() (FIXTURE_SOURCE below, checked
# against src/sema/conv.c) and is written to tests/lang/m5/conv/ as
#   ref_NN_<from>_to_<to>_ok.arnoldc / _err.arnoldc   (NN: the row number in
#                                 the whole table, as for M4)
# with the same contexts as M4: '=' and 'Z' are implicit (initialiser,
# assignment, argument, return value, cast); 'K' (enum -> integer), 'M'
# (integer / untyped constant -> enum), 'F' (fn -> *void / *const void) and
# 'G' (*void / *const void -> fn) are casts only (implicitly E0302 / E0318);
# '-' is E0302 / E0318 / E0304. The closest failing use of an identity cell
# is the M4 one (assignment to a const object, E0325) plus the operator
# rules of conv.h "M5 OPERATOR TYPING" for that kind (enum arithmetic E0303,
# record comparison E0336, fn ordering E0336); of an untyped constant cast
# to an enum, a constant outside the enum's base type (E0310); every use of
# the opaque Handle by value is E0322. Plus, once:
#   truthiness_fn.arnoldc          fn values in every condition and logical
#                                  operand (null is false)
#   truthiness_err_user.arnoldc    enums, records and unions there (E0306 /
#                                  E0303)
#   operand_user.arnoldc           comparisons between values of one enum,
#                                  == / != between fn values and @PLAIN ZERO
#   operand_err_user.arnoldc       every other operator on enums, fn values,
#                                  records and unions (E0313 / E0303 /
#                                  E0336 / E0327)

FIXTURE_KINDS = {"Mood": "enum", "Hue": "enum", "Point": "rec", "Pair": "rec", "Bits": "rec", "Handle": "opaque"}
M5_KINDS = ("enum", "rec", "opaque", "fn")

FIXTURE_SOURCE = [
    "CRUSH YOUR ENEMIES Mood: u8",
    "    CALM",
    "    ANGRY YOU SET US UP 10",
    "HEAR THE LAMENTATION OF THEIR WOMEN",
    "CRUSH YOUR ENEMIES Hue",
    "    RED",
    "    GREEN",
    "HEAR THE LAMENTATION OF THEIR WOMEN",
    "I'M A CYBERNETIC ORGANISM Point",
    "    HEY CHRISTMAS TREE x: i32",
    "    HEY CHRISTMAS TREE y: i32",
    "LIVING TISSUE OVER A METAL ENDOSKELETON",
    "I'M A CYBERNETIC ORGANISM Pair",
    "    HEY CHRISTMAS TREE x: i32",
    "    HEY CHRISTMAS TREE y: i32",
    "LIVING TISSUE OVER A METAL ENDOSKELETON",
    "WE'RE TWINS Bits",
    "    HEY CHRISTMAS TREE f: f32",
    "    HEY CHRISTMAS TREE u: u32",
    "WE'RE BASICALLY THE SAME",
    "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM Handle",
]


def check_fixture_source():
    """FIXTURE_SOURCE must be conv_ref_fixture_source() of src/sema/conv.c."""
    try:
        with open(CONV_C, encoding="utf-8") as f:
            text = f.read()
    except OSError:
        sys.exit("gen_conv_tests: cannot read %s" % CONV_C)
    m = re.search(r"const char \*conv_ref_fixture_source\(void\) \{\s*return((?:\s*\"(?:[^\"\\]|\\.)*\")+);", text)
    if not m:
        sys.exit("gen_conv_tests: cannot find conv_ref_fixture_source() in %s" % CONV_C)
    src = "".join(re.findall(r"\"((?:[^\"\\]|\\.)*)\"", m.group(1))).replace("\\n", "\n").replace("\\'", "'")
    if src != "".join(l + "\n" for l in FIXTURE_SOURCE):
        sys.exit("gen_conv_tests: conv_ref_fixture_source() in src/sema/conv.c differs from FIXTURE_SOURCE here")


def ref_cell_m5(a, b):
    """conv.h "M5 USER-TYPE CONVERSIONS", recomputed independently (top-level
    kinds; '=' and 'Z' are decided by ref_cell first)."""
    def is_int(t):
        return t[0] == "scalar" and t[1] in INTS

    def is_void_ptr(t):
        return t[0] == "ptr" and t[2] == ("scalar", "void")

    if a[0] == "enum":
        return "K" if is_int(b) else "-"
    if b[0] == "enum":
        return "M" if is_int(a) or a[0] == "uint" else "-"
    if a[0] == "fn":
        return "F" if is_void_ptr(b) else "-"
    if b[0] == "fn":
        return "G" if is_void_ptr(a) else "-"
    return "-"


FN_A = ["LISTEN TO ME VERY CAREFULLY fn_a(v: i32)", "    TALK TO THE HAND \"fn_a \", v", "HASTA LA VISTA, BABY"]
FN_B = ["LISTEN TO ME VERY CAREFULLY fn_b()", "    TALK TO THE HAND \"fn_b\"", "HASTA LA VISTA, BABY"]
FN_C = ["LISTEN TO ME VERY CAREFULLY fn_c(p: Point, b: *Bits) GIVE THESE PEOPLE AIR Point", "    I'LL BE BACK p",
        "HASTA LA VISTA, BABY"]
FN_HELPERS = (("fn_a", FN_A), ("fn_b", FN_B), ("fn_c", FN_C))
VOID_FN_A = "I'M A COP YOU IDIOT(*void, fn_a)"

# from spelling -> (setup lines, source expression, address or fn name or None)
M5_SOURCES = {
    "Mood": (["HEY CHRISTMAS TREE src: Mood YOU SET US UP Mood.ANGRY"], "src", None),
    "Hue": (["HEY CHRISTMAS TREE src: Hue YOU SET US UP Hue.GREEN"], "src", None),
    "u8": (["HEY CHRISTMAS TREE src: u8 YOU SET US UP 10"], "src", None),
    "i64": (["HEY CHRISTMAS TREE src: i64 YOU SET US UP 10"], "src", None),
    "untyped integer constant": ([], "10", None),
    "bool": (["HEY CHRISTMAS TREE src: bool YOU SET US UP @NO PROBLEMO"], "src", None),
    "f64": (["HEY CHRISTMAS TREE src: f64 YOU SET US UP 1.5"], "src", None),
    "@PLAIN ZERO": ([], "@PLAIN ZERO", None),
    "*Mood": (["HEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY", "HEY CHRISTMAS TREE src: *Mood YOU SET US UP &m"],
              "src", "&m"),
    "fn(i32) void": (["HEY CHRISTMAS TREE src: fn(i32) void YOU SET US UP fn_a"], "src", "fn_a"),
    "fn() void": (["HEY CHRISTMAS TREE src: fn() void YOU SET US UP fn_b"], "src", "fn_b"),
    "fn(Point, *Bits) Point": (["HEY CHRISTMAS TREE src: fn(Point, *Bits) Point YOU SET US UP fn_c"], "src", "fn_c"),
    "*void": (["HEY CHRISTMAS TREE src: *void YOU SET US UP " + VOID_FN_A], "src", VOID_FN_A),
    "*const void": (["HEY CHRISTMAS TREE src: *const void YOU SET US UP I'M A COP YOU IDIOT(*const void, fn_a)"], "src",
                    VOID_FN_A),
    "*i32": ([X_DECL, "HEY CHRISTMAS TREE src: *i32 YOU SET US UP &x"], "src", "&x"),
    "usize": ([X_DECL, "HEY CHRISTMAS TREE src: usize YOU SET US UP I'M A COP YOU IDIOT(usize, &x)"], "src", "&x"),
    "Point": (["HEY CHRISTMAS TREE src: Point YOU SET US UP Point{x: 3, y: 4}"], "src", None),
    "Bits": (["HEY CHRISTMAS TREE src: Bits YOU SET US UP Bits{u: 1065353216}"], "src", None),
    "const Point": (["HEY CHRISTMAS TREE src: const Point YOU SET US UP Point{x: 3, y: 4}"], "src", None),
    "*Point": (["HEY CHRISTMAS TREE pt: Point YOU SET US UP Point{x: 3, y: 4}",
                "HEY CHRISTMAS TREE src: *Point YOU SET US UP &pt"], "src", "&pt"),
    "*Handle": ([X_DECL, "HEY CHRISTMAS TREE src: *Handle YOU SET US UP I'M A COP YOU IDIOT(*Handle, &x)"], "src", "&x"),
}

M5_IMPLICIT = IMPLICIT_REF
M5_CAST = CAST_REF + "KMFG"


def m5_observe(frm, to, d):
    """(print arguments, expected text) observing the converted value d."""
    t = strip_top(to)
    tt, _ = parse_ref_type(t)
    _, src, addr = M5_SOURCES[frm]
    zero = frm == "@PLAIN ZERO"
    if tt[0] == "enum":
        # printing an enum prints its integer value (decision (d))
        return d, "0" if zero else "10"
    if tt[0] == "scalar":
        return d, "10" if frm == "Mood" else "1"
    if tt[0] == "fn":
        if zero:
            return "%s == @PLAIN ZERO" % d, "1"
        fn = addr if addr and addr.startswith("fn_") else "fn_a"
        return "%s == %s" % (d, fn), "1"
    if tt[0] == "ptr":
        if zero:
            return "%s == @PLAIN ZERO" % d, "1"
        a = VOID_FN_A if addr and addr.startswith("fn_") else addr
        return "I'M A COP YOU IDIOT(usize, %s) == I'M A COP YOU IDIOT(usize, %s)" % (d, a), "1"
    if tt == ("rec", "Bits"):
        return "%s.u" % d, "0" if zero else "1065353216"
    if tt[0] == "rec":
        return "%s.x, \" \", %s.y" % (d, d), "0 0" if zero else "3 4"
    raise SystemExit("gen_conv_tests: no M5 observation for %s -> %s" % (frm, to))


def m5_prog(idx, frm, to, cell, ok):
    kind = "every context it allows" if ok else "every context it forbids"
    title = ["M5 reference conversion row %d of src/sema/conv.c: %s -> %s, cell '%s' (conv.h" % (idx, frm, to, cell),
             "\"M5 USER-TYPE CONVERSIONS\"): %s. The fixture types come first" % kind,
             "(conv_ref_fixture_source)."]
    p = Prog(title, flags=None if ok else "--error-limit=0")
    p.helpers = []
    for line in FIXTURE_SOURCE:
        p.add(line)
    p.add("")
    p.add("IT'S SHOWTIME")
    for line in M5_SOURCES[frm][0]:
        p.add(line)
    return p


def m5_finish(p):
    p.add("YOU HAVE BEEN TERMINATED")
    for h in p.helpers:
        p.add("")
        for line in h:
            p.add(line)
    text = "".join(p.lines)
    for name, h in FN_HELPERS:
        if re.search(r"\b%s\b" % name, text):
            p.add("")
            for line in h:
                p.add(line)


def m5_ok(idx, frm, to, cell):
    _, src, _ = M5_SOURCES[frm]
    t = strip_top(to)
    implicit_ok = cell in M5_IMPLICIT
    if not implicit_ok and cell not in M5_CAST:
        return None
    p = m5_prog(idx, frm, to, cell, True)
    if implicit_ok:
        p.add("HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        args, want = m5_observe(frm, to, "d_init")
        p.add("TALK TO THE HAND \"init \", %s" % args)
        p.out.append("init " + want)
        if cell == "=" and t == "fn(i32) void":
            p.add("DO IT NOW d_init(7)")
            p.out.append("fn_a 7")
        if not is_const_top(to):
            p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
            p.add("GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
            args, want = m5_observe(frm, to, "d_assign")
            p.add("TALK TO THE HAND \"assign \", %s" % args)
            p.out.append("assign " + want)
        p.add("HEY CHRISTMAS TREE d_arg: %s YOU SET US UP pass(%s)" % (t, src))
        args, want = m5_observe(frm, to, "d_arg")
        p.add("TALK TO THE HAND \"argument \", %s" % args)
        p.out.append("argument " + want)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY pass(v: %s) GIVE THESE PEOPLE AIR %s" % (to, t),
                          "    I'LL BE BACK v", "HASTA LA VISTA, BABY"])
        if M5_SOURCES[frm][0] == []:
            p.add("HEY CHRISTMAS TREE d_ret: %s YOU SET US UP give()" % t)
            args, want = m5_observe(frm, to, "d_ret")
            p.add("TALK TO THE HAND \"return \", %s" % args)
            p.out.append("return " + want)
            p.helpers.append(["LISTEN TO ME VERY CAREFULLY give() GIVE THESE PEOPLE AIR %s" % t,
                              "    I'LL BE BACK %s" % src, "HASTA LA VISTA, BABY"])
    if cell in M5_CAST:
        p.add("HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (t, t, src))
        args, want = m5_observe(frm, to, "d_cast")
        p.add("TALK TO THE HAND \"cast \", %s" % args)
        p.out.append("cast " + want)
        if cell == "G":
            # the round trip calls the original function
            p.add("DO IT NOW d_cast(5)")
            p.out.append("fn_a 5")
    m5_finish(p)
    return p


def m5_err(idx, frm, to, cell):
    _, src, addr = M5_SOURCES[frm]
    t = strip_top(to)
    tt, _ = parse_ref_type(t)
    ft, _ = parse_ref_type(strip_top(frm))
    p = m5_prog(idx, frm, to, cell, False)

    def expect(code, line):
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR %s @%d" % (code, ln))

    if tt[0] == "opaque":
        # an opaque record has no values: the declaration is E0322 (one
        # cause, one error: the initialiser is not checked again)
        expect("E0322", "HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        m5_finish(p)
        return p
    if cell not in M5_IMPLICIT:
        expect("E0302", "HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        if not is_const_top(to):
            p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
            expect("E0302", "GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
        expect("E0318", "DO IT NOW take(%s)" % src)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY take(v: %s)" % to, "HASTA LA VISTA, BABY"])
    if cell not in M5_CAST:
        expect("E0304", "HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (t, t, src))
    if cell == "=":
        p.add("HEY CHRISTMAS TREE d_const: const %s YOU SET US UP %s" % (t, src))
        expect("E0325", "GET TO THE CHOPPER d_const HERE IS MY INVITATION %s" % src)
        if ft[0] == "enum":
            expect("E0303", "TALK TO THE HAND %s GET UP 1" % src)
        elif ft[0] == "rec":
            expect("E0336", "TALK TO THE HAND %s == %s" % (src, src))
        elif ft[0] == "fn":
            expect("E0336", "TALK TO THE HAND %s YOU HIT LIKE A VEGETARIAN %s" % (src, src))
    elif cell == "M" and frm == "untyped integer constant":
        # materialised at the base type (u8) first: must fit (E0310)
        expect("E0310", "HEY CHRISTMAS TREE d_big: %s YOU SET US UP I'M A COP YOU IDIOT(%s, 300)" % (t, t))
    elif cell == "Q":
        p.add("HEY CHRISTMAS TREE d_q: %s YOU SET US UP %s" % (to, src))
        expect("E0302", "HEY CHRISTMAS TREE d_back: %s YOU SET US UP d_q" % strip_top(frm))
    elif cell == "V":
        p.add("HEY CHRISTMAS TREE d_v: %s YOU SET US UP %s" % (to, src))
        expect("E0327", "TALK TO THE HAND *d_v")
    elif cell == "O":
        expect("E0303", "TALK TO THE HAND %s GET UP 1" % src)
    elif cell == "Z":
        expect("E0332", "HEY CHRISTMAS TREE d_untyped YOU SET US UP %s" % src)
    if not p.expects:
        return None
    m5_finish(p)
    return p


def m5_fixture_prog(title, flags=None):
    p = Prog(title, flags=flags)
    for line in FIXTURE_SOURCE:
        p.add(line)
    p.add("")
    p.add("IT'S SHOWTIME")
    return p


def truthiness_fn():
    p = m5_fixture_prog(["Function values are conditions and logical operands with C truthiness (conv.h",
                         "\"M5 TRUTHINESS\"): the null function is false. Every fn kind, in if / else-if /",
                         "while / ternary conditions and as operands of KNOCK KNOCK, CONSIDER THAT A DIVORCE,",
                         "NOT TO BE."])
    kinds = [("fn(i32) void", "fn_a"), ("fn() void", "fn_b"), ("fn(Point, *Bits) Point", "fn_c")]
    for k, (t, f) in enumerate(kinds):
        for set_ in (True, False):
            n = "f%d_%s" % (k, "set" if set_ else "null")
            p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (n, t, f if set_ else "@PLAIN ZERO"))
            b = 1 if set_ else 0
            tag = "%s %s" % (t, "set" if set_ else "null")
            p.add("BECAUSE I'M GOING TO SAY PLEASE %s" % n)
            p.add("TALK TO THE HAND \"if %s\"" % tag)
            p.add("BULLSHIT BECAUSE I'M GOING TO SAY PLEASE NOT TO BE %s" % n)
            p.add("TALK TO THE HAND \"else-if %s\"" % tag)
            p.add("YOU HAVE NO RESPECT FOR LOGIC")
            p.out.append(("if " if b else "else-if ") + tag)
            p.add("TALK TO THE HAND \"? %s \", IF IT BLEEDS %s WE CAN KILL IT 1 BULLSHIT 2" % (tag, n))
            p.out.append("? %s %d" % (tag, 1 if b else 2))
            p.add("TALK TO THE HAND \"&& %s \", %s KNOCK KNOCK @NO PROBLEMO, \" || \", @I LIED CONSIDER THAT A DIVORCE %s, \" ! \", NOT TO BE %s" % (tag, n, n, n))
            p.out.append("&& %s %d || %d ! %d" % (tag, b, b, 1 - b))
            p.add("STICK AROUND %s" % n)
            p.add("TALK TO THE HAND \"while %s\"" % tag)
            p.add("GET TO THE CHOPPER %s HERE IS MY INVITATION @PLAIN ZERO" % n)
            p.add("CHILL")
            if b:
                p.out.append("while " + tag)
    p.add("YOU HAVE BEEN TERMINATED")
    for _, h in FN_HELPERS:
        p.add("")
        for line in h:
            p.add(line)
    return p


def truthiness_err_user():
    p = m5_fixture_prog(["Enums, records and unions are not conditions (E0306) nor logical operands (E0303)",
                         "(conv.h \"M5 TRUTHINESS\": compare an enum with a member instead)."], flags="--error-limit=0")
    p.add("HEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY")
    p.add("HEY CHRISTMAS TREE pt: Point YOU SET US UP Point{x: 1, y: 2}")
    p.add("HEY CHRISTMAS TREE b: Bits YOU SET US UP Bits{u: 1}")
    for n in ("m", "pt", "b"):
        ln = p.add("BECAUSE I'M GOING TO SAY PLEASE %s" % n)
        p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
        p.add("YOU HAVE NO RESPECT FOR LOGIC")
        ln = p.add("STICK AROUND %s" % n)
        p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
        p.add("CHILL")
        ln = p.add("TALK TO THE HAND IF IT BLEEDS %s WE CAN KILL IT 1 BULLSHIT 2" % n)
        p.expects.append("// EXPECT-ERROR E0306 @%d" % ln)
        ln = p.add("TALK TO THE HAND @NO PROBLEMO KNOCK KNOCK %s" % n)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
        ln = p.add("TALK TO THE HAND %s CONSIDER THAT A DIVORCE @I LIED" % n)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
        ln = p.add("TALK TO THE HAND NOT TO BE %s" % n)
        p.expects.append("// EXPECT-ERROR E0303 @%d" % ln)
    p.add("YOU HAVE BEEN TERMINATED")
    return p


CMP_OPS = [("==", "YOU ARE NOT YOU YOU ARE ME"), ("!=", "IT'S NOT A TUMOR"), ("<", "YOU HIT LIKE A VEGETARIAN"),
           ("<=", "I'M AN OBSOLETE DESIGN"), (">", "LET OFF SOME STEAM BENNET"), (">=", "I'M OLD NOT OBSOLETE")]


def operand_user():
    p = m5_fixture_prog(["Operators on user types (conv.h \"M5 OPERATOR TYPING\"): every comparison between two",
                         "values of ONE enum (ordered by the base values), == / != between two fn values of one",
                         "fn type and between a fn value and @PLAIN ZERO (either side)."])
    p.add("HEY CHRISTMAS TREE calm: Mood YOU SET US UP Mood.CALM")
    p.add("HEY CHRISTMAS TREE angry: Mood YOU SET US UP Mood.ANGRY")
    pairs = [("calm", "angry", 0, 10), ("angry", "calm", 10, 0), ("angry", "Mood.ANGRY", 10, 10)]
    for sym, phrase in CMP_OPS:
        for a, b, va, vb in pairs:
            r = {"==": va == vb, "!=": va != vb, "<": va < vb, "<=": va <= vb, ">": va > vb, ">=": va >= vb}[sym]
            p.add("TALK TO THE HAND \"%s %s %s \", %s %s %s, \" \", %s %s %s" % (a, sym, b, a, phrase, b, a, sym, b))
            p.out.append("%s %s %s %d %d" % (a, sym, b, int(r), int(r)))
    p.add("HEY CHRISTMAS TREE h: Hue YOU SET US UP Hue.GREEN")
    p.add("TALK TO THE HAND \"hue \", h > Hue.RED, \" \", h == Hue.GREEN")
    p.out.append("hue 1 1")
    p.add("HEY CHRISTMAS TREE fa: fn(i32) void YOU SET US UP fn_a")
    p.add("HEY CHRISTMAS TREE fz: fn(i32) void")
    p.add("HEY CHRISTMAS TREE fo: fn(i32) void YOU SET US UP fn_o")
    for a, b, r in (("fa", "fn_a", 1), ("fa", "fo", 0), ("fz", "@PLAIN ZERO", 1), ("@PLAIN ZERO", "fa", 0),
                    ("fa", "fa", 1), ("fn_a", "fn_o", 0)):
        p.add("TALK TO THE HAND \"%s == %s \", %s == %s, \" \", %s YOU ARE NOT YOU YOU ARE ME %s, \" != \", %s != %s, \" \", %s IT'S NOT A TUMOR %s"
              % (a, b, a, b, a, b, a, b, a, b))
        p.out.append("%s == %s %d %d != %d %d" % (a, b, r, r, 1 - r, 1 - r))
    p.add("YOU HAVE BEEN TERMINATED")
    p.add("")
    for line in FN_A:
        p.add(line)
    p.add("")
    p.add("LISTEN TO ME VERY CAREFULLY fn_o(v: i32)")
    p.add("    TALK TO THE HAND \"fn_o \", v")
    p.add("HASTA LA VISTA, BABY")
    return p


def operand_err_user():
    p = m5_fixture_prog(["Operators that user types do not have (conv.h \"M5 OPERATOR TYPING\"): an enum next to",
                         "an integer, an untyped constant or another enum (E0313); arithmetic, bitwise and",
                         "logical operators on enums (E0303); ordering fn values (E0336), arithmetic on them",
                         "(E0303) and dereferencing them (E0327); comparing records and unions (E0336) and",
                         "arithmetic on them (E0303)."], flags="--error-limit=0")
    p.add("HEY CHRISTMAS TREE m: Mood YOU SET US UP Mood.ANGRY")
    p.add("HEY CHRISTMAS TREE h: Hue YOU SET US UP Hue.GREEN")
    p.add("HEY CHRISTMAS TREE u: u8 YOU SET US UP 10")
    p.add("HEY CHRISTMAS TREE f: fn(i32) void YOU SET US UP fn_a")
    p.add("HEY CHRISTMAS TREE g: fn(i64) void")
    p.add("HEY CHRISTMAS TREE pt: Point YOU SET US UP Point{x: 1, y: 2}")
    p.add("HEY CHRISTMAS TREE pr: Pair YOU SET US UP Pair{x: 1, y: 2}")
    p.add("HEY CHRISTMAS TREE b: Bits YOU SET US UP Bits{u: 1}")
    cases = [("E0313", "m == u"), ("E0313", "m == 10"), ("E0313", "10 YOU HIT LIKE A VEGETARIAN m"), ("E0313", "m == h"),
             ("E0313", "Mood.CALM != Hue.RED"),
             ("E0303", "m GET UP 1"), ("E0303", "m YOU'RE FIRED m"), ("E0303", "m THEY WERE ALL BAD m"),
             ("E0303", "m WHAT A HOTHEAD 1"), ("E0303", "GET DOWN m"), ("E0303", "TONIGHT HELL FREEZES OVER m"),
             ("E0303", "m KNOCK KNOCK @NO PROBLEMO"),
             ("E0336", "f < f"), ("E0336", "f I'M OLD NOT OBSOLETE fn_a"), ("E0303", "f GET UP 1"),
             ("E0303", "f GET DOWN f"), ("E0327", "*f"), ("E0313", "f == g"), ("E0313", "f == fn_b"),
             ("E0336", "pt == pt"), ("E0336", "pt != pt"), ("E0336", "pt < pt"), ("E0336", "b == b"),
             ("E0336", "pt == pr"), ("E0303", "pt GET UP pt"), ("E0303", "TONIGHT HELL FREEZES OVER b")]
    for code, e in cases:
        ln = p.add("TALK TO THE HAND %s" % e)
        p.expects.append("// EXPECT-ERROR %s @%d" % (code, ln))
    p.add("YOU HAVE BEEN TERMINATED")
    for _, h in FN_HELPERS[:2]:
        p.add("")
        for line in h:
            p.add(line)
    return p


def m5_files():
    check_fixture_source()
    rows = parse_ref_rows(include_m5=True)
    files = {}
    seen = 0
    for idx, (frm, to, c) in enumerate(rows, 1):
        if not uses_fixtures(frm, to):
            continue
        seen += 1
        mine = ref_cell(frm, to)
        if mine != c:
            sys.exit("gen_conv_tests: conv_ref_rows row %d %s -> %s is '%s' in src/sema/conv.c, the script's"
                     " rules give '%s'" % (idx, frm, to, c, mine))
        if frm not in M5_SOURCES:
            sys.exit("gen_conv_tests: no M5 source program for type %r (row %d): extend M5_SOURCES" % (frm, idx))
        base = "ref_%02d_%s_to_%s" % (idx, slug(frm), slug(to))
        ok = m5_ok(idx, frm, to, c)
        if ok:
            files[base + "_ok.arnoldc"] = ok
        err = m5_err(idx, frm, to, c)
        if err:
            files[base + "_err.arnoldc"] = err
    if not seen:
        sys.exit("gen_conv_tests: no M5 rows in conv_ref_rows of %s" % CONV_C)
    files["truthiness_fn.arnoldc"] = truthiness_fn()
    files["truthiness_err_user.arnoldc"] = truthiness_err_user()
    files["operand_user.arnoldc"] = operand_user()
    files["operand_err_user.arnoldc"] = operand_err_user()
    return {k: v.text() for k, v in files.items()}



# ---- M6: the C interop types (conv.h "M6 C INTEROP CONVERSIONS") ---------------
#
# tests/lang/m6/conv/ from conv_c_rows of src/sema/conv.c (conv_c_rules: the
# same `{"from", "to", 'c'},` line format, a separate table). Every row's
# cell is first recomputed by c_cell() below from an independent model of
# decision (f) of the M6 brief: all supported targets are LP64 (macOS arm64,
# Linux arm64, Linux x86-64, macOS x86-64), so a c_* type has one width
# everywhere; c_char is 8 bits, SIGNED on some targets and UNSIGNED on others
# (Linux arm64); an integer conversion is implicit ('W') only when the
# source's range is inside the target's on EVERY target (isize / usize count
# as 64-bit here), and c_char converts implicitly to and from nothing but an
# untyped constant or char literal in 0..127. Then, per row NN:
#   c_NN_<from>_to_<to>_ok.arnoldc   every context the cell allows, printing
#                                    the converted value: initialiser,
#                                    assignment and argument for the
#                                    implicit cells ('=' 'W' 'B' 'P' 'Q' 'V'
#                                    'O'), plus the cast for every cell but
#                                    '-' (casts between any integer types,
#                                    c_* included, always work)
#   c_NN_<from>_to_<to>_err.arnoldc  every context the cell forbids (E0302
#                                    as an initialiser and an assignment,
#                                    E0318 as an argument, E0304 for a '-'
#                                    cast), and for the implicit cells the
#                                    closest failing use: an untyped
#                                    constant just outside the target
#                                    (E0310; for c_char that is 128), the
#                                    reverse direction when it is not
#                                    implicit (E0302), a write through a
#                                    *const c_char (E0325), a dereference of
#                                    *const void (E0327), arithmetic on a
#                                    *void (E0303)
# Values are chosen so that the expected output is the same on every target:
# a conversion INTO c_char only ever sees values whose low byte is 0..127.
# Plus, once:
#   operand_c.arnoldc       a == b and a + b for every pair of a c_* type and
#                           an integer type (fixed-width or c_*) that has a
#                           common type (the mixing rule: the other type when
#                           the c_* operand converts to it losslessly, else
#                           the c_* type when the other converts to it)
#   operand_err_c.arnoldc   a == b for every such pair without one: E0315
#                           (mixed signedness) or E0313 (c_char with any
#                           other type, whatever the host's c_char)
#   char_constants_c.arnoldc / char_constants_err_c.arnoldc
#                           untyped constants and char literals into c_char
#                           (0..127 only, E0310 otherwise)

OUT_DIR_M6 = os.path.join(REPO, "tests", "lang", "m6", "conv")

# name -> (bits, signed); c_char: None (target-defined)
C_INTS = {
    "c_char": (8, None), "c_schar": (8, True), "c_uchar": (8, False), "c_short": (16, True),
    "c_ushort": (16, False), "c_int": (32, True), "c_uint": (32, False), "c_long": (64, True),
    "c_ulong": (64, False), "c_longlong": (64, True), "c_ulonglong": (64, False), "c_size": (64, False),
    "c_ssize": (64, True), "c_ptrdiff": (64, True),
}
FIXED_INTS = {"i8": (8, True), "i16": (16, True), "i32": (32, True), "i64": (64, True), "isize": (64, True),
              "u8": (8, False), "u16": (16, False), "u32": (32, False), "u64": (64, False), "usize": (64, False)}
ALL_INTS6 = dict(FIXED_INTS)
ALL_INTS6.update(C_INTS)
C_INT_ORDER = list(C_INTS)
ALL_INT_ORDER = ["i8", "i16", "i32", "i64", "isize", "u8", "u16", "u32", "u64", "usize"] + C_INT_ORDER


def c_ranges(t):
    """The ranges of integer type t on every supported target."""
    bits, sgn = ALL_INTS6[t]
    out = []
    for s in ((True, False) if sgn is None else (sgn,)):
        out.append((-(1 << (bits - 1)), (1 << (bits - 1)) - 1) if s else (0, (1 << bits) - 1))
    return out


def c_lossless(a, b):
    """Is a -> b lossless on every supported target (decision (f))?"""
    if a == "c_char" or b == "c_char":
        return False
    return all(lo_b <= lo_a and hi_a <= hi_b for (lo_a, hi_a) in c_ranges(a) for (lo_b, hi_b) in c_ranges(b))


def c_int_cell(a, b):
    if a == b:
        return "="
    if a == "bool":
        return "c" if b == "c_char" else "B"
    if b == "bool":
        return "T"
    if a in FLOATS:
        return "S"
    if b in FLOATS:
        return "I"
    return "W" if c_lossless(a, b) else "c"


C_PTR_PAT = re.compile(r"^\*(const )?(\w+)$")


def c_cell(frm, to):
    """The independent model of a conv_c_rows cell."""
    if frm == "string literal":
        m = C_PTR_PAT.match(to)
        return "P" if m and m.group(1) and m.group(2) in ("c_char", "u8") else "-"
    fp, tp = C_PTR_PAT.match(frm), C_PTR_PAT.match(to)
    if fp and tp:
        if fp.group(2) == tp.group(2):
            if fp.group(1) == tp.group(1):
                return "="
            return "Q" if tp.group(1) else "X"
        if tp.group(2) == "void" and (tp.group(1) or not fp.group(1)):
            return "V"
        if fp.group(2) == "void" and (tp.group(1) or not fp.group(1)):
            return "O"
        return "X"
    if fp and to in ("usize", "isize"):
        return "Y"
    if fp or tp:
        return "-"
    return c_int_cell(frm, to)


def parse_conv_c_rows():
    try:
        with open(CONV_C, encoding="utf-8") as f:
            lines = f.read().split("\n")
    except OSError:
        return None
    rows, inside = [], False
    for line in lines:
        if "conv_c_rows[] = {" in line:
            inside = True
            continue
        if inside and line.strip() == "};":
            break
        if inside:
            m = REF_ROW_RE.match(line)
            if m:
                rows.append((m.group(1), m.group(2), m.group(3)))
    return rows


def c_conv(v, t):
    """C conversion of v to integer type t (c_char: only values whose result
    is the same for either signedness are ever converted, see c_values)."""
    if t == "bool":
        return 1 if v != 0 else 0
    bits, sgn = ALL_INTS6[t]
    v &= (1 << bits) - 1
    if sgn and v >= 1 << (bits - 1):
        v -= 1 << bits
    return v


def c_values(frm, to):
    """Source values of integer type frm for a conversion to `to`."""
    if frm == "bool":
        return [1, 0]
    if frm in FLOATS:
        return None
    lo_hi = c_ranges(frm)
    lo_, hi_ = max(r[0] for r in lo_hi), min(r[1] for r in lo_hi)
    vs = [lo_, hi_, 0, 1, 100]
    if lo_ < 0:
        vs.append(-1)
    vs.append(c_conv(0x5A5A5A5A5A5A5A5A, frm) if frm != "c_char" else 90)
    out = []
    for v in vs:
        if not (lo_ <= v <= hi_):
            continue
        if to == "c_char" and (v & 0xFF) > 127:
            continue  # host-dependent result
        if v not in out:
            out.append(v)
    return out


def c_lit(t, v):
    if t == "bool":
        return "@NO PROBLEMO" if v else "@I LIED"
    if t == "c_char":
        return str(v)  # 0..127 only
    return str(v)


C_FLOAT_VALUES = {"f64": [("2.75", 2.75), ("-3.5", -3.5), ("100.0", 100.0)],
                  "f32": [("2.75", 2.75), ("-3.5", -3.5), ("100.0", 100.0)]}


CBUF = "HEY CHRISTMAS TREE buf: [4]c_char YOU SET US UP {104, 105, 33, 0}"
C_REF_SOURCES = {
    "*c_char": ([CBUF, "HEY CHRISTMAS TREE src: *c_char YOU SET US UP &buf[0]"], "src", "&buf[0]"),
    "*const c_char": ([CBUF, "HEY CHRISTMAS TREE src: *const c_char YOU SET US UP &buf[0]"], "src", "&buf[0]"),
    "*u8": (["HEY CHRISTMAS TREE ubuf: [4]u8 YOU SET US UP {104, 105, 33, 0}",
             "HEY CHRISTMAS TREE src: *u8 YOU SET US UP &ubuf[0]"], "src", "&ubuf[0]"),
    "*void": ([CBUF, "HEY CHRISTMAS TREE src: *void YOU SET US UP &buf[0]"], "src", "&buf[0]"),
    "*c_long": (["HEY CHRISTMAS TREE x: c_long YOU SET US UP 7", "HEY CHRISTMAS TREE src: *c_long YOU SET US UP &x"],
                "src", "&x"),
    "*i64": (["HEY CHRISTMAS TREE x: i64 YOU SET US UP 7", "HEY CHRISTMAS TREE src: *i64 YOU SET US UP &x"],
             "src", "&x"),
    "*c_int": (["HEY CHRISTMAS TREE x: c_int YOU SET US UP 7", "HEY CHRISTMAS TREE src: *c_int YOU SET US UP &x"],
               "src", "&x"),
    "*c_size": (["HEY CHRISTMAS TREE x: c_size YOU SET US UP 7", "HEY CHRISTMAS TREE src: *c_size YOU SET US UP &x"],
                "src", "&x"),
    "string literal": ([], "\"hi!\"", None),
}
C_IMPLICIT = "=WBPQVO"
C_CASTABLE = "=WBcTISPQVOXY"


def c_prog(idx, frm, to, cell, ok):
    kind = "every context it allows" if ok else "every context it forbids"
    title = ["M6 C interop conversion row %d of src/sema/conv.c (conv_c_rows): %s -> %s, cell '%s'" % (idx, frm, to, cell),
             "(conv.h \"M6 C INTEROP CONVERSIONS\"): %s." % kind]
    p = Prog(title, flags=None if ok else "--error-limit=0")
    p.helpers = []
    p.add("IT'S SHOWTIME")
    return p


def c_scalar_ok(p, frm, to, cell):
    implicit = cell in C_IMPLICIT
    to_print = to
    if frm in FLOATS:
        vals = C_FLOAT_VALUES[frm]
    else:
        vals = [(c_lit(frm, v), v) for v in c_values(frm, to)]
    for i, (text, v) in enumerate(vals):
        src = "s%d" % i
        p.add("HEY CHRISTMAS TREE %s: %s YOU SET US UP %s" % (src, frm, text))
        if to in FLOATS:
            want = fmt_float(i2f(v, to), to)
        elif frm in FLOATS:
            # saturating float -> integer ('S'); the values are in range or
            # below an unsigned type's 0
            lo_ = max(r[0] for r in c_ranges(to))
            want = str(max(lo_, int(v)))
        else:
            want = str(c_conv(v, to))
        if implicit:
            if i == 0:
                p.add("HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
                p.add("TALK TO THE HAND \"init \", d_init")
                p.out.append("init " + want)
                p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
            p.add("GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
            p.add("TALK TO THE HAND \"assign \", d_assign")
            p.out.append("assign " + want)
            p.add("TALK TO THE HAND \"argument \", pass(%s)" % src)
            p.out.append("argument " + want)
        p.add("TALK TO THE HAND \"cast \", I'M A COP YOU IDIOT(%s, %s)" % (to, src))
        p.out.append("cast " + want)
    if implicit:
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY pass(v: %s) GIVE THESE PEOPLE AIR %s" % (to, to),
                          "    I'LL BE BACK v", "HASTA LA VISTA, BABY"])
    del to_print


def c_ref_observe(frm, to, d):
    _, _, addr = C_REF_SOURCES[frm]
    if frm == "string literal":
        return "%s[0], \" \", %s[2], \" \", %s[3]" % (d, d, d), "104 33 0"
    if to in ("usize", "isize"):
        return "%s == I'M A COP YOU IDIOT(%s, %s)" % (d, to, addr), "1"
    return "I'M A COP YOU IDIOT(usize, %s) == I'M A COP YOU IDIOT(usize, %s)" % (d, addr), "1"


def c_ref_ok(p, frm, to, cell):
    setup, src, _ = C_REF_SOURCES[frm]
    for line in setup:
        p.add(line)
    if cell in C_IMPLICIT:
        p.add("HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        a, w = c_ref_observe(frm, to, "d_init")
        p.add("TALK TO THE HAND \"init \", %s" % a)
        p.out.append("init " + w)
        p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
        p.add("GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
        a, w = c_ref_observe(frm, to, "d_assign")
        p.add("TALK TO THE HAND \"assign \", %s" % a)
        p.out.append("assign " + w)
        p.add("HEY CHRISTMAS TREE d_arg: %s YOU SET US UP pass(%s)" % (to, src))
        a, w = c_ref_observe(frm, to, "d_arg")
        p.add("TALK TO THE HAND \"argument \", %s" % a)
        p.out.append("argument " + w)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY pass(v: %s) GIVE THESE PEOPLE AIR %s" % (to, to),
                          "    I'LL BE BACK v", "HASTA LA VISTA, BABY"])
    if frm != "string literal":
        p.add("HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (to, to, src))
        a, w = c_ref_observe(frm, to, "d_cast")
        p.add("TALK TO THE HAND \"cast \", %s" % a)
        p.out.append("cast " + w)


def is_c_ptr(t):
    return t in C_REF_SOURCES or t.startswith("*")


def c_row_ok(idx, frm, to, cell):
    if cell == "-":
        return None
    p = c_prog(idx, frm, to, cell, True)
    if is_c_ptr(frm) or is_c_ptr(to):
        c_ref_ok(p, frm, to, cell)
    else:
        c_scalar_ok(p, frm, to, cell)
    p.add("YOU HAVE BEEN TERMINATED")
    for h in p.helpers:
        p.add("")
        for line in h:
            p.add(line)
    p.lines.append("// EXPECT-NO-OTHER-WARNINGS\n")
    return p


def c_row_err(idx, frm, to, cell):
    p = c_prog(idx, frm, to, cell, False)

    def expect(code, line):
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR %s @%d" % (code, ln))

    if is_c_ptr(frm) or is_c_ptr(to):
        setup, src, _ = C_REF_SOURCES[frm] if frm in C_REF_SOURCES else ([], None, None)
        if src is None:  # an integer source into a pointer type
            setup, src = ["HEY CHRISTMAS TREE src: %s YOU SET US UP 7" % frm], "src"
    elif frm in FLOATS:
        setup, src = ["HEY CHRISTMAS TREE src: %s YOU SET US UP 2.75" % frm], "src"
    else:
        setup, src = ["HEY CHRISTMAS TREE src: %s YOU SET US UP %s" % (frm, c_lit(frm, c_values(frm, to)[0]))], "src"
    for line in setup:
        p.add(line)
    if cell not in C_IMPLICIT:
        expect("E0302", "HEY CHRISTMAS TREE d_init: %s YOU SET US UP %s" % (to, src))
        p.add("HEY CHRISTMAS TREE d_assign: %s" % to)
        expect("E0302", "GET TO THE CHOPPER d_assign HERE IS MY INVITATION %s" % src)
        expect("E0318", "DO IT NOW take(%s)" % src)
        p.helpers.append(["LISTEN TO ME VERY CAREFULLY take(v: %s)" % to, "HASTA LA VISTA, BABY"])
        if cell not in C_CASTABLE:
            expect("E0304", "HEY CHRISTMAS TREE d_cast: %s YOU SET US UP I'M A COP YOU IDIOT(%s, %s)" % (to, to, src))
    elif cell in "=WB":
        rev = c_cell(to, frm) if frm != "bool" else "T"
        if to == "c_char":
            expect("E0310", "HEY CHRISTMAS TREE d_big: c_char YOU SET US UP 128")
        elif to in ALL_INTS6:
            hi_ = min(r[1] for r in c_ranges(to))
            # just past the top (a 64-bit unsigned maximum is the largest
            # literal there is: then just below the bottom)
            expect("E0310", "HEY CHRISTMAS TREE d_big: %s YOU SET US UP %d" % (to, hi_ + 1 if hi_ < (1 << 64) - 1 else -1))
        if rev not in C_IMPLICIT:
            p.add("HEY CHRISTMAS TREE d_ok: %s YOU SET US UP %s" % (to, src))
            expect("E0302", "HEY CHRISTMAS TREE d_back: %s YOU SET US UP d_ok" % frm)
        if frm != to and frm in ALL_INTS6 and to in ALL_INTS6:
            # the row's two types are still distinct (decision (f)): a
            # pointer to one never converts to a pointer to the other, even
            # when the values convert both ways
            expect("E0302", "HEY CHRISTMAS TREE d_ptr: *%s YOU SET US UP SARAH CONNOR %s" % (to, src))
    elif cell == "P":
        p.add("HEY CHRISTMAS TREE d_ro: %s YOU SET US UP %s" % (to, src))
        expect("E0325", "GET TO THE CHOPPER d_ro[0] HERE IS MY INVITATION 1")
    elif cell == "Q":
        p.add("HEY CHRISTMAS TREE d_q: %s YOU SET US UP %s" % (to, src))
        expect("E0302", "HEY CHRISTMAS TREE d_back: %s YOU SET US UP d_q" % frm)
    elif cell == "V":
        p.add("HEY CHRISTMAS TREE d_v: %s YOU SET US UP %s" % (to, src))
        expect("E0327", "TALK TO THE HAND *d_v")
    elif cell == "O":
        expect("E0303", "TALK TO THE HAND %s GET UP 1" % src)
    if not p.expects:
        return None
    p.add("YOU HAVE BEEN TERMINATED")
    for h in p.helpers:
        p.add("")
        for line in h:
            p.add(line)
    return p


def c_slug(t):
    return slug(t).replace(" ", "_")


def c_common(a, b):
    """The mixing rule (conv.h "M6"): the common type of integer types a, b
    (at least one c_*), or (None, code)."""
    if a == b:
        return a, None
    if a == "c_char" or b == "c_char":
        return None, "E0313"
    if c_lossless(a, b):
        return b, None
    if c_lossless(b, a):
        return a, None
    sa, sb = ALL_INTS6[a][1], ALL_INTS6[b][1]
    return None, ("E0315" if sa != sb else "E0313")


def operand_c():
    p = Prog(["M6 operators mixing a c_* type with another integer type (conv.h \"M6\" COMMON TYPE):",
              "every pair WITH a common type: == and + (both operands hold 7)."])
    p.add("IT'S SHOWTIME")
    for t in ALL_INT_ORDER:
        p.add("HEY CHRISTMAS TREE v_%s: %s YOU SET US UP 7" % (t, t))
    for a in C_INT_ORDER:
        for b in ALL_INT_ORDER:
            ct, err = c_common(a, b)
            if ct is None:
                continue
            p.add("TALK TO THE HAND \"%s %s \", v_%s == v_%s, \" \", v_%s + v_%s" % (a, b, a, b, a, b))
            p.out.append("%s %s 1 14" % (a, b))
    p.add("YOU HAVE BEEN TERMINATED")
    p.lines.append("// EXPECT-NO-OTHER-WARNINGS\n")
    return p


def operand_err_c():
    p = Prog(["M6 operators mixing a c_* type with another integer type that have NO common type:",
              "E0315 (signed and unsigned) or E0313 (c_char with anything else)."], flags="--error-limit=0")
    p.add("IT'S SHOWTIME")
    for t in ALL_INT_ORDER:
        p.add("HEY CHRISTMAS TREE v_%s: %s YOU SET US UP 7" % (t, t))
    for a in C_INT_ORDER:
        for b in ALL_INT_ORDER:
            ct, err = c_common(a, b)
            if ct is not None:
                continue
            ln = p.add("TALK TO THE HAND v_%s == v_%s" % (a, b))
            p.expects.append("// EXPECT-ERROR %s @%d" % (err, ln))
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def char_constants_c():
    p = Prog(["M6 c_char from untyped constants and char literals in 0..127 (the range that means the same",
              "on every target, whatever the signedness of the host's char)."])
    p.add("IT'S SHOWTIME")
    p.add("HEY CHRISTMAS TREE a: c_char YOU SET US UP 0")
    p.add("HEY CHRISTMAS TREE b: c_char YOU SET US UP 127")
    p.add("HEY CHRISTMAS TREE c: c_char YOU SET US UP 'A'")
    p.add("HEY CHRISTMAS TREE d: c_char")
    p.add("GET TO THE CHOPPER d HERE IS MY INVITATION 'z'")
    p.add("TALK TO THE HAND a, \" \", b, \" \", c, \" \", d, \" \", echo('0'), \" \", echo(64 + 1)")
    p.out.append("0 127 65 122 48 65")
    p.add("TALK TO THE HAND c == 'A', \" \", c + 1, \" \", I'M A COP YOU IDIOT(i32, c) * 2")
    p.out.append("1 66 130")
    p.add("YOU HAVE BEEN TERMINATED")
    p.add("")
    p.add("LISTEN TO ME VERY CAREFULLY echo(ch: c_char) GIVE THESE PEOPLE AIR c_char")
    p.add("    I'LL BE BACK ch")
    p.add("HASTA LA VISTA, BABY")
    p.lines.append("// EXPECT-NO-OTHER-WARNINGS\n")
    return p


def char_constants_err_c():
    p = Prog(["M6 c_char: untyped constants and char literals outside 0..127 are E0310 (they would mean",
              "different values on signed-char and unsigned-char targets); typed values need a cast."],
             flags="--error-limit=0")
    p.add("IT'S SHOWTIME")

    def expect(code, line):
        ln = p.add(line)
        p.expects.append("// EXPECT-ERROR %s @%d" % (code, ln))

    expect("E0310", "HEY CHRISTMAS TREE a: c_char YOU SET US UP 128")
    expect("E0310", "HEY CHRISTMAS TREE b: c_char YOU SET US UP -1")
    expect("E0310", "HEY CHRISTMAS TREE c: c_char YOU SET US UP 255")
    expect("E0310", "HEY CHRISTMAS TREE d: c_char YOU SET US UP '\\xff'")
    p.add("HEY CHRISTMAS TREE u: u8 YOU SET US UP 65")
    expect("E0302", "HEY CHRISTMAS TREE e: c_char YOU SET US UP u")
    p.add("HEY CHRISTMAS TREE ok: c_char YOU SET US UP I'M A COP YOU IDIOT(c_char, u)")
    expect("E0302", "HEY CHRISTMAS TREE f: u8 YOU SET US UP ok")
    p.add("YOU HAVE BEEN TERMINATED")
    return p


def m6_files():
    rows = parse_conv_c_rows()
    if not rows:
        sys.exit("gen_conv_tests: cannot read conv_c_rows from %s" % CONV_C)
    files = {}
    for idx, (frm, to, c) in enumerate(rows, 1):
        mine = c_cell(frm, to)
        if mine != c:
            sys.exit("gen_conv_tests: conv_c_rows row %d %s -> %s is '%s' in src/sema/conv.c, the script's"
                     " rules give '%s'" % (idx, frm, to, c, mine))
        base = "c_%02d_%s_to_%s" % (idx, c_slug(frm), c_slug(to))
        ok = c_row_ok(idx, frm, to, c)
        if ok:
            files[base + "_ok.arnoldc"] = ok
        err = c_row_err(idx, frm, to, c)
        if err:
            files[base + "_err.arnoldc"] = err
    files["operand_c.arnoldc"] = operand_c()
    files["operand_err_c.arnoldc"] = operand_err_c()
    files["char_constants_c.arnoldc"] = char_constants_c()
    files["char_constants_err_c.arnoldc"] = char_constants_err_c()
    return {k: v.text() for k, v in files.items()}


def check_rules():
    # the script's rules must reproduce the 13x13 table, and the table must be
    # the one in src/sema/conv.c
    for i, s in enumerate(NAMES3):
        row = "".join(cell3(s, t) for t in NAMES3)
        if row != CONV_C_TABLE[i]:
            sys.exit("gen_conv_tests: rules disagree with the table for row %s: %s vs %s" % (s, row, CONV_C_TABLE[i]))
    rows = parse_conv_c()
    if rows is None:
        sys.exit("gen_conv_tests: cannot read %s" % CONV_C)
    for i, s in enumerate(NAMES3):
        if rows.get(s) != CONV_C_TABLE[i]:
            sys.exit("gen_conv_tests: src/sema/conv.c row %s is %r, the script expects %r"
                     % (s, rows.get(s), CONV_C_TABLE[i]))


def all_files():
    files = {}
    check_rules()
    for frm in NAMES:
        files["implicit_ok_%s.arnoldc" % frm] = implicit_ok(frm)
        files["implicit_use_err_%s.arnoldc" % frm] = implicit_use_err(frm)
        e = implicit_err(frm)
        if e:
            files["implicit_err_%s.arnoldc" % frm] = e
        files["cast_%s.arnoldc" % frm] = cast_row(frm)
        files["operand_ok_%s.arnoldc" % frm] = operand_ok(frm)
        e = operand_err(frm)
        if e:
            files["operand_err_%s.arnoldc" % frm] = e
    files["cast_err.arnoldc"] = cast_err()
    files["truthiness.arnoldc"] = truthiness()
    files["truthiness_err.arnoldc"] = truthiness_err()
    return {OUT_DIR: {k: v.text() for k, v in files.items()}, OUT_DIR_M3: m3_files(), OUT_DIR_M4: m4_files(),
            OUT_DIR_M5: m5_files(), OUT_DIR_M6: m6_files()}


USAGE = """usage: gen_conv_tests.py [--check]
  (no argument)  (re)write tests/lang/m2/conv/, m3/conv/, m4/conv/, m5/conv/ and m6/conv/
                 (only files whose text changed)
  --check        verify the committed files match; exit 1 if any differ
  -h, --help     show this help"""


def main(argv=None):
    args = sys.argv[1:] if argv is None else argv
    if any(a in ("-h", "--help") for a in args):
        print(USAGE)
        return 0
    unknown = [a for a in args if a != "--check"]
    if unknown:
        # never fall through to "regenerate" on a typo
        sys.stderr.write("gen_conv_tests.py: unknown argument %s\n%s\n" % (unknown[0], USAGE))
        return 2
    check = "--check" in args
    dirs = all_files()
    total = sum(len(f) for f in dirs.values())
    if check:
        bad = 0
        for out_dir, files in sorted(dirs.items()):
            for name, text in sorted(files.items()):
                path = os.path.join(out_dir, name)
                try:
                    with open(path, encoding="utf-8") as f:
                        if f.read() != text:
                            print("differs: " + path)
                            bad += 1
                except OSError:
                    print("missing: " + path)
                    bad += 1
            extra = [n for n in os.listdir(out_dir) if n.endswith(".arnoldc") and n not in files] \
                if os.path.isdir(out_dir) else []
            for n in extra:
                print("not generated: " + os.path.join(out_dir, n))
                bad += 1
        print("gen_conv_tests: %d files, %d problems" % (total, bad))
        return 1 if bad else 0
    written = 0
    for out_dir, files in sorted(dirs.items()):
        os.makedirs(out_dir, exist_ok=True)
        for name, text in sorted(files.items()):
            path = os.path.join(out_dir, name)
            try:
                with open(path, encoding="utf-8") as f:
                    if f.read() == text:
                        continue
            except OSError:
                pass
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            written += 1
    print("gen_conv_tests: %d files, %d written to %s" % (
        total, written, ", ".join(os.path.relpath(d, REPO) for d in sorted(dirs))))
    return 0


if __name__ == "__main__":
    sys.exit(main())
