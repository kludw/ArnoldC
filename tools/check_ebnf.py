#!/usr/bin/env python3
"""check_ebnf.py - the grammar of docs/LANGUAGE.md is closed (M8 review fix).

    python3 -I tools/check_ebnf.py [docs/LANGUAGE.md]

Collects every ```ebnf block of the file and checks that every rule name
used on a right-hand side is defined exactly once (`name = ... ;` at the
start of a line), and that every `(*` comment is closed by `*)`. Token
classes (IDENT INT FLOAT CHAR STRING EOL PHRASE_WORD) and the placeholders
of the notation block (section 3.1) are predefined. `make check-ebnf`
(part of `make test`) runs it; it is skipped when python3 is absent.
Exit status 0 when the grammar is closed, 1 otherwise.
"""
import collections
import re
import sys

PREDEFINED = {"IDENT", "INT", "FLOAT", "CHAR", "STRING", "EOL", "PHRASE_WORD",
              "definition", "x", "y"}


def tokens(block, problems, where):
    i, n = 0, len(block)
    while i < n:
        c = block[i]
        if block.startswith("(*", i):
            j = block.find("*)", i + 2)
            if j < 0:
                problems.append("%s: unclosed `(*` comment" % where)
                return
            body = block[i + 2:j]
            if "(*" in body:
                problems.append("%s: `(*` inside a comment (a comment is not closed where it "
                                "seems to be): %r" % (where, body.strip()[:60]))
            i = j + 2
            continue
        if c in "\"'":
            j = block.find(c, i + 1)
            # a long phrase may wrap onto the next line; a 'x' may not
            if j < 0 or (c == "'" and "\n" in block[i:j]):
                problems.append("%s: unterminated literal near %r" % (where, block[i:i + 30]))
                return
            yield ("lit", block[i:j + 1])
            i = j + 1
            continue
        m = re.match(r"[A-Za-z_][A-Za-z0-9_]*", block[i:])
        if m:
            yield ("id", m.group())
            i += len(m.group())
            continue
        if c == "\n":
            yield ("nl", c)
        elif not c.isspace():
            yield ("p", c)
        i += 1


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else "docs/LANGUAGE.md"
    with open(path, encoding="utf-8") as f:
        text = f.read()
    defs = collections.Counter()
    used = {}
    problems = []
    for m in re.finditer(r"^```ebnf\n(.*?)^```", text, re.S | re.M):
        line0 = text.count("\n", 0, m.start()) + 2
        where = "%s:%d" % (path, line0)
        toks = list(tokens(m.group(1), problems, where))
        at_start = True
        for k, (kind, val) in enumerate(toks):
            if kind == "id":
                if at_start and k + 1 < len(toks) and toks[k + 1] == ("p", "="):
                    defs[val] += 1
                else:
                    used.setdefault(val, where)
            at_start = kind == "nl"
    for name in sorted(set(used) - set(defs) - PREDEFINED):
        problems.append("%s: rule `%s` is used but never defined" % (used[name], name))
    for name, count in sorted(defs.items()):
        if count > 1:
            problems.append("%s: rule `%s` is defined %d times" % (path, name, count))
    for p in problems:
        print("check-ebnf: " + p)
    print("check-ebnf: %d rules, %d problems" % (len(defs), len(problems)))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
