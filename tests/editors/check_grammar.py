#!/usr/bin/env python3
"""check_grammar.py - test the generated VS Code / TextMate grammar (M8, decision (h)).

Run with `python3 -I tests/editors/check_grammar.py` (make test-editors) from
anywhere; paths are relative to the repository root (two levels up). It
needs only the Python standard library.

What it checks, reading the SOURCES OF TRUTH itself (not tools/gen_docs.c):

  1. editors/vscode/{package.json, language-configuration.json,
     syntaxes/arnoldc.tmLanguage.json} are valid JSON, the package points at
     the grammar and the configuration, and every regex compiles with
     Python's `re` and uses no Oniguruma-only construct (so the grammar is
     portable between Oniguruma and `re`).
  2. Every phrase of src/front/keywords.def is matched IN FULL by a pattern
     whose scope fits its class (statement / flow phrases keyword.control,
     operator phrases keyword.operator, type phrases storage.type,
     @-literals constant.language, SHUT UP a comment), alone, between other
     tokens, before `(` and `,`, and - for the phrases with a `,` / `!` - in
     the W0002 spelling without it. A phrase shadowed by a shorter one (or
     by any other pattern) fails, because the token found at the phrase's
     start would not cover the whole phrase.
  3. THERE IS NO BATHROOM is storage.type; every symbol of
     src/front/operators.def is keyword.operator; every intrinsic of the
     INTRINSIC table is support.function; a few literals and comments get
     their scopes; the function name after LISTEN TO ME VERY CAREFULLY is
     entity.name.function.
  4. The grammar runs over the corpus (every .arnoldc under tests/,
     examples/ and lib/std/) without a regex error and always makes
     progress.

The tokenizer below is a small model of TextMate's rule: at each position
every pattern of the current context is searched; the match that starts
first wins, ties go to the pattern listed first; `begin`/`end` rules push a
context. Includes (#name) are resolved through the repository.
"""
import json
import os
import re
import sys
import time

ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
EXT = os.path.join(ROOT, "editors", "vscode")

failures = []


def fail(msg):
    failures.append(msg)


def load_json(path):
    with open(path, "rb") as f:
        return json.loads(f.read().decode("utf-8"))


# ---- sources of truth --------------------------------------------------------------

def read(path):
    with open(os.path.join(ROOT, path), "rb") as f:
        return f.read().decode("utf-8")


def keywords():
    text = read("src/front/keywords.def")
    rows = re.findall(r'^X\(\s*([A-Z0-9_]+),\s*"((?:[^"\\]|\\.)*)",\s*(KC_[A-Z]+),\s*(SINCE_T[12])',
                      text, re.M)
    if len(rows) < 90:
        fail("keywords.def: found only %d X() rows" % len(rows))
    intrinsics = re.findall(r'^INTRINSIC\(\s*([a-z_0-9]+),', text, re.M)
    return [(tok, phrase.replace('\\"', '"'), cls) for tok, phrase, cls, _ in rows], intrinsics


def symbols():
    lexer = read("src/front/lexer.h")
    spell = dict(re.findall(r'^\s*TK_([A-Z]+),\s*/\*\s*(\S+)', lexer, re.M))
    ops = read("src/front/operators.def")
    toks = re.findall(r'^OP_(?:INFIX|PREFIX)\(\s*([A-Z_]+),', ops, re.M)
    out = []
    for t in toks:
        if t in spell and spell[t] not in out:
            out.append(spell[t])
    if len(out) < 15:
        fail("operators.def: found only %d symbol rows" % len(out))
    return out


SCOPE_OF_CLASS = {
    "KC_OPEN": "keyword.control", "KC_MID": "keyword.control", "KC_CLOSE": "keyword.control",
    "KC_STMT": "keyword.control", "KC_CLAUSE": "keyword.control", "KC_BANNER": "keyword.control",
    "KC_BINOP": "keyword.operator", "KC_UNOP": "keyword.operator", "KC_TERNARY": "keyword.operator",
    "KC_EXPR": "keyword.operator",
    "KC_TYPE": "storage.type", "KC_TYPEOP": "storage.type",
    "KC_ATLIT": "constant.language",
    "KC_COMMENT": "comment",
}

# ---- the tokenizer -------------------------------------------------------------------

ONIG_ONLY = [r"\h", r"\H", r"\G", r"\A", r"\z", r"\Z", "(?<name>", "(?>", "++", "*+", "?+", r"\p{", r"\k<"]


def compile_re(src, where):
    for bad in ONIG_ONLY:
        if bad in src:
            fail("%s: regex uses `%s`, which Python's re does not share with Oniguruma: %s" % (where, bad, src))
    try:
        return re.compile(src)
    except re.error as e:
        fail("%s: regex does not compile: %s: %s" % (where, e, src))
        return re.compile(r"(?!)")


class Rule(object):
    def __init__(self, d, repo, where):
        self.name = d.get("name")
        self.captures = {}
        for k, v in d.get("captures", {}).items():
            self.captures[int(k)] = v.get("name")
        self.match = compile_re(d["match"], where) if "match" in d else None
        self.begin = compile_re(d["begin"], where + ".begin") if "begin" in d else None
        self.end = compile_re(d["end"], where + ".end") if "end" in d else None
        self.inner = flatten(d.get("patterns", []), repo, where) if self.begin else []
        if not self.match and not self.begin:
            fail("%s: a rule with neither match nor begin" % where)


def flatten(patterns, repo, where, seen=None):
    seen = seen or ()
    out = []
    for i, p in enumerate(patterns):
        if "include" in p:
            ref = p["include"]
            if not ref.startswith("#") or ref[1:] not in repo:
                fail("%s: unknown include %s" % (where, ref))
                continue
            if ref in seen:
                fail("%s: include cycle at %s" % (where, ref))
                continue
            out.extend(flatten(repo[ref[1:]], repo, ref, seen + (ref,)))
        elif "match" in p or "begin" in p:
            out.append(Rule(p, repo, "%s[%d]" % (where, i)))
        elif "patterns" in p:
            out.extend(flatten(p["patterns"], repo, where, seen))
        else:
            fail("%s[%d]: empty rule" % (where, i))
    return out


class Grammar(object):
    def __init__(self, g):
        repo = {}
        for k, v in g.get("repository", {}).items():
            repo[k] = [v] if ("match" in v or "begin" in v) else v.get("patterns", [])
        self.top = flatten(g["patterns"], repo, "patterns")

    def tokenize(self, text):
        """[(start, end, scope)] over the whole text; begin/end contexts span lines."""
        tokens = []
        stack = []  # (rule, start)
        offset = 0
        for line in text.split("\n"):
            pos = 0
            cache = {}
            while pos <= len(line):
                if stack:
                    rule = stack[-1][0]
                    cands = [("end", rule)] + [("rule", r) for r in rule.inner]
                else:
                    cands = [("rule", r) for r in self.top]
                best = None
                for i, (kind, r) in enumerate(cands):
                    rx = r.end if kind == "end" else (r.match or r.begin)
                    key = (id(rx), i, len(stack))
                    hit = cache.get(key)
                    if hit is None or hit[0] > pos or (hit[1] is not None and hit[1].start() < pos):
                        m = rx.search(line, pos)
                        cache[key] = (pos, m)
                    else:
                        m = hit[1]
                    if m is not None and (best is None or m.start() < best[2].start()):
                        best = (kind, r, m)
                if best is None:
                    break
                kind, r, m = best
                s, e = m.start(), m.end()
                if kind == "end":
                    tokens.append((offset + stack[-1][1], offset + e, r.name))
                    stack.pop()
                elif r.begin is not None and r.match is None:
                    stack.append((r, s))
                else:
                    if r.captures:
                        for g, scope in sorted(r.captures.items()):
                            if scope and m.group(g) is not None:
                                tokens.append((offset + m.start(g), offset + m.end(g), scope))
                        if r.name:
                            tokens.append((offset + s, offset + e, r.name))
                    else:
                        tokens.append((offset + s, offset + e, r.name))
                pos = e if e > pos else pos + 1
            offset += len(line) + 1
        return tokens


def token_at(tokens, start):
    """The innermost (shortest) token starting at `start`."""
    best = None
    for s, e, scope in tokens:
        if s == start and (best is None or e - s < best[1] - best[0]):
            best = (s, e, scope)
    return best


def expect(grammar, text, needle, scope_prefix, what, exact=True):
    """`needle` (its first occurrence in `text`) must start a token whose
    scope starts with scope_prefix and that ends exactly where the needle
    ends (exact) or at or after it (not exact: a comment running on), and
    with exact, no shorter token may start there (a shadowing pattern)."""
    i = text.find(needle)
    end = i + len(needle)
    tokens = grammar.tokenize(text)
    at = [t for t in tokens if t[0] == i]
    inner = token_at(tokens, i)
    if not at:
        fail("%s: nothing matches `%s` in %r" % (what, needle, text))
        return
    ok = [t for t in at if (t[2] or "").startswith(scope_prefix) and (t[1] == end if exact else t[1] >= end)]
    if exact and inner[1] != end:
        fail("%s: `%s` is matched only as %r (%s) in %r" % (what, needle, text[inner[0]:inner[1]], inner[2], text))
    elif not ok:
        fail("%s: `%s` has scopes %s, expected %s... in %r" %
             (what, needle, ", ".join("%r:%s" % (text[s:e], sc) for s, e, sc in at), scope_prefix, text))


def drop_punct(phrase):
    return phrase.replace(", ", " ").replace("! ", " ")


def main():
    t0 = time.time()
    pkg = load_json(os.path.join(EXT, "package.json"))
    cfg = load_json(os.path.join(EXT, "language-configuration.json"))
    g = load_json(os.path.join(EXT, "syntaxes", "arnoldc.tmLanguage.json"))
    contributes = pkg.get("contributes", {})
    grammars = contributes.get("grammars", [])
    if not grammars or grammars[0].get("path") != "./syntaxes/arnoldc.tmLanguage.json" or \
            grammars[0].get("scopeName") != g.get("scopeName"):
        fail("package.json: the grammar entry does not point at syntaxes/arnoldc.tmLanguage.json / %s" %
             g.get("scopeName"))
    langs = contributes.get("languages", [])
    if not langs or ".arnoldc" not in langs[0].get("extensions", []) or \
            langs[0].get("configuration") != "./language-configuration.json":
        fail("package.json: the language entry must claim .arnoldc and the configuration file")
    for key in ("increaseIndentPattern", "decreaseIndentPattern"):
        compile_re(cfg.get("indentationRules", {}).get(key, ""), "language-configuration " + key)
    if cfg.get("comments", {}).get("lineComment") != "//":
        fail("language-configuration.json: lineComment must be //")

    grammar = Grammar(g)
    kws, intrinsics = keywords()
    n = 0
    for tok, phrase, cls in kws:
        scope = SCOPE_OF_CLASS.get(cls)
        if scope is None:
            fail("keywords.def: unknown class %s of %s" % (cls, tok))
            continue
        spellings = [phrase]
        if drop_punct(phrase) != phrase:
            spellings.append(drop_punct(phrase))  # W0002: accepted without the punctuation
        for sp in spellings:
            for ctx in ("%s", "x %s y", "    %s(1)", "%s, 2", "\t%s"):
                if cls == "KC_COMMENT" and ctx != "%s":
                    continue
                expect(grammar, ctx % sp, sp, scope, "phrase %s" % tok, exact=(cls != "KC_COMMENT"))
                n += 1
    expect(grammar, "HEY CHRISTMAS TREE x: THERE IS NO BATHROOM", "THERE IS NO BATHROOM", "storage.type",
           "contextual void alias")
    expect(grammar, "LISTEN TO ME VERY CAREFULLY gcd(a: i64)", "gcd", "entity.name.function", "function name")
    expect(grammar, "LISTEN TO ME VERY CAREFULLY gcd(a: i64)", "LISTEN TO ME VERY CAREFULLY", "keyword.control",
           "function phrase")
    expect(grammar, "I'M A FRIEND OF SARAH CONNOR strlen(s: *const c_char)", "strlen", "entity.name.function",
           "extern name")
    expect(grammar, "I'M A CYBERNETIC ORGANISM Target", "Target", "entity.name.type", "record name")
    expect(grammar, "I'M A FRIEND OF SARAH CONNOR I'M A CYBERNETIC ORGANISM FILE", "I'M A FRIEND OF SARAH CONNOR",
           "keyword.control", "opaque record line")
    for sym in symbols():
        expect(grammar, "a %s b" % sym, sym, "keyword.operator", "symbol %s" % sym)
        expect(grammar, "(%sb)" % sym, sym, "keyword.operator", "prefix symbol %s" % sym)
    for name in intrinsics:
        expect(grammar, "x @%s(T)" % name, "@" + name, "support.function", "intrinsic @%s" % name)
    expect(grammar, 'TALK TO THE HAND "a\\n\\x41b"', '"a\\n\\x41b"', "string.quoted.double", "string")
    expect(grammar, 'TALK TO THE HAND "a\\n"', "\\n", "constant.character.escape", "escape")
    expect(grammar, "x YOU SET US UP '\\n'", "'\\n'", "string.quoted.single", "char literal")
    # char literals scope their escapes like strings (review fix)
    for esc in ("\\n", "\\x41", "\\101", "\\'", "\\\\"):
        expect(grammar, "TALK TO THE HAND '%s', 'b'" % esc, esc, "constant.character.escape", "char escape %s" % esc)
    expect(grammar, "TALK TO THE HAND '\\q'", "\\q", "invalid.illegal.escape", "invalid char escape")
    expect(grammar, "I'LL BE BACK 'A'", "I'LL BE BACK", "keyword.control", "apostrophe phrase before a char")
    for num, scope in (("0xFF_FF", "constant.numeric.hex"), ("0b1010", "constant.numeric.binary"),
                       ("1_000", "constant.numeric.decimal"), ("2.5e-3", "constant.numeric.float"),
                       ("1e9", "constant.numeric.float")):
        expect(grammar, "x GET UP %s" % num, num, scope, "number %s" % num)
    expect(grammar, "TALK TO THE HAND x // GET UP", "// GET UP", "comment.line", "// comment")
    expect(grammar, "TALK TO THE HAND x SHUT UP GET UP 'x", "SHUT UP GET UP 'x", "comment.line", "SHUT UP comment",
           exact=False)
    expect(grammar, "HEY CHRISTMAS TREE p: *const u8", "u8", "storage.type", "primitive type")
    expect(grammar, "HEY CHRISTMAS TREE p: *const u8", "const", "storage.modifier", "const")
    tok = token_at(grammar.tokenize("HEY CHRISTMAS TREE GET"), 19)
    if tok is not None:
        fail("a lone first word of a phrase (`GET`) is scoped as %s" % tok[2])
    tok = token_at(grammar.tokenize("HEY CHRISTMAS TREE GETUP"), 19)
    if tok is not None:
        fail("`GETUP` (an identifier) is scoped as %s" % tok[2])
    tok = token_at(grammar.tokenize("x GET UPPER"), 2)
    if tok is not None:
        fail("`GET UPPER` (two identifiers) starts a token %r" % (tok,))

    # 4. the corpus
    files = 0
    nbytes = 0
    ntokens = 0
    for top in ("tests", "examples", os.path.join("lib", "std")):
        for dirpath, dirnames, filenames in os.walk(os.path.join(ROOT, top)):
            dirnames.sort()
            for fn in sorted(filenames):
                if not fn.endswith(".arnoldc"):
                    continue
                with open(os.path.join(dirpath, fn), "rb") as f:
                    text = f.read().decode("utf-8", "replace")
                files += 1
                nbytes += len(text)
                ntokens += len(grammar.tokenize(text))
    if files < 100:
        fail("corpus: only %d .arnoldc files found" % files)

    for msg in failures:
        print("test-editors: FAIL " + msg)
    print("test-editors: %d phrase checks, %d corpus files (%d bytes, %d tokens) in %.1fs: %s" %
          (n, files, nbytes, ntokens, time.time() - t0, "FAILED" if failures else "OK"))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
