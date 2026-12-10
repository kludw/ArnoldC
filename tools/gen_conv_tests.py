#!/usr/bin/env python3
"""gen_conv_tests.py - the conversion-matrix corpus (REWRITE_PLAN §4.2, §8 M2 exit).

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

The output is committed; rerun after changing the matrix:
    python3 tools/gen_conv_tests.py            # (re)write tests/lang/m2/conv/
    python3 tools/gen_conv_tests.py --check    # verify the committed files match
Only the standard library is used.
"""

import os
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT_DIR = os.path.join(REPO, "tests", "lang", "m2", "conv")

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
# (a drift between the two is reported, not silently followed).
CONV_C_TABLE = [
    "=BBBBBBBBBB",
    "T=WWWWccccc",
    "Tc=WWWccccc",
    "Tcc=WWccccc",
    "Tccc=cccccc",
    "TcccW=ccccc",
    "TcWWWW=WWWW",
    "TccWWWc=WWW",
    "TcccWccc=WW",
    "Tcccccccc=c",
    "TccccccccW=",
]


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
              "(Parenthesised: a lone string after BECAUSE I'M GOING TO SAY PLEASE is the 1.x",
              "syntax error E0106, which the legacy suite keeps.)"], flags="--error-limit=0")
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


def all_files():
    files = {}
    # the script's rules must reproduce conv.c's table exactly
    for i, s in enumerate(NAMES):
        row = "".join(cell(s, t) for t in NAMES)
        if row != CONV_C_TABLE[i]:
            sys.exit("gen_conv_tests: rules disagree with conv.c for row %s: %s vs %s" % (s, row, CONV_C_TABLE[i]))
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
    return {k: v.text() for k, v in files.items()}


USAGE = """usage: gen_conv_tests.py [--check]
  (no argument)  (re)write tests/lang/m2/conv/ (only files whose text changed)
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
    files = all_files()
    if check:
        bad = 0
        for name, text in sorted(files.items()):
            path = os.path.join(OUT_DIR, name)
            try:
                with open(path, encoding="utf-8") as f:
                    if f.read() != text:
                        print("differs: " + path)
                        bad += 1
            except OSError:
                print("missing: " + path)
                bad += 1
        extra = [n for n in os.listdir(OUT_DIR) if n.endswith(".arnoldc") and n not in files] if os.path.isdir(OUT_DIR) else []
        for n in extra:
            print("not generated: " + os.path.join(OUT_DIR, n))
            bad += 1
        print("gen_conv_tests: %d files, %d problems" % (len(files), bad))
        return 1 if bad else 0
    os.makedirs(OUT_DIR, exist_ok=True)
    written = 0
    for name, text in sorted(files.items()):
        path = os.path.join(OUT_DIR, name)
        try:
            with open(path, encoding="utf-8") as f:
                if f.read() == text:
                    continue
        except OSError:
            pass
        with open(path, "w", encoding="utf-8") as f:
            f.write(text)
        written += 1
    print("gen_conv_tests: %d files, %d written to %s" % (len(files), written, os.path.relpath(OUT_DIR, REPO)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
