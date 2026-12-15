#!/usr/bin/env python3
"""port_scala_tests.py - one-off migration of the legacy ScalaTest suite (§8 M0, §9 item 1).

Reads legacy-jvm/src/test/scala/org/arnoldc/*Test.scala and writes every
`it should "..." in { ... }` case as

    tests/legacy/<suite>/<slug>.arnoldc   the program, byte-exact (a program
                                          without a final newline keeps it that way)
    tests/legacy/<suite>/<slug>.out       expected stdout (from `should equal("...")`)
    tests/legacy/<suite>/<slug>.in        stdin (only InputTest: "123", no newline)
    tests/legacy/<suite>/<slug>.diag      expected compile failure (intercept[ParsingException])

plus tests/legacy/INDEX.tsv mapping every file back to its Scala source line and
test name. The output is committed; this script is not needed to build or test.
The generated files are never edited by hand afterwards (§9 item 1).

Usage:
    python3 tools/port_scala_tests.py            # (re)write tests/legacy/
    python3 tools/port_scala_tests.py --check    # verify committed files match

Compile-error sidecars: the port first wrote every .diag with the
placeholder DIAG_TEXT ("some error, no codes"). At M1 the 8 sidecars were
refined by hand to the exact diagnostics ArnoldC 2 reports (code, position
and message; tests/runner.c checks them in both dialects), which is a
deliberate, reviewed strengthening of the 1.x `intercept[ParsingException]`
expectation, not a change of it. REFINED_DIAGS below records those 8
expectations, so --check (CI) reproduces the committed files byte for byte
and still catches any accidental edit to them; a case missing from the table
falls back to DIAG_TEXT.

Only the standard library is used. The expected counts from §9 item 1 are
asserted: 89 cases (Arithmetic 29, Logical 25, Method 21, BranchStatement 9,
Feature 4, Input 1), 8 of them compile-error cases (2 Arithmetic, 1 Logical,
5 Method).
"""

import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCALA_DIR = os.path.join(REPO, "legacy-jvm", "src", "test", "scala", "org", "arnoldc")
OUT_DIR = os.path.join(REPO, "tests", "legacy")

# Scala file -> suite directory name, with the expected (total, error) counts.
SUITES = [
    ("ArithmeticTest.scala", "arithmetic", 29, 2),
    ("LogicalTest.scala", "logical", 25, 1),
    ("MethodTest.scala", "method", 21, 5),
    ("BranchStatementTest.scala", "branch_statement", 9, 0),
    ("FeatureTest.scala", "feature", 4, 0),
    ("InputTest.scala", "input", 1, 0),
]
EXPECTED_TOTAL = 89
EXPECTED_ERRORS = 8

DIAG_TEXT = (
    "# expected: compile error (legacy intercept[ParsingException]).\n"
    "# No codes are listed on purpose: tests/runner.c accepts a clean compile\n"
    "# failure (exit status 1, no crash) that reports at least one error and no\n"
    "# E0199 (\"not supported yet in this milestone\"), so this file never changes.\n"
)

# The refined compile-error expectations (M1; see the module docstring).
# "suite/slug" -> (note appended to the 1.x description, expectation lines
# [, the test name as the M1 sidecar spells it, when it differs from Scala's]).
# Each expectation line is `CODE @LINE:COL ["message text"]`, optionally
# preceded by `# comment` lines; never change these to make a test pass.
REFINED_DIAGS = {
    "arithmetic/detect_duplicate_variable_declarations": ("", [
        'E0201 @4:20 "DUPLICATE VARIABLE: VAR"',
    ]),
    "arithmetic/detect_faulty_variable_names": ("; 1.x: parse error", [
        'E0012 @2:20 "1VAR"',
    ]),
    "logical/detect_faulty_logical_operations": ("; 1.x: parse error at line 2", [
        "# `RIGHT? WRONG! VAR` is not a statement (the lexer stops at `?`):",
        "E0006 @2:6",
        "# and the chain lacks HERE IS MY INVITATION:",
        'E0101 @5:1 "HERE IS MY INVITATION"',
    ]),
    "method/detect_calls_to_methods_that_are_not_declared": ("", [
        'E0206 @2:11 "METHOD: noSuchMethod NOT DECLARED!"',
    ]),
    "method/detect_unclosed_main_method": ("; 1.x: parse error", [
        "# main is never closed (the method header comes before YOU HAVE BEEN TERMINATED):",
        'E0103 @1:1 "IT\'S SHOWTIME"',
        "# and the method itself is never closed either:",
        'E0103 @2:1 "HASTA LA VISTA, BABY"',
    ]),
    "method/detect_unclosed_methods": ("; 1.x: parse error", [
        'E0103 @3:1 "HASTA LA VISTA, BABY"',
    ]),
    "method/detect_if_a_non_void_method_tries_to_return_a_without_a_parameter": ("", [
        'E0503 @7:1 "NON VOID METHOD: method MUST RETURN AN ARGUMENT"',
    ], "detect if a non void method tries to return a without a parameter"),
    "method/detect_if_void_method_tries_to_return_a_parameter": ("", [
        'E0503 @5:1 "VOID METHOD: method CANNOT RETURN AN ARGUMENT"',
    ]),
}


def diag_text(base, scala, name):
    """The .diag sidecar of one compile-error case ("suite/slug")."""
    if base not in REFINED_DIAGS:
        return DIAG_TEXT
    note, lines = REFINED_DIAGS[base][:2]
    if len(REFINED_DIAGS[base]) > 2:
        name = REFINED_DIAGS[base][2]
    head = ("# expected: compile error (legacy intercept[ParsingException], %s: %s%s).\n"
            "# Each line: CODE @LINE:COL \"message text\" (tests/runner.c). Both dialects.\n"
            % (scala[:-len(".scala")], name, note))
    return head + "".join(line + "\n" for line in lines)


ESCAPES = {"n": "\n", "t": "\t", "r": "\r", '"': '"', "\\": "\\", "'": "'", "b": "\b", "f": "\f"}


class PortError(Exception):
    pass


def line_of(text, pos):
    return text.count("\n", 0, pos) + 1


def skip_ws(text, pos):
    """Skip whitespace and // or /* */ comments."""
    n = len(text)
    while pos < n:
        if text[pos].isspace():
            pos += 1
        elif text.startswith("//", pos):
            nl = text.find("\n", pos)
            pos = n if nl < 0 else nl + 1
        elif text.startswith("/*", pos):
            end = text.find("*/", pos + 2)
            if end < 0:
                raise PortError("unterminated comment at line %d" % line_of(text, pos))
            pos = end + 2
        else:
            break
    return pos


def read_string_literal(text, pos):
    """Parse one Scala "..." literal at pos; return (value, end)."""
    if text.startswith('"""', pos):
        raise PortError("triple-quoted strings are not supported (line %d)" % line_of(text, pos))
    if pos >= len(text) or text[pos] != '"':
        raise PortError("expected a string literal at line %d" % line_of(text, pos))
    out = []
    i = pos + 1
    while True:
        if i >= len(text) or text[i] == "\n":
            raise PortError("unterminated string literal at line %d" % line_of(text, pos))
        ch = text[i]
        if ch == '"':
            return "".join(out), i + 1
        if ch == "\\":
            e = text[i + 1]
            if e in ESCAPES:
                out.append(ESCAPES[e])
                i += 2
            elif e == "u":
                out.append(chr(int(text[i + 2:i + 6], 16)))
                i += 6
            else:
                raise PortError("unknown escape \\%s at line %d" % (e, line_of(text, i)))
        else:
            out.append(ch)
            i += 1


def read_concat(text, pos):
    """Parse `"a" + "b" + ...` starting at pos; return (value, end)."""
    pos = skip_ws(text, pos)
    value, pos = read_string_literal(text, pos)
    parts = [value]
    while True:
        p = skip_ws(text, pos)
        if p < len(text) and text[p] == "+":
            p = skip_ws(text, p + 1)
            value, pos = read_string_literal(text, p)
            parts.append(value)
        else:
            return "".join(parts), pos


TEST_RE = re.compile(r'\bit\s+should\s+"((?:[^"\\\n]|\\.)*)"\s+in\s*\{')
CODE_RE = re.compile(r'\bval\s+code\s*(?::\s*String\s*)?=')
EQUAL_RE = re.compile(r'\bgetOutput\s*\(\s*code\s*\)\s*should\s+equal\s*\(')
INTERCEPT_RE = re.compile(r'\bintercept\s*\[\s*ParsingException\s*\]\s*\{\s*getOutput\s*\(\s*code\s*\)\s*\}')
STDIN_RE = re.compile(r'\bwriteToFile\s*\(\s*path\s*,')


def slugify(name):
    s = re.sub(r"[^a-z0-9]+", "_", name.lower()).strip("_")
    if not s:
        raise PortError("empty slug for test name %r" % name)
    return s


def parse_suite(path):
    text = open(path, encoding="utf-8").read()
    starts = list(TEST_RE.finditer(text))
    cases = []
    for k, m in enumerate(starts):
        body_lo = m.end()
        body_hi = starts[k + 1].start() if k + 1 < len(starts) else len(text)
        body = text[body_lo:body_hi]
        name, _ = read_string_literal(text, m.start(1) - 1)
        where = "%s:%d (%r)" % (os.path.basename(path), line_of(text, m.start()), name)

        codes = list(CODE_RE.finditer(body))
        if len(codes) != 1:
            raise PortError("%s: expected exactly one `val code =`, found %d" % (where, len(codes)))
        program, _ = read_concat(body, codes[0].end())

        equals = list(EQUAL_RE.finditer(body))
        intercepts = list(INTERCEPT_RE.finditer(body))
        if len(equals) + len(intercepts) != 1:
            raise PortError("%s: expected exactly one assertion, found %d equal / %d intercept"
                            % (where, len(equals), len(intercepts)))
        expected = None
        if equals:
            expected, end = read_concat(body, equals[0].end())
            end = skip_ws(body, end)
            if end >= len(body) or body[end] != ")":
                raise PortError("%s: expected `)` after the expected output" % where)

        stdin = None
        stdins = list(STDIN_RE.finditer(body))
        if len(stdins) > 1:
            raise PortError("%s: more than one writeToFile" % where)
        if stdins:
            stdin, _ = read_concat(body, stdins[0].end())

        cases.append({
            "name": name,
            "line": line_of(text, m.start()),
            "program": program,
            "expected": expected,
            "error": bool(intercepts),
            "stdin": stdin,
        })
    return cases


def build_files():
    """Return ({relpath: bytes}, index_rows) for everything under tests/legacy/."""
    files = {}
    rows = []
    total = errors = 0
    problems = []
    for scala, suite, want_total, want_errors in SUITES:
        cases = parse_suite(os.path.join(SCALA_DIR, scala))
        n_err = sum(1 for c in cases if c["error"])
        if len(cases) != want_total or n_err != want_errors:
            problems.append("%s: found %d cases (%d errors), plan says %d (%d errors)"
                            % (scala, len(cases), n_err, want_total, want_errors))
        total += len(cases)
        errors += n_err
        seen = {}
        for c in cases:
            slug = slugify(c["name"])
            if slug in seen:
                seen[slug] += 1
                slug = "%s_%d" % (slug, seen[slug])
            else:
                seen[slug] = 1
            base = "%s/%s" % (suite, slug)
            files[base + ".arnoldc"] = c["program"].encode("utf-8")
            if c["error"]:
                files[base + ".diag"] = diag_text(base, scala, c["name"]).encode("utf-8")
            else:
                files[base + ".out"] = c["expected"].encode("utf-8")
            if c["stdin"] is not None:
                files[base + ".in"] = c["stdin"].encode("utf-8")
            rows.append((suite, slug, "%s:%d" % (scala, c["line"]),
                         "error" if c["error"] else "output", c["name"]))
    if total != EXPECTED_TOTAL or errors != EXPECTED_ERRORS:
        problems.append("total: found %d cases (%d errors), plan says %d (%d errors)"
                        % (total, errors, EXPECTED_TOTAL, EXPECTED_ERRORS))
    stale = sorted(set(REFINED_DIAGS) - {r[0] + "/" + r[1] for r in rows if r[3] == "error"})
    if stale:
        problems.append("REFINED_DIAGS names no compile-error case: " + ", ".join(stale))
    if problems:
        raise PortError("count mismatch against REWRITE_PLAN.md §9 item 1:\n  " + "\n  ".join(problems))

    index = ["# Generated by tools/port_scala_tests.py - do not edit.",
             "# suite\tslug\tscala source\tkind\ttest name"]
    for r in rows:
        index.append("\t".join(r))
    files["INDEX.tsv"] = ("\n".join(index) + "\n").encode("utf-8")
    return files, total, errors


def main(argv):
    check = "--check" in argv[1:]
    unknown = [a for a in argv[1:] if a != "--check"]
    if unknown:
        sys.stderr.write("usage: %s [--check]\n" % argv[0])
        return 2
    try:
        files, total, errors = build_files()
    except PortError as e:
        sys.stderr.write("port_scala_tests: %s\n" % e)
        return 1

    suite_dirs = sorted({rel.split("/")[0] for rel in files if "/" in rel})
    if check:
        bad = []
        for rel, data in sorted(files.items()):
            p = os.path.join(OUT_DIR, rel)
            try:
                with open(p, "rb") as f:
                    if f.read() != data:
                        bad.append("differs: " + rel)
            except OSError:
                bad.append("missing: " + rel)
        for d in suite_dirs:
            for fn in sorted(os.listdir(os.path.join(OUT_DIR, d))):
                if "%s/%s" % (d, fn) not in files:
                    bad.append("extra:   %s/%s" % (d, fn))
        for b in bad:
            print(b)
        print("%d cases (%d compile-error cases): %s"
              % (total, errors, "OK" if not bad else "%d problem(s)" % len(bad)))
        return 1 if bad else 0

    for d in suite_dirs:
        full = os.path.join(OUT_DIR, d)
        os.makedirs(full, exist_ok=True)
        for fn in os.listdir(full):  # stale files from an earlier run
            if "%s/%s" % (d, fn) not in files:
                os.remove(os.path.join(full, fn))
    for rel, data in files.items():
        with open(os.path.join(OUT_DIR, rel), "wb") as f:
            f.write(data)
    print("wrote %d cases (%d compile-error cases) under %s"
          % (total, errors, os.path.relpath(OUT_DIR, REPO)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
