# json ("TRUE LIES")

A strict [RFC 8259](https://www.rfc-editor.org/rfc/rfc8259) JSON validator
and pretty-printer written in ArnoldC 2. It is one of the M9 dogfood
programs (decision (d2) in [docs/MIGRATION.md](../../docs/MIGRATION.md)).
Each one is a real program of over 500 lines that shows the language can
carry one. This one uses a tagged-union DOM in an arena, a recursive-descent
parser that reports errors by line and column, UTF-8 validation and
encoding, a stable merge sort, buffered output, and the std library (`io`,
`fs`, `str`, `vec`, `arena`, `mem`).

```text
json [--indent N | --compact] [--sort-keys] [--check] [FILE|-]
```

json reads one JSON text from FILE, or from stdin when FILE is `-` or
missing. It parses the text strictly and prints it again.

| Option | Effect |
|---|---|
| `--indent N` | N spaces per nesting level, 0 to 64. The default is 4. With 0, every element goes on its own line with no indentation. |
| `--compact` | No whitespace at all. |
| `--sort-keys` | Prints the members of every object in key order. The sort is stable, so duplicate keys keep their input order. |
| `--check` | Only validates: prints nothing and exits 0 or 1. |
| `--help`, `-h` | Prints the usage line and exits 0. |

Options and FILE may come in any order, and `--` ends the options. When
`--indent` is given more than once, the last one wins.

Exit status:

- **0:** valid JSON.
- **1:** invalid JSON, or a file that cannot be read. json writes the first
  error to stderr and stops:

  ```text
  data.json:5:14: error: expected ',' or ']' after an array element, found '3'
  <stdin>:1:4: error: trailing comma before ']'
  json: missing.json: No such file or directory
  ```

  Lines and columns start at 1. Columns count bytes, so a tab or an `é`
  before the error moves it by 1 or 2 columns.
- **2:** a usage error. json prints the problem and the usage line to
  stderr.

## Build and run

```sh
make dogfood-json                      # build into build/dogfood/json/json and run the tests
./arnoldc -O2 dogfood/json/json.arnoldc -o json
printf '{"b": [1, 2.50], "a": "\\u00e9"}' | ./json --sort-keys
```

The last line prints:

```text
{
    "a": "é",
    "b": [
        1,
        2.50
    ]
}
```

## What "strict" means

json accepts exactly the RFC 8259 grammar:

- **One value.** The text is one value, with optional whitespace around it
  (space, tab, LF and CR only).
- **Literals.** `true`, `false` and `null`, spelled exactly so.
- **Numbers.** `-?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?`, of any
  length. json keeps each number as its text and never converts it, so it
  prints `1E400`, `-0` and `1.500` back unchanged. Nothing overflows or
  gets rounded.
- **Strings.** The content must be well-formed UTF-8 (Unicode table 3-7).
  json rejects overlong forms, encoded surrogates, anything above
  U+10FFFF, and stray continuation bytes. Control characters
  U+0000..U+001F must be escaped. The escapes are `\" \\ \/ \b \f \n \r \t`
  and `\uXXXX` (hex digits in either case). A surrogate pair
  `\uD83D\uDE00` (U+1F600) becomes the one code point it encodes. A lone surrogate
  has no UTF-8 form, so it is an error. `\u0000` is allowed and is kept as
  a NUL byte.
- **Objects.** Duplicate keys are allowed: RFC 8259 leaves their meaning
  open. json keeps every member in input order.
- **Nesting depth.** Arrays and objects may nest at most 512 levels deep.
  The 513th level is an error ("nested too deeply"), so no input can
  exhaust the stack.

Everything else is an error with a precise message. That includes a byte
order mark (which RFC 8259 §8.1 allows a parser to ignore; json rejects
it, as Python's `json` does), comments, trailing commas, single quotes,
`NaN` and `Infinity`, leading zeros, a leading `+`, unquoted keys, and data
after the value.

The output layout is the layout of Python's
`json.dumps(indent=N, ensure_ascii=False)`, which is also what
`python3 -m json.tool --no-ensure-ascii` prints:

- `"key": value`, with `,` at the end of each line.
- `[]` and `{}` for empty arrays and objects.
- A final newline.
- `--compact` prints `"key":value` with no spaces.

Strings use the shortest escapes: `\" \\ \b \f \n \r \t`, and `\u00XX`
(lowercase hex) for the other control characters. Everything else,
including `/`, DEL and non-ASCII text, is printed as raw UTF-8. Because of
this, printing is idempotent: `json` run on its own output reproduces that
output byte for byte. The layouts also convert into each other without
loss.

## How it is built

| Module | What |
|---|---|
| [json.arnoldc](json.arnoldc) | `IT'S SHOWTIME`: options, reading the input (`std/fs`, `std/io`), error reporting, exit status |
| [dom.arnoldc](dom.arnoldc) | The document model: `Kind` (an enum) and `Node`, a record with an anonymous union of payloads, all allocated in a `std/arena` |
| [parse.arnoldc](parse.arnoldc) | Recursive descent, one function per grammar rule. Errors keep their line and byte column. Elements wait on two shared `std/vec` stacks until their closing bracket, then are copied into the arena with their exact size. |
| [utf8.arnoldc](utf8.arnoldc) | UTF-8 validation (table 3-7), encoding of code points, hex digits |
| [pretty.arnoldc](pretty.arnoldc) | The printer: indentation, escaping, a stable merge sort for `--sort-keys`, and output through a `str.Builder` flushed in 64 KiB pieces |

Strings without escapes, and all numbers, are views into the input buffer,
so most of the DOM is never copied. The whole DOM is freed at once with the
arena. A 5 MiB document parses and pretty-prints in about 0.03 s at `-O2`
on an Apple M-series machine.

The DOM is the M9 "tagged union via enum, union and record". Here it is in
miniature, as a self-contained program:

```arnoldc
COME WITH ME IF YOU WANT TO LIVE "std/arena"

CRUSH YOUR ENEMIES Kind: u8
    NUMBER
    ARRAY
HEAR THE LAMENTATION OF THEIR WOMEN

I'M A CYBERNETIC ORGANISM Node
    HEY CHRISTMAS TREE kind: Kind
    WE'RE TWINS
        HEY CHRISTMAS TREE text: str
        HEY CHRISTMAS TREE items: []*Node
    WE'RE BASICALLY THE SAME
LIVING TISSUE OVER A METAL ENDOSKELETON

LISTEN TO ME VERY CAREFULLY new_node(a: *arena.Arena, kind: Kind) GIVE THESE PEOPLE AIR *Node
    HEY CHRISTMAS TREE n: *Node YOU SET US UP arena.alloc(a, PUMPING IRON(Node), @align_of(Node))
    GET TO THE CHOPPER n.kind HERE IS MY INVITATION kind
    I'LL BE BACK n
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY number(a: *arena.Arena, text: str) GIVE THESE PEOPLE AIR *Node
    HEY CHRISTMAS TREE n: *Node YOU SET US UP new_node(a, Kind.NUMBER)
    GET TO THE CHOPPER n.text HERE IS MY INVITATION text
    I'LL BE BACK n
HASTA LA VISTA, BABY

LISTEN TO ME VERY CAREFULLY show(n: *Node)
    WHO IS YOUR DADDY AND WHAT DOES HE DO n.kind
        MY DAD IS Kind.NUMBER
            WHISPER TO THE HAND n.text
        MY DAD IS Kind.ARRAY
            WHISPER TO THE HAND "["
            TWO WEEKS i, item IN n.items
                BECAUSE I'M GOING TO SAY PLEASE i LET OFF SOME STEAM BENNET 0
                    WHISPER TO THE HAND ","
                YOU HAVE NO RESPECT FOR LOGIC
                DO IT NOW show(item)
            CHILL
            WHISPER TO THE HAND "]"
    STOP WHINING
HASTA LA VISTA, BABY

IT'S SHOWTIME
    HEY CHRISTMAS TREE mem: arena.Arena
    REMEMBER WHEN I SAID I'D KILL YOU LAST DO IT NOW arena.free(SARAH CONNOR mem)
    HEY CHRISTMAS TREE items: [3]*Node YOU SET US UP {number(SARAH CONNOR mem, "1984"), number(SARAH CONNOR mem, "-1e3"), new_node(SARAH CONNOR mem, Kind.ARRAY)}
    HEY CHRISTMAS TREE root: *Node YOU SET US UP new_node(SARAH CONNOR mem, Kind.ARRAY)
    GET TO THE CHOPPER root.items HERE IS MY INVITATION items
    DO IT NOW show(root)
    TALK TO THE HAND ""
YOU HAVE BEEN TERMINATED
// EXPECT-STDOUT: [1984,-1e3,[]]
```

json's own modules use phrases for every operator, for example
`SARAH CONNOR mem` rather than `&mem`. The dogfood build compiles with
`-Wall -Werror`, and `-Wall` turns on the `symbols` lint (W0413). The
modules were written with symbols and converted with
`arnoldc fmt --arnold`.

## Tests

`make dogfood-json` runs [tests/run.sh](tests/run.sh). It is part of
`make dogfood`, and so of `make test`. Under `make asan` and
`test-asan-programs`, it runs with ASan and UBSan. Each part:

- **Accept cases.** [tests/accept/](tests/accept) has 87 valid inputs
  (`y_*.json`). Each case:
  - is valid and silent with `--check`;
  - matches the goldens in [tests/golden/](tests/golden) in four layouts:
    the default, `--compact`, `--sort-keys --indent 2` and `--indent 0`;
  - is idempotent in each layout;
  - converts between layouts without loss.
- **Reject cases.** [tests/reject/](tests/reject) has 111 invalid inputs
  (`n_*.json`). Each case must exit 1 with an empty stdout and exactly the
  one-line error of
  [tests/golden/reject.txt](tests/golden/reject.txt), with and without
  `--check`.

  The cases are hand-written in the spirit of JSONTestSuite. They cover
  every grammar rule, every escape, the UTF-8 boundaries (both well-formed
  and ill-formed), surrogates, depth 512 and 513, whitespace that is not
  JSON whitespace, and error positions after CRLF, tabs and multibyte
  characters.
- **Command line.** Usage errors, unreadable files, errors on stdin, and
  the goldens in [tests/cli/](tests/cli).
- **Python differential.** With python3 3.9 or later, run.sh compares
  json byte for byte with Python's `json.tool` (`--no-ensure-ascii`, in
  the same four layouts). It runs json.tool's own `main()` once per case
  inside one Python process. The cases in
  [tests/pydiff.skip](tests/pydiff.skip) are left out: there Python
  normalises numbers or merges duplicate keys by design. For every accept
  case, Python must also read each of json's outputs back as the value it
  reads from the input. Without python3, run.sh prints a "skipped" line.
- **Big input.** [tests/gen_big.awk](tests/gen_big.awk) generates a
  5.2 MiB document in the form `json --compact` prints. json must
  reproduce it byte for byte, directly and through the pretty layout. It
  must also sort it idempotently, and parse and pretty-print it in under 2
  seconds, timed by [tests/elapsed.c](tests/elapsed.c), a small C helper
  built with `$CC`. Set `JSON_BIG_LIMIT=SECONDS` to change the limit.
  Sanitizer runs report the time but do not enforce it.

After a deliberate change of the output, regenerate the goldens with
`JSON_UPDATE_GOLDENS=1 make dogfood-json` and review the diff.
