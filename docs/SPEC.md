# kama language specification (overview)

This is a semantics overview. The **grammar is authoritative** — see
[grammar.bnf](grammar.bnf) (generated from `kama.y`). Executable examples live in
[`../tests/`](../tests/) (`*.kama` with a `.expect` exit code). The design philosophy — *one way to do a
thing, explicit over implicit, no GC / RAII* — lives in [GOALS.md](GOALS.md); this document is the
semantics/feature reference. Status flags below: ✅ implemented, 🚧 reserved (not yet implemented).

## Model

kama compiles to **portable C** (native + WASM). No garbage collector — object lifetimes are deterministic
(RAII). Calls use **named arguments** (no positional). Every type declaration is `type value` (owns nothing,
copies), `type resource` (owns/has identity, moves, RAII-dropped), `type view` (a non-owning stack-only
borrow — a slice/span), or `type contract` (an interface).

**Source files are UTF-8**, and so are `kama.json`, `kama.local.json` and `kama_workspace.json`. A leading
UTF-8 byte-order mark (`EF BB BF`, which Windows PowerShell 5.1 and "UTF-8 with BOM" editors write unasked) is
ignored, so line and column positions are the same as without one. <!-- test: source_bom -->
A UTF-16 file is refused with a message that says so, not lexed as bytes: re-save it as UTF-8. <!-- xfail: source_utf16 -->
The rest of the file is UTF-8 **text** throughout, comments included, where no program observes the bytes;
well-formed multi-byte text is welcome in every string form, `char` literal and comment. <!-- test: source_utf8_valid -->
A byte that is not UTF-8 text is refused when the file is read, naming its line, byte column and offset: <!-- xfail: source_utf8_column -->
a stray `0xFF`, an overlong form, an encoded surrogate, a sequence cut short (`// caf<E9>` in Latin-1 is one), <!-- xfail: source_utf8_line_comment -->
and a NUL, which is valid UTF-8 but never text: a raw NUL in a string is rejected, and `\0` writes one. <!-- xfail: source_utf8_nul -->
A column counts bytes, a tab as one, which is what the language server reports. <!-- xfail: lex_tab_column -->

## Types ✅

| kama | C |
|---|---|
| `int8 int16 int32 int64` | `int8_t … int64_t` |
| `uint8 uint16 uint32 uint64` | `uint8_t … uint64_t` |
| `isize` / `usize` | `ptrdiff_t` / `size_t` — platform-varying (8 bytes on x86_64/arm64, 4 on wasm32/thumbv6m) |
| `clong` / `culong` | `long` / `unsigned long` — platform-varying the other way (4 bytes on Windows, 8 elsewhere); for an `extern` that mirrors a C `long` |
| `cchar` | `char` — C's byte, as a raw-pointer element only (`UnsafeConstPtr<cchar>` is `const char*`; `string.cstr()` returns one); never a value |
| `float32` / `float64` | `float` / `double` |
| `bool` | `bool` |
| `string` | `kama_string` (borrowed view or heap-owned RAII string) |
| `void` | `void` |
| user `type value`/`type resource` | `struct` (value semantics) |

No raw arrays and **no raw pointers — by design** (raw memory access is confined to `unsafe fn` at the FFI
boundary). Collections are generic library types.

### Numeric literals

| form | example | notes |
|---|---|---|
| decimal / hex / octal integer | `42`, `0xFF`, `0o17`, `1_000_000`, `0xFFFF_0000` | a digit separator is an underscore **between two digits** of a run (`1_000`, `0xFF_FF`, and `1_000.5` in a float); `1__0`, `10_` and `0x_F` are not literals. A leading `0` on a multi-digit integer is an error, not decimal: C, Go and Node read `0644` as octal 420, and kama's octal is `0o644` <!-- test: digit_separators --> <!-- xfail: digit_sep_double, digit_sep_trailing, digit_sep_after_prefix, leading_zero --> |
| based integer | `0b1010_2` | `0b<digits>_<base>`, base 2–32; the `_<base>` is required |
| integer suffix | `42i32`, `42ui32` | `u?i(8\|16\|32\|64)` — unsigned is **`ui`**; there is no bare `42u32` |
| float | `12.5`, `12.5e10`, `1e10`, `1.5e-3` | `digits.digits` with an optional exponent, **or** `digits` with a required one |
| float suffix | `1.5f32`, `1e10f64` | `f32` / `f64` |

**A float literal's dot needs digits on both sides** — `1.` and `.5` are rejected
(`tests/xfail/float_bare_dot.kama`); those are the error-prone spellings, `.5` reading as a stray member
access and `1.` as an unfinished expression. A **dotless exponent is fine** (`1e10`), because the exponent
marker already makes it unmistakably a float. This is exactly Swift's and Zig's rule. There is **no
normalization requirement**: `12.5e10` and `0.5e10` are both literals, not just `1.25e11`.

### The `string` type

There is **one** string type: lowercase `string`, a builtin like `int32`/`bool`/`float64`. It lowers to a
fat value that is one of two things, chosen automatically:

- a **borrowed** literal/view — **no allocation, no free** (a string literal `"ab"`, or a view onto another
  string's storage);
- a **heap-owned** RAII string — allocated on the heap, **freed on drop** (produced by operations that must
  build a new buffer, e.g. `concat`).

```kama
fn uint8 main() {
    string s = "ab";                    // borrowed literal — no alloc
    string t = s.concat(other: "cd");   // heap-owned, RAII-freed at scope exit
    bool eq = s.equals(other: t);   isize len = s.length();
    return 0;
}
```

You never spell the borrowed-vs-owned distinction; the type carries it, and RAII frees exactly the owned
ones. There is no separate capital-`String` collection type.

**UTF-8 everywhere.** A `string` is **UTF-8 bytes**; `length()` is the **byte** length (O(1)), and literals
encode `\u{…}` escapes to UTF-8 — `\u{0}` is one NUL byte, the same as `\0`, and a literal's bytes reach the
program exactly as written (C's trigraphs never touch `"??="`). <!-- test: string_escapes_exact -->
An escape names one Unicode scalar value: a surrogate (`\u{D800}`–`\u{DFFF}`) is rejected, <!-- xfail: lex_escape_surrogate -->
and so is a value above `\u{10FFFF}`, in a string or a `char`. <!-- xfail: lex_char_escape_above_max -->
Two ways to traverse it, kept distinct by type so bytes and characters never blur:

- **bytes** — `s[i]` returns the i-th byte as a **`uint8`** (bounds-checked); `foreach (uint8 b in s)`
  iterates bytes; `s.bytes()` hands out a **`ConstView<uint8>`** over the string's own storage — borrowed,
  **no copy** — which is what the byte-taking stdlib takes (`sha256(bytes:)`, `base64::encode(bytes:)`,
  `File.write(bytes:)`). It is a second-class borrow like any other view: fine as an argument, and a
  *local* needs the window `borrow s.bytes() as v { … }`, which `BytesViewable<ConstView<uint8>>` grants.
  There is no writable twin — `string` is immutable. Needs `std::collections` in the program (the view is
  a stdlib type); <!-- test: string_bytes -->
  without it `.bytes()` is refused with the import it needs. <!-- xfail: string_bytes_no_constview -->
  `give s.intoBytes()` moves the bytes out as a **`DynamicArray<uint8>`** that takes the string's block as its own,
  the reverse of `utf8::adopt` (Rust's `String::into_bytes`), so `adopt(bytes: give s.intoBytes())` copies nothing;
  a literal owns no block and is copied once. <!-- test: string_into_bytes -->
  It consumes the string: a named one says `give`, <!-- xfail: string_into_bytes_unmarked -->
  a later use of it is a use after a move, <!-- xfail: string_into_bytes_moved -->
  and a fresh one (`(a + b).intoBytes()`) needs no marker. Like `.bytes()`, it needs its stdlib type in the
  program, `std::collections::DynamicArray`, and is refused with that import without it. <!-- xfail: string_into_bytes_no_dynamicarray -->
  `foreach (char c in s)` is a type error — the byte/codepoint distinction is enforced. <!-- xfail: foreach_char_over_string -->
  That is one case of a general rule: a `foreach` binding must have the type the collection actually
  yields, and a mismatch is rejected rather than left to C's implicit conversions <!-- xfail: foreach_elem_type_mismatch -->
  (`tests/xfail/foreach_char_over_string`, `tests/xfail/foreach_elem_type_mismatch`).
- **codepoints** — `s.chars()` is a **UTF-8 codepoint iterator** (`implements Iterator<char>`):
  `foreach (char c in s.chars())` yields each Unicode scalar value as a **`char`**. It's a borrow, valid
  while the string is.

```kama
fn uint8 main() {
    string s = "A\u{E9}\u{20AC}";           // "Aé€" — 6 UTF-8 bytes, 3 codepoints
    int32 n = 0;
    foreach (char c in s.chars()) { n = n + 1; }   // n == 3 (codepoints, not bytes)
    uint8 first = s[0];                     // 65 ('A'), a byte
    return 0;
}
```

**`char`** is a distinct primitive — a Unicode scalar value backed by `uint32` (not a numeric type, so it
can't silently mix with ints). Literals: `'a'`, `'\n'`, `'\u{1F600}'`. Equality + ordering compare
codepoints; `cast<int32>(c)` / `cast<char>(i)` convert (arithmetic on codepoints is explicit, the Rust
model). `cast<char>` traps on a value that is no scalar value: a negative one, a surrogate (U+D800–U+DFFF), or one <!-- test: char_cast_negative, char_cast_surrogate, char_cast_past_max -->
past U+10FFFF, refused at compile time when it is a constant; `try cast<char>` is `None` on each. `truncate<char>` is <!-- xfail: char_cast_const_surrogate, char_cast_const_past_max, truncate_char, cast_const_float_surrogate -->
refused, since a value's low bits need name no scalar value, and `bitcast` takes only numbers. <!-- test: char_try_cast -->
A multibyte *source* char literal is decoded to its scalar value: `'é'` == `'\u{E9}'` == 233,
`'😀'` == `'\u{1F600}'` == 128512. A source byte that is not UTF-8 — `'<FF>'`, once read as 255 — is
rejected with the file, like any other (*Model*). <!-- xfail: source_utf8_char -->

**Operators & methods.** `string` carries the small, always-available ergonomic surface every language
ships — all compiler intrinsics on the primitive (no import), byte-oriented like `s[i]`:

- **`+` / `==` / `!=`** — `a + b` concatenates (a fresh heap-owned string), `a == b` / `a != b` compare
  bytes. The compiler special-cases string operands (not a user overload — `string` is a primitive); both
  operands must be `string` (`string + <number>` is a compile error — **string interpolation** is the one way <!-- xfail: string_plus_number -->
  to mix values into text; see below). An interpolation counts as a `string` operand (`name == "hi ${x}"`).
  For the same reason a type's operator cannot take a `string` operand (`V operator+(string s)` is refused; <!-- xfail: operator_string_operand -->
  give the operation a method that names it, `path.join(part: "dir")`).
  Chains and compose: `a + b + c`, `s.trim() == "x"`. `s += t` appends `t` to `s` in place, growing its buffer <!-- test: string_plus_assign -->
  as a builder does, and is the one compound assignment a string has: `s -= t` and `s++` are refused. <!-- xfail: string_compound_minus, string_increment -->
- **slice** — `substring(start:, end:)` copies the byte range `[start, end)` into an owned string. A
  **byte** range (use `.chars()` for codepoints), and **total with respect to the UTF-8 invariant**: it
  traps on an out-of-range offset *and* on one that would split a character, so it can never hand back an
  ill-formed `string`. Offsets that come from a search (`find`, `split`) are boundary-aligned by
  construction and cannot trap; an offset computed by *arithmetic* is the case to guard.
- **boundary + budget** — `floorCharBoundary(at:)` returns the greatest character boundary `<= at`
  (unchanged when `at` already is one, clamped to `0` before the start and to `length()` past the end). **Total** —
  never traps, O(1).
  It is what makes an arithmetic offset safe at either end of a range:
  `s.substring(start: 0, end: s.floorCharBoundary(at: 80))`. `truncate(maxBytes:)` names the common case
  on top of it — at most `maxBytes` bytes, never splitting — for a wire field, a column limit or a log cap.
  Both guarantee **valid UTF-8, not visually intact text**: a cut at a codepoint boundary can still split a
  grapheme cluster (an `e` + combining accent, an emoji ZWJ sequence, a flag). Segmentation is defined by
  UAX #29 and needs Unicode tables; it is not shipped, and its home is `std::unicode` — see
  [ROADMAP_DETAIL.md](ROADMAP_DETAIL.md) §2.
- **search** — `find(substring:)` returns `Optional<isize>` (the first byte offset, `None` when absent —
  null-safe, no `-1` sentinel; `isize`, as every index is); `findFrom(substring:, start:)` searches from byte
  `start` on and answers an offset still counted from the start of the string (a `start` past the end answers
  `None`, a negative one traps as a negative index does); `contains(substring:)`, `startsWith(prefix:)`,
  `endsWith(suffix:)` return `bool`; `isEmpty()`. Search matches bytes exactly, so it is right for any UTF-8.
- **ASCII case-insensitive comparison** — `equalsIgnoringAsciiCase(other:)` and `startsWithIgnoringAsciiCase(prefix:)`
  fold `A`–`Z` to `a`–`z` and compare every other byte exactly, with no allocation: the comparison a protocol makes on
  field names and tokens (`Transfer-Encoding`, `chunked`). The name says ASCII because that is all it folds; Unicode
  case folding is a different, table-driven operation, and its home is `std::unicode`.
- **transform** (each returns a fresh owned string) — `trim()` / `trimStart()` / `trimEnd()` strip **ASCII**
  whitespace; `replace(old:, with:)` swaps all non-overlapping occurrences; `toLower()` / `toUpper()` map
  **ASCII** case (bytes ≥ 0x80 untouched — UTF-8-safe). Unicode whitespace/casing are deferred to a later
  Unicode module.
- **`split(separator:)`** — a lazy `Split` iterator (`implements Iterator<string>`, like `.chars()`),
  yielding each piece as an owned string with no collections import: `foreach (string p in s.split(separator:
  ","))`. Go `strings.Split` semantics (consecutive/trailing separators yield `""`; an empty separator
  yields the whole string once). Collect into a `DynamicArray<string>` explicitly if you need random access.

```kama fragment
string path = "/usr/local/bin";
foreach (string part in path.split(separator: "/")) { … }   // "", "usr", "local", "bin"
string greet = "Hello, " + name + "!";
if (greet.toLower().contains(substring: "hello")) { … }
match (greet.find(substring: ",")) { case Some(value: i): …; case None: …; };
match (greet.findFrom(substring: "l", start: 3)) { case Some(value: i): …; case None: …; };   // i == 3
if (field.equalsIgnoringAsciiCase(other: "content-length")) { … }
```

### Formatting & string interpolation ✅

Rendering a value as text goes through **one** contract, `Formattable` (prelude, so it works without an import and
survives `--no-std`) — the display twin of `Serializable`:

```kama fragment
type contract Formattable for value, resource, enum, view, intrinsic { const fn void format(ref Formatter f); }
```

**Every std collection renders when its elements do** (`Formattable when [T: Formattable]`; a map when both its keys <!-- test: collections_formattable -->
and values do): a sequence or a view as `[1, 2, 3]`, a set as `{a, b}`, a map as `{k: v, k2: v2}`, each in iteration
order (a hash map's is its slot order, a `PriorityQueue`'s its heap order), an `InlineArray` included. A `SlotMap`
writes its values as a sequence, since a `Handle` has no text. A hash set's elements must also be `Copyable`, as its
`serialize` requires: its keys are read through its map's copying key iterator. A string element is written raw, as
the derive writes a string field, so `["a, b"]` and `["a", "b"]` print alike; the quoted rendering that tells them
apart is KR-222.

A type writes its pieces into a caller-owned **`Formatter`** sink (a growable UTF-8 buffer), so a whole nested
value materializes in **one** allocation — no O(n²) concat. `Formatter` has `writeStr` / `writeI64` /
`writeU64` / `writeF64` / `writeF32` / `writeBool` / `writeChar` and a `finish() -> string`. Every primitive
(`int8`..`uint64`, `float32/64`, `bool`, `string`) conforms. A float renders as the **shortest decimal that reads <!-- test: float_shortest_roundtrip -->
back as the same value**, the digits Rust, Go, Python, JavaScript and PostgreSQL print: `0.1`,
`0.30000000000000004`, and `0.3` for the float32 `0.3f32`. The style is `%g`'s, scientific when the exponent is
below -4 or at least 15 (6 for a float32), as PostgreSQL writes float8 and float4. Every NaN prints `nan`, whatever <!-- test: float_text_nonfinite -->
its sign bit or payload (the hardware picks a NaN's sign, so Rust, Go and Python print none), the infinities `inf` and
`-inf`, and zero `0` or `-0`, the same on every platform, and each reads back through `parse`; a precision (`${x:.2}`)
pads the same words with spaces and puts `+` only on an infinity. **`"${x}"` is the one way to render a value** —
it lowers to exactly this build, so there is no free wrapper beside it. `Formattable` is **infallible** (`void`,
no `Result`) — an in-memory write can't fail, unlike `serialize` over an I/O sink.

```kama
type value Point implements Formattable {
    int32 x; int32 y;
    public const fn void format(ref Formatter f) {
        f.writeStr(s: "("); f.writeI64(v: cast<int64>(this.x));
        f.writeStr(s: ", "); f.writeI64(v: cast<int64>(this.y)); f.writeStr(s: ")");
    }
}
```

**Interpolation.** A `${expr}` hole in a plain string literal splices a value in — lowered at **compile time**
to a `Formatter` build (a `writeStr` per literal chunk, `expr.format(ref f)` per hole), statically type-checked,
**no runtime reflection**:

```kama fragment
string s = "point ${p} at n=${n}, first=${who[0]}";   // p.format, n.format, who[0].format into one buffer
```

- **Holes are restricted** to an identifier — or **`this`** — with `.field` / `[index]` accessors
  (`${user.name}`, `${items[i]}`, `${this.id}`). Anything with an operator or call must be bound first
  (`int32 sum = a + b; "…${sum}"`) — logic stays out of string literals (Rust RFC 2795's restraint).
  A path is not a name either, so `${Mesh::extensions}` is refused at the `::`. <!-- xfail: interp_hole_path -->
  A type's or a module's member goes into a local first (`string e = Mesh::extensions;`, then `${e}`), or is joined with `+`.
  `this` is the only keyword admitted as a head, and it carries the same accessors as any other
  (`${this.inner.n}`, `${this.xs[0]}`); a bare `${this}` formats the receiver, exactly as `${p}` does for
  any other value. <!-- test: interp_this -->
- **Escape** a literal `${` as `\${`; a lone `$` (not before `{`) stays literal.
- **Verbatim** strings never interpolate — `@"raw ${x}"` is literal (the raw escape hatch).
- A **`char`-typed hole** renders as its character (`${c}` → the glyph) via a `writeChar` fast-path — the
  compiler detects `char` from the hole's type node (`char` shares `uint32`'s C type, so it can't hold a
  `Formattable` conformance directly).
- **Format specifiers** `${expr:spec}` render a numeric hole in a chosen form — the vocabulary **mirrors
  Kama's numeric literals** rather than printf. Precision is `.N` (`${pi:.2}` → `3.14`) — no printf type-letter,
  since the hole's type is already known; it requires a **float** hole. Base reuses the literal prefixes
  `0x`/`0o`/`0b`, and *the leading `0` you type is echoed*, so `${n:x}` → `ff` (bare) while `${n:0x}` → `0xff`
  (prefixed — itself a valid Kama literal); the letter's case controls digit case (`${n:0X}` → `0XFF`). Base
  requires an **integer** hole and shows the unsigned bit pattern of its declared width, so a signed negative
  round-trips (`${x:0x}` on `-1i8` → `0xff`). A spec on a user-type hole, or a kind mismatch (`.N` on an int,
  `0x` on a float), is a compile error — the `Formattable` contract stays spec-less (specs are `Formatter` <!-- xfail: interp_spec_user_type, interp_spec_kind_mismatch -->
  fast-paths). A **minimum field width** right-aligns: `${n:6}` space-pads, `${n:06}` zero-pads (the sign
  stays ahead of the zeros), and on a float it composes with a precision (`${pi:8.2}`, `${pi:08.2}`) — ideal
  for zero-padded columns (`${h:02}:${m:02}`). A leading **`+`** forces a sign on non-negatives (`${n:+}` →
  `+42`) and **`-`** left-aligns within the width (`${n:-6}`); both compose with the width/precision. The full
  spec grammar is `[+|-]* [0? width] [.precision] | [-]* [0? width] base`. A width and the `0`/`-` flags
  compose with a base: `${n:8x}` space-pads to 8, `${n:08x}` zero-pads to 8 (`000000ff` — the zero flag,
  NOT the prefix: the prefix is only ever the lone `0` directly before the letter, so `:0x` and `:08x` mean <!-- test: fmt_base_width -->
  different things, as printf's `%#x` and `%08x` do), and `${n:-8x}` left-aligns. A precision (`.N`) or a
  `+` with a base is a compile error — an integer has no fraction and a bit pattern no sign. A custom fill <!-- xfail: interp_spec_base_prec, interp_spec_base_plus -->
  character and center-align are not offered: both are presentation the caller composes over the rendered
  string, and a second fill vocabulary would be a second way to say `0`.
- **`@generate(Formattable)`** synthesizes a default field-dump `Formattable` impl so a type renders without a
  hand-written `format` — `Type { field1: v1, field2: v2 }`, each field dispatching to its own `Formattable` into
  the same sink (so nesting composes, one allocation):

  ```kama
  @generate(Formattable, of) type value Stat { public int32 hp; public bool alive; }
  fn uint8 main() {
      Stat st = Stat.of(hp: 30i32, alive: true);
      string s = "${st}";   // "Stat { hp: 30, alive: true }"
      return 0;
  }
  ```

  Strings render **raw/unquoted** (uniform single-contract dispatch — no special-case). A hand-written
  `format` wins over the derive; `@skip` omits a field. Every non-skipped field must itself be a
  primitive/string or a type that `implements Formattable`; one that is neither is refused, naming it. <!-- xfail: gen_format_unconformed_field -->
  A generic, a tagged `enum` and a payload-less `enum` may all carry the attribute (see *Derives*); an
  `Optional`-typed field renders because the prelude derives `Formattable` for it, and a collection-typed one
  renders as its collection does.
  It is named after the **contract** (`Formattable`), not `display`/`debug` — Kama has one to-string contract, no
  Display/Debug split; a quoted, structural rendering (`${x:?}`) is scheduled as KR-222, for structs and collections
  together.
- **Tagged strings** ✅ — an identifier placed **immediately** before a string (`html"…"`, `sql"…"`,
  `stripIndent"…"`; no space) makes it *tagged*: it calls the ordinary function of that name, the TAG, with a
  `Template` view over the string's trusted literal **parts** and its **holes**, kept separate — so a tag is
  just a function you can define:

  ```kama fragment
  fn string html(Template t) { /* literals verbatim, holes HTML-escaped — XSS-safe */ }
  fn SqlQuery sql(Template<SqlParam> t) { /* each hole a typed `?` parameter, never in the query text */ }

  string page = html"<b>${user}</b>";            // ${user} escaped, <b> kept raw
  SqlQuery  q = sql"… WHERE id = ${id}";          // the value travels out-of-band (injection-safe)
  string    s = stripIndent"…";                   // the literal template is dedented; hole values verbatim
  ```

  **What a hole is, the tag decides.** A `Template` (`Template<string>`) hands each hole over as TEXT, <!-- test: tag_sql, tag_typed_holes -->
  rendered through `Formattable` with its format spec (`html"${amt:.2}"`). A `Template<C>` for a contract `C`
  hands each hole over as a `C` value, checked against `C` where the tagged string is written: `sql"…
  ${point}"` is a compile error unless `Point` implements `SqlParam`, so an empty `Optional` hole is NULL — <!-- xfail: tag_hole_not_contract -->
  never the text "None" — and bytes stay bytes. A format spec on a typed hole, a hole that is not `C`, and a <!-- xfail: tag_hole_not_contract, tag_typed_hole_spec -->
  `Template` of anything but `string` or a contract are each refused. <!-- xfail: tag_template_hole_type -->

  **`Template` is a VIEW.** The compiler builds it for one call, over holes that live only as long as the
  statement's scope, so a tag takes it by value, never by `ref`, and it cannot be kept past that scope. <!-- xfail: tag_ref_template, template_escape -->
  (While it was a copyable `value`, a tag that returned it left a heap-use-after-free in safe code.) It
  exposes `partCount()` / `holeCount()` / `part(at:)` / `hole(at:)`, and the last two BORROW: `copy` what a
  tag keeps. An unknown tag, with no matching `fn` in scope, is a compile error. <!-- xfail: tag_unknown -->

  `std::fmt` ships `html`, `stripIndent`, and `sql` with `SqlQuery`, `SqlValue` (`Null`, `Bool`, `Int`,
  `Float`, `Text`, `Bytes`) and the contract `SqlParam`. Its adapters cover the integers that fit an `int64`,
  both floats, `bool`, `char`, `string`, `DynamicArray<uint8>` (bytes) and `Optional<T>` when `T` is
  `SqlParam`; `uint64` and `usize` are left out, because not every value fits. A type opts in by naming its
  one SQL value. Mapping a whole type to a row is an ORM's job, a library above std (ROADMAP_DETAIL §2).

## Collections & strings ✅

Built-in generics, monomorphized per element type and backed by the C runtime (unsafe internals, safe API —
the Rust-`Vec` model); **indexing is bounds-checked** (a clean trap, not UB). An indexed element `a[i]` is
a **place** (an lvalue): you can write a field through it (`a[i].x = v`), index it again
(`m[i][j] = v`), compound-assign it (`a[i] += x`), or borrow it (`ref a[i]`) — every form stays
bounds-checked. (Reading `a[i]` still yields a copy.) `[…]` takes one index: two are written `m[i][j]`. <!-- xfail: index_one_expression -->
The collection is reached before its index runs, so an index that moves what it is in is refused <!-- xfail: index_moves_collection -->
(`a[0].ia[grow(a: ref a)]`), and one reached through a `Shared` is held while its index runs, as a user <!-- test: shared_hold_builtin_index_sound -->
`operator[]`'s receiver is: `a.rowAt(i: 0).ia[b.grow()]` traps where `b` shares `a`'s object. <!-- test: shared_hold_builtin_index -->
One reached through a `Shared` the program finds by running code (`hs[cnt()].rowAt(i: 0).ia[b.grow()]`) is refused, <!-- xfail: index_impure_first_object -->
as a method receiver reached so is: name the object first. Both are refused in a constructor's or a destructor's <!-- xfail: ctor_impure_first_object -->
body too, whose own object no handle holds, since the object reached is another one.

```kama
import { std::collections::FixedArray, std::collections::DynamicArray };
@generate(of) type value Point { public int32 x; public int32 y; }

fn uint8 main() {
    FixedArray<int32> a = FixedArray.make(size: 4);   // fixed buffer, each element int32's default (0)
    a[0] = 10;  a[1] = 20;                          // bounds-checked []
    int32 first = a[0];
    foreach (int32 x in a) { /* ... */ }            // iterate (x is a copy)
    foreach (ref int32 x in a) { x = x * 2; }       // `ref`: mutate each element in place
    foreach (const ref int32 x in a) { /* ... */ }  // `const ref`: read each in place, write none

    DynamicArray<Point> ps = DynamicArray.empty();             // growable
    ps.add(item: Point.of(x: 1, y: 2));   isize n = ps.length();   Point q = ps[0];

    string s = "ab";                                // borrowed literal (no alloc)
    string t = s.concat(other: "cd");               // heap-owned, RAII-freed
    return 0;
}
```

A `FixedArray`'s every element is live from construction, so construction **builds** each one:
`FixedArray.make(size:)` gives each element `T`'s default, and exists only where `when [T: default]` holds <!-- test: fixed_array_fill -->
(see *Collections — the four-ctor matrix*); `FixedArray.filled(size:, value:)` gives each a copy of one value, <!-- xfail: fixed_array_make_no_default, fixed_array_make_field_defaults, fixed_array_make_enum -->
and exists only for a copyable element. A move-only element with no default is built in a `DynamicArray`. <!-- xfail: fixed_array_filled_not_copyable -->
Until `0.9.481` `make` zeroed the buffer for every `T`: a `FixedArray<File>` of 3 closed descriptor 0 three times
when it dropped, a declared field default read `0`, and a type with no constructor at all was built.

**A bounded list in place — `InlineDynamicArray<T>#(N)`.** Capacity `N` in line, length `0..N`, no heap (C++26
`inplace_vector`, Rust's `heapless::Vec`): the growable list a `type value` can hold, written in kama over
`InlineStorage`. Its kind follows its element's by a kind clause — over a value it is a value, copied as its bytes,
sent as one and held by a `type value`; over an element that owns something it is a resource that moves, drops
exactly its live elements, and deep-copies with `copy` when the element is `Copyable`. <!-- test: inline_dynamic_array_basic, inline_dynamic_array_owning -->

```kama
import { std::collections::InlineDynamicArray, std::collections::CapacityFull };
type value Packet { public InlineDynamicArray<uint8>#(64) body; public uint16 port; }

fn void fill(ref Packet p, uint8 b) {
    Result<Unit, CapacityFull<uint8>> r = p.body.add(item: b);
    match (r) { case Ok(value: _): { } case Err(error: _): { /* full: the byte is handed back */ } };
}
```

Its surface is `DynamicArray`'s, bounded. Being full is an expected state, not a trap: `add` and `insertAt` return
`Result<Unit, CapacityFull<T>>` and hand the item back (`match (give e) { case Item(item: x): … }`), and `addAll`
adds a whole run or none of it (`CapacityFull<Unit>`, as arrayvec's `CapacityError<()>`). A discarded growth is <!-- xfail: inline_dynamic_array_discarded_add -->
refused like any `Result`. `capacity()` is `N`, with nothing to reserve; `N` is at least 1. Indexing, `remove`, <!-- xfail: inline_dynamic_array_zero -->
`pop`, `swap`, `clear`, the views, the three `foreach` forms, `contains`/`indexOf`/`equals`, serde and `Sendable`
are `DynamicArray`'s, over the live prefix; an index past the length traps though the place exists. Reading more <!-- test: inline_dynamic_array_serde_bytes, inline_dynamic_array_index, inline_dynamic_array_insert_at -->
than `N` elements is an `Err` of kind `TooMany` at the first with no place (``too many elements at `stops[4]` ``) — <!-- test: de_too_many -->
never a truncation, and never a type mismatch, since every element read so far had the right type. Every place past the live prefix is
kept **zero**: a `pop` or `remove` clears what it vacates, so a copy, a send or a byte view never carries a popped
element's bytes, and two arrays holding the same elements are the same bytes. Its length is an `int32`, as `N` is, <!-- test: inline_dynamic_array_size -->
so over a fixed-width element it is one size on every target (`InlineDynamicArray<float32>#(48)` is 196 bytes natively
and on wasm32), which a table sized from its row's bytes needs. A value instance whose layout has no
padding is `BytesViewable` (`InlineDynamicArray<uint8>#(64)` is; three `uint8` places before the `int32` length are <!-- xfail: inline_dynamic_array_padded_bytes -->
not), and never `Blittable`: written as bytes, its length could claim places that hold nothing. It has no <!-- xfail: inline_storage_blittable -->
modification counter, since its places never move: an iterator reads the live length at every step. Over an
owning element it may not sit in a `type value`, as no resource may. <!-- xfail: inline_dynamic_array_owning_in_value -->

All collections own their storage and free it via RAII (with element-destructor chaining). Only the
`(collection, element-type)` pairs the program actually uses are emitted (pay-for-what-you-use). A **method
call on an element** works directly — `list[i].method()` borrows the element *in place*, so a mutating method
mutates the stored element; a `const` collection allows only const methods on its elements. Elements enter a
collection by the ownership rules below (`give` to move, `copy` to duplicate, a `value` copies).

`DynamicArray` / `FixedArray` also offer `reserve(n:)` (DynamicArray — preallocate to skip incremental growth),
`clear()` (DynamicArray), and `contains(item:)` / `indexOf(item:)` (both — present **only when the element is
`Equatable`**, i.e. `string` or a user type with `equals`). Removal on `DynamicArray` **returns the removed
element moved out** — `remove(index:) -> T` (shifts the tail; bounds-checked, so always a valid `T`) and
`pop() -> Optional<T>` (the last element, O(1), `None` when empty). Reclaim the element by binding the return,
or **discard it to drop** (`xs.remove(index: i);` drops cleanly). This is the one consistent removal shape
across every container — a single method that hands ownership back (matching `Deque.popFront`/`popBack` and
Rust's `Vec::remove`/`pop`), never a silent drop.

**Bulk copies take a view.** `DynamicArray.addAll(items: ConstView<T>)` appends a copy of every element in one <!-- test: range_triad -->
growth, and `View.copyFrom(source: ConstView<T>)` replaces every element of a window with a copy of the
same-position one — the source must be exactly as long, and a mismatch traps (`copy_from_slice`'s rule). Both <!-- test: view_copy_from_length -->
exist only for a `Copyable` element, and both are ONE `memcpy` when the element's copy is its bytes, in any
build — they lower to the floor's [`copyElements`](#writing-a-collection-in-kama--sizeof-panicassert-place-returning-methods-),
as every collection's `copy`, `clear` and drop lower to the range form of `drop`.
**Inside one buffer, `View.copyWithin(from:, to:, count:)`** copies the `count` elements at `from` over the `count` at <!-- test: view_copy_within -->
`to`, and the two runs may overlap — Rust's `copy_within`, JS's `copyWithin`, C's `memmove` — with `copyFrom`'s bound
and its drop-then-copy for an owning element, in pieces no longer than the gap between the runs and in memmove's
direction, so no source is overwritten before it is read; runs that do not overlap are one `copyElements`. A run past <!-- test: view_copy_within_bounds -->
either end traps. Two windows of one buffer, one written (`buf.sliceMut(…).copyFrom(source: buf.slice(…))`), are <!-- xfail: view_window_overlap -->
refused, naming the overlap and this method. `capacity()` answers how
many elements fit before the next append moves the buffer: `reserve(n:)` raises it to exactly `n`, and
`add`/`addAll` raise it geometrically (double, or straight to what a large `addAll` needs).
**`View.splitAt(index:)` makes two views of one**, `[0, index)` and `[index, length())`, answered as a `ViewHalves<T>` <!-- test: view_split_at -->
and taken apart by `match`, as every split in std is: `case Halves(before: l, after: r)`. `ConstView.splitAt` answers a
`ConstViewHalves<T>`. The two halves never overlap, and a recursion over them needs no index arithmetic of its own; an <!-- test: view_split_at_past_end -->
index past either end traps, as `slice` does.
**A capacity whose bytes do not fit an `isize` traps `capacity overflow`** before any allocator is asked, in every <!-- test: dynamic_array_capacity_overflow, deque_capacity_overflow, slot_map_capacity_overflow, map_capacity_overflow, ordered_map_capacity_overflow, fixed_array_capacity_overflow, channel_capacity_overflow -->
collection that grows and in a channel's ring, as Rust's `Layout::array` bounds every array. Through `0.9.994` the byte
count wrapped instead: `reserve` of 2^61 `int64`s asked for 0 bytes and recorded 2^61 as the capacity. A negative
`FixedArray` size and a negative index to `BitSet.set` or `toggle` trap the same way, since neither names a place. <!-- test: fixed_array_negative_size, bit_set_set_negative_index, bit_set_toggle_negative_index -->

**Growth that answers instead of trapping.** `tryReserve(n:)` is `reserve(n:)` answering `Result<Unit, AllocError>` <!-- test: collections_no_room_arrays, collections_no_room_hashes, collections_no_room_slots_bits, collections_no_room_fixed, collections_no_room_sorted, collections_no_room_heap -->
(`std::memory`): `NoRoom` when the allocator has none, and `TooLarge`, before any allocator is asked, when `n` elements'
bytes do not fit an `isize`. On an `Err` the collection is as it was. Beside it, an add that never allocates hands a
full collection's item back, as `InlineDynamicArray.add` does, in `Result<Unit, CapacityFull<T>>`:
`DynamicArray.addWithinCapacity`, `Deque.pushBackWithinCapacity` and `pushFrontWithinCapacity`,
`PriorityQueue.pushWithinCapacity`, and `Set.addWithinCapacity`/`OrderedSet.addWithinCapacity`/
`SortedSet.addWithinCapacity`. Those are Rust's `try_reserve` and `push_within_capacity`. A map hands back the pair:
`Map.putWithinCapacity`, `OrderedMap.putWithinCapacity` and `SortedMap.putWithinCapacity` answer
`CapacityFull<Entry<K, V>>`, taken apart with `intoParts()` (Zig's `putAssumeCapacity`, which asserts instead). A
present key is overwritten in place and needs no room, and an `OrderedMap` at least half dead compacts in place, which
allocates nothing, so it takes the put. A map's `reserve` keeps its promise after removals: its tombstones or holes are
cleared when they would otherwise make the `n`th entry rehash.
A `SortedMap` is a B-tree, with no buffer to grow, and has the pair all the same: every node but the root holds at
least 5 keys, so a tree of `n` entries has at most (n − 1)/5 + 1 nodes, and `reserve(n:)` makes the boxes those need
and holds them spare. A put within capacity hands its pair back when the boxes its splits need are not spare, and a
box a removal frees is kept while the promise needs it. Rust's `BTreeMap` has no `try_reserve`, its allocations
counted unpredictable (RFC 2116); the bound is what makes them predictable. `SlotMap.insertWithinCapacity` answers `Result<Handle, CapacityFull<V>>`, the handle in `Ok`, and a vacated
slot is room. A `BitSet` counts in bits: `reserve(bits:)` and `tryReserve(bits:)`, and `setWithinCapacity(index:)`
sets a bit below `capacity()` and hands back an index past it. `toggle` has no twin, since past the capacity a toggle
is a set. A negative index traps, as `set`'s does. <!-- test: bit_set_set_within_capacity_negative_index -->
A `FixedArray` is sized when it is made, so it answers at construction: `tryWithAllocator(allocator:, size:)` and
`tryFilledWithAllocator(allocator:, size:, value:)` return `Result<FixedArray<T, A>, AllocError>`, as Zig's
`allocator.alloc(T, n)` and Rust's `Box::try_new_uninit_slice_in` do. The global heap passes `GlobalAllocator.make()`,
so a length read from a stranger's header answers instead of ending the program. A collection drawn
from an arena it must not outgrow reserves once and fills to its limit, where the infallible `add` would end the
program. The infallible members are unchanged, so the default stays the mainstream one: Rust, C++, Swift and Go trap.

### Slices / spans — `View<T>` and `ConstView<T>` ✅

A **`View<T>`** is a non-owning window over a contiguous run of `T` — a slice / span (zero copy, no
ownership transfer) — and **`ConstView<T>`** is its read-only half (Rust `&mut [T]` / `&[T]`, C# `Span<T>` /
`ReadOnlySpan<T>`). Both are a **`type view`** (the stack-only-borrow kind; see *Type declarations*): the
escape check keeps them from being stored, and **the window rule below keeps them from outliving their
buffer**, so neither can dangle — without a borrow checker, and without lifetimes.

```kama
import { std::collections::DynamicArray, std::collections::View, std::collections::ConstView };
fn void uploadToGpu(ConstView<float32> window) { }

fn uint8 main() {
    DynamicArray<float32> verts = DynamicArray.empty();  // … fill …
    borrow verts.viewMut() as all {                         // a WINDOW — `verts` is frozen inside it
        View<float32> mid = all.slice(from: 2, count: 4);   // a sub-range [2, 6) — a derive, no new window
        foreach (ref float32 x in mid) { x = x * 2.0; }     // mutate-through: writes back to `verts`
        isize n = mid.length();   float32 first = mid[0];   // bounds-checked index (a place)
    }
    uploadToGpu(window: verts.slice(from: 0, count: 3));    // a read-only subrange down — no copy, no window needed
    verts.add(item: 1.0);                                   // mutable again: the window has closed
    return 0;
}
```

#### The window — `borrow <place> as v { … }` ✅

`borrow` names something for a block. A place is second-class in kama — passed (`ref`/`const ref` parameters) and
returned (`fn ref T`), never stored — so there is no `ref` local; `borrow` is how a place gets a name, and how a view
gets the extent it is valid for. The extent is **lexical**: a `borrow` block is it, one C block plus one initializer
per binding, no runtime cost — no lifetime annotation, and no programmer's promise.

```kama fragment
borrow xs[i] as e { … }                    // an element — `e` IS `xs[i]`
borrow this.rig.joints[k] as j { … }       // a field path, and elements inside it
borrow m.getRefMut(key: name) as v { … }   // a call returning `ref`/`const ref`, with any arguments
borrow d.view() as v { … }                 // a view mint: `Viewable<ConstView<T>>` grants `view()`
borrow m.values() as vals { … }            // `ValuesIterable<I>` grants `values()` — `Map` has no `view()`
```

A host is a **place** or a **mint**, and nothing else:

- **A place** — an element (`xs[i]`, `grid[r][c]`), a field path (`o.inner.x`), or a call that returns `ref` or <!-- test: borrow_place -->
  `const ref` (`m.getRefMut(key: k)`, a free `fn ref`), with any arguments. The alias **is** that place: a write
  through it writes the place, it passes on as `ref`/`const ref`, and it is `const` when the place is read-only
  (a `const ref` result, a field of a `const` value). The place is named **once**, when the window opens, so an <!-- xfail: borrow_place_const_write -->
  index changed inside the block does not move it. An argument's temporary (a `"key"` literal for a `const ref
  string` parameter) lives for the window, since a `const ref` result may point into it.
- **A mint** — a nullary member of a `@viewable` contract the receiver's type implements; the alias is the view it
  makes. The grant names its own member, so nothing is hardcoded: a container alone would not say which view to
  open (`DynamicArray` grants three), and a mint takes no arguments — narrow by deriving off the alias with <!-- xfail: borrow_mint_takes_args -->
  `.slice(…)` inside the window, which is free.

- **A place reached through a view that closes its window** — `borrow hits.lock().value() as m` — is one window: the <!-- test: borrow_closing_chain -->
  window makes the view once, holds it, and closes it when the window closes (*A view that closes its window*,
  below), so the place is held exactly as long as the view that reaches it. The mint's receiver is frozen as a
  mint's is. One window closes one view, so a host reaches through at most one, and a place reached this way may <!-- xfail: borrow_closing_chain_two_mints, borrow_closing_chain_return_place -->
  not be returned.

Refused, each with its own sentence and no cascade after it: **a bare local** (`borrow a as v` — `a` already names <!-- xfail: borrow_bare_host -->
its place), and **a value**: a call that returns one, a field of one (`mk().x`), or a mint on one (`mk().view()`), which <!-- xfail: borrow_place_value_call, borrow_place_value_fn, borrow_place_temporary, borrow_mint_temp_receiver -->
nothing holds beyond the statement — bind it to a local first. A mint answers to access as any call does: a private one <!-- xfail: borrow_mint_private -->
opens no window outside its type.

Four rules, and together they are what lets the paragraph above say "cannot dangle":

1. **The host's roots are FROZEN for the extent of the block** — no assignment, no non-`const` `ref`/`out` <!-- xfail: borrow_place_frozen_container, borrow_place_frozen_receiver, borrow_place_frozen_ref_arg -->
   argument, no `give` out of them, no non-`const fn` receiver overlapping them. The roots: a field path itself, an
   element's container, a mint's or a place-returning call's receiver, and every `ref`/`const ref` argument of
   that call — the signature lets the result point at any of them, so freezing the receiver alone would be unsound
   for a free `fn ref`. A mint on such a call (`borrow h.items().viewMut() as v`) freezes the call's roots the same <!-- xfail: borrow_mint_call_receiver_frozen -->
   way, so `h.items().add(…)` cannot grow the buffer `v` views. An element is a place in its container: a window <!-- xfail: borrow_element_view_grow, borrow_element_view_ref_arg, borrow_element_view_assign, borrow_element_alias_index_write --> <!-- test: borrow_element_roots -->
   over storage `arr[0]` owns (`borrow arr[0].view() as w`, `foreach (x in arr[0])`) freezes `arr` and every index of
   it, since `arr[0]` and `arr[1]` are disjoint only when the indices are — so `arr[0].add(…)`, `ref arr[1]` and
   `arr[1] = give z` are refused there, and so is writing another index of `xs` while `borrow xs[i] as e` names one.
   Conflict is a **prefix test over places**, so a *disjoint sibling field stays fully
   mutable*: `borrow this.buf.view() as b { this.hits = this.hits + 1; … }` is legal, because two distinct
   fields cannot overlap in storage. Reads are untouched — a `const fn` call, an index, a `foreach` over the
   frozen host, and (under a view) an element written in place, which moves no buffer — `arr[0][1] = 5` inside a
   window over `arr[0]`, or `arr[0].add(…)` under `borrow arr.view()`, whose buffer stays where it is — where the
   window's or the loop's operand is named through names, fields and elements: one a call hands back views storage <!-- xfail: operand_call_roots -->
   somewhere in the call's roots, so `borrow this.list().viewMut()` (`list()` returning `this.items[0]`) and
   `foreach (ref int32 c in xs.viewMut()[0].iterMut())` refuse `this.items[0] = …` and `xs[0] = …`. A program's own
   mint views what its body names: under `borrow h.view() as w`, `view()` returning `this.rows.view()`, `h.rows[0] = mk()` <!-- test: viewable_mint_inner_place_ok -->
   and `h.other = 1` build, and with `view()` returning `this.rows[0].view()`, which views somewhere inside `h`, <!-- xfail: viewable_mint_inner_place -->
   `h.rows[0] = mk()` is refused. A write through the alias, or through a view made from it (`t = w.slice(…)`), is <!-- test: viewable_mint_inner_place_ok -->
   what the window is for, and a window over one of its elements still holds that element. One storage takes one name: two <!-- xfail: viewable_mint_inner_place, borrow_place_overlap, borrow_place_nested_same, borrow_two_bindings_overlap, borrow_nested_same_place, foreach_ref_nested_same -->
   bindings over one container, or a window inside a window over the same storage, are refused — `xs[0]` and
   `xs[1]` are disjoint only when the indices are, which nothing proves in general. A window reached THROUGH an <!-- test: borrow_nested_through_alias -->
   enclosing window's alias is not a second name: `borrow tx.conn().transaction() as inner` freezes `tx` for its <!-- xfail: borrow_nested_alias_frozen -->
   block, so one name is usable at a time (a reborrow), and the windows close inside out.
2. **Nothing leaves the block.** A view alias may not be reseated; a place alias is no value to store, `give` <!-- xfail: borrow_alias_reseat, borrow_place_give -->
   cannot move out of the host it points into (`replace(place:, with:)` swaps a value in), and a `fn ref` result
   is judged by what the alias points into — a place inside a local is refused, as returning the local's own <!-- xfail: borrow_place_fn_ref_local -->
   place would be. Reading through the alias copies the value out, which is always fine.
3. **A view LOCAL's root must already be lifetime-bounded** — a `borrow` alias, a by-value view parameter,
   a derive off either, or a call's result when every view handed to it was bounded and it takes nothing by
   `ref`: its own return rule let the result root at any of them, so `h(w: w, d: arr)` returning `d.view()` <!-- xfail: view_ref_arg_launders -->
   is a view of `arr`, which this frame can still grow. A view minted from a container you can still name is
   *not* bounded, because the next line may grow it, and is an error with the window as its remedy. <!-- xfail: view_local_unbounded -->
4. **A store may not outlive what it stores.** A view binding's **depth** is the innermost window open where <!-- xfail: view_store_unbounded, view_param_store, view_store_shorter_window -->
   it was declared — the caller's, outside every window — and `x = e` needs `e`'s window to enclose `x`'s. Only a <!-- test: view_store_depth -->
   binding at the caller's depth is returnable. The rule reads no statement order, so a loop that reads `x`
   before a later store cannot get past it, and it keeps the shapes a parser is written in: the cursor loop
   `rest = rest.slice(from: n, count: …)`, and an accumulator found in a loop and returned after it. What it
   refuses is `outer = vb` from a window nested inside `outer`'s, which closes first, and `ref T` with `T` a
   view, which is a view by reference however it is spelled (`std::memory::swap` over two views, or a <!-- xfail: view_swap_generic_ref -->
   `ref View<int32> operator[]`, through which `h[0] = v` would reseat the holder's view; `This` is the type it <!-- xfail: view_ref_operator -->
   names, so `ref This` in a view's own member is the same). Rust proves <!-- xfail: view_ref_this_operator, view_ref_this_param -->
   the same thing with lifetimes and C# fixes a `ref struct` local's scope from its initializer; kama reads it
   off the block.

`borrow` works the same in every statement position — a function or method body, a loop body left by <!-- test: borrow_place_positions -->
`break`/`continue`/`return`, a `match` arm, a generic body, a `spawn`ed child's body, a `parallel_for` body — and in
a `comptime fn`, which borrows its own locals' elements and field paths and is checked by the same rules (a call <!-- test: borrow_place_comptime --> <!-- xfail: borrow_place_comptime_call -->
that returns a place has no compile-time form). A place a `spawn`ed child holds by `ref` cannot be named until its <!-- xfail: borrow_place_held_by_child -->
`scope` joins it.

**A view that closes its window.** A `type view` may declare `~dtor`. It frees nothing — a view owns nothing — and
runs when the window that minted the view closes, on every path out of the block (its end, `return`, `break`, <!-- test: borrow_view_closes -->
`continue`), after the block's own locals, and once; a window's several bindings close in reverse. So a transaction
is a window that rolls back unless the code committed, with no guard object to store and no closure:

```kama fragment
borrow conn.begin() as tx { tx.execute(sql: "…"); tx.commit(); }   // ~Tx() rolls back unless commit() ran
```

Such a view is **pinned to its window**, because a second one is a transaction no window ends — committing a copy
commits nothing the window sees. A helper takes it `ref`/`const ref` to call it, and cannot assign it another: <!-- xfail: closing_view_ref_assign -->
`a = b` would have each window close the other's. A view handed to the same call must outlive the window it came from,
since the helper may store it there, as the view's own method may: `redirectIt(t: tx, to: vt)` is refused when `vt` is <!-- xfail: closing_view_ref_helper_store -->
from a window inside `tx`'s, and inside the helper the view is the caller's, so one of the helper's own windows is <!-- xfail: closing_view_ref_param_store -->
never stored into it. A `?:` over aliases is the alias it chose, a place, as a borrowed <!-- test: closing_view_ternary_place -->
`?:` over a type that owns something is (*A ternary hands off one arm*), so `(first ? tx : ty).isDone()` reads
`tx` or `ty` where it lives, and `(first ? tx : ty).commit()` is a write through it, refused: choose with <!-- xfail: ternary_write_closing_view -->
`if`/`else`. Its arms name aliases, since `copy tx` there would be a second, and it is not assigned, as `a = b` is <!-- xfail: closing_view_ternary_copy_arm, closing_view_ternary_target -->
not. A value `match` yields a copy of an arm that names one, so it never names one: choose with `if`/`else`; an arm <!-- xfail: closing_view_match_copy -->
that makes a fresh one, in a mint's `return`, is moved. Refused are a local <!-- test: closing_view_match_mint -->
of it, a copy of the alias, <!-- xfail: view_closes_local, view_closes_copy, view_closes_by_value, view_closes_out -->
a by-value or `out` parameter, a return from anything but its own constructor or a granted mint, a type argument, <!-- xfail: view_closes_return, view_closes_generic, view_closes_outside_borrow, view_closes_foreach -->
a mint anywhere but a window (`conn.begin().commit()`), and a `foreach` over one a window already holds, which would
copy it out of that window. An operator is never a mint, so `operator~` returning one is refused like any other <!-- xfail: lock_guard_from_operator -->
function: `~w` would make it outside every window. A trap aborts without running it, as for every destructor; a panic an `@onPanic` region <!-- test: view_closes_onpanic, foreach_closing_onpanic -->
recovers runs it, as it runs every destructor of the frames it leaves, so the transaction rolls back. (A database
server rolls back an uncommitted transaction when its connection drops, so an abort loses nothing the server kept.)

**A `foreach` is the other window such a view lives in** (KR-263), when it is an iterator: the loop makes it — its <!-- test: foreach_view_closes -->
operand is the mint (`foreach (Entry<K, V> e in live.drain())`), or the container's own `iterator()`/`iterMut()`/
`iterConst()` returns one — holds it for the whole loop, and runs its destructor when the loop is left: run dry,
`break` (from a `match` arm too), `return` (from a nested loop too), after the body's locals and the pass's binding,
once; `continue` stays in the loop. So `Map.drain()` empties the map however the loop ends, Rust's `HashMap::drain`
guarantee, with no guard to name. The operand is a `borrow` host's kind of mint — granted, nullary, on a receiver <!-- xfail: foreach_closing_ctor_operand, foreach_closing_temp_receiver -->
something names, reaching through no other closing view — and it is a call like any other: a non-`const` mint is <!-- xfail: foreach_closing_const_receiver, foreach_closing_nested_same_host -->
refused on a read-only receiver and inside another loop over the same host. Refused too: a loop over a view a window <!-- xfail: view_closes_foreach, foreach_ref_closing_alias -->
already holds, in all three loop forms, and returning a `ref` binding of such a loop, or a field of one, whose place <!-- xfail: foreach_closing_ref_return, foreach_closing_ref_return_field -->
the view's destructor ends.

**Why a window and not a `ref` local.** `ref Joint j = this.rig.joint(name: n);` is safe only if its host stays
frozen from the declaration to `j`'s last use — a region nobody wrote. Rust infers that region (lifetimes and a
borrow checker); C++ does not check it (`auto& j = …` dangles when the vector grows); C#'s ref locals lean on a GC
and cannot point into a `List<T>`; Swift has none. kama has no lifetimes, so the frozen region is the visible block,
the rule a view window already used — one construct for both. A `ref` local is a parse error that points here. <!-- xfail: ref_local -->

The rule covers **every `type view`**, not just `View<T>`: an iterator that borrows is a view. That is only
expressible because the mint is read from the grant — `Map` has no `view()`, so before that,
`MapValueIter<int32> mi = m.values();` had no window it could open at all.

**`foreach` and `parallel_for` are the same window under a different spelling.** Each holds a borrowing
iterator over its operand for the extent of the body, so the operand is frozen there by rule 2 —
`foreach (int32 x in d) { d.add(item: 9); }` is a **compile error**, not the runtime panic the growable <!-- xfail: iter_reserve_dynarray, iter_reserve_map -->
containers' mods counter used to raise. The operand roots through its receiver, so `foreach (v in
m.values())` freezes `m`, and an element operand is iterated where it lives and freezes its container:
`foreach (x in arr[0]) { arr.add(…) }` is refused. <!-- xfail: foreach_element_grow_container, foreach_inline_element_grow_container -->
A `foreach (ref …)` binding is an element of its operand, so what holds the binding holds that element of the operand:
inside `foreach (ref DynamicArray<int32> c in xs)`, `borrow c.view() as w { xs[0] = …; }`, `foreach (y in c) { xs[0] = <!-- xfail: foreach_ref_element_held -->
…; }`, the same over a `match` payload of `c`, and `two(a: ref c, b: ref xs[1])` are refused, and writing inside `c`
(`c[0] = 2`, `c.add(…)`, a call on a payload of it) stays legal. <!-- test: foreach_ref_element_subject -->
An element of a view held in a local is an element of what the view covers, a window's alias stands at what its window
views, and a `borrow` of a place at that place: inside `borrow d.viewMut() as v`, `borrow v[0].view() as z { d[0] = …; }` <!-- xfail: window_through_alias -->
is refused, and so is `xs[0][0] = …` under `borrow p[0].view()` with `borrow xs[0] as p`, while a write through the <!-- xfail: window_through_alias -->
alias, which is what its own window is for (`v[0] = …`, `p = …`), stays legal. <!-- test: window_through_alias_ok -->
So with `View<…> t = av` inside `borrow a.viewMut() as av`, `borrow t[0].view() as w { a[0] = …; }` and
`borrow av[0].view() as w { t[0] = …; }` are refused, as is `a[0] = …` under a window over `l[0]`, `l` a split's
part; a view a call made (`inner(rows: av)`) is somewhere in what the call was handed, so a window over its element <!-- xfail: view_local_element_write -->
refuses any write inside that. Writing a view local's elements in place (`t[1] = …`, `foreach (ref … c in t) { c =
…; }`) beside the window it was made from stays legal, and so do a write of the other half of a split under a window
over this one, and an index that writes its receiver through a `borrow` of it, as when spelled there. <!-- test: alias_write_in_place_ok -->
A loop over a view local or a split's part whose elements own nothing holds the buffer the view covers alone, so with <!-- test: window_through_alias_ok -->
`View<int32> t = nv`, `ns[1] = 2` inside `foreach (ref int32 c in t)` builds, as it does inside a loop over `nv` itself.
Where the code can name the operand's fields (in its type's own method, or a `friend`), the element is somewhere in the
operand, since `h.items[0]` reaches it too: a window over it refuses any write inside `h`, and two places reached <!-- xfail: foreach_ref_element_reach -->
through the one binding still relate as their own places do (`two(a: ref c[0], b: ref c[1])`). <!-- test: foreach_ref_element_reached --> The loop calls its container's mint
itself, and a non-`const` one (`iterMut()`, an `iterator()` that writes) is a write to the container: refused over a <!-- xfail: foreach_const_container_mint -->
read-only place, and inside another loop over the same container, as `d.iterMut()` written out would be. Reads stay free: a `const fn` call on the operand, an element write through a
`ref` binding (that is what `foreach (ref …)` is *for*), and any disjoint container or sibling field. The
mods counter remains as defense in depth for the `unsafe`/FFI paths that no static rule sees.

An iterator that **owns** its source — a `resource`, as `std::io::Lines` is — is advanced **where it is named**: <!-- test: foreach_owning_iter -->
`foreach (string ln in ls)` moves `ls` itself on, so what it recorded is still there after the loop (`ls.error()`), a
second loop resumes where the first stopped, and `ls` is dropped once, at its own scope's end. It is frozen for the <!-- xfail: foreach_owning_iter_give -->
body and may not be read-only, since the loop writes it. One the operand MAKES (`foreach (… in <!-- xfail: foreach_owning_iter_const -->
Lines::<File>.make(src: give f))`) belongs to the loop, which drops it when it is left. A `value` or `view` iterator
is copied into the loop, as every value is.

**So is a `match` arm that binds a view of a lookup.** A container may return an `Optional` view (`public const fn <!-- test: match_view_window -->
Optional<ConstView<int32>> find(int32 k)`), and `match (s.find(k: 1))` takes it apart: an arm that binds the view
holds the subject's roots — here `s` — still for that arm, its binding takes the arm's depth (rule 4), so it is <!-- xfail: match_window_frozen_write, match_window_give_root, match_window_ref_root, match_window_reseat -->
stored nowhere outside the arm, and it is as returnable as the subject (a lookup on a `ref` parameter, yes; on a <!-- xfail: match_window_store_out, match_window_return, match_window_value_view -->
local, no). An arm that binds no view holds nothing, since the subject is reachable only through an arm's bindings, so
lookup-or-insert is one `match`:

```kama fragment
match (s.find(k: key)) {
    case Some(value: v): { use(v: v); }         // `s` is held still here
    case None:           { s.put(v: fresh); }   // and may grow here
};
```

Rust's NLL accepts the same shape (`match map.get_mut(&k) { Some(v) => …, None => { map.insert(…); } }`). A subject
behind a `Shared` gets the arm the runtime access a window gets. <!-- test: match_view_window_shared_write -->

- Obtain one from a container: `DynamicArray`/`FixedArray`/`InlineArray` expose **`view()`** (whole) and
  **`slice(from:, count:)`** (bounds-checked sub-range), both `const fn`, minting the read-only
  **`ConstView<T>`** — so a `const ref` container can open a window — and **`viewMut()`**/**`sliceMut()`**,
  minting the writable `View<T>`. `View<T>` has `slice` (writable), `splitAt`, `length()`, `isEmpty()`, `operator[]`
  (a mutate-through place), `swap`/`reverse`, and `iterator()`/`iterMut()`; `ConstView<T>` has `slice`
  (read-only), `splitAt`, `length()`, `isEmpty()`, a **`const ref T operator[]`** — the read-only place, which indexes
  any element, copyable or not, without copying it, so there is no `get(index:)` — `iterator()`, and
  `dataPtr()` (the `UnsafeConstPtr<T>` for C). `InlineArray` is built in, so its `view()`/`viewMut()` exist
  only in a program that has the view types; without them the call is refused with the import it needs. <!-- xfail: inline_array_view_no_constview -->
  A view a call returns indexes directly — `s.bytes()[1]`, `d.viewMut()[0] = 7` — as does any value: an
  array returned by value, or a member of one. <!-- test: index_rvalue_receiver -->
- A view **flows down the call stack** as a by-value parameter. A callee that only reads takes a
  **`ConstView<T>`**, and a `View<T>` argument **narrows to it implicitly** at every sink — an argument, an
  initializer, an assignment, a `return` — the direction kama already takes for `const ref` parameters
  and `UnsafePtr<T>` → `UnsafeConstPtr<T>`; a generic `ConstView<T>` parameter infers `T` from a `View<T>`
  argument through the same pair. The reverse is refused, naming `viewMut()`, and a write through a <!-- xfail: const_view_to_mut -->
  `ConstView<T>` — `cv[0] = x`, a `foreach (ref …)`, a `parallel_for` — is refused as a write through a <!-- xfail: const_view_write, foreach_ref_const_view, parfor_const_view -->
  `const ref` place; `viewMut()` on a `const ref` container is refused like any non-`const fn` call. <!-- xfail: view_from_const_receiver -->
  A view may **not** be stored in a field of anything but another view, a collection element, a `static`, or <!-- xfail: view_field, view_collection_elem, view_optional_field, view_static -->
  a box (`Owned`/`Shared` of a contract), each of which outlives every window — a type that holds a view is a <!-- xfail: view_into_owned_contract, view_into_shared_contract -->
  view itself (*Views compose*, below). It may be **returned only** when it borrows `this` or a `ref`/view
  parameter (so `arr.slice(...)` on a `ref`/`this` receiver is fine; a view over a *local* is rejected); a <!-- xfail: view_return_over_local, view_ctor_over_local, enum_payload_view -->
  `foreach (ref …)` or borrowing-`match` binding is as returnable as what it aliases, and a view's own by-value <!-- xfail: view_return_ref_binding, view_return_own_storage -->
  storage is what holds the view, not what it borrows. A `?:` hands back one of its arms, so each arm is judged as <!-- test: ternary_return_arms, ternary_return_mints -->
  it would be returned alone: `return c ? this.b.viewMut() : this.a.viewMut();` is returned, and so is a mint's
  choice between two constructors or two locks (its condition is no window, so a lock it opens is refused), and <!-- xfail: ternary_mint_condition_lock -->
  an arm over a local is refused. A `?:` of values that own nothing is a copy the statement holds, and a value a <!-- xfail: ternary_return_view_arm_local, ternary_return_view_copy -->
  call hands back is dropped when the function returns, so a view of either is refused: <!-- xfail: view_return_fresh_receiver -->
  `(c ? this.b : this.a).view()` over two `InlineArray` fields, `this.mk().view()`. To hand back data you own,
  copy into a `DynamicArray`.
- **A view may not be passed by `ref`/`out`** — it is already a borrow, and the only thing the extra <!-- xfail: view_ref_param, view_out_param -->
  indirection adds is the power to reseat the caller's view at storage the caller never named. Pass it by
  value (it is two words) or return one. The ban covers contract members too, where a bodiless signature
  would otherwise propagate the spelling to every implementer.
- **A view argument may not root in another argument's mutable place**, nor in the receiver of a <!-- xfail: view_arg_aliases_ref, view_arg_aliases_receiver -->
  non-`const fn`: `bad(d: ref d, v: d.view())` and `b.eat(v: b.view())` hand the callee a window over
  storage it may grow. A view roots through its *receiver*, so a chained derive roots where its receiver
  roots — and a call's view result roots at its receiver, at every view it was handed and at everything it
  takes by `ref`, so `g(v: firstHalf(xs: a.viewMut()), d: ref a)` is refused as the unwrapped call is, and a <!-- xfail: view_arg_overlap_through_fn -->
  ternary or a `match` expression roots wherever any arm does. A view into an element and a mutable argument naming <!-- xfail: view_arg_match_expr -->
  that element's container, or another index of it, are refused the same way: `g(v: arr[0].view(), d: ref arr)`. <!-- xfail: view_arg_element_aliases_ref, view_arg_element_aliases_elem -->
- **A writable view argument writes its elements.** The callee may replace any element in place (`p[0] = mk()`), so <!-- xfail: view_argument_writes_elements -->
  where the elements own storage, a `View` argument is judged as `ref v[…]` would be: beside a window over an
  element (`borrow v[0].view() as w { zap(p: v); … w[2] }`), a loop over one, or a payload binding of one, which an
  enum element retagged through the view would leave reading the new case's bytes as the old one's. The window's own
  alias handed over is what the window is for; a `ConstView` writes nothing, and replacing an element that owns <!-- test: view_argument_writes_elements_ok -->
  nothing frees nothing, so neither is judged.
- **`foreach` needs a place to iterate from.** `foreach (x in d.view())` has nowhere to put the view and
  nothing holding the buffer still — open a window and iterate the alias. An operand that *is* its own
  iterator (`"ab".chars()`, `m.valuesMut()`) is copied by value and stays legal.
- **A view is minted by the type it views, and by nothing else.** A view is a bidirectional
  relationship — it does not exist without a type to view — so a `type view`'s **constructor is private**
  while the view holds a raw pointer, at any depth, and writing `public` on it is then a compile error rather <!-- xfail: view_ctor_public, view_ctor_public_raw_deep -->
  than a silent downgrade (the same rule a `view` *field* already obeys). A view that holds no raw pointer
  creates no borrow — it only re-holds views it was handed — so it may declare a public constructor, whose
  result roots where its view arguments root (*Views compose*). Two places may call it: the **view itself**, which is what makes `View.slice`
  work; and the **type being viewed**, which declares that relationship by implementing a member of a
  contract marked **`@viewable`**. Implementing such a member lets that member's body mint the view it <!-- xfail: view_ctor_forge, viewable_not_marked -->
  returns — the return type self-selects, so a marked contract cannot over-grant, and a member returning
  `int32` mints nothing. No other body may: not a free function, nor the viewed type's own destructor or other <!-- xfail: view_mint_grant_free_fn, view_mint_grant_dtor -->
  members.

  ```kama fragment
  @viewable type contract Viewable<V>    for resource, value, view { fn V view(); }      // the read-only window
  @viewable type contract ViewableMut<V> for resource, value, view { fn V viewMut(); }   // the writable one

  type resource DynamicArray<T, A> implements …, Viewable<ConstView<T>>, ViewableMut<View<T>> {
      public unsafe const fn ConstView<T> view() { return ConstView::<T>.over(at: this.data, count: this.len); }
      public unsafe fn View<T> viewMut()         { return View::<T>.over(at: this.data, count: this.len); }
  }
  ```

  Two contracts rather than two members of one, because a grant is read **by member name**: `borrow
  d.viewMut()` and `parallel_for` each look for exactly their own mint, and a type that can only ever be
  read grants `view()` alone. `View<T>` itself implements `Viewable<ConstView<T>>` — its `view()` is the
  narrowing, and the one route outside `ConstView` to that view's private constructor.

  The marked contracts in tree are `Viewable<V>`/`ViewableMut<V>`, `Iterable<T>`/`IterableMut<T>` (prelude) and
  `ValuesIterable`/`ValuesIterableMut`/`EntriesIterable` (`std::collections`). A **`@viewable` contract is a
  mint protocol, not a value**: it declares *who* may hand out a view, so boxing one would erase the very
  identity the grant is about. It emits no C type at all — no vtable, no fat pointer — and naming one as a
  local, parameter, field or return type is an error. Use it in an `implements` clause or as a generic <!-- xfail: mint_protocol_not_a_value -->
  bound. `borrow` and `parallel_for` are **nominal** on it too: a host whose method was never granted is
  rejected, though resolution stays structural, so the emitted call is still direct. `parallel_for` wants
  one specific grant — `viewMut()` — because it needs contiguous storage it can write; `borrow` accepts any.

  **What the mint buys is auditability and generality; the window is what buys soundness.** A view is
  minted only by a type that claims to own the memory — but that type's own `view()` can still return a
  truthful pointer with a false length, and no type system without lifetimes can tell. That residual is
  named and small: the trusted set is the `unsafe fn` bodies of the types that own the memory, and it is
  greppable at declarations. What safe kama can no longer do is hold a correctly-minted view across a
  mutation of the thing it views.

- **A borrowing iterator is itself a view.** Every collection iterator — `ViewIter`/`ViewIterMut`,
  `DynamicArrayIter`, `MapValueIter`, `BitSetIter`, the `string` iterators `Chars`/`Split`, all of them — is
  declared `type view`, so it obeys the same escape rules as the `View<T>` above: a local or a by-value
  parameter, returnable from the container's own `iterator()`/`values()` (it borrows `this`), and **never** a
  field of anything but a view, a collection element, a box or a `static` — an enum carrying one is a view
  itself — **and it obeys the window rule**, so an iterator
  local is bounded exactly as a `View<T>` local is. That closes the *laundering* path, where a `View<T>`
  could not be stored in a field but its iterator, holding the same pointer, could. It costs nothing at the
  use site: `foreach` resolves `iterator()`/`iterMut()` structurally and emits direct monomorphized calls, so
  a view-kind iterator is never widened to a contract value. The mods-counter fail-fast the growable
  containers carry is unrelated and was never a substitute — it points into the container too, so reading it
  after a free *is* the use-after-free.

#### Views compose — a type that holds a view is a view ✅

A zero-copy parser keeps views into its input. A **`type view` may hold views**, and an **enum with a view <!-- test: view_composite, view_enum_payload, view_enum_field -->
payload is a view** — `Optional<V>`, `Result<V, E>`, a user `type enum` with a view case — under every rule
above: stack-only, never a field of anything but a view, never a collection element, returnable only where it
borrows what the caller holds, and a local of it bounded by a window. So absence is in the type, not a
sentinel:

```kama
import { std::collections::ConstView };

type view Tokens {
    ConstView<uint8> rest;
    public ctor over(ConstView<uint8> input) { this.rest = input; }   // no raw pointer: a public constructor
    public fn Optional<ConstView<uint8>> next() {                      // an Optional of a view is a view
        isize n = 0;
        while (n < this.rest.length() && this.rest[n] != 32) { n = n + 1; }
        if (n == 0 && this.rest.length() == 0) { return Optional::None; }
        ConstView<uint8> word = this.rest.slice(from: 0, count: n);   // a derive off `this`
        isize skip = n < this.rest.length() ? n + 1 : n;
        this.rest = this.rest.slice(from: skip, count: this.rest.length() - skip);
        return Optional::Some(value: word);
    }
}

fn uint8 main() {
    string text = "zero copy";
    int32 words = 0;
    borrow text.bytes() as b {
        Tokens t = Tokens.over(input: b);                               // bounded by the window `b` came from
        while (true) { match (t.next()) { case Some(value: w): { words = words + 1; } case None: { break; } }; }
    }
    return cast<uint8>(words);   // 2
}
```

`Tokens` is the view's pointer and length — 16 bytes on a 64-bit target, on the stack — and
`Optional<ConstView<uint8>>` is that plus its tag. Nothing is allocated and no byte is copied.

- **A public constructor** is allowed when the view reaches no raw pointer at any depth (through a value's <!-- xfail: view_ctor_public_raw_deep, view_ctor_public_ref -->
  fields, an `Optional`, an `InlineArray`, a bare type parameter), and every parameter that carries its borrow
  must be a by-value view: a `ref` container is storage the caller can still grow.
- **A view read from a composite's field** roots where the composite roots, and `this` in a view's method is the
  caller's. Storing into such a field obeys rule 4: `this.rest = this.rest.slice(…)` is a derive off the same
  holder. So a composite's non-`const` method may be handed only views that outlive its receiver —
  `t.reset(other: vb)` with `vb` from a window nested inside `t`'s is refused at the call. <!-- xfail: view_field_store_param -->
- **Not held:** a view that closes its window (it lives only as its `borrow` alias, which runs its destructor), <!-- xfail: view_field_closing, view_enum_closing_payload -->
  as a field or a payload; and a view field handed out as a mutable place (`fn ref ConstView<uint8> …`), <!-- xfail: view_field_place_return -->
  through which it could be reseated where rule 4 cannot see.
- **An enum of a view** passes by value only, as a view does, and a `match` binds its payload as a view rooted <!-- xfail: view_enum_ref_param, view_match_unbounded_subject -->
  where the subject roots — copied out, never read in place. Over a subject nothing else bounds, a lookup such as
  `match (s.find(k: 1))`, an arm that binds the view is a window (*The window*, below). Its other cases may own: `Result<ConstView<uint8>, Owned<Error>>` is kama's own error convention, and
  it is moved and drops its `Err` exactly once, as any enum does. A user enum with a view case is no collection <!-- xfail: view_enum_in_collection, view_enum_store_shorter_window -->
  element, and its stores obey rule 4.

A structure that must outlive the parse — an AST kept in a collection — keeps offsets into an owned buffer
instead. That is what rustc itself does, and it is the honest limit of a language without lifetimes. Rust stores a
borrow anywhere and proves it with lifetimes; C# lets a `ref struct` hold `Span<T>` and `ref` fields, and Swift a
`~Escapable` struct hold `Span`, with `Optional` of one accepted since SE-0465 — kama takes the second road, with
no annotation.

#### The bytes of a plain value — `@generate(BytesViewable)` / `@generate(Blittable)` ✅

A plain `value` that a program sends, hashes or uploads as-is wants its own in-memory bytes, not a serialization
pass. The type hands them out itself, as `string` hands out `s.bytes()`: <!-- test: bytes_view_value -->

```kama
import { std::collections::ConstView, std::collections::View };
type enum Phase : uint8 { Lobby, Play }

@generate(BytesViewable)            // read: numbers, `bool`, `char`, an enum with a declared integer type
type value Round { public uint32 tick; public Phase phase; public bool live; public uint8 spare0; public uint8 spare1; }

@generate(Blittable)                // read and write: numbers only
type value Snapshot { public uint32 tick; public InlineArray<float32>#(64) pos; }

fn uint32 sum(ConstView<uint8> b) { uint32 s = 0; for (isize i = 0; i < b.length(); i++) { s = s + cast<uint32>(b[i]); } return s; }
fn void receive(View<uint8> into) { }
fn void step(ref Round r, ref Snapshot snap) {
    uint32 h = sum(b: r.bytes());                        // an argument needs no window
    borrow snap.bytesMut() as w { receive(into: w); };   // received in place
}
```

`bytes()` is a `ConstView<uint8>` over the value's storage and `bytesMut()` a `View<uint8>`; both are minted by the
type, so the window rule applies as to any view. Two facts make them sound, and the compiler proves both:

- **Every byte belongs to a field.** Padding holds whatever the memory held before, so two equal values could hash
  differently and a send would leak it. A type with padding is refused, naming the gap — "`Hdr` has 3 bytes of <!-- xfail: bytes_view_padding -->
  padding after `tag`" — so the fix is a field there or another order. The check assumes natural alignment, so
  "no padding" holds on every target, at both pointer widths for `usize`/`isize`; the C compiler then asserts
  each field's offset for the target being built.
- **`Blittable`: every bit pattern of every field is a valid value.** A `bool` byte of 2, a surrogate `char` or an <!-- xfail: bytes_view_blittable_numbers -->
  enum tag outside its variants is not, so a writable view takes numbers only; such a type still reads as bytes.

A field qualifies when it is a number, a `bool`/`char`/declared-width enum (read only), an `InlineArray` or <!-- xfail: bytes_view_not_plain -->
`Simd` of those, or a value that itself declares the view. An enum with payloads, an undeclared-width enum, a
pointer and anything that owns or borrows memory are refused, naming the field; so are an enum, a `resource` and <!-- xfail: bytes_view_kind -->
a type that already has a `bytes()`. On a generic type the view is conditional, as every derive is: each <!-- xfail: bytes_view_clash -->
instance gets the strongest level its fields allow, and a use that wants more says why. <!-- xfail: bytes_view_instance -->

A run of plain elements is plain bytes too: an `InlineArray`, a `ConstView<T>` and a `View<T>` over such a `T` give
`bytes()` (and over numbers `bytesMut()`), `len * sizeof(T)` bytes of the same buffer — `borrow list.view() as v <!-- test: bytes_view_arrays -->
{ send(bytes: v.bytes()); }`. `BytesViewable` and `Blittable<R, W>` are the prelude contracts a bound names;
`Blittable` refines `BytesViewable`.

The bytes are in **host layout** — a mirror, not a portable format; kbin is the portable one — and byte equality
is equality of representation (`-0.0` and `0.0` differ). **A lone number has no byte view** (a non-goal): a method
on a number receives a copy, so there is no storage to view; `std::num::byteswap*` and kbin put a number on the wire.

### Hash maps & sets (`std::collections`) ✅

`Map<K, V, H: Hasher = DefaultHasher, A: Allocator = GlobalAllocator>` (open-addressing, linear-probing,
tombstoned, grows at 0.75 load) and `Set<K, H: Hasher = DefaultHasher, A: Allocator = GlobalAllocator>` (a
thin wrapper over `Map<K, Unit, H, A>`), over a key `K: Hashable + Equatable` (the trailing `A` is the custom
allocator — see "Custom allocators" below). These two key contracts are in the **prelude**:

```kama fragment
type contract Hashable  for value, resource, enum, intrinsic { const fn uint64 hash(); }
type contract Equatable<T is This> for value, resource, enum, intrinsic { const fn bool equals(const ref T other); }
```

Keys are hashed and compared **by content**, so a lookup key built any way (a concat, a fresh
construction) finds the stored entry. `string` and every **integer width** satisfy both out of the box, via
**pure-kama** `type adapter` blocks that ship in the **prelude** (universal — no `std::collections`
import; *no* compiler blessing). **`hash()` returns a cheap CONTENT hash**
— identity (`cast<uint64>(this)`) for an integer, FNV-1a over the UTF-8 bytes for a `string` — and the
**avalanche/mixer is a separate, pluggable step** the `Map`/`Set` apply via their `H: Hasher` type
parameter: `slot = H::finish(k.hash()) & (cap-1)`. `H` defaults to **`DefaultHasher`** (splitmix64, strong
avalanche, DoS-*agnostic* — see below) so `Map<K, V>` is unchanged; `Map<K, V, FastHasher>` swaps in a
cheaper single-multiply mixer for trusted, well-distributed keys (the `Hasher` contract + both hashers live
in `std::collections`). `string` declares `Equatable` with an empty body, satisfied by its built-in `equals`; each
integer's is scalar (a conformance on a **primitive** — `this` is the scalar itself). Floats get `Equatable`
only (exact `==`) — intentionally not hash-keyable. A third prelude contract,
`type contract Comparable<T is This> for value, resource, enum, intrinsic { const fn Ordering compareTo(const ref T other); }` (returning the prelude enum
`Ordering { Less, Equal, Greater }`), gives every int/float/string a total order through the same pure-kama
`type adapter` blocks — the bound for `PriorityQueue` and the sorted containers. A **user key** declares `implements Hashable, Equatable<This>`
and provides the two methods. Bounds are **nominal**: the `implements` is required (a coincidental `equals`
is not enough), the same rule as `foreach`.
A `BitSet` keys a map too. It is a set of indices, not a bit vector of a chosen length, so two sets are equal and hash
alike when the same bits are set, whatever their capacity, as Java's `BitSet` and Rust's `bit-set` compare members.
`isDisjoint` asks whether two sets share a bit without building their intersection. <!-- test: bit_set_reach -->

```kama
import { std::collections::Map, std::collections::Set };

fn uint8 main() {
    Map<string, int32> counts = Map.empty();
    counts.put(key: "a", value: 1);
    counts.put(key: "a", value: 2);                        // overwrite (drops the old value)
    int32 v = match (counts.get(key: "a")) { case Some(value: x): x; case None: 0; };   // 2
    counts.remove(key: "a");   bool has = counts.contains(key: "b");   isize n = counts.length();

    Set<string> seen = Set.empty();
    seen.add(key: "x");   bool member = seen.contains(key: "x");
    return 0;
}
```

`foreach (K k in map)` / `foreach (K k in set)` iterates the keys (a by-value key iterator, present for a
`Copyable` key; it guards against a mid-iteration `put`/`remove` like the `DynamicArray` iterator).
`foreach (V v in m.values())` iterates the **values** by copy (present for a `Copyable` value), and
`foreach (ref V v in m.valuesMut())` **borrows every value in place** to mutate it — the value analogue of
`iterMut()`, and the way to walk a map whose key isn't `Copyable` — and `foreach (const ref V v in
m.valuesConst())` reads every value in place, from a `const fn`, so a function that only borrows a map
(`const ref Map`) walks values that are not `Copyable`. `copy m` deep-copies a whole map
(independent clone) — present only when **both** key and value are `Copyable`, gated by a **multi-condition
`when [K: Copyable, V: Copyable]`**. `foreach (Entry<K,V> e in m.entries())` iterates the **key-value pairs**
by copy (`e.key()` / `e.value()`), present only when **both** key and value are `Copyable` — the pair analogue
of `iterator()` (keys) and `values()`. `Entry<K,V>` is a named pair (the language has no tuple, by decision: a named pair is greppable and self-describing — explicit over implicit, GOALS 5 — and a one-line `type value` is the spelling); a key is never
mutated in place (that would corrupt the table), so there is no `entriesMut()` — mutate values via
`valuesMut()` / `getRefMut`.

**`drain()` moves every pair out** (KR-263; Rust's `HashMap::drain`), with no `Copyable` asked of either half: <!-- test: map_drain, ordered_map_drain, sorted_map_drain -->

```kama fragment
foreach (Entry<string, Session> e in live.drain()) {           // live is empty after the loop, its table kept
    match (give e.intoParts()) { case Parts(key: k, value: s): { archived.put(key: give k, value: give s); } };
}
```

Each pair is moved once, as the owned `Entry` the loop binds, and taken apart by name with `give e.intoParts()` →
`EntryParts::Parts(key:, value:)` (kama has no tuple). The map is **empty after the loop however it ends** — run
dry, `break`, `return` — because the drain is a view that closes its window: the `foreach` holds it and its
destructor drops what the loop did not take (*A `foreach` is the other window*). The table is kept for reuse. The
loop freezes the map, so a `put`/`remove` in the body is refused, and a read is legal and sees exactly the pairs <!-- xfail: map_drain_put -->
not yet taken. `Map` drains in table order, `OrderedMap` oldest first, `SortedMap` smallest key first; `Set`,
`OrderedSet` and `SortedSet` drain their members the same way (`foreach (string k in seen.drain())`), and
`ConcurrentMap.drain()` moves every pair into one `Map`, shard by shard under each shard's lock. Consuming a map is <!-- test: concurrent_map_drain -->
`drain()` and then dropping it, so there is no second, consuming spelling. The grant is the `@viewable` contract
`Drainable<I>` (`std::collections`), as the other iterations are granted.

`Map` is **move-only**: it owns its keys and values (dropping the key + handing the value back on `remove`,
dropping both on overwrite/`clear`/end of life — ASan/UBSan-clean for owning keys *and* values, e.g.
`Map<string, DynamicArray<string>>`). Lookups **borrow** the key (`ref K`), so they don't consume a key you're
holding. Three value accessors form a consistent trio: `get(key:) -> Optional<V>` hands back a **deep copy**
(present only when `V` is `Copyable`); `getRef(key:) -> const ref V` **borrows the stored value in place**, read-only, and `getRefMut(key:) -> ref V` is its writable twin (any `V` —
the accessor that makes a `Map` of move-only values like `Owned`/`Shared`/a collection first-class rather than
write-only; panics on an absent key, so guard with `contains` first, as a map lookup is *partial*);
`remove(key:) -> Optional<V>` **moves the value out** (`None` when absent — reclaim it or discard to drop).
A key that is an inline rvalue — a `string`/number literal or a user-type ctor — is materialized into a temp
automatically, so `m.get(key: 5)` / `m.get(key: Point.make(x: 1, y: 2))` work without binding a local first.

`std::collections` also carries **`Deque<T>`** (a growable ring buffer — O(1) push/pop at both ends) and
**`PriorityQueue<T: Comparable>`** (a binary heap). **Every constructor states which element comes out first**, as a
required `order: PopOrder` — `PriorityQueue.empty(order: PopOrder::SmallestFirst)`, the fit for A* and event
scheduling, or `PopOrder::LargestFirst` — and there is no default one: a queue built the wrong way round would pop in
the wrong order without an error (KR-366). It has the four constructors every collection has: `empty(order:)`,
`withCapacity(order:, capacity:)`, `withAllocator(order:, allocator:)` and `withCapacityAndAllocator(order:,
allocator:, capacity:)`. `push(item:)` and `pop() -> Optional<T>` are O(log n), `peek() -> Optional<T>` (copy, `Copyable`
element) / `peekRef() -> const ref T` (read-only borrow, panics when empty; `peekRefMut()` to mutate in place) read the root O(1). It orders via the element's
`Comparable.compareTo`, is move-only (deep-copies only for a `Copyable` element), and — since its stored order
is not the order it hands elements out — isn't iterable; drain it with `pop`. (It's backed by a `DynamicArray`,
which gained an O(1) `swap(i:, j:)` in-place element exchange.) `view()` borrows that backing array read-only, in
stored order (`borrow q.view() as v { foreach (… in v) … }`), and `order()` says which end comes out first:
together they are a queue's whole state, which a hash or an inspector reads without draining it.
**A round trip is exact.** It serializes when its element does, as `{"order":"SmallestFirst","items":[1,2,4,5,3]}`: the
direction, which a bare array could not carry (a largest-first queue would read back smallest-first and pop in the wrong order),
then the array in stored order, so a loaded queue hashes, pops and breaks ties as the saved one did.
An `items` that is not a heap in that direction is refused as `Malformed` at the element that outranks its parent (`items[3]`). <!-- test: priority_queue_serde -->
It is never re-heapified, because a repaired heap is a different queue from the one saved.

**`SlotMap<V>`** is a generational slot map (Rust's `slotmap`; the ECS entity / asset registry): `insert(value:)
-> Handle` hands back a stable, Copyable `Handle`, and `get(handle:) -> Optional<V>` (copy, `Copyable`) /
`getRef(handle:) -> const ref V` (read-only borrow, panics on a stale handle; `getRefMut(handle:)` writes) / `remove(handle:) -> Optional<V>` (moves out)
all **reject a stale handle** — one whose slot was removed, or removed and reused for a different value —
returning `None` (or panicking on `getRef`) instead of aliasing the new occupant. That's a per-slot generation
counter (odd while occupied, bumped on every insert/remove), so a handle can safely outlive the value it names
and a dangling handle is caught, not a use-after-free. `contains(handle:)`, `length`/`isEmpty`, `clear`, and
`values()`/`valuesMut()` (iterate the live values, copy or borrow) round it out.
**A `Handle` survives a serde round trip** — save a slot map, load it, and every handle a caller stored
elsewhere still resolves to the same value, which is the only reason to hold handles rather than indices.
That is what the wire format is for: it preserves the slot LAYOUT — the per-slot generation array
*including vacant slots*, then the live values in ascending slot order, then the free list as a stack whose
last entry is the next slot reused (`{"slots":[1,2,1],"values":[10,30],"free":[1]}`) — so a hole costs a
generation and no payload, and the size is proportional to the high-water slot count rather than to the live
count. The free list is written because its order is state: it picks the slot the next insert reuses, so a
map loaded and stepped is the map saved and stepped, which replay and rollback rely on. A free list that does
not name every vacant slot exactly once is refused as `Malformed`. Only `len` is derived on read. <!-- test: slotmap_serde_reuse -->
The compact alternative (write only the live values, rebuild dense) was rejected for failing **silently**: a
stale handle could then coincidentally match a rebuilt slot and alias the wrong value, which is the exact
accident the generation check exists to prevent. `Handle` is itself `Serializable`, so the handles a caller
stored travel beside the map; its `index` is an `isize`, which has no wire format, so the wire carries a
fixed-width `int64` and a handle written on one target reads back on another.
<!-- test: slotmap_serde_handles --> <!-- test: ser_graph_slotmap -->

**`SortedMap<K: Comparable<K>, V>` / `SortedSet<K: Comparable<K>>`** are the **ordered** map/set — a **B-tree**
(min-degree 6; peer: Rust `BTreeMap`, C++ `std::map`) keyed by `Comparable.compareTo`, not a hash. They mirror
`Map`/`Set` (`put`/`get`(copy)/`getRef`(in-place borrow, panics absent)/`remove -> Optional<V>`/`contains`/
`length`/`isEmpty`/`clear`/deep `copy`/JSON serde), but keys stay **sorted**, so they add the ordered queries a
hash map can't answer: `first()`/`last()` (min/max key) and `floor(key:)`/`ceil(key:)` (nearest ≤ / ≥). They
list as `Map`/`Set` do, in **ascending key order**: `foreach (K k in m)` (resp. `foreach (K k in s)`), `values()` and
`entries()`, each element a copy, and `range(from:, to:)`, the keys of the half-open window `[from, to)` (empty when
`from >= to`), for map and set alike (serde likewise writes the entries in ascending order). Each walks the tree in
place on a path stack, so listing allocates nothing whatever allocator the map names, and a `@noheap` body may list
one; a list to keep is a loop into a `DynamicArray` the caller names. <!-- test: noheap_sorted_map_listing --> A node holds
its keys and values inline at full fanout, and an internal node holds its child slots in a second box (Rust's and
Abseil's leaf/internal split), each child an `Owned<BTreeNode>` box, so a subtree moves as one owned pointer and the
splits (insert, bottom-up) / borrows + merges + predecessor-swaps (remove) relocate move-only keys **and** values
with ownership intact, allocating nothing but a box. They have the collections' four ctors and their no-room pair
(*Growth that answers instead of trapping*). <!-- test: sorted_map_stress -->
`getRef` forwards an in-place borrow up the tree via the escape checker's chained-ref-return rule (a `fn ref T` may
return a place-returning method call whose receiver roots at `this`). `SortedSet<K>` wraps `SortedMap<K, Unit>`,
as `Set` wraps `Map`.

**`OrderedMap<K: Hashable + Equatable<K>, V>` / `OrderedSet<K>`** keep the third order a map can have: **insertion** <!-- test: ordered_map_basic, ordered_set_basic -->
(Python's `dict`, Java's `LinkedHashMap`, .NET 9's `OrderedDictionary`). Lookup is O(1) as in `Map`, and every walk —
`foreach`, `values()`/`valuesMut()`/`valuesConst()`, `entries()`, serde — goes in the order keys were first put; a
`put` on a present key replaces the value and keeps the place. They mirror `Map`/`Set` member for member (`H` and
`A` included) and add what order answers: `first()`/`last()` (the oldest and newest key, O(1)) and `moveToEnd(key:)`
(an entry becomes the newest, its key and value relocated, not copied) — together an LRU: `moveToEnd` on a hit,
evict `first()` at capacity. The layout is Python's compact dict, entries in order plus a hashed index of their
positions. **`remove` is O(1) and never moves an entry**: it leaves a hole iteration skips. Holes are reclaimed in
exactly two places, so a program chooses when their O(n) cost is paid: an insert that finds the entries full
rebuilds them (in place when at least half are dead, growing otherwise — inserts stay amortized O(1)), and **`compact()`**
does it on demand. `compact()` is `reserve()`'s mirror — one moves a growth, the other a compaction, out of the
`put` that would pay it — so a frame or an audio callback pays neither. There is no positional access (`at(index:)`):
with holes it would be O(n). Serde writes insertion order too: a text-keyed map is a keyed object in the order its <!-- test: ordered_map_serde -->
keys were put (where `Map` sorts them), a repeated key in a document keeps its first position and takes its last
value (a strict reader refuses it), other keys write `Map`'s pair array, and a text-keyed `OrderedMap` merges per key, keeping its order. <!-- test: ordered_map_merge -->

### Custom allocators ✅

A collection's memory source is a trailing type parameter `A: Allocator = GlobalAllocator`. Because it
defaults (default type parameters), `DynamicArray<T>` / `Map<K,V>` / bare `BitSet` are unchanged; the
allocator is opt-in. Every container that manages its own heap buffer carries it: `DynamicArray`, `Map`,
`Set`, `Deque<T, A>`, `FixedArray<T, A>`, `BitSet<A>` (its first type parameter, so a plain `BitSet` is now
the all-defaulted instance), `SlotMap<V, A>`, `OrderedMap<K, V, H, A>`/`OrderedSet<K, H, A>`, and `PriorityQueue<T, A>` (which owns no buffer itself — it
threads `A` to its embedded `DynamicArray<T, A>`). A stateful allocator arrives via a named **`ctor`**:
`withAllocator(allocator:)` for the growable containers, `withAllocator(allocator:, size:)` and
`filledWithAllocator(allocator:, size:, value:)` for the eager `FixedArray`, and `withAllocator(order:, allocator:)` for `PriorityQueue`. The ordered containers thread it
too: `SortedMap<K, V, A>` / `SortedSet<K, A>` push `A` through the B-tree — every node box and child-slot box, the
root included, and the stacks that hold a reserve's spare boxes draw from `A` (via the placement `new(allocator:)`
below), so the whole tree lives in the arena, and once it is dropped `arena.reset()` reuses its region.
An **`Allocator` is a copyable value handle** (the C++ `std::pmr::polymorphic_allocator` / Rust `&Bump` / Zig
`std.mem.Allocator` model), a three-method contract. It is **foundational**, so the `Allocator` contract and the
default `GlobalAllocator` live in the **global prelude** (beside `Comparable`/`Hashable`) — both the collections
*and* the smart pointers name them, and they survive `--no-std`. The concrete strategy types `Arena`/`BumpAllocator`
stay in `std::collections`.

```kama fragment
type contract Allocator for value {
    fn Optional<UnsafePtr> allocate(usize bytes, usize align);  // None on OOM/exhaustion — fallible seam (never panics)
    fn Optional<UnsafePtr> reallocate(UnsafePtr pointer, usize bytes, usize newBytes, usize align);
    fn void deallocate(UnsafePtr pointer, usize bytes, usize align);
}
```

**`reallocate` resizes a block the allocator handed out** and keeps its first min(`bytes`, `newBytes`) bytes. It <!-- test: alloc_reallocate -->
may move the block, and the allocator does the whole job: in place when it can, otherwise a new block, the bytes,
and its old block back. So `None` means what it means for `allocate`, out of memory, and the original block is
then untouched and still the caller's. That is C's `realloc` contract, and Zig's `remap`. `GlobalAllocator` is
`realloc`. An arena's `BumpAllocator` grows the block it handed out last where it stands, by moving its offset,
and otherwise bumps a fresh block and copies. An allocator with nothing smarter to do allocates, copies and
deallocates. A growing `DynamicArray` calls it instead of doing those three steps itself, because a resize can
extend a block or remap its pages where a copy cannot. On Linux the difference was 5× on a megabyte-scale
append (bench `bulk`): freed blocks went back to the kernel, and every round faulted them in again.

**Both halves carry the block's layout** — its size and its alignment (a power of two) — the model Rust's <!-- test: alloc_size_truth, alloc_align -->
`Layout` and Zig's aligned allocation use. `allocate` must return storage aligned to `align`, since a type holding a `Simd` field
needs 16 and an `@align(64)` type needs 64; `deallocate` is handed back **exactly** the layout the block was
allocated with, so an allocator may trust it (a size-class pool keeps no per-block header). The compiler and
the stdlib always pass `sizeof`/`alignof` of what they place, and the object's own layout
(`sizeof(ptr:)`/`alignof(ptr:)`) when a base handle may hold a derived one. The container stores `A alloc` by
value and routes every buffer through `this.alloc.allocate/reallocate/deallocate`; dispatch is a **direct monomorphized
call** (no vtable), so a `GlobalAllocator` (a zero-size handle onto the runtime's allocation funnel, the system
heap) costs nothing. A **stateful** allocator is a small handle pointing into a
**caller-owned `Arena`** (one heap buffer, bump-allocated, `reset()` bulk-frees in O(1)). **The arena must outlive every
store and handle drawn from it, and is checked to.** Rust proves this with `&'bump Bump` lifetimes, which kama has not,
so these are run-time checks, as kama makes one for a `Shared` access. The arena counts the blocks it has handed out and
not had back, and `reset()` and its drop trap while one is live, before a byte is reused or freed. A handle carries the <!-- test: trap/arena_drop_live, trap/arena_reset_live -->
generation its arena had when the handle was made, which moves on when the arena drops, so a handle or an empty store
that outlived its arena traps at its next allocation, even when a new arena holds the record now; an empty store that is <!-- test: trap/arena_handle_outlives, trap/arena_empty_store_outlives, trap/arena_record_reused -->
only dropped calls nothing and runs clean. A store's drop hands its blocks back, so ordinary code never meets a trap; an <!-- test: arena_empty_store_dropped -->
`unsafe fn` that takes a raw block (`allocate`, `Owned.release()`) hands it back with `deallocate` or `Owned.adoptIn`.
A store leaked on purpose keeps its block counted, so its arena's drop traps: a leak into an arena is reported, not
silent. The offset, the count and the generation live in a record apart from the buffer and from the `Arena` value,
which the runtime never frees (a dropped arena's record serves the next arena made), so an arena moves freely with <!-- test: arena_move_handles, arena_in_a_type -->
handles out, and a record passes between threads only through the runtime's lock. The cost is an add and a compare per <!-- test: arena_records_threads -->
allocator call. Up to `0.9.1106` the rule was documented only, and a store returned past its arena's drop read freed
memory. Since Kama has no constructor overloading, a stateful allocator arrives via
a **named `ctor`** (`DynamicArray.withAllocator(allocator:)`), which assigns `alloc` on the value it builds. `Allocator`/`GlobalAllocator` are prelude (global, no import); `Arena` and `BumpAllocator` ship in
`std::collections`:

```kama
import { std::collections::DynamicArray, std::collections::Map, std::collections::Arena, std::collections::BumpAllocator };

fn uint8 main() {
    Arena arena = Arena.make(capacity: 1 << 16);                             // caller-owned; drops last
    DynamicArray<int32, BumpAllocator> xs = DynamicArray.withAllocator(allocator: arena.handle());
    Map<int32, int32, A: BumpAllocator> m = Map.withAllocator(allocator: arena.handle());  // named arg skips H
    // ... fill/use; xs and m draw from the one arena; their drops hand their blocks back; the Arena frees the buffer.
    return 0;
}
```

**Fallible seam (✅ shipped, MCU step 5).** `allocate` returns `Optional<UnsafePtr>` — `None` on OOM/exhaustion,
never panics. Infallible `new` and the direct-`malloc` containers (`DynamicArray`, `Map`, `Set`, `Deque`,
`FixedArray`, `BitSet`, `SlotMap`, `PriorityQueue`) plus the boxed `SortedMap`/`SortedSet` B-tree keep the
pre-step-5 **panic-on-OOM** behavior. Each growing collection grows through one route that checks the request's bytes
with the prelude's `arrayBytes` and answers `std::memory::AllocError` (`NoRoom`, `TooLarge`), and its infallible growth
panics with that answer's message; `new` unwraps the `Optional` via the prelude `unwrapPtr`, and `try new` takes the
same pointer through `ptrOrNull`, the sibling that answers with a null pointer so the failure can become a `None`. The ONE non-panic construction entry is **`try new`** (below); user code that calls `allocate`
directly can `match` on `None` (e.g. a bump/arena that stops at exhaustion instead of trapping — the
game-engine frame-allocator / real-time pattern, not only MCU).

#### `try new` — non-panic construction ✅ (MCU step 5)

`try new T.make(...)` yields
`Optional<Owned<T>>` — `None` when the allocation fails, instead of panicking. It is the single fallible
construction entry (`new` stays the infallible sugar that unwraps-or-panics); there is no parallel
`tryAllocate`.

**`try` accepts exactly what `new` accepts** — they share one grammar rule, so the two spellings cannot
drift: the placement form (`try new(allocator: a) T.make(…)`), the on-type turbofish
(`try new T::<A>.make(…)`), and an interface-element handle (`Optional<Owned<Contract>>`,
`Optional<Shared<Contract>>`) all work. Like `try cast`, it needs a **declared destination** to read
`Some`'s payload type from — a local, an argument, or the function's return type — which is what makes a
fallible factory the ordinary shape.

```kama fragment
Optional<Owned<Box>> b = try new Box.make(v: 7);
match (b) { case Some(value: x): use(box: ref x); case None: { /* OOM — recover, don't trap */ } };

fn Optional<Owned<Mesh>> load(string path) { return try new Mesh.parse(path: give path); }   // return position

// Placement: the block comes from the arena, and `None` is how an EXHAUSTED arena answers — no trap.
Optional<Owned<Shape, BumpAllocator>> s = try new(allocator: arena.handle()) Circle.make(r: 5);
```

When the box has no room the constructor never runs (as in C++, where a null allocation evaluates no initializer),
and a local `give`n to it is dropped there, since nothing else holds it. <!-- test: try_new_given_arg -->
So is a value `try new give v` boxes: the answer is `None`, and `v` is dropped there (Rust's `Box::try_new_in` the
same). <!-- test: new_value_allocator -->
Nor does its argument list: an argument built inline, `Big.make(t: Tok.make(id: 1))`, is made only once the box is
drawn, so a box with no room makes no `Tok`, and one bound to a `const ref` parameter is dropped with the statement. <!-- test: try_new_inline_arg -->
`try new` covers the box, and the box is one allocation: a `Shared`'s counts share its object's block (*Smart pointers*), <!-- test: try_new_shared_arena -->
so a box with no room for both answers `None` and never traps. What the constructor allocates for itself is the
constructor's, as with Rust's `Rc::try_new` and C++'s `new (std::nothrow)`: a `make` that fills a `DynamicArray`
still panics when that array finds no room. A collection's growth is made fallible by the collection's own pair instead:
`tryReserve(n:)` first, then adds within capacity, or for a `FixedArray`, `tryWithAllocator` (*Collections & strings*).
A constructor that answers `AllocError` takes its box with it under `new`, so one `Result` covers both (*Fallible
construction*). A bare
`try new` into a box whose allocator is anything but `GlobalAllocator` is refused, because that block would be released through <!-- xfail: try_new_stateful_bare -->
the wrong allocator. An arena-backed box is built with the placement form
([tests/try_new_arena.kama](../tests/try_new_arena.kama),
[tests/try_new_iface.kama](../tests/try_new_iface.kama),
[tests/xfail/try_new_stateful_bare.kama](../tests/xfail/try_new_stateful_bare.kama)).

#### No-heap subset ✅ (MCU step 5)

A per-region **`@noheap`** function attribute and a whole-program **`--no-heap`** build flag make every
emitter-visible heap allocation a **compile error** — `new`/`try new`, `spawn`/`parallel_spawn` argument <!-- xfail: noheap_new, noheap_try_new, noheap_spawn, noheap_error_box, noheap_interp -->
boxing, error-boxing into `Owned<Error>`, and string interpolation's `Formatter` buffer all funnel through
one gate. Target-independent (composes with `--target embedded`). A `parallel_for` allocates nothing: its chunks run on
the job pool from a record on the frame that waits for them. Starting the pool does allocate, so a program whose `@noheap` <!-- test: parfor_noheap -->
code reaches a `parallel_for` starts the pool before `main` (*Data parallelism*).

**The two answer different questions.** `@noheap` proves a BODY, so it refuses an allocation where it is
written. `--no-heap` proves the PROGRAM, and a program is what its **entry points reach**: `main`, every <!-- xfail: noheap_flag_reached_helper -->
`expose fn`, and every `@foreignEntry` body. A body nothing reaches is not part of it. An allocating helper
nobody calls builds, and so does a stdlib module whose error paths allocate, merely imported. <!-- test: noheap_flag_unreached_helper, noheap_flag_import_uuid, noheap_flag_import_json, noheap_flag_import_hex -->
What a no-heap object promises follows: the reached program never allocates. A build compiles only that
reached program, so an unreached body is not in the object at all (*docs/packages.md*); a `kama transpile`
output, which keeps everything, may still name `malloc` in one. Every no-heap and bare-metal compile gets one
section per function, so the board's link drops unreached code with `--gc-sections` (*docs/targets.md*).

**`@noheap` is transitive**, which is what makes it a proof rather than a lint: a `@noheap` body may not <!-- xfail: noheap_transitive_new, noheap_transitive_deep, noheap_transitive_method -->
call anything that allocates, however many calls away it is, and the diagnostic names the chain
(`tick -> mix -> grow`). Nothing has to be annotated for this — where the compiler can see the callee it
**infers**, so an ordinary un-annotated helper is fine exactly when it is allocation-free
([tests/noheap_chain.kama](../tests/noheap_chain.kama)). Reachability includes **destructors**: owning a <!-- xfail: noheap_dtor_of_local -->
local whose `~T()` allocates allocates, even though the body contains no call. That holds for the drops the <!-- xfail: noheap_field_dtor, noheap_optional_dtor -->
compiler writes itself as well: owning a type whose FIELD frees, or an `Optional` whose payload does, reaches
that free. The call graph is read from the C the build emits, so every call the compiler writes is an edge,
whether or not any source line spells it.

The chain ends at libc, and `GlobalAllocator` is the leaf, unless the program declares a global allocator (below): a container or box drawing from it is <!-- xfail: noheap_container_growth, noheap_container_local, noheap_owned_drop, noheap_flag_container -->
rejected inside a no-heap region, including merely *owning* one (dropping it frees; `free` can block on the
allocator's lock exactly as `malloc` can). **The whole-program `--no-heap` flag applies the same leaf**, so
a no-heap build cannot reach `malloc` through a container either. A reached allocation is reported where it is
written when that is in a body you wrote. Otherwise the diagnostic anchors on the innermost function **you**
wrote, the frame holding the call you can change, and never on a prelude or `std::` body, which would name code
the author did not write and cannot edit. The same container over a **bump allocator** is fine and needs no
annotation: `A` is a type parameter, so `DynamicArray<T, BumpAllocator>` is a different monomorph reaching
a different `allocate` ([tests/noheap_arena.kama](../tests/noheap_arena.kama)) — which is the idiom a
real-time region is expected to use. A **`new` is judged the same way, by the allocator it draws from**: a
placement `new(allocator: a)` takes its block from `a`, so it is legal exactly when `a` is, while a bare
`new` is refused as the libc allocation it is ([tests/noheap_new_bump.kama](../tests/noheap_new_bump.kama)). <!-- xfail: noheap_new --> Under the whole-program flag the region itself must not come from the heap
either: `Arena.make` draws its buffer from `GlobalAllocator`, so a `--no-heap` program backs a `BumpAllocator` with storage it owns.

**The runtime's own C is READ, not declared.** kama ships the runtime headers, so the compiler scans them the
way it scans the C it emits: every `static inline` body is a node in the same call graph, and what a runtime
extern does with the heap is DERIVED. `#` lines are skipped, so **both arms of every `#if` are read** — which
is what makes a no-heap verdict the same on every target, mechanically rather than by anyone remembering to
say so. The scan bottoms out in two leaves. The **allocation funnel** (`kama_alloc`/`kama_realloc`/`kama_free`) is an edge
into the declared pool's entries when a program declares a global allocator, and a heap fact when it does not <!-- test: noheap_pool_fmt, noheap_pool_args -->
— so a pool-backed program may build a string, format a number and read its arguments, all from storage it
owns. A **foreign allocator** — one that hands back a block the program must release through a route the
funnel never served, such as `getaddrinfo` — is a fact **always**, pool or not. <!-- xfail: noheap_pool_resolve -->

Because that verdict is derived rather than declared, it reads the seam as written — so **`std::fs`'s
PATH calls allocate on no target and a no-heap program may use them**: `exists`, `stat`, `rename`, <!-- test: noheap_flag_fs -->
`remove`, `createDir`, `removeDir` and `File.open` in every `OpenMode`, with no pool declared. Windows
converts UTF-8 to UTF-16 into a caller-owned stack buffer to earn that (the heap conversion it replaced
was a fact on Linux and wasm too, since both arms are read). The **directory and whole-file** calls are
not, for reasons of their own and on every target: `readDir` owns a `DIR*`/cursor, `readFile` and <!-- xfail: noheap_flag_fs_readdir -->
`removeDirAll` own a growing buffer, and `createDirAll` takes a `substring` for each parent.

**C the compiler cannot read still declares itself.** An `extern fn` into C kama does not ship is marked <!-- xfail: noheap_heap_extern -->
`@heap`, and a call to it is then an allocation fact like any the compiler writes: `@heap extern fn UnsafePtr
vendor_block_alloc(usize n);`. The mark is on the SYMBOL, so a redeclaration without it does not unmark the
call. An unmarked user extern is unchecked C, as it always was — **unless its C names an allocator the
compiler can see**: a reached `extern fn calloc` is refused whether or not anyone marked it, because the call <!-- xfail: noheap_unmarked_alloc -->
the compiler writes spells the name. `@heap` is refused on anything but an `extern fn`: a body's allocations are seen without <!-- xfail: heap_attr_on_body, heap_attr_on_fnptr -->
it, and a `fnptr` has no C of its own. It is also refused on a symbol **kama's own headers define** — there <!-- xfail: heap_attr_on_runtime_symbol -->
the answer is derived, and a mark would not agree with it but override it: a mark is unconditional, so one
placed on `kama_fmt_i64` would refuse a formatted string whose bytes came from the program's own pool.

`string` is the one **intrinsic** that mints heap, and it is immutable, so every method that "changes" one <!-- xfail: noheap_string_concat, noheap_string_method, noheap_string_copy, noheap_foreach_copy -->
returns a NEW owned string: `a + b`, `concat`, `substring`, `trim*`, `replace`, `toLower`/`toUpper`,
`truncate`, `split` and a deep `copy` are all rejected in a no-heap region. So is `foreach (string s in xs)`,
which yields each element **by value** and deep-copies to do it — `foreach (ref string s in xs)` borrows and
is legal. Reading a string is always legal (`length`, indexing, the predicates), and a string **literal** is
a borrowed view that allocates nothing, so `string tag = "voice";` belongs in a real-time body.

[tests/noheap_realtime_ok.kama](../tests/noheap_realtime_ok.kama) is the standing control for all of this:
a literal, an `InlineArray<T>#(N)` with a `borrow` window and an in-place `sortUnstable`, and a borrowed heap
object — the whole of it legal, with no annotation anywhere but the one attribute.

Where the compiler **cannot** see the callee, the target must **declare** the promise, and the call is
otherwise rejected rather than assumed harmless: a `fnptr` or bound function pointer has no knowable <!-- xfail: noheap_fnptr_call -->
target at all. A **contract member** or **`virtual` method** is different. It is dispatched through a slot, but a
slot holds only a function some vtable the program builds installed there, and a build sees every one of them, so
a call through it is an edge to **every implementer the program defines** — the class-hierarchy analysis that
whole-program C++ compilers and Java JITs use. The call is legal exactly when each of those is, and the refusal <!-- test: noheap_contract_member, noheap_contract_two -->
names the slot it went through and the implementer that allocates: `` `total` -> `Area.area [Blob]` -> <!-- xfail: noheap_contract_impl_slot -->
`Blob::area` -> … ``. The proof is over the program as built, so adding an implementer that allocates
refuses every `@noheap` call through that slot, naming it. Marking the **contract member** `@noheap` states the <!-- xfail: noheap_contract_impl -->
promise once instead: every implementation is then checked against it, exactly as `const fn` already works
on a contract ([tests/noheap_contract.kama](../tests/noheap_contract.kama)). A generic body bound by the <!-- xfail: noheap_generic_bound_alloc -->
contract (`fn measure<T: Area>(T x)`) calls each instance directly, and its chain names the instance as
written, `measure<Blob>`. A virtual call the compiler devirtualizes (a `final` class, a `final fn`, or a
method nobody overrides) is a direct call. One limit is outside any kama build: a host calling an
`expose fn` can hand it a contract value whose vtable it built in C, and that vtable's functions are
unchecked C, like an unmarked `extern fn`.

**A destructor is a slot like any other.** Dropping an `Owned`/`Shared`/`Weak` handle over a **contract** or
a **virtual base** runs the concrete object's `~T()` through the vtable, so the drop is an edge to every
implementer's or subclass's destructor, and it is refused in a no-heap region when any of them frees to <!-- xfail: noheap_drop_contract_box, noheap_drop_contract_box_heap, noheap_drop_virtual_box -->
the system heap — even when the handle's own storage is an arena: `` `Shape.kama_dtor [Circle]` -> `Circle::kama_dtor` ``.
Two declarations state the promise instead of leaving it to the implementers of the day:
`@noheap ~Base()`, which **every subclass destructor is then held to** — a subclass that owns a field which
frees must say so, and is refused when it cannot — and a contract declared **`for value`**, whose <!-- xfail: noheap_dtor_override -->
implementations own nothing and therefore have no destructor to dispatch
([tests/noheap_drop_box_ok.kama](../tests/noheap_drop_box_ok.kama)). A handle over a **concrete** type is
unaffected: its destructor is a direct call the analysis already reads. With a declared pool
(`@globalAllocator`) every implementer's destructor frees into it, so a boxed error builds under <!-- test: noheap_pool_serde -->
`--no-heap` ([tests/noheap_pool_serde.d](../tests/noheap_pool_serde.d)).

The **`fnptr` seam has the same escape, spelled on the signature**: `@noheap fnptr int32 Op(int32 x);` <!-- test: noheap_fnptr -->
makes the promise part of the named type, so every function bound to it must itself be `@noheap` — in <!-- xfail: noheap_fnptr_bind, noheap_fnptr_bind_arg -->
**every** bind position, a local initializer, an assignment, a call argument, a field, a field's default and a
module `static` alike — and a call through such a slot is then legal inside a no-heap region
([tests/noheap_fnptr.kama](../tests/noheap_fnptr.kama)). One direction, as on a contract: a `@noheap`
function may be bound to a plain signature, which constrains only itself. `BindableFunctionPtr<Sig>`
inherits it, because its `Sig` *is* an `fnptr` type. Without this a callback — the shape a real-time
system is built from — had no legal spelling in a `@noheap` region at all.

`@noheap` marks a **body**, so it goes on any declaration that has one: a free `fn`, and equally a <!-- test: noheap_method -->
**method, `ctor`, destructor or operator**. The member forms matter because a real-time entry point is
naturally a method — `synth.fill(…)` — and a destructor is what runs at the end of a real-time scope.
It is rejected where there is no body to gate: on a module `static`, and on the bodyless `extern` forms <!-- xfail: noheap_on_static, attr_on_extern -->
— an `extern "<h>";` and an `extern fn`, whose bodies are C and cannot be checked at all. A **`fnptr`** is
the exception, and by the same property rather than in spite of it: it declares a TYPE for someone else's
body to satisfy, so the promise has somewhere to land (above). `@interrupt` and `@section` remain rejected <!-- xfail: attr_on_fnptr -->
on all three, because they attach to emitted code and a `fnptr` emits only a typedef. `@interrupt` stays
free-function-only (a vector table reaches its handler by symbol, and a member's C name is mangled and
takes a receiver); `@section(".name")` is legal on a free `fn` and a member. The other
attribute a bodyless form accepts is `@linkName("…")` on an `extern fn` — it names a *symbol*, not a
body, and an `extern fn` is the one bodyless form that has one (*FFI — calling C*); on a `fnptr` it is <!-- xfail: linkname_on_fnptr -->
rejected, as it is on an ordinary `fn`, whose C name is kama's to choose. <!-- xfail: linkname_on_fn -->

```kama fragment
@noheap fn int32 tick(int32 n) { /* new / "${x}" / spawn here is a compile error */ ... }

type value Mixer {                                     // ...and the same gate on a member
    @noheap public fn int32 fill(int32 n) { ... }      // the natural spelling for an audio callback
}
```

#### Global allocator — `@globalAllocator` ✅

Every heap block a kama program's C obtains, resizes or releases goes through one funnel, the runtime's `kama_alloc`/`kama_realloc`/`kama_free`,
and that includes each box, container buffer, string, error box and a held `spawn`'s arguments. It defaults to the platform
allocator. A program replaces that default with a **declaration**:

```kama fragment
import { std::concurrent::Atomic };

@globalAllocator type resource Pool implements GlobalHeap {
    InlineArray<uint64>#(4096) storage;   // storage the program owns
    Atomic<int32> lock;                   // every field starts at zero
    Atomic<usize> bumped;
    Atomic<usize> head;
    public unsafe fn Optional<UnsafePtr> allocate(usize bytes, usize align) { … }
    public unsafe fn Optional<UnsafePtr> reallocate(UnsafePtr pointer, usize bytes, usize newBytes, usize align) { … }
    public unsafe fn void deallocate(UnsafePtr pointer, usize bytes, usize align) { … }
}
```

`GlobalHeap` has the same three members as `Allocator`, and it is a separate contract because the two are different
things. An `Allocator` is a **handle**: there are many of them, stored in containers and copied. `GlobalHeap` is
**the heap**: there is exactly one, and only the funnel calls it. The default `A`, `GlobalAllocator`, is a handle
onto the funnel, so it follows the declaration with no change. A bare `DynamicArray<T>` draws from the pool.

**One instance, process-wide.** The compiler emits `Pool kama_global_allocator = {0};` once, in the entry
translation unit, and every translation unit and every isolate calls into it. A block allocated in one isolate may
be freed in another ([tests/global_allocator_isolates.kama](../tests/global_allocator_isolates.kama)). The
declaration is held to rules that follow from that: <!-- test: global_allocator_pool, global_allocator_isolates -->
- **At most one** per program. <!-- xfail: global_allocator_two -->
- **A `type resource`, not generic, implementing `GlobalHeap`.** The heap has identity and must not be copied, and
  the contract is what promises the funnel its three members. <!-- xfail: global_allocator_value, global_allocator_generic, global_allocator_no_contract -->
- **No constructor and no field initializer.** The instance is a C global, and nothing runs before `main` to
  construct it (an MCU has no hook for that either). It starts as zero bytes, so a pool is designed to begin at
  zero: an empty free list, and nothing bumped yet. <!-- xfail: global_allocator_ctor, global_allocator_field_init -->
- **Fields follow the sharing-seams rule**, because every isolate writes the same object. Each field is an
  `Atomic`, a deeply `immutable` value, raw storage (`UnsafePtr`), or an `InlineArray`/`Simd` of scalars. A plain
  `usize` would be written without synchronization. <!-- xfail: global_allocator_mutable_field -->
- **A pool may not reach the funnel.** Once a pool is declared, the funnel *is* the pool, so a pool that draws from
  `GlobalAllocator`, or from anything that allocates through it, calls itself. It is refused in every build, and the <!-- xfail: global_allocator_reaches_itself -->
  diagnostic names the cycle.

**Reaching the instance — `global::<Pool>()`.** The pool is the only object that knows what the program has
allocated, so a program can ask it: `global::<Pool>()` is a place (`ref Pool`) naming the one instance. It is the one form
for every declared instance, a bare-metal board's clock as much (*Building* below); until `0.9.881` it was `globalHeap`.
<!-- test: global_allocator_reach, global_allocator_reach_units -->

```kama fragment
@globalAllocator type resource Pool implements GlobalHeap {
    Atomic<isize> live;                                       // blocks out and not yet returned
    public fn isize liveCount() { return this.live.load(); }   // …published by the pool, like any method
    …
}

isize n = global::<Pool>().liveCount();
```

The type argument names the declared allocator and is checked against it, so the dependency is written at the
call site rather than resolved silently. Naming a type that is not the declared one is refused, <!-- xfail: global_allocator_reach_wrong_type -->
and so is the call in a program that declares none. <!-- xfail: global_allocator_reach_undeclared -->
The result is the pool's ordinary surface: a private field stays private through it. <!-- xfail: global_allocator_reach_private -->
`Pool` itself obeys the file rung like any other name, so a pool read from another file is `export`ed and
`import`ed there. A `fn ref Pool` of the program's own may return the place — it roots in static storage
(see *Writing a collection in kama*, place-returning methods).

**No-heap.** `@noheap` and `--no-heap` keep one meaning: *never reaches the system heap*. With a declaration, the
funnel is the pool rather than the system heap. Every allocation the no-heap gate would refuse becomes a call into
`GlobalHeap::allocate`, and the pool's own body decides. A pool over storage it owns therefore makes boxes,
containers, strings and error boxes legal under both — and, because the runtime's own C is read rather than
marked, that reaches the runtime too: a pool-backed program may format a number and read its arguments. <!-- test: noheap_pool_fmt, noheap_pool_args -->
A pool that calls a `@heap` extern is refused, and the chain runs through the pool <!-- xfail: global_allocator_noheap_heap_pool -->
(`tick -> GlobalHeap::allocate -> Pool::allocate`). `--no-heap` still refuses whatever the declaration does not
cover: a `@heap` extern reached from anywhere, a slot call it cannot see through, and **a foreign allocator**,
which no declaration can excuse — the pool never handed that block out, so it cannot take it back. <!-- xfail: noheap_pool_resolve -->

The sanitizer leg's layout check (`KAMA_ALLOC_CHECK`) wraps whichever implementation is active, so a declared pool
is held to the same promise as the default: every `deallocate` receives exactly the layout its block was allocated with.

#### Foreign entry points — `@foreignEntry` / `@callerThread` ✅

A function handed to C as a callback may run on a thread kama did not create: an audio render callback,
a completion port, an RTOS ISR. Every module `static` is **per isolate** (`_Thread_local`, see *Module
statics*), so on such a thread a static holds only its **declared initialiser** — never a value some
isolate assigned — and a mixer that keeps its buffer in a static reads silence. The program compiles and
runs. That is the failure this pair exists to make a compile error, and it is a **declaration, not an <!-- xfail: foreign_entry_static_read -->
inference**, because the compiler genuinely cannot know: `kama_run_loop` is `while (tick(state)) { }` and
calls back on the calling thread, CoreAudio's render callback does not, and nothing in either signature
says which. The threading contract of a C API is knowledge only the seam author has.

- **Every `fnptr` type handed to an `extern fn` must carry one of the two.** `@callerThread` says the C
  API calls back on the calling isolate — `qsort`'s comparator, a run loop's tick — and nothing changes.
  `@foreignEntry` says it may run on a thread kama did not create. A bare signature at the crossing is <!-- xfail: foreign_crossing_undeclared -->
  refused, so is a bare function name handed over with no `fnptr` type to carry the contract at all, <!-- xfail: foreign_crossing_bare_name -->
  and a signature claiming both is a contradiction. <!-- xfail: foreign_crossing_both --> `@callerThread` on an
  ordinary body describes no crossing and is refused; it belongs on a `fnptr` type or an `expose fn`. <!-- xfail: callerthread_on_body -->
- **A callback FIELD of a `type extern value` is a crossing too**, and it is judged at the **bind** —
  wherever the kama function lands in the field, through the type's constructor or by field name — <!-- xfail: foreign_callback_in_extern_struct, foreign_callback_field_assign -->
  because a C-layout type exists for one reason, to match a C header, so the construction route cannot
  matter. This is the shape real C APIs use: WebGPU, CoreAudio and miniaudio all take their callback
  inside a descriptor struct, which is exactly where a callback runs on a thread kama did not create. At
  the bind rather than at the field's declaration, because a descriptor a program only ever RECEIVES
  from C holds no kama function, and an annotation that drives no check is worth nothing. An `fnptr`
  field on an ORDINARY type is a kama callback table, invisible to C, and declares nothing. <!-- test: foreign_callback_ok -->
- **Every route into C is asked, not just the argument.** An ordinary kama type carrying a callback is
  judged where it CROSSES, since the bind into it was legitimate — the walk reaches the callback through <!-- xfail: foreign_callback_in_plain_struct -->
  fields and through a raw pointer, whose pointee is named. And a callback handed BACK — an `expose fn`
  returning one, bare or inside a value — crosses as surely as one passed in, with no call site for the <!-- xfail: foreign_callback_expose_return -->
  argument check to watch, so the `expose` boundary asks. Its PARAMETERS are not asked: a callback
  arriving from C is C's own function pointer, and C owes kama no contract for it.
- **`@foreignEntry` names a region, and the region is checked.** Every function bound to a
  `@foreignEntry` signature — at any bind position — and every body that carries the attribute itself is
  a root, and the region is the root plus everything it reaches, over the same call graph the no-heap
  proof walks. Inside it, **reading a module `static` that is assigned anywhere outside the region is an
  error**, reported at the read with the chain from the root: that read can only ever see the <!-- xfail: foreign_entry_static_read, foreign_entry_static_transitive, foreign_entry_via_fnptr_bind -->
  initialiser. Assigning a static inside the region is fine (per-thread scratch), reading a `comptime` is
  fine (a C `static const`, one object for every thread), and a `@callerThread` callee is not a region <!-- test: foreign_entry_ok -->
  at all. The state a callback needs travels through the pointer the C API hands it — `UnsafePtr` in,
  one `unsafe fn` at the seam to turn it into a `ref`, and everything downstream is safe and typed,
  `Atomic<T>` fields included.
- **The attribute on a body is the declared escape** for a pointer handed to C by a route no bind can
  see — placed in raw memory, registered later — the same role `@noheap` on a `fnptr` plays for
  allocation. A descriptor struct is no longer such a route: it is a bind, and it is checked (above).

#### Recoverable regions — `@onPanic(recover: <constant>)` ✅

A panic — a bounds miss, a narrowing or arithmetic fault, division by zero, a bad shift, a float cast,
`panic`, `assert`, out of memory — terminates the process, and in a real-time callback it does so from a
thread the player cannot see: the mixer dies and the game goes silent. `@onPanic` names a **region** that
**recovers instead**: the fault leaf still writes its message (a glitch stays visible on stderr), every frame
between the fault and the region drops what it owns, and the region returns the value it declared. The mixer
glitches and degrades. <!-- test: onpanic_bounds, onpanic_nested, onpanic_void -->

```kama fragment
@foreignEntry @noheap @onPanic(recover: 1)      // a C loop's tick returns 1 to keep running
fn int32 tick(UnsafePtr state) { … }             // any panic inside, at any depth, returns 1
```

- **The region names its own value**, because no default is right: a C loop's tick returning `1` continues, so
  a zero would end the very loop the region was meant to save. `recover:` takes a constant: a literal, or a case
  with no payload of the region's own return type, so a region whose result is an `Optional` recovers to <!-- test: onpanic_recover_case -->
  `Optional::None` and its caller needs no number set aside to mean "failed". A case that carries a payload has <!-- xfail: onpanic_recover_case_payload -->
  nothing to be built from, and a case of another type is no value of the region's. A `void` region takes <!-- xfail: onpanic_recover_case_other -->
  none, and a value-returning one must give it. <!-- xfail: onpanic_missing_recover -->
- **A recovery runs the destructor of everything the frames it leaves own**, in every body the region reaches: <!-- test: onpanic_destructible_local, onpanic_destructible_callee -->
  locals and by-value parameters, temporaries and values in flight to a call, the fields a constructor has built, <!-- test: onpanic_ctor_half_built, onpanic_slot_destructible_local -->
  the windows they hold (a closing view rolls back), the copies an element loop has placed in a container's spare <!-- test: onpanic_std_copies, onpanic_frame_gaps -->
  capacity or a fixed array, and a `new`'s block (a `try new`'s too) before the box adopts the object built in it. <!-- test: onpanic_new_box -->
  A field a constructor's prologue builds (its type's `default`, its own initializer) counts from the line that <!-- test: onpanic_ctor_fill -->
  builds it, before the next is built, and a value is never dropped before it is built. What the initializer holds <!-- test: onpanic_generated_fill_inflight -->
  while it runs counts too, in a generated `T.default()` and a reader's declared values as in a written constructor.
  A `slot` an `out` argument fills counts once the call has returned, so a callee that faults before its fill leaves
  nothing to drop.
  A constructor's `this` counts whole from the moment every field holds a value, and is then dropped through its
  destructor, as a constructor's abandoning `return` drops it (*Fallible construction*); a derived constructor's base
  counts from `this.base`'s install, as C++ destroys a base built before the derived constructor threw. What a derived
  `Deserializable` reader, a merge and an object graph's walk hold is dropped too: the key in hand, the value being <!-- test: onpanic_serde_oom, onpanic_graph_oom -->
  built (its `@field(default)` values as each is built, and not the field whose read faulted, which holds nothing <!-- test: onpanic_serde_built -->
  yet), a merge's commit log, a graph's table of nodes. So is what the runtime draws before a panic of its own. <!-- test: onpanic_runtime_oom -->
  Each body a region reaches keeps a frame record of its owners in a per-thread chain, which the
  recovery walks newest first before it lands: kama's own chain, so it works where the toolchain's unwinder does not
  (wasm, MSVC's C, bare metal). A body no region reaches keeps none, and a program with no region is unchanged. So a
  region may allocate and own; `@noheap` beside it is the author's choice, for a callback that must not allocate. <!-- test: onpanic_not_noheap -->
- **A region writes only what it owns**, so a recovery leaves nothing half-written that outlives it. State comes in
  by value and goes back through the return value, which `recover:` fills on a fault (`recover: Optional::None`), or
  behind an `UnsafePtr`, where `unsafe` vouches for it. Refused, each with the reason and the way out:
  - a writable `ref` parameter, as `out` is. An `Atomic` is the exception, whole at every instant, and so is a <!-- xfail: onpanic_ref_param -->
    synchronized handle (`Locked`, `ReadWriteLocked`, `ConcurrentMap`, `Waker`), whose writes are made under a lock
    a fault is never recovered from (below);
  - a writable view, at any depth of an input (inside an `Optional`, a field of a `type view`, a receiver's), and an <!-- xfail: onpanic_writable_view, onpanic_view_in_optional -->
    iterator that writes (`DynamicArrayIterMut`, `MapValueIterMut`, any view that implements `IteratorMut` or hands <!-- xfail: onpanic_iter_mut_input -->
    out a writable place);
  - a method region that writes its receiver in place. A `const fn` region reads it and a `give fn` region owns it, <!-- xfail: onpanic_method_writes_receiver -->
    each judged as an input;
  - an input that carries a writable `Shared` or `Weak` in any field, element or payload, by value or by `const ref`: <!-- xfail: onpanic_shared_input -->
    a copy of the handle is a second name for the caller's object. A `Shared<immutable T>` passes, as does a `Shared` <!-- test: onpanic_inputs -->
    the region makes itself. Where a type hides what it holds the rule is `Sendable`'s, so the verdict stays local: a <!-- xfail: onpanic_contract_input -->
    contract value passes only when its contract requires `Sendable` of every implementor, a class others may extend <!-- xfail: onpanic_bindable_input -->
    only when it declares `Sendable` (which each class extending it is then held to), and a `BindableFunctionPtr` <!-- xfail: onpanic_extensible_input -->
    never does;
  - a write to a module `static` in any body the region reaches with recovery on, named with the chain, however it <!-- xfail: onpanic_static_write -->
    is reached: a mutating method or a `ref` loop on it, a function or method that hands out its place, a `borrow` <!-- xfail: onpanic_static_ref_fn, onpanic_static_ref_method, onpanic_pool_write -->
    of one of its elements or fields, a constructor the region runs, and `global::<T>()`, the program's one pool or <!-- xfail: onpanic_static_borrow_alias, onpanic_static_ctor_write -->
    board clock, which is a static by another spelling. A destructor and a body C can enter run with recovery off
    (below), so no recovery stops one of their writes part-way, and they may write one; so may anything through an
    `UnsafePtr` static, the vouched way out.

  Rust's `UnwindSafe` draws the same lines (`&mut T` is not unwind safe, `&T` is when `T` is, an `Rc<T>` only over a
  `T` with nothing to write) and leaves them advisory; here they are the gate.
- **No park inside a region**: a recovered panic is a longjmp, and one across a fiber switch would land on another
  fiber's stack, so a region that reaches a `join`, a `Fiber`'s drop or a `scope`'s close, a call through a function <!-- xfail: onpanic_park_join -->
  value included (it reaches every function bound to its signature), is refused with the chain <!-- xfail: onpanic_fnptr_scope_join -->
  in every program, since a child may hold pointers into the frame that started it, which the longjmp leaves; <!-- xfail: onpanic_scope_join -->
  (KR-3 decision 15), and so, in a program that runs fibers, is one that makes a socket call or waits on a channel. <!-- xfail: onpanic_park_socket, onpanic_park_channel -->
  In a program that runs none neither is a park, and a region may make one. <!-- test: onpanic_socket_no_fibers, onpanic_channel_no_fibers -->
- **An isolate's entry may be a region, and is then the isolate's boundary**: a panic ends the isolate, and the join <!-- test: onpanic_isolate_result -->
  raises it again or answers it as a `Result` (*Isolates — An isolate that panics*). Its gate is the isolate's: the
  static, input and wait rules above are a region's, which a boundary is not, and a boundary has no other use.
- **Regions nest** (each saves the previous slot), and the slot is **per thread**, so a foreign audio
  thread's region never sees another isolate's. A region is a *body*, a function's or any method's (an enum's <!-- test: onpanic_enum_region -->
  or an adapter's too, whatever it returns): on a `fnptr` type, a constructor or a destructor it is refused. <!-- xfail: onpanic_on_fnptr -->
- **Recovery crosses only frames the gate proved: never a drop in progress, never C.** A panic raised while a
  destructor runs inside a region is not recovered, and the process ends as it would with no region. A destructor's <!-- test: onpanic_drop_ok -->
  owner still counts the value as live, so recovering there would drop it again: through `0.9.1107`, a panic in an <!-- test: trap/onpanic_drop_panics, trap/onpanic_arena_drop_panics -->
  element's destructor during `xs.clear()` gave two elements four destructor runs, and in an arena a use-after-free.
  A destructor reached through a `fnptr`, a contract member or a virtual method is reached like any other. <!-- test: trap/onpanic_slot_drop_panics -->
  The same holds for a body C can enter: an `expose fn` (an `@interrupt` handler is one), a `@foreignEntry` body, a
  function bound to a `@callerThread` or `@foreignEntry` signature, and the `@globalAllocator` pool's three entries, <!-- test: trap/onpanic_pool_fault -->
  which the allocation funnel calls. Each turns recovery off for its extent, however it <!-- test: trap/onpanic_callback_fault -->
  is reached. A `qsort` comparator that faulted used to be recovered through `qsort`'s own frames, and an interrupt
  handler that faulted on bare metal would have left handler mode by a longjmp. The rule is C++'s (destructors are
  `noexcept`) and Rust's (a panic in a drop while unwinding, or at an `extern "C"` frame, aborts). A destructor that
  returns turns recovery back on, so a fault after it is recovered as before. The cost lands only in a program that
  declares a region, and only in the destructors a region reaches and the bodies C can enter: every other body carries
  a guard the C compiler folds away in a release build (a load and a branch at `-O0`).
- **A region takes no `out` parameter**, a method no more than a function: a recovered panic returns before the body <!-- xfail: onpanic_out_param, onpanic_method_out_param -->
  fills it, and the caller would read a hole as a value. The return value, which `recover:` fills, is the region's output
  on that path. So `recover:` is held to what a `return` of it would be (in range, of the right kind), and a region <!-- xfail: onpanic_recover_range -->
  returns a value, not a place: after a fault there is no place to hand back. <!-- xfail: onpanic_recover_place -->
- **std's containers stay sound when user code they call faults mid-update.** A `hash()`, an `equals()` or a `compareTo()`
  that panics while a `Map`, `Set`, `OrderedMap`, `OrderedSet`, a sort, a `PriorityQueue` or a search is mid-update is <!-- test: onpanic_map_user_panic, onpanic_ordered_user_panic -->
  recovered like any fault. It may leave the container logically wrong (a key not put, or put but not found) and may <!-- test: onpanic_order_user_panic -->
  leak, but every element it reports is there, once, and it grows and drops whole. The container is the caller's, behind
  the region's pointer, so a recovery drops none of it, and each is written to be safe at the call itself, a stricter
  bar than Rust's "minimal exception safety".
- **A panic while this thread holds a lock that may write its value is not recovered**, wherever the region stands: <!-- test: trap/onpanic_lock_window -->
  the value is shared by every handle, so a recovery would leave it half-written for the next window (*`Locked`*). The
  line `kama: not recovered: this thread holds a lock …` follows the panic's own, and the process ends. A shared window <!-- test: onpanic_shared_window -->
  cannot write its value and does not stop a recovery, as Rust poisons an `RwLock` only in write mode. A `borrow` that
  names one lock through two handles traps before it takes either, so that trap is recovered, with no lock held. <!-- test: trap/onpanic_lock_group_twice -->
- **The process-level panic hook does not run** for a recovered panic: the region's declared recovery *is*
  the handling, and `setPanicHandler`'s hook keeps its contract of running only when the process is about
  to terminate. <!-- test: onpanic_handler_not_run -->
- The mechanism is `setjmp`/`longjmp`. `<setjmp.h>` is hosted-only, so the runtime includes it — after its feature-test <!-- test: onpanic_with_os_seam -->
  macros, so a region never costs a Linux build the OS seam — and builds its recovery path only for a program
  that declares a region; every other program is
  untouched. On wasm this rides emscripten's `setjmp` support; on `--target embedded` the toolchain must
  supply the header (newlib does).

### Allocator-aware `new` / `Owned<T, A>` / `Shared<T, A>` / `Weak<T, A>` ✅

Heap-*boxed* objects draw from an allocator too: `Owned<T, A: Allocator = GlobalAllocator>`,
`Shared<T, A>`, and `Weak<T, A>`. A bare `new T.make(args)` is unchanged (`A` defaults to `GlobalAllocator` → the
system heap); a **placement** form `new(allocator: a) T.make(args)` draws the block from `a` and stores the handle in
the box, so its dtor releases through the **same** allocator — letting a boxed object live in a caller-owned
arena, its bytes reclaimed in bulk at `reset()` once it is dropped:

```kama
import { std::collections::Arena, std::collections::BumpAllocator };
type resource Node { int32 v; public ctor make(int32 v) { this.v = v; } }

fn uint8 main() {
    Arena arena = Arena.make(capacity: 1 << 12);                  // drops last (outlives the box)
    Owned<Node, BumpAllocator>  n = new(allocator: arena.handle()) Node.make(v: 42);
    Shared<Node, BumpAllocator> s = new(allocator: arena.handle()) Node.make(v: 7);   // pointee AND ctrl from the arena
    // n/s's drops hand their blocks back to the arena's count; the Arena frees the region.
    return 0;
}
```

**A value already made is boxed with `new give v` or `new copy v`** — moved in, or copied — where a constructor's <!-- test: new_value_global, new_value_allocator -->
result would be, with the placement list and under `try` as the constructor form is:

```kama fragment
Owned<Device, Mem> d = new(allocator: m) give device;      // any `D: Device`, in the program's memory
Optional<Owned<Device, Mem>> t = try new(allocator: m) give device;
Owned<Point> p = new copy origin;                          // a plain value is boxed as a copy
```

It fills every box the constructor form fills: a handle over the value's own type or over a contract it implements, an
`Owned` or a `Shared` (one block with its counts), on the global heap or from an allocator; a primitive or a `string`
into a contract handle as where it is handed. A plain value is copied in (`new give p` is refused for `new copy p`), a <!-- xfail: new_value_plain_give, new_value_not_copyable, new_value_wrong_element -->
move-only one moved (its source is then gone, as after any `give`), and a field is not given out of its owner here <!-- xfail: new_value_use_after_move, new_value_give_field -->
either. The marker is what tells a value from a type, so a call's result is bound to a local first:
`new(allocator: m) makeDevice()` reads as the constructor form. Rust writes `Box::new_in(v, a)`, C++
`std::allocate_shared<T>(a, std::move(v))`, Odin `new_clone(v, allocator)`; through `0.9.1072` kama had no spelling
for it, and a library holding any implementation of its contract in a program's allocator did it in an `unsafe fn`.

The allocator must be spelled on the box type (`Owned<T, A>` / `Shared<T, A>`, explicit over implicit — a
`new(allocator: BumpAllocator)` into a box spelled `Shared<T>` is a compile error). Any `A` but `GlobalAllocator` <!-- xfail: new_alloc_shared -->
**requires** the placement form. A bare `new` draws from the global allocator while the box releases through `A`, <!-- xfail: new_bare_stateful -->
so it is a compile error even for a stateless `A`, since the two families would meet only by accident. For <!-- xfail: new_bare_stateless_custom -->
`Shared`/`Weak`, the pointee and its control block are **one** block drawn from `A`, and every handle carries
its own copyable `A` value (copied through `copy()`/`downgrade()`/`tryUpgrade()`), so whichever handle observes
`strong == 0 && weak == 0` — even a `Weak` that outlived its `Shared` — frees the block through the right
allocator; once a ref-counted graph is dropped, `arena.reset()` reuses its whole region. With allocator-aware `new`,
**`SortedMap`/`SortedSet`** (whose B-tree nodes box through `new`/`Owned`) thread `A` through their full
`SortedMap<K, V, A>` / `SortedSet<K, A>` form (every node box, the root included, placement-`new` from `A`). **Interface-element** boxes (`Owned/Shared/Weak<Contract, A>`, e.g. `Shared<Shape,
BumpAllocator>`) draw from the allocator the same way: the type-erased fat handle (`{obj, vtbl[, ctrl]}`) grows a
by-value `A alloc` + pointee `objsize`, so the block (for a `Shared`, the counts and then the pointee) is drawn from `A` and freed through it
— completing allocator coverage for **every** box (concrete and contract-erased). Default-`GlobalAllocator`
interface boxes are byte-identical to before (they keep the plain intrinsic macros). One design limit:
object-graph serialization (`@generate` `Shared`/`Weak`/`Owned` edges) is **`GlobalAllocator`-only** — a graph
edge spelling a stateful `A` is rejected at compile time (deserialize has no allocator on the wire). <!-- xfail: graph_alloc_iface -->

## Smart pointers ✅ (triad → prelude/built-in ✅ — embedded, always in scope, no `import`)

The smart-pointer triad `Owned`/`Shared`/`Weak` is **prelude / built-in — always in scope, no `import`**.
RAII-over-GC *is* the language (every `new T.make(args)` already targets a `HeapOwner`, and the compiler
special-cases the triad throughout: `HeapOwner`/`Deref`, never-null checks, drop insertion, ctrl-block layout),
so the ownership triad is as fundamental as `int` or `UnsafePtr` and shouldn't require an import. "Built-in" means
**always-available, not rewritten in C**: they stay **kama-defined** (RAII `resource`s over `Deref`/`HeapOwner`,
refcounting in kama), loaded as part of the prelude like the primitive `Hashable`/`Equatable` conformances.

The compiler adds only what a library can't express: the type-erasure (fat pointer + vtable) that makes
`Owned<Shape>`/`Shared<Shape>` over a **contract** work, `new T.make(args)` heap placement into any `HeapOwner<T>`,
and — because it *is* their emitter — direct manipulation of their internals (ctrl blocks, shell-adopt,
ownership transfer) in the emitted C of the serialization graph lowering, so that machinery leaks **no** public
`__`-methods onto the triad.

`Owned<T>` — unique heap ownership (= Rust `Box` / C++ `unique_ptr`), zero overhead, **move-only**,
**auto-deref**, RAII-freed. The kama surface stays pointer-free; the raw pointer is confined to the library.
Use it for heap objects, recursive data structures, and polymorphic ownership.

```kama fragment
Owned<Counter> c = new Counter.make(start: 40);     // `new` heap-boxes the ELEMENT type
c.bump();  int32 n = c.get();                        // auto-deref: . reaches the pointee
Owned<Counter> d = c;                                // MOVE: c is now empty (moved-from)
fn Owned<Node> make(int32 v) { return new Node.make(id: v); }   // inline `new` in return/arg position — factory, moves out
```

Move-only: copying/initializing/returning an `Owned` transfers ownership and invalidates the source, so the
pointee is freed exactly once (RAII, with the pointee's destructor).

**The foreign boundary — `adopt` in, `release()` out.** `HeapOwner<T>`'s `ctor adopt(UnsafePtr<T> raw)` is
how ownership *enters* kama from a host API (Rust's `Box::from_raw`); **`unsafe fn UnsafePtr<T> release()`**
is how it *leaves* (`Box::into_raw`): it hands back the raw block and empties the handle, so the
destructor frees nothing. That is the one sanctioned way for a value to outlive the frame that made it —
hand it to the host's own userdata slot in one `unsafe fn`, borrow through it in the callback via a
`ref T` parameter, and `adopt` it back to destroy. It is *not* a way to own through a raw pointer inside
kama: a `static` will not hold a resource and a raw element will not be dropped or called through (see
*The raw seam*). An `Owned<T, A>` over a custom allocator releases the same block; the host must give
it back to `adoptIn` with that allocator, or free it as the allocator would. `Shared<T>` has no `release()`:
its control block makes the ownership a count, not a pointer, so there is nothing a host could hold.
<!-- test: owned_release -->

**A box that keeps a header: `HeapHeader<H>`.** `Shared<T>` keeps its counts in the same block as its object, so <!-- test: try_new_shared_arena, alloc_size_truth, alloc_align, heap_header_box -->
making one is one allocation — the layout of Rust's `Rc`, Swift's objects and C++'s `make_shared` — and a make and
drop costs about 40% less than two blocks did (16.7–19.1 ns against 28.2–29.5, an 8-byte object on an M4). A heap owner says it keeps a header with `implements HeapHeader<H>`, and `new` then
draws one block laid out `[pad][H][T]`: the `H` immediately before the object, with a pad only when `T`'s alignment
exceeds `sizeof(H)`. `adopt` receives the object's address as always and finds its header at `raw - sizeof(H)`; `new` <!-- xfail: heap_header_resource, heap_header_not_owner -->
leaves the header's bytes for `adopt` to write, so `H` is a `type value` of plain data, `adopt` still allocates nothing,
and only a heap owner may declare one. The owner
frees the whole block, which starts `round_up(sizeof(H), alignof(T))` bytes before the object, is that many bytes
plus the object's, and is aligned to the larger of the two alignments. Its sacrifice is the one Rust and
`make_shared` make: a `Weak` that outlives the last `Shared` keeps the whole block, not only the counts, until it
goes. It reads the layout as the `Shared` would have: from `T`, or, for a class, through the vptr, which only
construction writes (Swift frees an object after `deinit` by the type pointer in its header the same way).

**From an `Owned` to a `Shared`: `Shared.from(owned:)`.** A hand-off moves a handle into its own type only. An <!-- test: shared_from_owned -->
`Owned`'s block holds its object alone, with no room in front for a `Shared`'s counts, so becoming a `Shared` means a
new block. `Shared.from(owned: give o)` is that one route (Rust's `Rc::from(Box<T>)`): it draws a block from the box's
own allocator, moves the object's own bytes into it, and gives the old block back without a drop. That is one allocation
and a copy of `sizeof` the object, not of what it owns, since a `DynamicArray` field moves as its pointer and lengths.
It works for a box over a contract too, and out of memory panics, as `new` does. A bare `give` refuses rather than allocate: <!-- xfail: handoff_owned_to_shared, handoff_owned_to_shared_iface -->

```kama fragment
Owned<Mesh> m = new Mesh.load(path: p);        // built and changed while it has one owner
m.normalize();
Shared<Mesh> s = Shared.from(owned: give m);   // now shared
```

The other hand-offs between two handles over one element are refused with what they would take. A `Shared` never <!-- xfail: handoff_shared_to_owned, handoff_weak_to_shared, handoff_shared_to_weak_give -->
becomes an `Owned`, because it may have other holders. A `Weak` becomes a `Shared` only through `tryUpgrade()`, and a
`Shared` becomes a `Weak` only through `downgrade()`. A box never changes the allocator its block goes back to, so an <!-- xfail: handoff_cross_allocator -->
`Owned<T, BumpAllocator>` is not an `Owned<T>`.

**Where an adopted block comes from, and where it goes back.** A bare `new T.make(…)` into any `HeapOwner<T>` — <!-- test: box_basic, box_dtor, rc_basic -->
the stdlib's or one you write — draws the block from `GlobalAllocator` with `T`'s layout, so the owner's
destructor returns it there, with the object's own layout read before the drop: `usize n = sizeof(ptr: this.p);
usize a = alignof(ptr: this.p); drop(ptr: this.p); GlobalAllocator.make().deallocate(pointer:
cast<UnsafePtr>(this.p), bytes: n, align: a);`. Not libc `free`: kama's heap goes through one funnel that a
program may replace, and the sanitizer leg checks every release against the layout its block was allocated with.

```kama
type resource World { int32 x; public ctor make() { this.x = 0; } }
unsafe fn UnsafePtr<World> install(Owned<World> w) { return w.release(); }   // the host's userdata now owns it
unsafe fn void teardown(UnsafePtr<World> raw) { Owned<World> back = Owned.adopt(raw: raw); }   // dropped here
```

**Ownership hand-off — `give` / `copy`.** When a *named* owned value is handed off — in an initializer,
assignment, argument, or return — an explicit marker states the intent, uniformly in all four positions:
**`give`** moves (invalidates the source), **`copy`** retains (`Shared`/`Weak`) or duplicates. **Every owning
kind is movable**; what varies is whether it is *also* `Copyable` and what a *bare* hand-off defaults to.
`Owned` is move-only — a bare hand-off moves, and `copy Owned` is an error (it's unique). `Shared`/`Weak` <!-- xfail: copy_owned -->
are `Copyable` and declare `bare: copy`, so a bare hand-off **retains** (refcount++); `copy` is the explicit
retain, and **`give` still moves the handle** — the ref transfers and the source is consumed (this is how a <!-- xfail: contract_handle_give_moved -->
`Shared` returns from a factory without a spurious retain/drop). A `value`/primitive just copies. A fresh
`new`/constructor/call result needs no marker. Smart pointers also **pass by value**: the callee *owns* the
argument and drops it at function end — `fn int32 use(Owned<T> p)` consumes it (`use(p: give x)`), `fn int32
peek(Shared<T> s)` retains it (`peek(s: x)`, `x` stays valid). A handle given on some paths only is dropped on the <!-- test: contract_handle_give_ok -->
others, since the `give` empties it. A store into a handle builds its value before it drops the old one, so <!-- test: handle_store_reads_target -->
`p = pass(q: give n, k: p.get(k: 0))` reads `p` first.

```kama fragment
Owned<Counter> b = give a;   // explicit move (a consumed)
Shared<Counter> t = s;       // copy/retain (default) — both valid
Shared<Counter> u = copy s;  // explicit retain (same as bare); `give s` moves the handle (s consumed)
```

*(`copy` of a collection is a deep copy — a fresh buffer, element-wise: a bitwise-copyable element is copied
memberwise, a `Copyable`-resource element is deep-copied via its own `copy` ctor. A resource element that is not
`Copyable` is rejected. `give` of a collection **moves** the buffer.)* <!-- xfail: copy_resource_coll -->

Reading a value after `give` moved it is **a compile error** — including out of a declaration's initializer, <!-- xfail: use_after_move_string_init -->
and including an element-slot store `v[i] = give s`, <!-- xfail: use_after_move_string_elem_slot -->
and a variant payload `E::V(f: give s)`. <!-- xfail: use_after_move_string_variant -->
Those three are spelled out because "uniformly" above is a claim about the hand-off SHAPE as much as about
the type, and it was true of `string` in only some of the shapes until `0.9.436` — with nothing here able
to tell, since the fixtures tested the site and tested the type but never the intersection.

**`this` is a named value.** In a method it names the receiver the CALLER owns, so the method may hand off <!-- test: this_receiver_handoff -->
`copy this` (into a local, an argument, a return, a payload), and a bare hand-off takes the type's bare
default, but it never moves the receiver: `give this`, or a bare hand-off that would move, is refused. <!-- xfail: this_give_in_method, this_bare_handoff -->
In a named ctor `this` is the value under construction, the ctor's own, and `give this` hands it back. Only its
`return` may (`return give this;`, `return Result::Ok(value: give this);`): giving it anywhere else would hand on <!-- xfail: ctor_give_this_arg, ctor_give_this_local, ctor_give_this_fallible -->
the value the caller is about to receive, so the caller gives the constructed value instead (`eat(h: H.make())`).

**A ternary hands off one arm, so each arm is the hand-off.** `c ? a : b` over a type that owns something <!-- test: ternary_owning_arms -->
chooses between values; it never bit-copies one. Where it is handed off, a named arm carries the marker the
same value would carry alone: `string label = useName ? copy name : copy fallback;`. A fresh arm, such as a
literal, a call or a constructor, needs no marker: `useName ? copy name : "anonymous"`. A bare named arm takes
its type's bare default when that default leaves the source alive: a `Shared` retains, and a
`Copyable(bare: copy)` resource copies. Otherwise the arm is refused, and so is a `give` in any arm. <!-- xfail: ternary_handoff_bare_named, ternary_arm_give, ternary_arm_move_resource -->
A ternary runs one arm, so a move there would leave the value moved on one path and live on the other. That is
the "moved on some paths" error an `if` gets. A move nested deeper in an arm, such as `f ? wrap(s: give a) : …`
or the right side of `&&`/`||`, is judged the same way. <!-- xfail: ternary_move_in_arm, shortcircuit_move_rhs -->
Where the ternary is borrowed instead of handed off, it is a place it reads: the receiver of a `const fn`, a
`const ref` argument, a `match` subject (its bindings are `const`), an operand, the collection a by-value `foreach`
walks, the place a `borrow` names (`borrow (c ? a : b) as r`, with `r` `const`). `(useName ? name : fallback).length()` reads <!-- test: ternary_foreach_place, borrow_ternary_place -->
the chosen string where it lives and copies nothing, and so does one over a type C holds by value: two `int32`s, <!-- test: ternary_borrow_value_arms -->
two value structs. A fresh arm there is held in a temporary, which is dropped only if that arm ran, and a
marker there is refused as on any other sub-expression. <!-- xfail: ternary_arm_copy_borrow -->
A ternary yields one of its arms, handed off or as a place, so its arms are one type; a class and a class derived <!-- xfail: ternary_place_mixed_types, ternary_handoff_mixed_types, ternary_borrow_arm_types -->
from it are the base, and two handles over them the base's handle. <!-- test: ternary_base_derived_arms -->
**A ternary place is read and never written.** It is one of two places, and each check kama makes on a write names
one: a view freezing its host, two arguments of one call, `const`, a `match` subject an arm still reads. So a write
through it is refused, wherever it is: a call that is not `const`, a `ref` argument, an assignment to it or into a <!-- xfail: ternary_write_receiver, ternary_write_ref_argument, ternary_write_assign -->
field or element of it, a compound assignment, `++`/`--`, a `foreach ref`, an iterator the loop advances, and a <!-- xfail: ternary_write_field, ternary_write_element, ternary_write_compound, ternary_write_increment -->
`give fn`. `if`/`else` writes the one chosen: `if (c) { a.add(item: 5); } else { b.add(item: 5); }`. `const` is <!-- xfail: ternary_write_foreach_ref, ternary_foreach_iterators, ternary_write_give_fn, ternary_place_const_arm -->
deep here as everywhere, so a non-`const` call through a ternary of two handles is refused too, while <!-- xfail: ternary_write_handle -->
`Shared<Pane> h = c ? a : b;` hands one off and `h` writes. This is Swift's rule ("result of conditional operator
'? :' is never mutable"); of the other memory-safe languages, C# and Rust write through a conditional only with each
arm marked as a reference, and Rust then needs its borrow checker to judge it.
A read through it is judged against both arms, since either may be the one read: a `ref` argument to either arm <!-- xfail: ternary_read_receiver_ref_arg, ternary_read_receiver_elem_arm, ternary_read_const_ref_elem_arg -->
beside it in one call, a view of either written in that call, a write to either arm in a `match` arm that binds <!-- xfail: ternary_read_const_ref_view_arg, ternary_read_const_ref_two_refs, ternary_match_subject_write -->
the subject's payload, and a write to either while a `borrow` holds the `?:`. A `?:` is a place only when both arms <!-- xfail: ternary_match_subject_ref_arg, ternary_match_subject_retag, ternary_borrow_freezes_arms -->
are, so `borrow (c ? a : mk()) as r` is refused as a borrow of a value is. <!-- xfail: ternary_borrow_alias_write, ternary_borrow_value_arm -->
Two fresh arms make a value, which is written as a call's result is: `(c ? mk() : mk()).add(item: 1)` adds to the <!-- test: ternary_fresh_arms_write, ternary_fresh_value_from_place -->
one it built, and `(c ? a : b).snapshot().add(item: 1)` to what a `const fn` built from the place. An arm read
through something `const` is as `const` as that, so `(c ? h.handle() : g.handle()).add(item: 1)` over two `const` <!-- xfail: ternary_fresh_handle_arms_const -->
holders is refused, and a `base.` field is a place like any other field of `this`. A value is not a place, so <!-- xfail: ternary_base_field_arms_write -->
assigning to one is refused: `(c ? 1 : 2) += 3`, as `f() = 5` is. <!-- xfail: assign_ternary_value, assign_call_result -->
`this` in a member is an arm like any other, the object it names in a type that owns nothing too, and so is a <!-- test: ternary_this_arm, value_this_arm -->
store of it, `o = this`. A contract value beside an object implementing that contract is the contract, the object <!-- test: contract_arm_choice -->
borrowed as one.

**A value-producing `match` hands off one arm the same way.** A named owning value in an arm carries its <!-- test: match_arm_handoff -->
marker, whether it is a local from outside the `match` or the arm's own binding: `case A: copy t;`,
`case Some(value: x): give x;`. A bare named arm takes its type's bare default only when that default leaves
the source alive, as a ternary arm does; otherwise it is refused. <!-- xfail: match_arm_bare_named, match_arm_bare_binding -->
Unlike a ternary arm, an arm may `give`: every arm's moves meet at the end of the `match`, as an `if`'s
branches meet, so a value given in one arm and not another is the "moved on some paths" error an `if` gets.
So is a store whose right side gives its own target away on some paths only (`x = match (k) { case A: <!-- xfail: store_target_some_paths -->
{ s = eat(l: give x); := L.make(v: 3); } case B: L.make(v: 2); }`): whether to drop the old `x` would be a run-time
question. Given on every path or none, the store knows. <!-- test: store_target_every_path -->
A value-producing `match` may also be assigned to an existing binding or field of any type, `string` included.
It takes its type from where it stands, so as a receiver or an indexed operand, which name none, it is refused: <!-- xfail: match_receiver_untyped -->
bind it to a typed local first. Handed to a contract parameter, each arm is borrowed as that contract, for <!-- test: contract_arm_choice -->
writing unless the parameter is `const`, so a `const` object is an arm only of a `const` one. <!-- xfail: match_contract_arm_const -->

**Move-only `resource` values + the `Copyable` contract.** A **`type resource`** value (it owns something, or
has identity) is **move-only**: a bare named hand-off *moves* (the source is consumed, its destructor
suppressed), so its heap is freed exactly once — a silent copy is never emitted (that would double-free).
`give` is optional emphasis; `copy` is an error unless the type opts in. A `resource` **opts into copy** <!-- xfail: copy_value -->
**nominally** — `implements Copyable<This>(bare: …)` (the prelude contract `Copyable<T is This> { ctor copy(ref T source); }`)
plus a **public `copy` constructor** (a lone `copy` ctor without the `implements` does *not* make a type
copyable). It is a **`ctor`** because a copy *is* a new object — the same reason a self-returning `static fn`
is rejected as a disguised constructor; the source is *borrowed* (`ref This`), since copying never consumes <!-- xfail: self_returning_static_fn -->
it — and borrowed **mutably**, not `const ref`, because a *retaining* copy bumps a refcount reached through
the source and const is deep (the write is refused through a `const ref`, raw pointer or not). The `copy` <!-- xfail: copy_const_ref_retain_write -->
ctor must spell that `ref` itself: a parameter's ref-constness is part of the signature (below, *const ref*), <!-- xfail: copy_const_ref_signature -->
so `ctor copy(const ref This source)` does not conform even when it never writes through the source. That costs
nothing at the call: a `Copyable` resource element still copies out of a `const ref` container, since the one <!-- test: copy_resource_const_ref -->
copy funnel casts the const place. Copying never consumes
it. Opting in **requires declaring the bare-hand-off default**: `Copyable<This>(bare: give)` (a bare hand-off moves)
or `Copyable<This>(bare: copy)` (a bare hand-off deep-copies). A marker (**`give x`** / **`copy x`**) always
overrides the default; there is no "ambiguous — must annotate" error. Because `copy`/`give` are markers only
in expression position, they're **contextual keywords** — usable as member names, so the opt-in ctor is
literally named `copy`.

```kama
import { std::collections::DynamicArray };

type resource Res implements Copyable<This>(bare: copy) {   // a bare hand-off deep-copies
    DynamicArray<int32> items;
    ~Res() { }
    public ctor make() { this.items = DynamicArray.empty(); }
    public ctor copy(ref Res source) { this.items = copy source.items; }     // the Copyable ctor
}
fn uint8 main() {
    Res a = Res.make();
    Res b = copy a;   // deep copy — a stays valid, b has its own buffer
    Res c = give b;   // move — b consumed
    Res d = a;        // bare — follows the declared default (here: deep-copy)
    return 0;
}
```

**Auto-deref — the `Deref<T>` / `DerefMut<T>` contracts.** The standard smart pointers forward member
access to their pointee (`ptr.method()`/`ptr.field` reach the held `T`). Any type can opt into the same
**auto-deref** by implementing the prelude contracts — the `implements` is the explicit gate:

```kama fragment
type contract Deref<T>    for value, resource { const fn const ref T deref(); }   // the read-only place
type contract DerefMut<T> for value, resource { fn ref T derefMut(); }           // the writable place
```

When a member isn't found on the wrapper itself, it resolves on the pointee `T` and is called through a
place into the pointee: **`derefMut()`** when the type implements `DerefMut<T>` and the receiver is
mutable, else **`deref()`**, which is a `const fn` returning a `const ref T` — so a `const ref Owned<T>`
reaches its pointee's `const fn`s, and a type implementing only `Deref<T>` forwards reads and refuses a
write or a non-const call through it. Resolution is recursive, so deref chains: `a.n` with `A: Deref<B>` and <!-- xfail: deref_readonly_call, deref_readonly_write -->
`B: Deref<Counter>` is `Counter`'s `n`, one place per step, and a step through `deref()` makes every step after <!-- test: deref_chain -->
it read-only, a `DerefMut<T>` further down notwithstanding. A handle handed where an object down its chain is <!-- xfail: deref_chain_readonly_call, deref_chain_readonly_write -->
wanted (a `ref T` or `const ref T` argument, a contract value) is dereferenced the same way, and a writable
borrow through a read-only step is refused. The places `deref()` and `derefMut()` hand out root at <!-- xfail: deref_chain_readonly_borrow -->
`this`, so they are bound by the same second-class-borrow rules as `ref T operator[]` (no lifetimes
needed). This is how a smart pointer is written as an ordinary `resource` (RAII + move-only come free)
rather than a compiler intrinsic; `Owned`/`Shared` implement both halves. A field or method of the wrapper <!-- test: handle_pointee_field_name, deref_pointee_method_name -->
that the site may not name is not found there: `s.c` on a `Shared<Inner>` is `Inner`'s `c`, though `Shared`
keeps a private `c` of its own, which its own methods still reach, and `w.peek()` on a wrapper with a private
`peek` calls the pointee's, or one further down the chain. Where nothing further down has a member of the name <!-- xfail: deref_chain_private -->
that the site may name, the last one that has it is refused as private, <!-- xfail: handle_private_field, deref_private_method -->
as Rust's field lookup and method probe do. A rule that judges the call (what it writes, what it holds) reads <!-- xfail: deref_pointee_method_write -->
the pointee's method too.

```kama
type value Point { public int32 x; public int32 y; public const fn int32 sum() { return this.x + this.y; }
                   public ctor make(int32 x, int32 y) { this.x = x; this.y = y; } }
type value BoxP implements Deref<Point>, DerefMut<Point> {
    Point inner;
    public ctor make(Point p) { this.inner = p; }
    public const fn const ref Point deref() { return this.inner; }
    public fn ref Point derefMut() { return this.inner; }
}
fn uint8 main() {
    BoxP b = BoxP.make(p: Point.make(x: 30, y: 12));
    int32 s = b.sum();   // auto-deref -> Point__sum(BoxP__derefMut(&b))  (42)
    int32 x = b.x;       // auto-deref -> BoxP__derefMut(&b)->x           (30)
    b.x = 1;             // a write goes through `derefMut()`; with only `Deref<Point>` it is refused
    return 0;
}
```

**The give/copy behavior matrix.** **Every owning kind is movable**; a bare hand-off follows the kind's
default (a `Copyable` type must declare it with `bare:`), and an explicit marker overrides. The rule is
uniform across all four hand-off positions — **initializer, assignment, argument, return** — and a *fresh*
rvalue (`new`/constructor/call result) never takes a marker.

| kind | bare hand-off | `give` | `copy` |
|---|---|---|---|
| primitive / `value` | **copy** (cheap) | copy (a value's move is a copy) | copy (redundant, allowed) |
| `Owned<T>` (unique) | **move** | move (emphasis) | ⛔ "is unique" |
| `Shared<T>` (ref-counted) | **retain** (strong++) | **move** (transfer the handle) | retain (explicit) |
| `Weak<T>` (weak ref) | **retain** (weak++) | **move** (transfer the handle) | retain (explicit) |
| collection (`FixedArray`/`DynamicArray`/`string`) | ⛔ marker required | **move** (buffer) | **deep copy** (fresh buffer) |
| plain `resource` (move-only value) | **move** | move (emphasis) | ⛔ "opt into `Copyable`" |
| `Copyable` resource (has a `copy` ctor) | its declared `bare:` default | move | **deep copy** via `copy` |
| collection of `Copyable` elements | ⛔ marker required | move | **deep copy** (element-wise `copy`) |
| `enum` whose payload owns | **move** | move (emphasis) | **deep copy** when every payload copies (variant-wise), else ⛔ naming the payload |

A marker on a fresh rvalue is an error. Move tracking is compile-time: reading a moved value, moving out of a <!-- xfail: handoff_fresh -->
field/element, and a conditional move that is still live at scope exit are all rejected — there is no runtime <!-- xfail: move_in_loop_break_maybe -->
drop flag. **Assigning a moved local gives it a value again**, and every later use is sound; the old value is <!-- test: move_reassign -->
dropped only if it is still live, so a `give` before the assignment, or one on its right side
(`r = wrap(r: give r)`), leaves nothing to drop:

```kama fragment
one.add(item: give t);              // t is moved…
t = Tree::Node(kids: give one);     // …and holds a value again
```

A local moved on only some paths cannot be assigned: whether to drop its old value would be a run-time question. <!-- xfail: move_reassign_maybe -->
A handle over a contract (`Owned<Shape>`, `Shared<Shape>`) can, since a `give` empties it: its drop is right on <!-- test: contract_handle_give_ok -->
every path. A handle over a type is a value like the rest, and is refused the same way. <!-- xfail: move_reassign_maybe -->
Moving, inside a loop, a value declared outside it is allowed only when every path back to the loop's start — the <!-- xfail: move_in_loop, move_in_loop_partial, move_in_loop_continue -->
end of the body, and each `continue` — assigns it again; otherwise the next pass would move it a second time. A
`break` carries its state out of the loop, so a local moved before a `break` and live at the loop's own exit is
moved on some paths only. A `while` or `for` condition runs before every pass, so a value it moves is held to the <!-- xfail: loop_cond_move, loop_cond_move_for -->
same rule, and since the loop ends on a failed test it is moved after the loop (`while (eat(b: give w)) { w = …; }`); <!-- xfail: loop_cond_move_after -->
a `do … while` condition is a pass's last step, so nothing can give a value it moved a new one before the next. <!-- xfail: loop_cond_move_dowhile -->
<!-- test: loop_cond_move_rearm -->
An `out` parameter, once filled, is held to the same rule. <!-- xfail: out_param_given_in_loop -->

**Filling a hole inside a loop is the mirror rule.** A hole is a `slot`, an `out` parameter or a local given away. A fill
(an `out` argument, or an assignment) drops nothing, since nothing is there, and that is decided once, where the fill is
written. So a hole of a type with a drop, declared outside a loop and filled inside it, must be a hole again — given
away — on every path back to the loop's start, or the next pass would fill it over a live value that nothing drops. <!-- xfail: out_fill_in_loop, hole_assign_in_loop, hole_given_assign_in_loop -->
Leaving the loop after the fill, by `return` or `break`, is the usual shape; filling it and giving it away on every pass <!-- test: out_arg_holes, out_fill_give_loops -->
is the other. A primitive written on every pass drops nothing and is not held to it. A loop's condition runs on every <!-- xfail: out_fill_loop_condition -->
pass, so it may fill no hole at all, and a `for` update clause is judged where it runs, after the body. <!-- xfail: out_fill_for_update_live -->

**Shadowing is a compile error — kama has none.** A binding may not take the name of a parameter, an <!-- xfail: shadow_param, shadow_field, shadow_enclosing -->
enclosing-scope local, or an in-scope field of the enclosing type (C#-aligned; one name = one binding within
any live scope — keeps both name resolution and move tracking unambiguous). **Every** binding is covered,
not just a declaration —
a `for` counter, a `foreach` variable and a `match` payload binding are each refused the same three ways. <!-- xfail: binder_shadow_for_local, binder_shadow_foreach_local, binder_shadow_foreach_param, binder_shadow_foreach_field, binder_shadow_match_local, binder_shadow_match_field -->
Nor may a binding take the name of a **function, type, module `static` or module constant in scope** — <!-- xfail: shadow_function_local, shadow_function_param, shadow_function_field, shadow_type_local, shadow_extern_own, shadow_sibling_imported, shadow_module_const_local, shadow_module_static_field, shadow_module_const_imported -->
declared in its file or imported into it — and with nothing implicit in scope (KR-87) that needs no exception. "In scope" is what a use is held to, so a <!-- test: binding_scope_per_file -->
sibling file's private name, a sibling's export this file does not import, and a dependency's file-private
`extern` are free to take: a call to any of them from here is refused as not visible. A **field** is a binding too: it is <!-- xfail: mod_sibling_private, mod_sibling_unimported, extern_undeclared -->
reachable bare in its type's methods, so it is held to the same rule, and may not share a name with a <!-- xfail: field_method_same_name -->
method of its own type. The **language's names** — `Optional`, `Result`, `Owned`, `Ordering`, the core
contracts, every name the prelude declares — are in every scope like `string`, so no binding and no <!-- xfail: reserved_binding_name, reserved_type_name -->
declaration may take one.
A pattern's *label* names the variant's field and is unrestricted (`case V4(a: o1)`); it is the binding
beside it that must be fresh.
Sibling scopes may reuse a name freely (they never coexist), whatever binds it — two sequential `for` loops <!-- test: local_scope_sibling_match, local_scope_sibling_foreach, local_scope_for_init, local_scope_sibling_const -->
over `i` are ordinary, because the counter dies with its loop.
A *parameter* sharing a field's name — the `this.x = x` constructor idiom — is
allowed; a static method has no `this`, so a local there can never shadow a field, and neither exemption is
narrowed by the rule above. A `foreach` or `match` binding in a static method or a constructor is that <!-- test: static_binding_field_name -->
binding wherever its name is written, whatever field its type declares, and a bare field name in a static
method is refused for its missing `this`. <!-- xfail: static_field_bare_name -->

`Shared<T>` — ref-counted shared ownership (= C++ `shared_ptr` / Rust `Rc`). **Copyable**: each copy retains
(refcount++), each drop releases, and the pointee is destroyed when the **last** handle goes away. Over a contract <!-- test: contract_handle_collection -->
too, as is a `Weak`, so a `Copyable` bound takes one and `DynamicArray<Shared<Src>>` walks by value.

```kama fragment
Shared<Tex> a = new Tex.make(id: 7);
Shared<Tex> b = a;     // retain — a and b share one Tex (both valid)
b.use();  int32 n = a.id;
// a, b drop in RAII order; the Tex is freed exactly once, with the last handle
```

`Weak<T>` — a non-owning weak reference to a `Shared<T>`'s pointee. It does **not** keep the pointee alive, so
it **breaks reference cycles** that `Shared` alone would leak. You can't dereference a `Weak` (it may be
dead) — **upgrade** it with the checked `tryUpgrade()`, which returns an `Optional<Shared<T>>` you must
`match` on, so the dead case is impossible to ignore:

```kama fragment
Weak<Tex> w = s.downgrade();                  // make a weak ref from a Shared (does not keep Tex alive)
int32 id = match (w.tryUpgrade()) {           // -> Optional<Shared<Tex>>
    case Some(value: up): up.id;                     // alive: use the upgraded Shared
    case None: -1;                            // dead: the cycle-safe path
};
```

**A value being dropped is already dead to its `Weak`s.** While the last `Shared`'s destructor runs, `tryUpgrade()`
answers `None` — so a destructor that upgrades a weak back-edge to its own value (an observer, a parent pointer) can <!-- test: shared_teardown_upgrade -->
never hand out a `Shared` to memory about to be freed. Rust's `Weak::upgrade` answers the same way.

**The last `Shared` can take its value back out with `give s.intoInner()`**, a `give fn Optional<T>`. It consumes the <!-- test: shared_into_inner, shared_into_inner_race -->
handle; the one whose release is the last gets `Some(value)`, and any other gets `None`, the value living on in the handles
that remain. When every holder calls it, exactly one gets the value, even on several isolates at once. A `Weak` cannot
upgrade afterwards, since the value has left its block, which stays only for the `Weak`s. This is Rust's
`Rc::into_inner`, and `Locked.intoInner`'s shape. It is also how a long chain is let go without one level of recursion
per link: a destructor that loops, taking each next link it holds the last handle to and unlinking that link's tail
before letting it go, so dropping the link does not recurse. <!-- test: shared_into_inner_chain -->

```kama fragment
Optional<Shared<Link>> at = this.unlink();                       // in ~Link(): take the tail
bool more = true;
while (more) {
    more = false;
    match (replace(place: ref at, with: Optional::None)) {
        case Some(value: s): {
            match (give s.intoInner()) {
                case Some(value: link): { at = link.unlink(); more = true; }   // the last handle: keep going
                case None: { }                                                   // someone else's: theirs now
            };
        }
        case None: { }
    };
}
```

A contract box and a box of an extensible type have no `intoInner()`: the object behind them may be a different type <!-- xfail: shared_into_inner_contract, shared_into_inner_extensible -->
than the box names, which a move out by value would cut short (Rust's `T: Sized`). Such an object goes when its last
`Shared` is dropped.

**Two handles to one value cannot pull its storage out from under each other.** Two `Shared` handles to one value are
two names the place rules cannot tell apart, so kama checks at run time what they check statically, with Swift's model.
A conflict traps, in every build, naming both sites:

```kama fragment
Shared<Core> b = a;
borrow a.first() as x {   // a window: an access to the value for its extent
    b.grow();             // TRAP at grow's `this.items.add` — "made at …:2 … (core.kama:9)"
}
```

What the model counts:
- **What an access is to.** An access is to a stored field of an object a `Shared` may hold: the `T` of a
  `Shared<T>`, a class boxed into a `Shared<Contract>`, and their bases and subclasses. The object may be reached
  through `this`, a `ref`, or a handle. A field's own internals, such as `items`' buffer, are covered by the access on
  the field. <!-- test: shared_exclusivity_precise -->
- **Instant accesses.** A field write is an instant access.
- **Accesses that last a call.** A call handed a field's interior is an access for the call's length: a non-`const`
  call on a field, a `ref` or `const ref` argument, and a view minted for the call. Arguments are evaluated before it
  begins, so `this.items.add(item: this.items.length())` is legal. <!-- test: shared_ref_into_heap, shared_field_box_replaced, shared_view_argument -->
  The access is to each object the place or the view is in, so one a call or a constructor hands back is in what its <!-- test: call_access_forwarder_method, call_access_forwarder_free, call_access_forwarder_ctor -->
  `ref` and view arguments hand it, and a `?:`'s or a value `match`'s in each arm's, as a hold's is (below): <!-- test: call_access_forwarder_ternary, call_access_forwarder_match -->
  `gv(v: m.pass(v: a.view()), b: b)` and <!-- test: call_access_forwarder_ref_method, call_access_forwarder_ref_free -->
  `gr(p: ref passFreeR(p: ref a.at(i: 0)), b: b)` trap where the callee grows `a`'s value through `b`, and so do <!-- test: call_access_forwarder_ok -->
  `gv(v: m.pass(v: a.view()).slice(from: 0, count: 1), b: b)` and `Win.over(v: a.view()).growThen(b: b)`, where <!-- test: call_access_forwarder_receiver -->
  the view a forwarder hands back is a call's receiver. <!-- test: call_access_forwarder_view_receiver -->
- **Accesses that last a window.** A window (`borrow`, `foreach`, a borrowing `match`) is an access for its extent.
  Through a handle, it is to the whole value, because a place a method returns is opaque at the call. <!-- test: shared_borrow_mutation, shared_borrow_field_write, shared_borrow_match, shared_method_window, shared_this_alias -->
- **Accesses that last until a call or an assignment begins.** A place reached before something else runs (*Functions*)
  is held while it runs: a compound assignment's place over its right side, a user operator's included, and over the
  arguments after it a place a `ref`, `const ref` or contract argument hands the callee, what a view argument reads (a
  view a constructor or an enum case builds included, `Win.over(v: a.view())`, `Optional::Some(value: a.view())`), a
  bare `string` a read-only intrinsic is handed, an element receiver and a view receiver. A place is held in each
  object its path leads to, however deep (`this.sh.at(i: 0)` in `this` and in the value `this.sh` holds), a place or
  a view a call hands back in what its `ref` and view arguments hand it, a free function's, a generic one's and a
  method's alike (a handle among them, `ref o.sh`, in the value it holds too; `m.pass(p: ref a.at(i: 0))` in `a`'s
  value, not the local `m`), a view a view's method hands back in what that view reads, an element of a view in what
  the view reads (`a.vm()[0]`, and `(c ? a.vm() : d.vm())[0]` in what both arms' views read), a `?:` in the objects of both arms and a value `match` in those of every arm, a block
  arm's `:=` value included, one an arm yields from its own payload binding in what the binding holds while the <!-- test: match_arm_handle_view_held, match_arm_handle_view_call, match_arm_handle_view_ok -->
  subject is that arm's variant (`case Some(value: h): h.view()`, with `h` a second handle, in a nested `match`'s arm <!-- test: match_arm_handle_view_nested -->
  too; the subject a name or an element of a list, `arr[0]`, and one on any other subject is refused), and a place <!-- test: match_arm_handle_view_element -->
  in a named constructor or a destructor as anywhere but in that body's own <!-- xfail: match_arm_handle_view_temp -->
  `this`. A method that skips its own checks because its object was clean on entry
  checks them while it holds a place, which may be in its own object through a handle. So
  with `b` a second handle to `a`'s value, `a.at(i: 0) += b.grow()` traps at `grow`'s write, which would free the <!-- test: shared_hold_compound, shared_hold_this_compound -->
  storage the place is in, as `put(p: ref a.at(i: 0), v: b.grow())` and `a.atV(i: 0).add(by: b.grow())` do, and <!-- test: shared_hold_ref_arg, shared_hold_receiver, shared_hold_view_arg, shared_hold_contract_arg -->
  `a.rowAt(i: 0).ia[1] = b.grow()`, whose `InlineArray` is reached before the value runs. One <!-- test: shared_hold_builtin_store -->
  handle, named, is refused when it compiles; a copy of it handed to a callee is a second handle, met when it runs. <!-- xfail: compound_rhs_shared_receiver -->
  A place reached through a contract does the same, since the object a contract value borrows may be a `Shared`'s whenever a <!-- test: contract_shared_place, contract_param_place -->
  class implementing it may be: `g.slot(i: 0) += a.grow()` with `g` a `Shared<Slots>`, and `k.slot(i: 0) += b.grow()` <!-- test: contract_shared_window, contract_param_window -->
  with `k` a `Slots` parameter, trap, as does a window through either; with no such class, nothing is held. <!-- test: contract_place_access_ok -->
  A contract argument holds the place it was made from for the call's length, as a `ref` one does: `viaC(s: o.sc, <!-- test: contract_arg_call_access, contract_arg_call_element -->
  o2: o2)` traps where its callee replaces `o.sc` through `o2`, and so does one made from an element the callee grows. <!-- test: contract_arg_call_ok -->
  A place that cannot move is not held (`this.n += o.bumpN()`), and reading the value meanwhile stays legal. <!-- test: shared_hold_sound, shared_hold_hoisted -->
  Nor is a place whose one way to move is the replacement of the box it is in: a field of the object a `Shared` or
  an `Owned` holds (`a.items`, `this.sh.items`) or an element of an `InlineArray` there (`o.sh.ia[1]`), or that box
  handed over as the object it holds (the receiver of `this.sh.firstPlus(…)` and of a contract's `o.sc.get(…)`, <!-- test: shared_box_check_inline_elem, shared_box_check_contract_recv -->
  `ref this.sh` to a `ref H`). Where it is reached, the box's pointer is read, and where it is used, compared: a box
  another handle replaced meanwhile traps there, before the place is used, even if its old object lives on elsewhere,
  since the check sees the replacement and not what it freed. A field named bare is `this.` that field, here as <!-- test: shared_box_check_bare_field, shared_hold_bare_field, shared_window_bare_field -->
  everywhere (`sh.n += other.replaceSh()`, `items[0] += other.grow()`). A call through the <!-- test: shared_hold_box_field, shared_box_check_through -->
  box among the arguments (`this.st.log.add(item: this.st.nextId())`) and a write of that object in place through <!-- test: shared_box_check_pointee, shared_box_check_owned, shared_box_check_compound -->
  another handle (`a.items.add(item: b.grow())`) meet nothing. With one handle a method of an object further out is <!-- test: shared_box_check_string, shared_box_check_operator, shared_box_check_packed -->
  refused there, since by its signature it may replace the box (`Owned<O> o; o.sh.items.add(item: o.replaceSh())`, <!-- xfail: box_outer_owned_write, box_outer_owned_compound -->
  `o.sh.ia[1] += o.replaceSh()`), as is a later argument that replaces the box, with no `Shared` at all (`put(p: ref <!-- xfail: box_inline_elem_one_handle, owned_inline_elem_arm_move -->
  a.ia[1], v: …)`, the second argument replacing an `Owned<H> a`).
  A place a method hands back is held in its whole value, as a window through a handle is, so meanwhile any write to that value
  through another handle traps, one that moves nothing included (`s.at(i: 0) += bump(h: s)`, `bump` writing `s.n`). <!-- test: shared_hold_copy_arg -->
  <!-- test: shared_hold_box_arg, shared_hold_string_arg, shared_hold_inner, shared_hold_free_fn, shared_hold_ctor_arg, shared_hold_dtor, shared_hold_user_op -->
  <!-- test: shared_hold_freefn_handle, shared_hold_freefn_view, shared_hold_ternary -->
  <!-- test: shared_hold_clean_body, shared_hold_deep, shared_hold_view_ctor, shared_hold_view_variant, shared_hold_view_receiver, shared_hold_bitwise -->
  <!-- test: shared_hold_fwd_method, shared_hold_fwd_bitwise, shared_hold_fwd_view, shared_hold_fwd_match, shared_hold_fwd_generic, shared_hold_fwd_view_method -->
  <!-- test: shared_hold_view_elem, shared_hold_match_block, shared_hold_ternary_view_elem --> <!-- xfail: view_elem_compound_write, view_elem_arg_write, match_block_view_arg_write, ternary_view_elem_compound_write -->
  A hold is a lasting access, so the park rule refuses a wait while one is open, as it does in a window: on a fiber, <!-- xfail: shared_hold_park -->
  `a.at(i: 0) += nap()` is refused where `nap` sleeps, so wait first, into a local. <!-- xfail: shared_hold_park -->
  A call through a `fnptr` there is refused too, as one that could switch fibers. <!-- xfail: shared_hold_park_fnptr -->
  A box check is no lasting access, and a wait while one is open is legal: `o.sh.n += nap()` builds, a fiber that <!-- test: shared_box_check_park -->
  writes the object in place meanwhile moves nothing the place is in, and one that replaces `o.sh` is met by the check. <!-- test: shared_box_check_park_swap -->
  A held place whose object is reached through code (`x.getH().atV(i: 0)`, `this.m.getR().at(i: 0)`) is refused, <!-- xfail: shared_hold_impure_arg, shared_hold_impure_link -->
  as a call's access through one is, an arm of a `?:` included: name the object first. <!-- xfail: shared_hold_ternary_impure -->
  An operand that runs only sometimes and a long `else if` ladder hold only on the path that reaches them. <!-- test: shared_hold_jumps -->
  The hold cannot tell a write in place from a move, so with one handle such a place is judged by what may be written
  at all: `this.items[0] += set(x: ref this.items[1])` builds in a type no `Shared` holds and is refused in one that <!-- xfail: shared_hold_strict_sibling -->
  may be a `Shared`'s value, where called while the value is not clean it would trap. A view argument is judged so too:
  `sumv(v: this.items.view(), k: set(x: ref this.items[1]))` is refused there. <!-- xfail: shared_hold_view_strict -->
- **The conflict rule.** Two accesses conflict when three things hold:
  - they overlap;
  - one of them may change the storage;
  - the new one is not the live one's own work, which means an object inside the part the live one handed out (its
    receiver, its argument, its alias).
- **Mutations versus reads.** A window holds its storage against mutation only, so reading inside one stays legal, as
  it is statically. Opening a writable window is checked as a mutation, so two writable windows through two handles
  trap. <!-- test: shared_two_windows -->
- **Calls.** A call on a value through a handle is no access of its own; its field accesses are. So
  `b.setTitle(t: …)` during `foreach (o in this.observers)` runs. A contract handle's value is checked the same way.
  <!-- test: shared_contract_reentry -->
- **Cost.** Every lasting access is recorded per thread, in a node in its own frame, with the span of every open one
  kept beside the list. A mutable `Shared` never crosses an isolate, so one thread's record sees every access to its
  value. What is paid where:
  - Outside the span, a check is two compares.
  - A mutating method of a payload class asks once, on entry, whether its object is clean, and then checks none of
    its own writes. A callee's accesses close before it returns, so the answer holds.
  - A call on a field holds the field only when the callee can reach the value by a path it was not handed: a
    mutable handle, an indirect call, or a foreign function. The compiler reads that off the program's call graph,
    as Swift's optimizer does.
  - A frame's own local is never a payload, so it is never checked.
  - `Shared<immutable T>` has nothing to check.
  - A program with no `Shared` is unchanged.
- **`@onPanic`.** A region's recovery restores the record as the region found it, so a region may hold a borrow.
  <!-- test: shared_borrow_extent, onpanic_shared_borrow -->
- **Fibers.** On an isolate that runs fibers — any code its entry, `main` included, reaches once it reaches a
  `spawn fiber` — a lasting access may not reach a **park**, a call that lets another fiber run: a `join`, a `Fiber`'s <!-- xfail: park_window_join, park_window_root, park_window_scope_close, park_window_fiber_drop -->
  drop, a `scope`'s close, a socket call that would block — a read, a write, an accept, a connect (*Sockets on a <!-- xfail: park_window_socket_read -->
  fiber*) — any `File` read or write, a standard stream's, `Process.wait()` and `Command.run()` (*Pipes and children <!-- xfail: park_window_file_read -->
  on a fiber*; whether a `File` holds a pipe is a run-time fact, so every one counts) — a channel's wait — a receive with nothing queued, a send into a full channel (*Channels*) — or a <!-- xfail: park_window_channel_recv -->
  `sleep`. Fibers share the thread's record, which ends accesses in the order they began; a fiber that <!-- xfail: park_window_sleep -->
  parked inside one would let another change what it holds. It is a compile error naming the chain, for a window and <!-- xfail: park_call_access -->
  a call that holds a field alike, and so is a call through a `fnptr` inside one, whose target could park. A call that <!-- xfail: park_window_fnptr -->
  only blocks the thread, such as `println`, is no park: no other fiber runs. A spawn is none either,
  so a window may spawn into a `scope` opened outside it, and an isolate that runs no fibers is not held to the rule. <!-- test: park_rule_allowed -->
  Take what is needed out of the window and wait after it; a broadcast takes the handles out of the list first. Rust's
  `RefCell` held across an `.await` panics at run time, and a lint (`await_holding_refcell_ref`) is all that warns.

Rust's `Rc` forbids mutation without a `RefCell`, whose borrow flag panics on a conflicting `borrow_mut` for the whole
value. Swift traps an overlapping access to a class property at run time, as kama does here.

`.downgrade()` is the only way to get a `Weak`, for a handle over a contract and over a concrete type alike.
A `Shared` given where a `Weak` is wanted (`Weak<Tex> w = s;`, an argument, a return, a field) is refused, naming `s.downgrade()`. <!-- xfail: weak_needs_downgrade -->
Boxing and upcasts change what a handle owns; this would change whether it owns, which is written down. An `Owned`
has no weak handle.

**A handle over a contract answers the same members.** Over a contract, `Owned`, `Shared` and `Weak` are a box the
compiler builds, its object and vtable beside the counts, and the box answers exactly the members std's type of the
same name declares. Its `deref()` and `derefMut()` hand out the object as its contract (`s.deref().sides()`, or
straight to a contract parameter), where over a type they hand out a `ref T`. <!-- test: box_identity -->
- A contract local may not hold what `deref()` hands out, just as it may not hold the handle (`Shape d =
  s.deref();`). <!-- xfail: contract_local_over_box_deref -->
- An `Owned` over a contract has no `release()`, since nothing can point at a contract with an `UnsafePtr`. <!-- xfail: contract_box_release -->
- The box has nothing std's type lacks. <!-- xfail: contract_box_no_valid -->

**Whether two handles hold one object** is `std::memory::sameObject(a:, b:)`. It takes two `Shared`s or two `Weak`s,
over a contract or a type, and compares the addresses of their objects, the vtable aside (Rust's `Rc::ptr_eq`).
- It is a free function rather than a method, since a handle's members resolve before its object's and a method would
  hide one of the object's.
- It is not `==`, which on Rust's `Rc` compares the values.
- Two `Weak`s to an object that has dropped still compare equal: the block stays while either holds it.
- An `Owned` owns its object alone, so it has no `sameObject`. <!-- xfail: same_object_owned -->
- `addr(of: s.deref())` is refused and points here, because a contract value is not a place. <!-- xfail: addr_of_contract_deref -->

**No null (safe surface) — see GOALS §3b.** A value, `Owned`/`Shared`, `ref`/`out` borrow, or contract value
is always valid: there is nothing to null-check. `null` is only for `UnsafePtr<T>` at the FFI boundary, and
that holds in **both directions** and for **every** other type — a safe type can neither be *compared* to
`null` (`== null` / `!= null` is a compile error; the C habit checks the wrong thing here) nor *set* to it. <!-- xfail: null_safe_compare -->
`int32 x = null;`, `Thing t = null;`, a `string` field defaulted to `null`, `x = null` and `x == null` on
any of them are all rejected, and so is `null == null`, which asks nothing; <!-- xfail: null_compare_null --> model absence with `Optional<T>`, or use a zero value. The rule reads the
**declared type**, so it covers primitives — and it does not care whether you are inside an `unsafe fn`,
which changes what may be *dereferenced*, not what may be null. An unresolved or FFI type name is left
alone, since a C typedef for a pointer is a legitimate `null` target. A `Weak<T>`'s liveness is obtained through `tryUpgrade() -> Optional<Shared<T>>`,
whose result forces you to handle the dead case.

Passing a smart pointer: **borrow** it by passing `ref T` — the borrow names the *object* (`ref T`,
storage-agnostic; a `ref` may not name the smart pointer itself), which auto-derefs to the held object; or <!-- xfail: ref_handle -->
**transfer by value**, where the callee owns the argument and drops it at function end (`Owned` moves in,
`Shared` retains). The pointee is a **`value`/`resource`** or a **contract** — `Owned`/`Shared`/`Weak<Shape>`
own a concrete implementer behind a fat handle and dispatch polymorphically (see Contracts below). A smart
pointer works as a *field*, *return*, and a **collection element** — `DynamicArray<Shared<Shape>>` stores and drops
each handle in RAII order and dispatches polymorphically through it. See **Generics** below.

### Handing out what a place holds — `replace` and `swap` ✅

A field or an element cannot be `give`n, a handle's included: that would leave its owner holding a moved-from <!-- xfail: handle_field_give -->
value. Nor can a `ref` parameter, whose owner is the caller, as a method's receiver is: `give p`, and `p += v` <!-- xfail: give_ref_param, give_ref_param_compound -->
through a free `F operator+(F a, F b)`, which takes `p` by value, are refused. `std::memory` has the two moves that
keep the place full instead. **`replace(place:, with:)`** hands back <!-- test: memory_replace_swap -->
what `place` held and leaves `with` there, and **`swap(a:, b:)`** exchanges what two places hold. Nothing is ever
moved-from, so the move state has nothing new to track. Unlike the triad, they are an ordinary import, and `take`
is `replace(place: x, with: T.default())`.

```kama
import { std::memory::replace, std::collections::DynamicArray };

type resource Batch {
    DynamicArray<int64> items;
    public ctor make() { this.items = DynamicArray.empty(); }
}
type resource Builder {
    Batch batch;
    public ctor make() { this.batch = Batch.make(); }
    public fn Batch finish() { return replace(place: this.batch, with: Batch.make()); }   // a fresh batch stays
}
fn uint8 main() { Builder b = Builder.make(); Batch done = b.finish(); return 0; }
```

## Functions ✅

```kama
fn int32 add(int32 a, int32 b) { return a + b; }
fn uint8 main() { return cast<uint8>(add(b: 20, a: 10)); }   // named args; reordered to declared order
```
**Arguments are evaluated in the order they are written**, left to right, whatever order the parameters are <!-- test: arg_order -->
declared in: `add(b: f(), a: g())` calls `f` first. An enum variant's payload is evaluated the same way, and so <!-- test: array_literal_order -->
are an array literal's elements (`[f(), g()]` calls `f` first). So
`both(a: copy s, b: give s)` copies `s` before it moves, and a `give s` written BEFORE a `copy s` leaves
nothing for the copy to read, which is refused. <!-- xfail: arg_order_give_first -->
C leaves a call's argument order unspecified; kama does not. The same order holds for an operator's operands, a <!-- test: operand_order -->
method's receiver and a compound assignment: `a() + b()` calls `a` first, `make().scale(by: f())` calls `make`
before `f`, and `xs[i()] += f()` calls `i` before `f`, on every target and with any C compiler. Every compound <!-- test: compound_bitwise_order -->
does: `&=`, `|=` and `^=` too, on an integer or a `bool`, and a right side that runs nothing is read after the place <!-- test: compound_place_first_order -->
is reached (`xs[idx()] |= STEP` reads `STEP` after `idx` runs).
So a compound assignment reaches its place before its right side runs, and a right side that could move the place
is refused: one that writes the array an element is in (it may grow), the map a looked-up place is in (it may <!-- xfail: compound_rhs_grows_element, compound_rhs_grows_string_element, compound_rhs_grows_this_element -->
rehash), or the enum a payload binding is in (it may retag), since the place would then point at storage moved or <!-- xfail: compound_rhs_rehashes_map_place, compound_rhs_retags_payload_subject -->
freed. What the right side writes is read off each callee's signature, a `fnptr`'s included, since the `ref` marker is
optional. `a[0] += grow(b: a)` is refused as the marked form is, and so are `a[0] += g(a: a)` through a `fnptr` whose <!-- xfail: compound_rhs_fnptr_unmarked -->
parameter is a `ref`, a writable contract argument and a constructor's `ref` <!-- xfail: compound_rhs_unmarked_ref, compound_rhs_contract_arg, compound_rhs_new_ref_arg -->
argument, a write of an element (`g[0][0] += growRow(r: ref g[0])`), a method reached through an `Owned`, a <!-- xfail: compound_rhs_element_ref_arg, compound_rhs_element_receiver, compound_rhs_owned_receiver, compound_rhs_shared_receiver -->
`Shared` or a contract, and a contract local, which writes the object it borrows (`h.at(i: 0) += k.grow()`). <!-- xfail: compound_rhs_contract_local, compound_rhs_contract_local_place, compound_rhs_contract_param_place -->
The place and the write each stand where the binding or alias they go through does, as if spelled there: under
`borrow xs[0] as p`, `xs[0][2] += reset(x: ref p)` is refused, and so are `v[0][2] += reset(x: ref xs[0])` in <!-- xfail: alias_write_moves_place -->
`borrow xs.viewMut() as v`, the same through a split's part, and `useV(v: xs[0].view(), k: reset(x: ref p))`. <!-- xfail: alias_write_moves_place -->
Compute the right side first: `int32 d = grow(b: ref a); a[0] += d;`. A plain `=` into an element of a built-in
collection reaches the collection first and the element when it stores, so a value that moves the collection is <!-- xfail: store_value_moves_collection -->
refused the same way (`rows[0].ia[1] = growR(a: ref rows)`, an `InlineArray` in an element of `rows`), while
`ia[0] = touch(a: ref ia)` stores into a local `InlineArray`, which stays where it is. A place that cannot move may be <!-- test: shared_hold_builtin_index_sound -->
written by its right side: `n += next(n: ref n)` reads `n` after `next` ran, and so does `this.n += this.bump()`. <!-- test: compound_rhs_plain_place -->
An element of an `InlineArray` is in the array wherever the array is (`ia[0] += touch(a: ref ia)`), and a handle <!-- test: compound_inline_array_element -->
handed to a parameter of its pointee's type lends the object, not the box (`o.x += setTo(p: ref o)`). <!-- test: compound_owned_field_ref_object -->
A call's arguments are judged the same way. A place a `ref`, `const ref` or contract argument hands the callee, what
a view argument reads, and an element receiver are reached where they are written and used once every argument ran,
so an argument written after one that writes what its place is in is refused: `put(p: ref a[0], v: grow(a: ref a))`, <!-- xfail: arg_place_moved_by_later_arg -->
a `const ref` or view argument read so, `a[0].add(by: grow(a: ref a))`, and `put(p: ref s.at(i: 0), v: s.grow())`.
A box field handed over as the object it holds is in the box, which replacing frees (`this.box.add(by: this.replace())`),
and a `string` a read-only intrinsic is handed is read where it lies (`h.replace(old: ss[0], with: clear(ss: ref ss))`).
A receiver that is a view is reached before the arguments too, and reads what it views when the method runs, so it is
judged as a view argument: `Win.over(v: xs.view()).firstPlus(k: grow(xs: ref xs))` is refused, and so is <!-- xfail: view_receiver_arg_write -->
`xs.view().slice(from: grow(xs: ref xs), count: 1)`. <!-- xfail: view_receiver_slice -->
A variant's payloads are judged as arguments, and a view inside a payload's value (`Optional::Some(value: a.view())`) <!-- xfail: variant_view_payload_written -->
as that view: `P::Both(v: a.view(), k: growArr(a: ref a))` is refused, and <!-- xfail: variant_view_payload_written -->
`P::Both(k: growArr(a: ref a), v: a.view())`, the view made after the growth, builds. <!-- test: write_beside_held_order -->
A view through a binding or a contract local reads what it stands for (*A call holds the views it is handed apart*),
and an element a loop lets be written in place is still judged here: in `foreach (ref … row in xs)`, both <!-- xfail: view_through_binding -->
`useV(v: row.view(), k: reset(x: ref xs[0]))` and `useV(v: xs[0].view(), k: reset(x: ref xs[0]))` are refused. <!-- xfail: view_through_binding -->
A view a call hands back may be of anything its arguments reach, so an element written in place there is judged as
moving it: `useV(v: crow0(rows: a.view()), k: reset(x: ref a[0]))` is refused, `crow0` handing back some row's view, <!-- xfail: view_argument_made_by_call -->
while `bump(x: ref a[0][3])` beside it, which can move no buffer, builds. <!-- test: arg_place_later_write_ok -->
So are the parts of a split of such a view: in `match (crow0(rows: a.view()).splitAt(index: 1))`, `a[0] = mk()` is <!-- xfail: split_of_call_view -->
refused in the arm, while a write through a part of data that owns nothing (`x[1] = 4`), which frees nothing, builds. <!-- test: alias_write_in_place_ok -->
A split minted on a binding or an alias holds what that stands for, as a window over it would: in <!-- xfail: match_window_binding_mint -->
`foreach (ref … c in xs)`, `xs[0] = mk()` is refused in an arm of `match (c.viewMut().splitAt(index: 1))`, and so is <!-- xfail: match_window_binding_mint -->
`o = Optional::None` in one over a split of `o`'s payload binding; a write through a part builds. <!-- test: match_window_binding_mint_ok -->
A view a call made from a view, held in a local or bound by an arm over its split, stands somewhere inside what it was <!-- xfail: view_local_made_by_call_used_after_write -->
made from, so a write that may free storage there ends it, as a write of a `match` subject ends its payload aliases:
in `View<int32> q = firstOf(v: p); p[0] = mk(); return q[2];` the read of `q` is refused, and inside a loop a use <!-- xfail: view_local_made_by_call_used_after_write -->
anywhere in it is refused at the write. The view read before the write, written through itself, or made again after <!-- test: view_local_made_by_call_ok -->
it builds, and so does a write that frees nothing: data that owns nothing, or std's mint of another view.
A place that cannot move is not refused (`put(p: ref this.n, v: this.bump())`, `this.items.add(item: this.grow())`), <!-- test: arg_place_later_write_ok -->
nor is an element written in place beside one (`a[0].add(by: a[1].bump())`: `a[1]` may be `a[0]`, which stays where
it is), a `?:` over values, which is copied where it is written, or a later argument that only reads. A view of an <!-- test: inline_array_view_later_write -->
`InlineArray` reads the array's own storage, so it moves only as the array's place does: `sumv(v: ia.view(), k:
zap(a: ref ia))` builds and reads what `zap` wrote, and so does that view inside a payload's value beside a later <!-- test: variant_view_payload_ok -->
payload that writes the array. The same view is refused beside a growth of the list when the <!-- xfail: inline_array_view_moves -->
array is an element of a `DynamicArray`, and beside any write of the object when a `Shared` holds it.

`ref` and `out` parameters both pass by pointer, but they are **different promises**:

- **`ref T x`** — a read-write **borrow** of a value that is already live. The marker at the call site is
  optional (`f(x: ref v)` and `f(x: v)` are both fine), because nothing is riding on it. It marks a parameter
  that borrows its argument: a `ref` or `const ref` one, or a contract value, which borrows its object for the
  call. On any other by-value parameter it would mean nothing, and is refused, and it never makes <!-- xfail: ref_marker_by_value -->
  a pointer: a raw pointer parameter takes `addr(of: v)`, not `ref v`. <!-- xfail: ref_marker_to_pointer -->
- **`out T x`** — the callee **must assign it** on every path before returning, and may not read the <!-- xfail: out_read_before_assign -->
  incoming value, which `x += 1` reads too, after its right side: `x += fill(y: out x)` reads a filled `x`. <!-- xfail: out_compound_read -->
  A fill in the right operand of `&&` or `||`, or in one arm of a ternary, is on some paths only. <!-- test: out_compound_filled_by_rhs --> <!-- xfail: out_fill_short_circuit, out_fill_ternary_arm -->
  It is assigned **whole**, by `x = …` or by handing it on as an `out` argument: a field write before that is no
  fill, since the other fields would hold nothing, and building a value field by field is a constructor's job. <!-- xfail: out_param_field_fill -->
  **The call site must say `out`** (`divmod(a: 17, b: 5, q: out quotient, r: out rem)`).
  The marker is mandatory because both forms lower to the same `T*`: without it neither a reader nor the
  caller's definite-assignment analysis could tell a borrow from a fill. `out` is what lets a
  [`slot`](#uninitialized-storage--slot-) be filled by a callee and counted as assigned afterwards.
  **The argument names a hole**: a `slot` not yet filled, or the caller's own `out` parameter before its fill. The
  callee's first assignment drops nothing, since its parameter arrives empty, so a live value handed in would be
  written over and never dropped: a live local, a `ref` parameter, a field or an element is refused, and so is a <!-- xfail: out_arg_live_local, out_arg_ref_param, out_arg_field -->
  hole filled already, on every path or on some. Writing over a live value is `=`. Nothing else in the same call may <!-- xfail: out_arg_filled_slot, out_param_forwarded_filled, out_arg_maybe_filled -->
  name the hole, the receiver included: the callee writes it while the other part reads it or gives it away. <!-- xfail: out_arg_named_twice -->

```kama
fn void divmod(int32 a, int32 b, out int32 q, out int32 r) { q = a / b; r = a % b; }
fn uint8 main() {
    slot int32 quotient; slot int32 rem;
    divmod(a: 17, b: 5, q: out quotient, r: out rem);   // 3, 2
    return 0;
}
```

**`const ref T x` is a read-only borrow, and it is what a literal or a temporary may bind to.** Neither
has an address, so the compiler materialises one into a temp — which is what lets `m.get(key: 5)`,
`readFile(path: "some/path")` and `useShape(a: Square(3))` be written without binding a local first. Any
other value works the same way: `take(v: a + 1)`, `take(v: count())`, `take(v: -a)`, `take(v: mk().y)`, <!-- test: const_ref_rvalue -->
each held in storage of the parameter's type, and so is a value built in place for the call: a variant <!-- test: constref_composite_temps -->
(`Optional::Some(value: h)`, an enum's case), an array literal, a value `match` or a ternary of them. That <!-- test: temp_drop_statement -->
temp dies at the end of the statement — before the next one runs, as a call receiver's does — so a **non-`const` `ref`/`out` cannot take one**: the callee's <!-- xfail: ref_literal_mutable, ref_string_literal_mutable, ref_temporary_nonconst, ref_rvalue_mutable, ref_composite_temporary -->
write would land in storage nothing can read back. The repair is whichever the callee meant — bind a
local if it really writes, or say `const ref` if it never did. Prefer `const ref` for any parameter you
only read; it is what makes the borrow usable at a call site. A handle a call returns is the exception, <!-- test: ref_returned_handle -->
because a borrow of a handle names the object it holds: `pick(h: ref x.getH()) += 2` holds the returned
handle to the end of the statement, so the write lands in the object, and drops the handle there.

**No borrow in a call overlaps a mutable one.** Two `ref`/`out` arguments naming overlapping places hand the <!-- xfail: ref_arg_overlap, ref_arg_overlap_field, ref_arg_overlap_receiver -->
callee two mutable borrows of one object, and so does a `ref`/`out` argument overlapping the receiver of a
non-`const fn`. A `const ref` argument is a borrow too: overlapping a mutable argument or such a receiver, it
lets the callee change or free what it reads (`two(a: o, b: ref o)`, `b.absorb(other: b)`). Each is refused at <!-- xfail: const_ref_arg_aliases_ref, const_ref_arg_aliases_receiver -->
the call. A `give` is a write to its place, since what it is handed to may drop it, so it is refused wherever something <!-- xfail: give_beside_const_ref_arg -->
still to run uses that place: a `const ref`, `ref`, view or contract argument over it earlier in the call, at any <!-- xfail: give_beside_view_arg -->
depth (`f(a: x, b: give x)`, `f(a: x, b: g(c: give x))`), a view payload earlier in a variant, or a `string` that a <!-- xfail: give_beside_string_arg -->
`string` method reads (`s.replace(old: t, with: eat(x: give t))`); the receiver of the call it is an argument of <!-- xfail: give_of_call_receiver -->
(`d.add(item: eatSum(x: give d))`); the collection it indexes (`d[eatIdx(x: give d)]`); the holder of the field or <!-- xfail: give_of_indexed, give_into_own_store -->
element a store writes, by `=` or a compound operator (`d[0] = eatSum(x: give d)`); and an operand read where it <!-- xfail: give_after_operand_read -->
lives (`s + eat(x: give s)`). A `match` arm's payload binding counts as its subject, and a move nobody writes, a <!-- xfail: give_of_payload_subject -->
resource operand an operator takes by value, is judged the same (`a + a`). Give a copy, or move it after. A read into a <!-- xfail: operator_operand_moved_generic -->
temporary is done before the `give` runs, so `s.length() + eatLen(x: give s)` builds, and so does a `give` on a path <!-- test: give_beside_other_place -->
that returns before the read, or breaks out of or continues a loop around the call, or a loop inside that path. A
`break` or `continue` to a loop inside the call, around that path, comes back to the read, and is refused when it runs <!-- xfail: give_in_arm_that_loops_back, give_loop_body_jumps_back -->
after the `give`; one written before it runs first, and a loop's body that leaves is such a path too. The test is <!-- test: give_jump_before_move -->
the window's prefix test over places, so disjoint fields stay legal:
`f(a: ref p.lo, b: p.hi)`. A receiver that is an element is compared by what holds it, so an argument that
CONTAINS the receiver is refused too: `this.items[0].touch(owner: ref this)` would let the method grow <!-- xfail: ref_arg_holds_receiver, ref_arg_holds_receiver_local -->
`this.items` and move its own `this`. A receiver behind a contract — an `Owned<Handler>` element — is judged <!-- xfail: ref_arg_holds_receiver_contract -->
by the contract member's signature, the only one in view. A `const fn` reads its receiver, so a mutable argument
overlapping it is refused as well: `b.peek(other: ref b)` could free what `peek` reads through `this`. <!-- xfail: ref_arg_const_fn_receiver -->

**An element is a place too, inside its container.** `ref xs[i]` names some element of `xs`, so it overlaps `xs`
itself: `grow(e: ref xs[0], xs: ref xs)` and `fly(at: ref arr[0], live: arr)` are refused as a field beside its <!-- xfail: ref_arg_element_container, const_ref_arg_container_element -->
value is, and so is `this.grow(e: ref this.xs[0])`. Two elements of one container, at least one of them written, <!-- xfail: ref_arg_receiver_element -->
follow the rule two `spawn`s over one container follow: distinct constant indices pass, equal ones are refused, <!-- xfail: ref_arg_same_element -->
and any other pair is compared when the call runs, which traps as an index out of range traps when the two name
the same storage. So `swap2(a: ref xs[i], b: ref xs[j])` and `bs[i].collide(other: ref bs[j])` compile, and run <!-- test: ref_arg_elements -->
when `i != j`. The comparison is by address, which holds only where element `i` never owns element `j`: std's <!-- test: ref_arg_same_element, ref_arg_same_element_receiver, ref_arg_element_field -->
contiguous containers (`InlineArray`, `DynamicArray`, `FixedArray`, `InlineDynamicArray`, `View`, `ConstView`).
A container indexed through its own `operator[]` is refused instead, and so is an argument reached through an <!-- xfail: ref_arg_element_user_index -->
element's own storage, as `grid[k][l]` beside `grid[i]` is: growing `grid[i]` frees what `grid[k][l]` points <!-- xfail: ref_arg_element_in_element -->
into, at any `l`. Two `const ref` elements only read, so they may name the same one.

**A contract argument borrows as well:** as `ref` does, or as `const ref` does when the parameter is `const`. So <!-- xfail: contract_borrow_two_args, contract_borrow_const_and_mutable -->
`both(a: l, b: l)`, `mix(a: l, b: l)` over a `const` and a writable parameter, and `a.merge(other: a)` are refused, <!-- xfail: contract_borrow_receiver -->
two contract locals over one object are one place, and two elements are told apart as two `ref` elements are, when <!-- xfail: contract_borrow_two_locals -->
the call runs if their indices are computed. Two `const` contract parameters share an object. <!-- test: contract_arg_same_element, contract_borrow_const -->

"Every path" is a real flow merge, not "assigned somewhere": an `if`/`else` in which **both** arms assign
counts, a lone `if` does not, and an arm that ends in `return`/`break`/`continue` never reaches the join
and so owes nothing to it.

**A non-`void` function must return on every path.** Reaching the closing brace without a value is a
compile error in kama itself — not a C-compiler diagnostic against generated code, which the language
server could not see. A path satisfies it by RETURNING or by DIVERGING, so all of these are accepted:
an `if`/`else` where both arms return; a `match` where every arm does (a `match` is exhaustive by
construction); a tail call to `panic`; and a loop that cannot exit: its condition is the literal `true`, or a <!-- test: return_paths -->
`for` has none (`while (true)`, `for (;;)`, `do … while (true)`), and no `break` leaves it. A `break` in a `match`
arm leaves the loop the `match` is in, an expression's `match` too (`int32 q = match (k) { case A: { break; } … };`), <!-- xfail: match_expr_break_falls_out -->
so such a loop can fall out, and the code after it runs. `void` functions may <!-- test: match_expr_break_leaves_loop -->
fall off the end. The analysis is deliberately one-sided — it reports only what it can prove, so a construct it
does not model costs a diagnostic, never a false rejection.
(Fixtures: `tests/return_paths.kama` for what must be accepted, `tests/xfail/missing_return` for what
must not.)

## FFI — calling C ✅

`extern fn Ret name(params);` declares a C function's call signature (name + named params for lowering); the
C **prototype comes from the header** you `extern "<header.h>";` — kama never emits a prototype for an
extern function (so there's no redeclaration conflict, and a missing include is a plain C error). Link
libraries with `--link`. The FFI boundary is the language's only "unsafe" seam (explicitly `extern`):

```kama
extern "<stdlib.h>";             // every C function comes from an explicit header
extern "<math.h>";
extern fn UnsafePtr  malloc(usize n);     // UnsafePtr = void* (opaque pointer/handle); usize = size_t
extern fn void free(UnsafePtr p);
extern fn float64 sqrt(float64 x);  // libm auto-links when a program `extern "<math.h>";`s (pay-for-use)

unsafe fn int32 demo() {          // calling an `extern fn` is the unsafe seam
    UnsafePtr p = malloc(n: 64);
    if (p == null) { return 1; }  // hold / null-check / compare — but no deref yet
    free(p: p);
    return cast<int32>(sqrt(x: 1764.0));   // 42
}
fn uint8 main() { return cast<uint8>(demo()); }   // safe code may call an `unsafe fn`
```

**The FFI rule (one sentence): declare C types/functions by `extern`-including their header.** An `extern`
declaration is purely kama's call-signature (name + named params, so it can lower the call) — the actual C
prototype comes from the header you include with `extern "<header.h>";`. kama never emits a C prototype for
an extern function, so there are no redeclaration conflicts; and the runtime hides its own libc dependencies
(block-scope declarations), so **no** C function (not even `malloc`) is available without its header — a
missing include is a plain C error, never a silent guess.

**An `extern` is a file-private declaration, like any other.** A file names an extern it declares, or one it
imports from a file that `export`s it — a `type extern value` and an `extern fn` alike, keeping its literal C
spelling either way. A file that names one it neither declares nor imports is refused. <!-- xfail: extern_undeclared -->
Repeating the declaration in another file is still legal — every declaration of one C symbol must agree
(`tests/xfail/extern_disagree`), and a file in a loose build root, with no module to import from, has no other
way. Exporting an extern widens nothing: CALLING one requires an `unsafe fn` wherever it is imported; wrapping
it in an ordinary `fn` is how a module offers a SAFE surface instead. `tools/check-extern-rung.sh` holds all of it.

**`@linkName("symbol")` binds an `extern fn` to a C symbol spelled differently from its kama name** —
Rust's `#[link_name]`. The kama name is what the file calls; the string is what the call emits. It is
how a C function whose name is a kama *keyword* gets a binding at all, and how a binding takes a
name the API's own is not:

```kama
extern "adder.h";
@linkName("match") extern fn int32 cMatch(int32 a, int32 b);          // C's `match` — a kama keyword
@linkName("kama_test_add") extern fn int32 plus(int32 a, int32 b);
```

The string is a C symbol — letters, digits and `_`, not starting with a digit — and not a C keyword; <!-- xfail: linkname_bad_symbol, linkname_c_keyword -->
it takes exactly one string literal, like `@section`. <!-- xfail: linkname_no_arg -->
**One C symbol has one kama binding in a program**: `extern fn abs` in one file and
`@linkName("abs") extern fn magnitude` in another is an error, because the agreement rule below compares <!-- xfail: linkname_rebound_extern -->
declarations by kama name and two names for one symbol would let them disagree in silence.
(`tests/linkname_extern.d/`.) Repeating `extern fn UnsafePtr malloc(usize n);` in each file that
calls `malloc` is the idiom, not a smell — it is what a C header does, and a declaration is not a
definition. A file that would rather not repeat it wraps the extern in an ordinary `fn` and exports **that**;
the wrapper costs nothing, because `--release` folds the program into one translation unit and a
pass-through compiles to the same instructions as the direct call.

**On a `type extern value` itself, `@linkName` names the C struct** — a header's `vec2_t` bound as kama's <!-- test: linkname_extern_type -->
`Vec2`. kama code writes the kama name, imports and exports it by that name, and sees it in diagnostics; the
emitted C spells the struct's own name. (`core::PanicInfo` is the runtime's `kama_panic_info` this way.)

**On a field of a `type extern value`, `@linkName` names the C member** — the same attribute, for a struct
field a header spelled with a kama keyword or a name the binding would rather not take:

```kama
extern "settings.h";                     // struct Settings { BaseSettings base; int match; float mass; }
type extern value BaseSettings { public int32 up; public int32 slope; }
type extern value Settings {
    @linkName("base")  public BaseSettings baseSettings;
    @linkName("match") public int32 matchCount;
    public float32 mass;
}
```

kama code writes the kama name (`s.baseSettings.up = 1`, `Settings.of(baseSettings: …)`); the C reads the <!-- test: linkname_extern_field -->
member. It marks only an extern value's fields, since every other type's fields are kama's to spell, and one <!-- xfail: linkname_field_not_extern -->
member of the header's struct has one kama field. <!-- xfail: linkname_field_shared_member -->

**Every declaration of one C symbol in a program must agree** — same return type, same parameter names,
same parameter types. They are one entry: kama emits no prototype, so nothing downstream could catch a
mismatch, and calls are lowered by *named argument*, so two declarations differing only in parameter order
would silently reorder one file's arguments (`memcpy(dst:, src:)` emitting `memcpy(src, dst, n)`). The same
holds for a `type extern value` — matching field names and types. A disagreement is an error naming both <!-- xfail: extern_disagree -->
files.

`UnsafePtr` is `void*`; `UnsafePtr<T>` is `T*` — an **opaque carrier** (hold, pass to/from C, `null`-check, compare;
**no dereference** in kama outside an `unsafe fn`). `UnsafeConstPtr<T>` is the read-only twin, `T const*`
(bare, `const void*`): same carrier, no store through it, no conversion back to `UnsafePtr<T>` (see
*`unsafe fn`*). `usize`/`isize` map to `size_t`/`ptrdiff_t`. Names beginning
`kama_` are reserved for the runtime: no declaration, member, enum value or variant may take one (§ *C names*), <!-- xfail: reserved_kama_type, reserved_kama_function, reserved_kama_static, reserved_kama_comptime, reserved_kama_method, reserved_kama_ctor, reserved_kama_type_constant, reserved_kama_value, reserved_kama_variant -->
though an `extern` or an `expose fn`, whose C name is its declared symbol, and a local, a parameter or a field may.

**Pointer arithmetic is not in the language** — `p + n` on a raw pointer is an error, in both the bare and <!-- xfail: ptr_arithmetic -->
the typed form, and so are `-p`, `~p` and `null` as any arithmetic operand. <!-- xfail: raw_pointer_operand --> An offset is **`addr(of: p[i])`**, which scales by the element type (a bare `UnsafePtr`
takes a `cast<UnsafePtr<uint8>>(…)` first), <!-- xfail: bare_ptr_element, bare_const_ptr_element --> and an address that is genuinely being *computed* becomes a
number with `cast<usize>(p)`. Carrying `+` as well would be a second spelling of the same step, and on a
bare `UnsafePtr` a byte-stepping one that disagrees with the typed form. Comparisons stay: a carrier is
`null`-checked and compared, and the check is written out — a raw pointer is not a condition, so C's `if (p)` <!-- xfail: cond_raw_pointer -->
is `if (p != null)`.

**A `cast` converts between scalars and pointers, on both sides** — an aggregate is neither, so `cast<UnsafePtr>(someInlineArray)` is refused exactly as a cast TO an aggregate always was. <!-- xfail: cast_aggregate_source -->
An aggregate's storage address is `addr(of: arr[0])`, and an element's address is an ordinary `usize` <!-- test: addr_element_to_usize -->
(`cast<usize>(addr(of: arr[0]))`) — the shape an allocator's own bookkeeping is written in.

### Math (`std::math`) ✅

Engine Tier-0 linear algebra — concrete value types, each named by its element, plus a full scalar surface over libm.
`import { std::math::F32Vec3, std::math::F32Mat4, std::math::sqrt, std::math::sin, … };`. <!-- test: math_widths -->

| element   | vectors       | quaternion | matrices      |
|-----------|---------------|------------|---------------|
| `float32` | `F32Vec2/3/4` | `F32Quat`  | `F32Mat2/3/4` |
| `float64` | `F64Vec2/3/4` | `F64Quat`  | `F64Mat2/3/4` |
| `int32`   | `I32Vec2/3/4` | —          | —             |
| `uint32`  | `U32Vec2/3/4` | —          | —             |
| `int64`   | `I64Vec2/3/4` | —          | —             |
| `uint64`  | `U64Vec2/3/4` | —          | —             |

The prefix is std's short spelling of a width, as in `readU32` and `WideI64`, so a name says its element at a glance.
Through `0.9.1111` the `float32` set was `Vec2/3/4`, `Quat` and `Mat2/3/4`, and there was no other. Every element
type has one surface, so a `float64` vector is a `float32` one at the other width.

**An integer vector** has `+`, `-`, `*` and `/` by a scalar, `==`, `dot`, `lengthSq`, `distanceSq`, `hadamard` and,
on the 3-vectors, `cross`; a signed one has unary `-`. It has no `length`, `normalized`, `distance` or `lerp`, whose
answers are not integers. Its arithmetic is its scalar's, component by component: signed overflow traps in a debug <!-- test: trap/math_ivec_overflow -->
build and wraps in a release one, unsigned overflow wraps, and division by zero traps. There is no integer quaternion,
which no maths library has, and no integer matrix, whose inverse is not integral: a lattice basis is three `I32Vec3`
columns.

**A conversion is a ctor named by its source type** — `F64Vec3.fromF32Vec3(v:)`, `I32Vec3.fromF32Vec3(v:)`,
`F32Quat.fromF64Quat(q:)`, `F32Mat4.fromF64Mat4(m:)` — one for every other element type at the same size, since kama
has no overloading. Each converts every component as `cast<T>` converts a scalar: exactly when widening, to nearest
for `float64` → `float32` (∞ past `float32`'s range), and toward zero for a float → integer. A component that does not <!-- test: trap/math_convert_float_oob, trap/math_convert_narrow -->
fit an integer type traps: an out-of-range or NaN float, or a negative to an unsigned.

The vectors and quaternions are `Serializable` and `Deserializable` as records of their fields, so a component holding <!-- test: math_serde -->
one is read from data: `{"x": 1, "y": 2, "z": 3}` for an `F32Vec3`, `{"x": 0, "y": 0, "z": 0, "w": 1}` for an
`F32Quat`; a merge (`mergeJsonBuffer`) sets only the components the data names. The matrices are not yet: each holds
an `InlineArray` of columns, which serde does not read or write (KR-342).

**One name per scalar operation, at BOTH float widths** — the width is inferred from the argument, so
`sqrt(x: 1.0)` is a float64 call and `sqrt(x: 1.0f32)` a float32 one. That matters because a bare `1.0`
literal in kama is a **float64**, so a float32-only module made `sin(x: 1.0)` a type error for the most
obvious thing a reader would write. kama has no overloading, so the usual answers were unavailable (C
suffixes every float32 entry point, Go and Java ship one width and make you convert, C# adds a second
class `MathF`); the mechanism used instead is kama's own — a **contract with a `type adapter` impl per
width**, exactly how `Comparable` reaches every primitive. Each operation is one generic free function over
`Real`, and the per-width libm call lives in the impls: `sqrt cbrt sin cos tan asin acos atan exp log
log2 log10 floor ceil round trunc abs` (one argument) and `pow fmod atan2 hypot` (two).

`Real` is **exported**, so a user type can join in — `type value MyFixed implements Real<This> { … }` and every
function above works on it. Its methods carry the same names as the free functions (as Rust's
`Float::sqrt` and Swift's `squareRoot()` do), so an implementer writes `public fn MyFixed sqrt()`.
`atan2` keeps C's `(y, x)` meaning, but the arguments are **named**, so the classic mix-up cannot happen
silently. The engine helpers that have no libm counterpart stay float32 under their kama names:
`pi`/`tau`/`halfPi`/`epsilon`/`radians`/`degrees`/`lerp`/`signf` — constants are
zero-arg functions because a zero-argument generic has nothing to infer from. The seam is `kama_math.h`:
a kama function cannot share a name with the **extern** it calls, so the binding is renamed rather than
the API (the same rename is now spelled in kama as `@linkName("sqrt") extern fn … cSqrt(…)`; the header
predates it). Each is the platform's libm, except in a program built with `reproducible-float`: there the
14 that IEEE 754 does not require correctly rounded (all but `sqrt`, `floor`, `ceil`, `round`, `trunc`,
`abs` and `fmod`) come from musl compiled into the program, so they give the same bits on every target. <!-- test: repro_math -->
See [targets.md](targets.md#no-heap-webgpu-and-reproducible-float--the-same-shape-for-the-same-reason).

A generic call infers from any argument whose type is known, including another generic call's result:
`abs(x: sin(x: t))` is `abs<float64>`, because the inner call is solved first. A field, an element and a
`?:` infer the same way, and so do `this` and its fields in a member body (`cos(x: this.yaw)`). An operator
expression is its operator's result, which need not be either operand's type: where `A * B` is a `B`,
`same(v: a * b)` is `same<B>`. <!-- test: generic_nested_inference, infer_this_field, operator_result_generic_infer -->
A `match` payload binding infers as its payload's type, in a generic body too, where `case One(x: y): weight(x: y)` <!-- test: generic_payload_infer -->
over a `Box<T>` subject is `weight<T>`: a generic recursion over a split's halves needs no turbofish.
One limit worth knowing: a `ref` parameter may not name a smart pointer, so a contract instantiated at <!-- xfail: ref_handle -->
`Owned<T>` — e.g. `Order<Owned<T>>` — is not expressible; sort or compare the resources themselves.
Methods + operators (one `operator*` per type: matrices/quaternions **compose**, vector transform / rotate
are named methods — no overloading). Matrices are **column-major** with the **column-vector** convention
(`result = M * v`, GPU/WebGPU-native); `perspective`/`orthographic`/`lookAt` target **WebGPU 0..1 depth**,
right-handed. `F32Quat` is a unit quaternion (`fromAxisAngle`/`fromEuler`, Hamilton `*`, `rotate`, `slerp`/
`nlerp`, `toMat3`/`toMat4`). `F32Quat.fromMat3(m:)` and `F32Quat.fromMat4(m:)` turn a pure rotation back, reading a <!-- test: math_quat_from_mat -->
4×4's upper 3×3 and ignoring its translation. A matrix with scale or shear wants `F32Quat.nearestTo(m:)`, the rotation
of its polar decomposition `m = R·P`, which does not depend on column order as Gram-Schmidt's answer does. Its
determinant must be positive. `F64Quat` and `F64Mat2/3/4` are the same at `float64`. **SIMD** needs no
explicit vector types or intrinsics: the value types have a **SIMD-ready contiguous layout** (`F32Vec4` = 16 B,
`F32Mat4` = 4×`F32Vec4`, `F64Vec4` = 32 B), and in a `--release` build the C backend **auto-vectorizes** the
elementwise ops (`F32Vec4` `+`/`-`/scale, `F32Mat4.transform`, `F32Mat4*F32Mat4`) to **NEON on aarch64, SSE on the x86-64 baseline, and v128 on
wasm** (the wasm build passes `-msimd128`; see [targets.md](targets.md) *Platform notes*) — landing
hot math **at C parity**, and often better than a hand-written vector type would: clang de-interleaves the
array to SoA registers and computes four `dot`s or four transforms at once. This relies on
the ops **inlining** into the caller, which release builds guarantee (see *Building & debugging* — release
compiles as one translation unit). Results are bit-identical to the scalar path (the exact-value semantics are
unchanged; SIMD is a pure throughput property). `F32Quat`'s Hamilton product is intentionally left scalar — its
shuffled ± pattern makes a hand-vectorized version *slower* than the 16 pipelined scalar FMAs on measured
hardware (ARM64), which is the same effect that makes the auto-vectorized path win generally.

⚠️ **One limit, measured.** An **arbitrary shuffle** or a **lane mask as a value** has no spelling in kama at
all, at any target: those are what an explicit SIMD surface would add, and auto-vectorization cannot produce
them from scalar source — see *Explicit SIMD* below. *(The other limit this paragraph
used to carry — that a wasm build got no vector instructions at all — was real and is fixed: the driver now
passes `-msimd128` on every wasm build. Both halves of the claim above are held down by guards that read
real machine code, `tools/check-simd-native.sh` and `tools/check-simd-wasm.sh`; it went wrong twice for
want of them.)*

### Numbers (`std::num`) ✅

Numeric type **limits** as zero-arg functions — `int8Min/Max` … `int64Min/Max`, `uint8Max` … `uint64Max`,
`float32Max`/`float32MinNormal`/`float32Epsilon` (signed min is `-max - 1`) — and per-width integer
**operations** — `min`/`max`/`clamp`, ONE generic each over `Comparable<T>` (every integer width, `float32`/`float64`
under their total order, `string`, a user type implementing `Comparable<This>`; `min`/`max` answer `a` on `Equal`,
`clamp` panics on `lo > hi`), plus per-width `absI32/signI32` (+ `I64`: no contract names an integer that can be
negated) — and explicit **wrapping** arithmetic `wrappingAddI32`/`wrappingSubI32`/`wrappingMulI32`/
`wrappingNegI32` (+ `I64`) for intentional overflow. `import { std::num::int32Max, std::num::min,
std::num::wrappingAddI32, … };`. The `minI32`/`minI64`/`minf` ladder that spelled the width in the name is gone:
<!-- test: generic_min_max_clamp --> a literal beside a typed sibling now binds `T` (generic inference defers an
unsuffixed literal), so `min(a: n, b: 9)` with `isize n` is the whole spelling.

The **wide product** — `mulWideU64(a:, b:) -> WideU64 { hi, lo }`, `mulHighU64` (the top 64 bits, Lemire's
multiply-shift in one call) and the signed `mulWideI64 -> WideI64` — is the answer to "kama has no `int128`": <!-- test: wide_mul -->
a native 128-bit width is a non-goal (`__int128` exists in clang and gcc on 64-bit targets only, so it would be
a numeric type that exists on some targets, which the fixed-width position forbids), while the two things that
reach for one — a `Fixed<int64>` backing's intermediate product, an unbiased random range — need exactly this
product, which is four 32-bit limb multiplies in plain unsigned arithmetic on every target. The unsigned pair was
`Wide64` through `0.9.1112`, and is named for its element as `WideI64` is.

**A number at a byte offset, in a stated order** — `loadU16`/`loadU32`/`loadU64(from: ConstView<uint8>, at:, order:)` <!-- test: endian_load_store -->
and `storeU16`/`storeU32`/`storeU64(into: View<uint8>, at:, value:, order:)`, with `ByteOrder { Little, Big }` the
format's order (KR-270): `loadU32(from: hdr.view(), at: 8, order: ByteOrder::Little)` reads a glTF header's length.
The order is one typed argument, as Go's `binary.LittleEndian` and Zig's `.little` are, not a suffix on twelve names;
signed widths go through `bitcast`; bytes past the view's end trap, naming the caller's line, as an index does. <!-- test: endian_load_past_end -->
`byteswap*` stays the value transform; host-order helpers stay out, since a stated order needs no knowledge of the host.

### Sorting & searching (`std::collections`) ✅

`import { std::collections::sort, std::collections::sortUnstable, std::collections::binarySearch,
std::collections::lowerBound, std::collections::isSorted, std::collections::Order, … };`.

**Free functions over a `View<T>`, not methods on each container.** One implementation therefore serves
`DynamicArray`, `FixedArray` and any **sub-range** — `sort(items: xs.sliceMut(from: 1, count: 4))` orders a
window and leaves everything outside it untouched, which a per-container `xs.sort()` could not express.
`View<T>` gained `swap`/`reverse` to support this: a view is second-class in *escape*, not in mutability
(it already writes through its place-returning `operator[]`), and putting the raw move there keeps every
algorithm above it safe. Descending order needs no API — `sort`, then `reverse`.

**Two guarantees, deliberately both.** `sort` is **stable** and `sortUnstable` is an in-place introsort
(median-of-3 quicksort, insertion-sort cutoff, heapsort depth fallback, so the worst case stays
O(n log n)). Stability is what makes sorting by a minor key and then a major key produce the intended
answer; an in-place sort is what an MCU or an audio callback can afford. The stable form sorts an **index
permutation** and applies it with swaps, which keeps it O(n log n) *and* free of a `Copyable` bound, so
move-only elements sort stably too — the cost is the `int32` buffers, and therefore the heap.
**`sort`/`sortWith` are `@compileFor(!NOHEAP)`**, so a `--no-heap` build does not silently reach the
allocator: they simply do not exist there, and the diagnostic says so.

**Ordering comes from a contract, never a function pointer.** `Comparable` gives the natural order;
`Order<T>` supplies any other, through `sortWith`/`sortUnstableWith`/`binarySearchWith`/`lowerBoundWith`.
A comparator is an *object*, so it may carry state (a key index, a direction, a collation table) — which
is what stands in for a capturing closure, since kama has none. It is also the faster choice: a
`C: Order<T>` bound monomorphizes to a direct, inlinable call, where an `fnptr` is an indirect call the C
compiler cannot inline (the reason `qsort` trails `std::sort`). `fnptr` could not express it in any case —
a function-pointer type takes no type parameters (ROADMAP_DETAIL §2).

**The same object is kama's closure — the generic functor.** Anything a capturing closure would hold is a
field: declare the callback signature as a contract (`type contract Handler<E> for resource { fn void
call(ref E e); }`), write one `type resource` per handler with its captured state as fields, and either
**store** it — an event table is a `DynamicArray<Owned<Handler<Click>>>`, dispatched through the contract — <!-- test: functor_event_table -->
or **lend** it for one call, the non-escaping case where Rust would borrow locals: the functor is passed
`ref`, never moved, and the caller reads its state back afterwards. The lent form is spelled as a generic <!-- test: functor_by_ref -->
bound, `fn void each<T, V: Visitor<T>>(ref DynamicArray<T> xs, ref V v)`, because a concrete value cannot be
passed to a `ref` parameter of contract type (mutable references are invariant — see *Contracts*), and the
bound monomorphizes to a direct call. There is no prelude `Callable` family: without variadic generics it
would be an arity ladder, and a callback signature is the library's own contract, as `Order<T>` is. What a
closure would add is syntax only — the handler type, its ctor and the conformance line written for you; not
borrowed captures, which no lifetime tracking means kama would not have in either spelling. It is sized and
not scheduled (ROADMAP_DETAIL §2).

Because a `ref` parameter may not name a smart pointer, `Order<Owned<T>>` is not instantiable: sort a <!-- xfail: ref_handle -->
container of the resources themselves. Searching splits what Rust folds into `Result<usize, usize>` —
kama's `Result<T, E>` constrains `E` to `Error`, so `binarySearch` returns `Optional<int32>` (the **first**
index of an equal run) and `lowerBound` returns the total insertion point.

Rust's `sync::{Mutex, RwLock}` are `std::concurrent`'s `Locked` and `ReadWriteLocked`, whose value is reachable only
inside a lock window that cannot wait (see *Concurrency*). `Once` has no counterpart, and that is a **stance, not a
gap**: a module `static` is per-isolate and takes a compile-time initializer, so there is nothing to initialize once.

### Parsing (`std::fmt`) ✅

`import { std::fmt::ParseError, std::fmt::Parseable };` — the exact inverse of this module's `intStr`/`f64Str` side
(`std.fmt.parseInt` is Zig's placement too).

```kama
import { std::fmt::ParseError, std::fmt::Parseable };
fn Result<int32, ParseError> readCount(string text) {
    Result<int32, ParseError> r = Parseable::<int32>.parse(text: text);
    return r;
}
```

**A parse fails, it does not come up absent**, so the result is `Result`, not `Optional` — GOALS #3d draws
exactly that line — and `ParseError` separates `Empty` / `InvalidDigit` / `OutOfRange`, because "not a
number" and "too big for this type" want different messages. Rust, Zig and Go all keep that distinction;
only the boolean and optional shapes discard it.

**One spelling, no `parseI32`/`parseI64` ladder.** `Parseable::<int32>.parse(text: t)`, the type named with the
contract since nothing in the arguments names it: a contract (`Parseable`) plus a per-type `type adapter` supplying a fallible `ctor` named <!-- test: parse_int, prim_ctor_through_bound -->
`parse(text:)`, as every type with a written form names its own (`Date.parse(text: t)`, *Construction*). A primitive
has no constructors of its own, so that `ctor` is the contract's, named with it (*`type adapter`*): generic code
writes `T.parse(text: s)` under a bound, and concrete code `Parseable::<int32>.parse(text: t)`;
`int32.parse(text: t)` is refused, naming that call. <!-- xfail: prim_ctor_bare --> Covers `int8`…`int64`, `uint8`…`uint64`, `float32`/`float64` and `bool` (exactly
`"true"`/`"false"`). `ParseableRadix::<T>.parseRadix(text:, radix:)` adds bases 2..36 for the integer widths (`ParseableRadix`), case-insensitive, with **no** `0x`/`0b` prefix — <!-- test: parse_radix -->
the base is already an argument. A base outside 2..36 is the caller's mistake, not the text's, so it panics. It is a <!-- test: parse_radix_base -->
name of its own rather than a `radix:` on `parse` because kama has no optional parameters, so every decimal parse
would state `radix: 10`, and because floats and `bool` share `parse` and have no base. Parsing is **strict**, as in Rust: no whitespace is trimmed and a trailing byte is an error, so <!-- test: parse_errors -->
`" 7"` and `"7x"` both fail. A float is read in Rust's spelling — a sign, then digits with an optional
fraction and exponent, or `inf`/`infinity`/`nan` in any case — so a hex float and a NaN payload fail too, <!-- test: parse_float_strict -->
and it is converted once, by `strtod` or `strtof`. Only overflow is `OutOfRange`; a value too small for the
type rounds to zero or a subnormal, as a literal does. A JSON number into a float field follows the same
rules, and one out of range or malformed fails the document. <!-- test: json_float_document -->

### ASCII (`std::ascii`) ✅

`import { std::ascii::isDigit, std::ascii::isAlpha, std::ascii::isSpace, std::ascii::toLower, … };` — `isDigit`, `isHexDigit`, `isAlpha`,
`isAlnum`, `isSpace`, `isUpper`, `isLower`, `isPunct`, `isControl`, `isAscii`, `toLower`, `toUpper`,
`digitValue`, all over `char`.

Named `ascii` rather than `char` for two reasons: `char` is a keyword, so `std::char` cannot be a module
path; and the name states the limit in every import line instead of a footnote. This is the same boundary
Zig draws with `std.ascii`; text beyond ASCII is `std::unicode` (below). Every predicate is **false** for a non-ASCII codepoint rather than guessing, and
`toLower`/`toUpper` return one unchanged — so they can never corrupt one. Free functions rather than
methods because `char` and `uint32` share a C type and the conformance registry cannot hold both.

### Unicode normalization (`std::unicode`) ✅

`import { std::unicode::normalize, std::unicode::NormalizationForm };` — `normalize(s:, form:)` returns `s` in one
of UAX #15's four forms, and `isNormalized(s:, form:)` asks whether it already is. One text can be spelled several
ways in code points (`é` precomposed or as `e` + a combining accent; the ligature `ﬁ`; a full-width `Ａ`), and
normalizing picks one spelling, so two strings that mean the same compare equal byte for byte. `Nfd`/`Nfc` are the
canonical forms, which keep the text exactly, decomposed or recomposed. `Nfkd`/`Nfkc` also fold compatibility
variants into plain letters — `normalize(s: "Ａﬁ", form: NormalizationForm::Nfkc)` is `"Afi"` — which is what <!-- test: unicode_normalize -->
SASLprep applies to a password before SCRAM hashes it, and what an identifier comparison or a search index usually
wants. A `string` in and a `string` out: UTF-8 both ways. The tables are the Unicode Character Database at one pinned
version, generated (`tools/gen-unicode`) and held to the UCD's own `NormalizationTest.txt`, every line of it, by
`tools/check-unicode.sh`. They are read-only data in a program that imports this module and in no other. Unicode
casing, whitespace and grapheme segmentation are the module's to add (ROADMAP_DETAIL §2).

**Fixed-point — `Fixed<B> comptime(int32 F)`.** A signed binary fixed-point `type value` in the same module, for
FPU-less targets and for exact fractional arithmetic: `+ - * /` through operator overloading (multiply and
divide widen through `int64` and re-scale), conversion to and from every number through `cast` — it implements
`Castable`, so `cast<Fixed<int32>#(16)>(3)`, `cast<float64>(q)` and `try cast<int8>(q)` read as they do for a number
(see *The three conversion verbs*) — and saturating
`satAdd`/`satSub`/`satMul`. The base operators trap on overflow like every other integer op above; the
`sat*` forms clamp. Pure library, no compiler support.

Both halves of the format are parameters. `B` is the **backing integer**, bounded by the `FixedBacking<B>`
contract (`int8`/`int16`/`int32`; `int64` is not one today, because `wide()` widens *into* an `int64` — a
native `int128` is a non-goal, and `std::num::mulWideI64` is the 128-bit product an `int64` backing would
widen through, an additive change if a consumer wants it), and `F` is the fraction count as a **comptime parameter** — so `Fixed<int32>#(16)` is
the classic Q16.16 and `Fixed<int16>#(8)` is Q8.8. The backing is *passed*, not computed from a bit count:
kama has no type-level computation — a type is passed, never computed, which is the simplicity line GOALS 4 draws — and Rust's `fixed` and C++'s `fixed_point<Rep, Exponent>` pass storage
explicitly for the same reason. Pairing a fraction with a backing too narrow to hold it (`Fixed<int8>#(16)`)
is a compile error, from one [`comptime assert`](#compile-time-assertions--comptime-assert-) in the type's <!-- xfail: fixed_bad_pairing -->
own body reading `sizeof(B)` — not a rule the compiler knows about this type. See
[MCU_READINESS.md](MCU_READINESS.md) for the no-FPU story it belongs to.

**Arithmetic on two values of one type yields that type.** `uint8 + uint8` is a `uint8`, at every width —
kama's own rule, the one Rust, Swift and Go have, and *not* C's integer promotion, which would make the
result an `int` and every sub-`int` expression a narrowing on the way back out:

```kama
fn uint8 hexDigit(uint8 v) {
    if (v < 10ui8) { return 48ui8 + v; }   // `uint8 + uint8` : uint8 — no cast, nothing to convert
    return 97ui8 + (v - 10ui8);
}
```

Two consequences worth stating, because C answers both differently:

- The result **wraps** into its own type rather than surviving at `int` width. `uint8 a = 200ui8, b =
  100ui8;` makes `a + b` equal to `44`, and it is 44 everywhere — `cast<int32>(a + b)`, `(a + b) > 250ui8`
  and `(a + b) / 2ui8` all read the wrapped value. C would carry 300 until something narrowed it, so the
  two agree only where the value is immediately stored into a `uint8`. An unsuffixed literal takes the other <!-- test: arith_literal_operand -->
  operand's type, so `a + 100` is the same `uint8` operation, and `int8` `100 + 100` traps as `a + b` does. <!-- test: arith_overflow_i8_literal -->
  Compile time computes every operation the same way, so a `comptime` value is the one run time would compute.
  That holds for `~` and a shift as well, at the operand's width, which for `usize` and `isize` is the target's: <!-- test: comptime_fold_complement_width -->
  `comptime usize HALF = (~cast<usize>(0)) >> 1;` is 2^63 − 1 on a 64-bit target and 2^31 − 1 on wasm32.
- A **shift** takes its type from its LEFT operand alone. The right one is a count, not a co-operand, so
  the two need not agree: `int64 x; x << someInt32` is fine, as is `(c >> 4ui8)` on a `uint8`. Both are <!-- xfail: op_shift_float -->
  integers: `n << 1.5` and `f << 1` are refused.

C's promotion is not part of kama's surface, which is the point: a reader should not have to know it to
predict which lines need a cast. The emitted C carries an explicit narrowing so the two agree.

**There is no implicit numeric conversion.** If two numeric types differ, the conversion is written down
— the Rust/Swift/Go rule. It applies in two places:

- **Wherever a value crosses into a destination of a stated type** — a local, a field, an assignment, a
  `return`, a `match` arm, an argument, an enum payload. `int8 a = big;` is an error wanting <!-- xfail: narrow_local, narrow_return, narrow_argument -->
  `cast<int8>(big)`. Every declaration's initializer is such a crossing — a `const` or `comptime` local, a
  module `static` or `comptime`, a type's `const` field or `comptime` constant — so `comptime int32 W = <!-- xfail: decl_init_every_kind -->
  sizeof(int64);` wants `cast<int32>(…)` exactly as `int32 w = sizeof(int64);` does.
- **Between an operator's two operands.** `int32 + uint8` does not compile, and neither does <!-- xfail: op_mixed_width, op_mixed_sign, op_compare_usize -->
  `int32 < usize`. That second one is the point: C answers `-1 < 1u32` with *false*, and a rule that
  covered assignments but not comparisons would leave the sharpest edge in place.

It is every crossing, not just narrowing — widening, a signedness flip and int/float in either direction
are all conversions. What is **not** a conversion, and needs no cast:

| | |
|---|---|
| a literal, typed by its destination — or by the other operand | `int8 a = 100;` · `float32 f = 3;` · `v < 10` on a `uint8` |
| arithmetic over literals, which is still the literal — including a shift of an unsuffixed literal whose value fits an `int32` | `int8 a = 2 + 3;` · `isize n = 1 << 16;` |
| arithmetic on one type, which yields that type | `a + b` on two `uint8`s |
| a shift, whose count is a count and not a co-operand | `x << someInt32` on an `int64` |
| a literal handed to a generic `T`, or arithmetic, a ternary or a `match` made only of literals, which takes the width its typed siblings bind | `pick(a: 0, b: n)` on an `isize n` · `clamp(x: x, lo: 0.0 - 100.0, hi: limit)` on a `float32 limit` <!-- test: generic_infer_literal_arith --> |
| a literal OPERAND of a generic argument, typed by the other operand | `sqrt(x: 1.0 + a)` on a `float32 a` is `sqrt<float32>` |
| a `match` whose every arm is a literal, typed by its destination | `return match (k) { case A: 0; case B: 1; };` from an `isize` function |
| a `bitcast` literal, typed by the target's width | `bitcast<uint64>(1.0)` reads `1.0` as a `float64` |

A literal takes the other operand's type only when it is a number of that kind: a float literal is no integer, so
`n + 1.5`, `n == 1.0` and `n += 2.5` on an `int32` are refused, as `int32 z = 1.5;` is. <!-- xfail: op_float_literal_int -->
An integer literal is a float's (`f + 1`). <!-- test: primitive_operator_kinds -->

**`bool` is a truth value, not a number.** It keeps its logic (`!`, `&&`, `||`, `&`, `|`, `^`) and its equality,
and has no arithmetic: `b + 1`, `-b`, `~b`, `b++` and `b += true` are refused, and so is an operator between a <!-- xfail: op_bool_arith -->
`bool` and a number (`b == 1`). Count one with `b ? 1 : 0`. <!-- xfail: op_bool_mixed -->
**`%` is an integer operator.** A float's remainder is `std::math`'s `fmod(x:, y:)`, as in C, C++, Go and Swift,
and `f % 2.0` is refused, naming it. <!-- xfail: op_float_remainder -->
A compound assignment is held to its operator's rules, since `a op= b` is `a = a op b`: `n += "x"` is refused as <!-- xfail: op_compound_string -->
`n + "x"` is.

A **named** constant is not a literal: `comptime int32 N = 5;` states a type, so `int8 x = N;` wants a <!-- test: literal_destinations -->
cast. A constant that does not *fit* its destination is rejected for that instead (`int8 a = 300;`). <!-- xfail: lit_oob_local, lit_oob_constref_argument, generic_literal_fold_oob -->
So is a ternary's literal arm, since a ternary yields one of its arms: `int8 a = c ? 1 : 300;` is refused for its <!-- xfail: lit_oob_ternary_arm, lit_oob_ternary_argument -->
`300`, which no `int8` holds, though only the run where `c` is false reaches it.

**An array literal's element is such a crossing too, into the element type** — written out or a fill, nested, at <!-- test: array_literal_element_type -->
compile time as at run time. So `[4611686018427387904, 1]` builds an `InlineArray<int64>`, and `[300, 1]` is no
`InlineArray<uint8>`, as `uint8 x = 300;` is no `uint8`; an `int64` local is no `int32` element. Through `0.9.1068` <!-- xfail: array_literal_element_out_of_range, array_literal_fill_out_of_range, array_literal_nested_out_of_range, array_literal_comptime_out_of_range -->
the elements were judged by nothing: `[300, 1]` built and held 44, and the wide literal was refused as too wide for <!-- xfail: array_literal_element_conversion, array_literal_element_kind -->
`int32`.

**A float literal is typed the same way.** Beside a `float32` — an operand, a ternary's other arm, a destination, <!-- test: float32_literal_typed -->
a `cast<float32>` — an unsuffixed `0.319` *is* a `float32`, so `x == 0.319` compares two `float32`s and `x * 0.1`
is `float32` arithmetic, exactly as `x == 0.319f32` and `x * 0.1f32` are. Its value is the decimal rounded once, to
`float32`, and compile-time code computes it the same way (`tests/comptime_float32_literal.kama`). One past the <!-- test: comptime_float32_literal -->
range it is typed to is rejected: `float32 f = 1e39;`, like `1e39f32` and `1e999`, has no value to give. <!-- xfail: float32_literal_out_of_range, float_literal_suffix_overflow, float64_literal_overflow -->

**A `ref` parameter is a destination like any other.** A literal has no address, so one bound to a
`const ref` is materialised into a temp — and that temp is the parameter's storage, typed by the
parameter: `a.contains(item: 2)` on a `DynamicArray<int64>` stores an `int64`, and the same call on a
`DynamicArray<isize>` stores an `isize`. It reads as a detail of the lowering and is not one. Typing the
temp from the literal instead handed the callee a four-byte slot to read eight bytes out of, and the
container answered `false` for a value it held (`tests/constref_literal_width.kama`, fixed in `0.9.138`).

### `isize` is the size type; `usize` is the C ABI

**A length, a count and an index are an `isize`** — every collection's `length()`/`count()`, every
`operator[]`, every index parameter, `string`/`Fixed`/`View` included. `usize` is reserved for quantities
crossing into C: `sizeof`, an allocation size, an `extern fn` mirroring a `size_t`.

`isize`/`usize` are platform-varying (`ptrdiff_t`/`size_t` — 8 bytes on x86_64/arm64, 4 on wasm32/thumbv6m),
which is why they keep `size` in their names: the name is what says a crossing to a fixed width needs a
cast, and `isize → int32` is a genuine narrowing on a 64-bit host. The other two platform-varying types
are **`clong`/`culong`**, C's `long`/`unsigned long` — 4 bytes on Windows, 8 elsewhere, so an `extern`
mirroring a C `long` must say `clong`, never `isize`. All four take the same refusals: `bitcast` is refused <!-- test: clong_extern -->
(a reinterpret that holds on one target breaks on the next), and there is no wire format. A compile-time <!-- xfail: bitcast_clong, clong_serialize -->
`sizeof` of one is this build's number, as a run-time one is: 8 on x86_64 Linux, 4 on Windows or wasm32. <!-- test: comptime_layout -->

**`cchar` is C's `char`, and never a value.** kama's `char` is a 32-bit codepoint; C's is a byte that is a
third type beside `int8` and `uint8`, and a libc prototype spelled `const char*` warns on either. So `cchar`
exists only as what a raw pointer points at — `UnsafeConstPtr<cchar>` is `const char*` (what `string.cstr()` <!-- test: cchar_extern -->
returns), `UnsafePtr<cchar>` is `char*`, nested and in a `type extern value` field alike — and every bare use
is a compile error: a local, a field, a parameter or return outside a pointer, a generic argument, a `cast` <!-- xfail: cchar_bare_local, cchar_field, cchar_generic_arg, cchar_adapter_target, cchar_elem_read -->
target, `sizeof`, and reading `p[i]` through one; the bytes are a `cast<UnsafePtr<uint8>>` away. A raw
pointer's `char` meaning C `char` was the alternative, and is a non-goal: `DynamicArray<char>.dataPtr()`
would declare a 1-byte stride over a 4-byte buffer.

The size type is **signed**, which is the part that is easy to get wrong. The intuition says a length
cannot be negative, so make it unsigned — but unsigned does not *prevent* the invalid state, it makes it
*unrepresentable*, so an erroneous negative becomes an enormous positive instead of an obvious `-1`:

```kama fragment
usize len = 0;   usize last = len - 1;    // 18446744073709551615 — silently
isize len = 0;   isize last = len - 1;    // -1, which fails `< length` and trips a bounds check
```

kama traps signed overflow in every build and lets unsigned wrap (it is defined), so `usize` would put the
most common length expression, `len - 1`, in the one arithmetic domain with no protection. The collections
already relied on signedness: `operator[]` bounds-checks `i < 0 || i >= len`, a test that cannot be written
against an unsigned index. Go's `len() -> int`, Swift's `Int`, Python's `Py_ssize_t` (PEP 353) and C++20's
`std::ssize()` all landed in the same place; the unsigned camp (C, C++, Rust, Zig) predates the lesson.

**They carry the four value contracts, and deliberately not the two wire ones.** `isize`/`usize` implement <!-- xfail: serialize_isize_field, deserialize_usize_field -->
`Formattable`, `Hashable`, `Equatable` and `Comparable`, so a length can be interpolated, be a `Map`/`Set` key,
be `contains`-searched and be sorted — the four a size type needs, given that every `length()`, `count()`
and index is one. They implement **neither `Serializable` nor `Deserializable`**, and they are the only
primitives that do not: a stream is read by a program that is not the one that wrote it, so a field whose
width is `ptrdiff_t` would be 8 bytes written natively and 4 read on wasm32. A platform-varying width has
no wire format. Give a serialized field a fixed width (`int64`/`uint64`) and `cast` at the boundary;
`@generate(Serializable)` over an `isize` field is an error naming the field. <!-- xfail: serialize_isize_field -->

The same line divides everything else about them: `bitcast` is refused (an equal-width reinterpret that <!-- xfail: bitcast_clong -->
compiles on one target is a different program on the next), while `Formattable`'s widening `cast<int64>` and a
compile-time `sizeof` — this build's number, like the run-time one — are not. **What decides is whether the
operation needs ONE width on every target.**

**Bare `int` is not a kama type.** It was an alias for `int32` carrying no information of its own, and a
reader coming from C or Go would expect a *platform* width from the name — the opposite of what it meant.
Write `int32` for a fixed 32-bit integer, or `isize` for a size. **`double` is gone the same way** — it
aliased `float64`, and every kama float states its width. Neither `uint` nor `float` ever existed, but both
get the same diagnostic, because a C or Go reader will try them and "unknown type" would send them hunting
for a missing import instead of a different spelling.

**The rule holds through a binding.** A `foreach` element and a `match`-arm payload are typed values like
any other, so both of these are errors wanting a cast — they are not a hole the rule quietly skips:

```kama fragment
foreach (int64 x in xs) { int8 n = x; }                              // error, not 44
int8 n = match (big()) { case Some(value: c): c; case None: 0i8; };  // error, not 44
```

Where kama cannot be certain of a type it still says nothing rather than guessing — a type parameter, a
comptime parameter, an `extern fn` result, an intrinsic with no declared return type, and a
value-producing `match` seen before its arms are bound. Silence there is deliberate: a rule built on a
classifier that confuses "this is a primitive" with "I have no idea" is either silent on every primitive or
fires on every unresolved name.

### Two types are two types, even when they share a representation

The rule above is about *width*. This one is about **identity**: a value must already have its
destination's type, and sharing a machine representation does not make two types one. It reaches the three
kinds of type that a C backend would otherwise let blur together.

**A plain `enum` is not an integer, and not another `enum`.** Its values are named variants, so:

```kama fragment
type enum A : uint8  { A0, A1, A2 }
type enum B : uint8  { B0, B1, B2 }

A a = A::A2;
B b = a;              // error — two distinct enums, whatever tag width they share
uint8 n = a;          // error — an enum is not its underlying integer
A back = n;           // error — an integer names no variant until it has been checked
A z = 0;              // error — an enum value is written by name: `A::A0`
A c = a + A::A1;      // error — the result would be an `A` that is no declared variant
bool q = (a < A::A1); // error — ordering is `Comparable`: `@generate(Comparable)` on `A` gives it one
```

(`tests/xfail/identity_enum_cross_enum.kama`, `identity_enum_to_int`, `identity_int_to_enum`,
`identity_enum_int_literal`, `identity_enum_arith`, `identity_enum_order`, `identity_enum_cmp_cross`.)

The two directions have different doors, because they are not symmetric. **Enum → integer is total**, so
it is an ordinary cast: `cast<int32>(Code::Bad)`. **Integer → enum is fallible by construction** — an
arbitrary integer names no variant — so it is `try cast<Color>(x)`, yielding `Optional<Color>`, and the
`None` arm is where a byte off a wire gets handled. `==`/`!=` between two values of the *same* enum is
the one operator that stays; everything else goes through `match`.

**`char` is one Unicode codepoint, not a number.** `s[i]` is a `uint8` (a byte); `.chars()` yields
codepoints. The two never cross implicitly, in either direction:

```kama fragment
char c = 'a';   uint32 u = 65ui32;
uint32 n = c;   // error — cast<uint32>(c)
char d = u;     // error — cast<char>(u)
char e = 65;    // error — write the character: 'A'
```

That last line is where contextual literal typing stops. `float32 f = 3;` is accepted because 3 *is* a
`float32`; `65` is not a codepoint, it is an integer standing in for one.
(`tests/xfail/identity_char_to_int.kama`, `tests/xfail/identity_char_literal.kama`.)

**A `fnptr` signature type is nominal.** Two signatures with the same shape are still two types, and
assigning one signature-typed value into another is an error — including, and especially, when the shapes <!-- xfail: identity_sig_cross_sig, identity_sig_arity -->
differ, since calling through a mismatched function pointer is undefined behavior that neither the C
compiler nor the sanitizers will report here. Assigning a *function* to a signature is checked
structurally and is unaffected.
(`tests/xfail/identity_sig_cross_sig.kama`, `tests/xfail/identity_sig_arity.kama`.)

**A user class is not another user class.** Two `type value`/`type resource` declarations are two types
however alike their fields, and a value of one is never accepted where the other is declared — in a
local initializer (one marked `give` included), an assignment, an argument, a `return`, or an operator's operand: <!-- xfail: class_identity_value, class_identity_operator, class_identity_give_init -->

```kama fragment
type value Mat4 { … }   type value Vec4 { … }
Vec4 v = …;
Mat4 m = v;             // error — unrelated types; convert explicitly, or take a contract both implement
Mat4 p = m * v;         // error — `Mat4 * Vec4` needs an operator declared for that pair
```

The rule holds inside a generic body too: `fn f<T>(T x) { Mat4 m = x; }` is judged per instantiation,
and is an error exactly when `T` is bound to something other than `Mat4`. <!-- xfail: class_identity_generic_fn, class_identity_generic_type -->
(`tests/xfail/class_identity_value.kama`, `class_identity_operator`, `class_identity_generic_fn`,
`class_identity_generic_type`.)

What this rule does **not** touch: a contract destination (which admits every kind by design, so
`Hashable h = someInt32;` keeps working), an inheritance upcast, `Owned`/`Shared`/`Optional` promotion,
and any hand-off whose type kama cannot resolve — the same silence the width rule keeps. Every exemption is
pinned, running, by `tests/identity_exemptions.kama`. Binding a value to a contract it does *not*
implement is a separate error (`tests/xfail/contract_arg_nonconforming.kama` and its two siblings).

**No undefined behavior in arithmetic** (Rust's model). Every integer operation is *defined* — never C's
UB:
- **Signed overflow** (`+`/`-`/`*`, and `-x` on `TYPE_MIN`) **traps** in debug builds (catches the
  accidental-overflow bug during development — `kama: arithmetic overflow -- int32 + overflowed`,
  `tests/trap/signed_overflow`, `neg_min`) and **wraps** two's-complement in release (`-fwrapv`, zero-cost,
  *defined* — not UB). The debug check is the compiler's own (`KAMA_ADD`/`SUB`/`MUL`/`NEG`, or `KAMA_ADD_T` & co.
  where the operand type is known — the overflow builtins under `!NDEBUG`, the plain operator under `NDEBUG`), so a debug overflow prints which operation
  overflowed, runs the panic hook and is recoverable inside an `@onPanic` region. **A compound assignment
  and `++`/`--` follow the same rule** through place operators that take the place by address — `a[idx()]
  += 1` evaluates its index exactly once, `i++` hands back the old value — which is also what gives `int8
  x += y` the range check C's `+=` never had (`tests/trap/compound_overflow_i8`, `tests/arith_compound_place_once`).
  Intentional signed wrapping is opt-in: `std::num`'s `wrappingAddI32`/`wrappingSubI32`/`wrappingMulI32`/
  `wrappingNegI32` (+ the `I64` set) always wrap and never trap (computed in the unsigned type), or just use
  unsigned math directly. **Unsigned overflow always wraps** (as C already defines).
- **Divide by zero** and **`INT_MIN / -1`** **trap** in every build — always bugs, never UB. Both are
  **emitted by the compiler** (`KAMA_DIV`/`KAMA_MOD` in the runtime header: one branch per fault, then a
  cold leaf that prints `kama: division by zero`, runs the panic hook and, inside an `@onPanic` region,
  recovers). The `TYPE_MIN / -1` check is on the *operands*, since `INT64_MIN / -1` overflows the width a
  result check would use (`tests/trap/div_zero`, `mod_zero`, `intmin_div`, `intmin_div64`); `TYPE_MIN % -1`
  is `0`, where C traps computing it.
- **Shift ≥ the promoted width, or negative,** **traps** (`kama: shift by 40 is outside the 32-bit width` —
  `tests/trap/shift_width`); a **signed left shift into the sign bit** (`1 << 31`) is **defined** (computed
  in the unsigned type — a defined bit pattern), so bit-twiddling is safe.
- **Out-of-range or NaN `float → int`** **traps** (`tests/trap/float_cast_oob`); in-range truncates toward zero.
  In range means the truncation fits, so `cast<uint8>(-0.5)` is `0` and `cast<int8>(-128.5)` is `-128`, as in C,
  Rust and Swift, while `cast<int8>(-129.0)` traps (`tests/try_cast_float`, `tests/trap/float_cast_low`).
  A **constant** float that would trap, or a NaN, is rejected at compile time instead, whether a literal, a <!-- xfail: cast_const_float_oob, cast_const_float_name, cast_comptime_float_oob, cast_comptime_nan -->
  `comptime` name or arithmetic on them.
- **A narrowing `cast<T>(x)` whose value does not fit `T`** **traps**, in every build — the integer sibling
  of the line above, and the same policy for the same reason. `cast` preserves the *value*, so a value that
  does not fit is not a conversion but a different number: `int32 big = 300; int8 a = cast<int8>(big);`
  aborts rather than binding 44. A **constant** that does not fit is rejected at compile time instead. The <!-- xfail: cast_const_oob -->
  escapes are explicit and cost nothing: **`truncate<T>(x)`** keeps the low bits, **`try cast<T>(x)`** hands
  back `Optional<T>`. A widening, a same-type cast, and one whose operand provably fits emit no check at
  all, and where the check remains its bounds are compile-time constants — so the comparison that cannot
  fail folds away. The 64-bit targets are judged too, at the value's own signedness: `cast<uint64>(-1)` is <!-- xfail: cast_const_u64_negative, cast_const_i64_past_max -->
  rejected. **A conversion the compiler evaluates answers what run time answers**: in a `comptime` <!-- xfail: cast_comptime_fn_oob, cast_comptime_u64_negative, cast_comptime_surrogate -->
  initializer or a `comptime fn`, `cast` is rejected where it would trap, `try cast` builds its `Optional` <!-- test: comptime_cast -->
  (`None` exactly there), and only `truncate` keeps the low bits.
- **The signed-overflow rule holds at EVERY width** — `int8` and `int16` behave exactly as `int32` and
  `int64` do. This used to be a documented exception, and it is worth recording why, because the cause is
  not obvious: C promotes `int8`/`int16` operands to `int`, so `100i8 + 100i8` is computed as 200 where
  `-fsanitize=signed-integer-overflow` sees nothing at all, and kama's own narrowing of the result back to
  `int8` (the *D-arith* rule above) is a **conversion**, which the overflow check does not watch either.
  The value silently became `-56` while `int32 MAX + 1` trapped. The compiler now emits the check the
  sanitizer cannot: `+ - *` on a signed sub-`int` are range-checked against the operand type, trapping in
  debug and truncating in release, and `/` is checked in **every** build because the only division that can
  overflow is `TYPE_MIN / -1`, which the rule above promises unconditionally
  (`tests/trap/arith_overflow_i8`, `arith_overflow_i16`, `arith_div_i8_min`).
  **Shifts are deliberately exempt** — `<<` takes its type from the left operand alone and a signed left
  shift into the sign bit is *defined* (above), so `3i8 << 7i8` is `-128`, not an overflow
  (`tests/arith_same_type`). **Unsigned is untouched at every width:** wrapping is defined and stays silent.

Enforced by the compiler's own checks in the emitted C (`KAMA_DIV`/`KAMA_MOD`/`KAMA_SHL`/`KAMA_SHR`,
`kama_f2i_chk`, the narrowing checks) + `-fwrapv` — so a kama program can't hit arithmetic UB whether
built debug or release, and every fault it can raise takes ONE path: a message, the panic hook, recovery
inside an `@onPanic` region. Until `0.9.160` division by zero, a bad shift and a float cast were
`-fsanitize-trap` — the same compare-and-branch, lowered to a bare `__builtin_trap` that printed nothing,
ran no hook and could not be recovered from; and any `-fsanitize` at all is what made emscripten refuse
`-sWASM_WORKERS`, so there was no audio thread in the browser.
⚠️ **The two tiers differ in exactly one macro definition**, and that is load-bearing rather than
incidental. `-fsanitize=signed-integer-overflow` used to supply the debug trap, and it was not reliably
suppressed by `-fwrapv` (Apple clang does not suppress it; Ubuntu clang and gcc do), so passing it in
release made overflow trap on one platform and wrap on another *and* cost a compare-and-branch on every
signed add and multiply — against an invariant that calls release arithmetic C-parity. Since `0.9.161` no
tier passes it: the debug check is `KAMA_ADD` & co. under `!NDEBUG`, and under `NDEBUG` the same macros
are the plain operator, so the release tier relies on `-fwrapv` alone with the one case it does not
define (`TYPE_MIN / -1`) checked explicitly. `tools/check-release-arith.sh` asserts both the semantics
and the zero cost, on a tier the fixture suite cannot build.

```kama
import { std::math::F32Vec3, std::math::F32Mat4 };
fn uint8 main() {
    F32Mat4 vp = F32Mat4.perspective(fovyRad: 1.0472f32, aspect: 1.777f32, near: 0.1f32, far: 100.0f32)
            * F32Mat4.lookAt(eye: F32Vec3.of(x: 0.0f32, y: 2.0f32, z: 5.0f32),
                           center: F32Vec3.zero(), up: F32Vec3.unitY());   // method chaining
    F32Vec3 p = vp.transformPoint(p: F32Vec3.of(x: 1.0f32, y: 0.0f32, z: 0.0f32));
    return cast<uint8>(p.length());
}
```

### Standard I/O (`std::io` / `std::fs` / `std::net` / `std::process`) ✅

A native, single-binary I/O foundation — **library over FFI, no new language surface** beyond the prelude's
`enum Unit` (the empty `Result<Unit, E>` payload — one error convention for void-fallible ops). `std::io`
gives `IoError` + error classification; `std::fs` gives a RAII `File` (fd closed by its destructor; opened
`Read`, `Write` — create/truncate — `Append`, `ReadWrite` — create, never truncate — or `CreateNew`, which is
`AlreadyExists` if anything is at the path, in the same step as the create <!-- test: fs_create_new -->), with random access: `seek`
(a `SeekFrom` — `Start`, `Current` or `End`), `readAt`/`writeAt` at an offset, which leave the cursor where it was on
every OS (Windows moves it for a positioned call, so kama puts it back, as Go does), and `setLength`; a pipe has no
position and answers `NotSeekable` <!-- test: fs_random_access --> <!-- test: proc_pipe_seek -->; a lock on the whole file — `lock`/`lockShared` <!-- test: fs_file_lock -->
wait, `tryLock`/`tryLockShared` answer `WouldBlock` when it is held elsewhere, `unlock` and closing release it, and so
does the holder's death, so a lock file needs no pid check (Rust's `File::lock`; `flock` on Linux and macOS, advisory;
`LockFileEx` on Windows, mandatory — another handle's read or write fails while it is held; none on wasm, `Unsupported`); plus free `readFile`/`writeFile`/`readText`/`writeText`/`stat`/`readDir`/`remove`,
`createDir`/`createDirAll`/`removeDir`/`removeDirAll`/`rename`/`exists`, `symlink` and `hardLink` <!-- test: fs_links -->
(`original:`, `link:`; on Windows a symbolic link wants Developer Mode or a privilege, past which it is `PermissionDenied`, and
wasm's filesystem has no hard links), and a `Metadata` of `size`,
`kind`, `modified` (a `std::time::Timestamp` — nanoseconds where the filesystem records them, whole seconds
on Windows), `changed` (the change time — `st_ctim`, Windows' `ChangeTime` — which no user tool can set back, as `cp -p`
and `touch -r` set `modified`), `id` (a `FileId`, equal for two reads of one file through any path, kept by a rename: a
device and inode on Linux and macOS, a volume serial and a 128-bit file id on Windows; `Equatable` and `Hashable`, so a <!-- test: fs_metadata_identity -->
cache keys on it — git's index keys on the same) and `permissions` (the nine bits the file records, not an access check — below). `kind` is a `FileKind`
— `File`, `Dir`, `Symlink`, `Fifo`, `CharDevice`, `BlockDevice`, `Socket`, `Other` — with `isFile()`, `isDir()` and
`isSymlink()` for the common questions; `stat(path:)` follows a symbolic link and `symlinkStat(path:)` describes the
link itself, and `File.metadata()` asks an OPEN file, so a check and the read after it are about one file. <!-- test: fs_file_kind -->
An open `File` does not hold its path: while it is open, the path can be renamed, removed, created again or replaced
by a `rename`, and the file reads on through all of it — POSIX's rule, kept on Windows by opening every file with delete
sharing, as Rust's std does. <!-- test: fs_open_rename_remove -->
`owner` and `group` come from the same stat, so they describe the same file as `permissions` (libpq accepts a <!-- test: fs_owner -->
group-readable key only when root owns it). On Linux and macOS they are a `std::process::UserId` and `GroupId`, the
stat's `st_uid`/`st_gid`. On Windows they are an `Optional` of each: the SIDs the file's security descriptor names,
which the stat reads for `permissions` anyway, and `None` where this account may not read that descriptor —
another account's private file. Rust and Go expose no owner on Windows, and Python and Node report `0`.
`std::net` gives RAII `TcpListener`/`TcpStream` (blocking TCP),
`UnixListener`/`UnixStream` (Unix-domain) and `UdpSocket`. All fallible calls return `Result<…, IoError>`, consumed by `match`.

**Sockets on a fiber.** A socket call that would block — a read or a write, an accept, a connect, a datagram's send or
receive, a `sendFile`, descriptors passed over a Unix socket — parks only its fiber on an isolate that runs fibers, and <!-- test: fiber_tcp_echo, fiber_tcp_bulk, fiber_unix -->
the core runs the others until the socket is ready (KR-3, `docs/design/fibers.md` decision 7). The same call blocks the
thread on an isolate that runs none, so a function is written once for both. Underneath, kama makes such a socket
non-blocking and registers it with the isolate's scheduler at its first wait; neither is the program's to see:
- **A socket the program made non-blocking keeps answering `WouldBlock`**, on a fiber too, for a program that drives <!-- test: fiber_net_user_nonblocking -->
  its own `Poller`.
- **A socket moved to another isolate** is taken off the first isolate's scheduler by whichever isolate next uses or <!-- test: fiber_net_handoff, fiber_net_timeout_handoff -->
  drops it, even straight after a read on it timed out; on an isolate that runs no fibers it is a blocking socket again.
- **`intoDescriptor()` hands the descriptor back in the mode the program asked for**, off any scheduler; `adopt` reads <!-- test: fiber_net_descriptor -->
  the mode a descriptor arrives in on POSIX, and takes it as blocking on Windows, which cannot read it back.
- **`rawHandle()` lends the descriptor as it is**, non-blocking on a fiber. A `duplicateDescriptor()` shares the open
  socket's mode, so one used on a fiber is non-blocking; kama's own data calls there pass `MSG_DONTWAIT` (POSIX), so a
  duplicate set back to blocking cannot stall the core.
- **On Linux a Unix-socket connect to a full accept queue** is made again after a pause until there is room, as a
  blocking connect waits; the program's own non-blocking connect answers `WouldBlock` there.
- **A socket's first wait on a fiber allocates its registration**, and so does a pipe end kama made, so in a program
  that runs fibers `@noheap` code may make no socket call and no `File` read or write (KR-245); a standard stream's
  wait lasts the one call and allocates nothing, and since a timed park grows the scheduler's timer heap, no channel wait or join
  either. A program runs fibers when its code spawns one: importing `std::concurrent` for a channel or an isolate is
  not running fibers, and such a program compiles none of this. <!-- test: onpanic_channel_no_fibers -->
- **`std::time::sleep` parks too**, and so does `Poller.wait` on epoll and kqueue, on the Poller's own descriptor, so a <!-- test: fiber_sleep, fiber_poller_wait -->
  fiber that drives its own `Poller` does not stop the isolate's others. A Windows `Poller` has no descriptor to park
  on, and there a fiber's wait still blocks the thread until the offload pool (KR-3 step 7).

**Two fibers on one socket.** A proxy copying both ways or a WebSocket with a heartbeat is a reader and a writer at once, and a <!-- test: fiber_tcp_split, fiber_dgram_split, fiber_unix_split -->
two fibers may not both hold one socket by `ref`, so a socket comes apart. `give conn.split()` consumes a `TcpStream` and answers a `TcpHalves`,
taken apart by `match`: `case Halves(reader: r, writer: w)`. A `TcpReader` is a `Reader` with `setReadDeadline`, a `TcpWriter` is
a `Writer` with `sendFile` and `setWriteDeadline`, and both have the addresses. Each half calls the socket's own methods, so
each keeps its own direction's deadline, and one set before the split still holds. A `UnixStream` splits into a `UnixReader` and a
`UnixWriter`, which add `peerCredentials`, `recvDescriptors` and `sendDescriptors`; a `UdpSocket` into a `UdpReceiver` and a
`UdpSender`, and a `UnixDatagram` likewise, named for their calls. Settings of the whole socket (`setNoDelay`, multicast,
`setNonBlocking`, a datagram's `connect`) are made before the split or after `reunite`. <!-- test: net_split_reunite -->
- **Dropping a stream's writer sends a FIN,** so the peer reads end of file while the reader still reads its reply. The last half to go
  closes the socket, and removes a file a `UnixDatagram` bound.
- **The way back is `TcpStream.reunite(reader: give r, writer: give w)`**, likewise on the other three. Halves of two different sockets
  are refused with both handed back, in a `TcpUnjoined`, an `Error` taken apart by `match`.
- **Neither half is `Sendable`:** they share one socket with fields each one's calls change, and thread-per-core never moves a <!-- xfail: tcp_half_not_sendable -->
  connection. `reunite` gives back a stream that may cross. A half is 8 bytes, and the split allocates one cell for the socket.

**Pipes and children on a fiber.** A `File` over a pipe, a FIFO or a terminal parks only its fiber while it waits, as a <!-- test: proc_fiber_pipe, fiber_sched -->
socket does, and so do `StdIn`, `StdOut` and `StdErr`, `Process.wait()` until the child exits, and `Command.run()`
while it captures; off a fiber each blocks its thread as before. Go and tokio put a child's pipes on their poller the
same way, and Rust's std blocks. Which descriptors kama switches is the rule that keeps the parking invisible:
- **Only a pipe end kama made is made non-blocking**: `Command`'s `Stdio::Piped` ends, which `Process.stdout()` lends
  and `takeStdout()` hands out. The child's end is its own open file and never sees the mode.
- **Any other descriptor is never switched**: stdin and the other standard streams, a FIFO opened by path, a
  descriptor `File.adopt` took. Its mode belongs to every process sharing it (Node's libuv switched inherited stdio
  and left the parent shell's terminal non-blocking). On a fiber its call waits for readiness, parked, and is then made
  blocking, which readiness makes safe for one reader; a write then takes at most `PIPE_BUF` bytes, which a ready pipe
  takes whole. A descriptor the OS will not watch, `/dev/null`, is read as off a fiber.
- **A pipe end kama made is blocking again once it is handed out**, by `intoDescriptor()` or `duplicateDescriptor()`, <!-- test: proc_fiber_pipe -->
  and for good: a child given it, or the duplicate, reads a blocking stream, and the `File`'s own later calls on a fiber
  still park, as an inherited pipe's do. Go's `File.Fd()` and tokio's `ChildStdout` into a `Stdio` do the same; a
  socket's duplicate keeps the mode instead, since its calls pass `MSG_DONTWAIT` and a pipe's `read` has no such flag.
  On Windows the end goes through a relay thread instead, as Rust's std does: an overlapped end cannot be made
  synchronous, and `ReadFile`'s documentation calls one broken under a reader that passes no OVERLAPPED, so an
  anonymous pipe takes its place under the same descriptor number and a thread copies between the two until either
  side ends. `rawFd()` lends the descriptor as it is: on Windows, the overlapped end until it is handed out.
- **A child's exit is watched without a process-wide handler**: a pidfd on Linux 5.3 and later, `EVFILT_PROC` on macOS
  and the BSDs, the process handle itself on Windows (a wait completion packet into the scheduler's port), and
  elsewhere, or where seccomp refuses `pidfd_open`, a look with `WNOHANG` after a pause that doubles from 1 ms to 64 ms.
  No SIGCHLD handler is installed for a host or a library to collide with.
- **On Windows a pipe end kama made is the overlapped end of a named pipe**, and the child's end is synchronous, as <!-- test: proc_fiber_pipe, fiber_sched -->
  libuv, Python and Rust before 1.89 make them. A read or write on a fiber parks on the end's event, through a wait
  completion packet into its scheduler's port; on a thread it waits on that event, and measured no slower than an
  anonymous pipe. `Command.run()` captures both streams with no thread. An inherited stream, a console or an anonymous
  pipe has neither readiness nor overlapped I/O there, so on a fiber its read or write holds the core until KR-3 step
  7's pool takes it; a child's own standard streams are such.
- A regular file's read waits on the disk, not on a peer: it is the plain system call, and goes to the offload pool
  with KR-3 step 7.
- **A name lookup on a fiber parks on Windows**: `resolve` hands Windows' own lookup (`GetAddrInfoExW`) an event and <!-- test: fiber_resolve -->
  parks on it, so the isolate's other fibers run while the lookup is out; on a thread it runs inline, as before.
  Elsewhere it is `getaddrinfo`, which takes no event, so on a fiber it holds the core until KR-3 step 7's pool takes
  it. A numeric host is no lookup and never waits.

- **On Linux the scheduler runs on io_uring** wherever the kernel allows it (6.1 or later, and not refused by a
  container's seccomp, SELinux or `kernel.io_uring_disabled`), and on epoll everywhere else; `KAMA_IO_URING=0` picks
  epoll ([targets.md](targets.md)). Android always runs epoll, with millisecond deadlines: an app's seccomp filter ends
  a process that asks for a ring or a finer wait, rather than refusing the call. Neither changes what a program does. A stream read or write that waits is handed to <!-- test: fiber_read_cancel, fiber_write_cancel -->
  the kernel with the caller's buffer, and the fiber leaves the wait only once the kernel has let go of it: a read whose
  deadline passes loses no byte, and a write whose deadline passes has sent exactly the count it reports. On x86-64
  every write is handed to the kernel, and elsewhere a write makes its system call first and is handed over only when
  the socket is full: a measured delta ([benchmarks/servers.md](benchmarks/servers.md), *io_uring*). One deployment
  runs faster on epoll: a server whose clients are mostly on its own host, at thousands of connections a core, since
  loopback charges the server for its client's receive of every reply and that receive costs more under the ring
  (servers.md, *At 10,000 connections on loopback*).

**Deadlines.** `setReadDeadline(at:)` and `setWriteDeadline(at:)` on a stream or a datagram socket, and <!-- test: net_deadline, fiber_deadline -->
`setAcceptDeadline(at:)` on a listener, take an absolute `Instant` and keep it until it is reset; `Optional::None`
clears one. A call made once it has passed fails with `Err(TimedOut)` at once, even with bytes waiting, and so does a
call still waiting when it passes (Go's model, KR-3 decision 11). One deadline therefore bounds an exchange of several
calls — a request read in pieces, a `writeAll` — where a per-call timeout (Rust's `set_read_timeout`, Java's
`setSoTimeout`) restarts on every call, so a peer that sends a byte at a time holds it open for ever; set it before
each call for a per-call limit. A connect's deadline is `ConnectOptions.deadline`, through `connectWith`, as <!-- test: net_connect_deadline -->
`ListenOptions` goes through `bindWith`. On a fiber the call parks until the deadline; on a thread a socket with one
waits in a poll for the time left, and a socket with none costs the one system call it always did.

**An `IoError` is a kind and, when the OS reported it, the OS's code** — the two facts every mainstream library keeps
apart. `e.kind()` is an `IoErrorKind` (`NotFound`, `AlreadyExists`, `PermissionDenied`, `WouldBlock`, `ConnectionRefused`, …,
`Interrupted`, `Other`), which a caller branches on with `match (e.kind())`. `e.rawOsError()` is the POSIX errno or,
on Windows, the Winsock or Win32 code, and `e.message()` quotes the system's own words for it: <!-- test: io_error_model -->
`"not found (os error 2: No such file or directory)"`; `e.osMessage()` is those words alone, as `strerror` gives
them, or `None` when no OS code backs the error. So two failures of one kind stay distinguishable to whoever
reads the log — `EPERM` and `EACCES` are both `PermissionDenied`, and say "Operation not permitted" and "Permission
denied" — and an unclassified one is `Other` with its code and text rather than a bare "i/o error". An error kama
raises itself, `IoError.make(kind: IoErrorKind::InvalidInput)`, has a kind and no code. `Interrupted` is a signal
arriving during a blocking call; `Poller.wait(timeoutMs:)` absorbs it and waits out the time that is left.
`TooManyOpenFiles` is Rust's name with its scope: the process (EMFILE, Winsock's `WSAEMFILE`, Win32's <!-- test: proc_open_file_limit -->
`ERROR_TOO_MANY_OPEN_FILES`) or the whole system (ENFILE) at its limit on open files and sockets. That is an
`accept` that cannot take the connection, an `open` or a `socket`. `NotConnected` is Rust's name too: a socket with <!-- test: net_not_connected -->
no connection (ENOTCONN, Winsock's `WSAENOTCONN`), such as the peer of a UDP socket that never connected.
`InvalidData` is Rust's name for someone else's bytes that the operation cannot accept: text that is not UTF-8, a <!-- test: fs_text -->
compressed stream that is corrupt or fails its checksum, an archive header that does not parse. `InvalidInput` is the
caller's own argument. `LimitExceeded` is a bound the caller set being reached, such as a decoder's limit on its output.
`Unsupported` is Rust's name for a call this platform does not have, such as a file lock on wasm or a file's <!-- test: fs_file_lock -->
permissions on the Xbox: ENOSYS, ENOTSUP or EOPNOTSUPP (Win32's `ERROR_CALL_NOT_IMPLEMENTED`, Winsock's `WSAEOPNOTSUPP`),
which `Other` would leave a program unable to tell from a failure it cannot name. `OutsideRoot` is a path given to a
`std::fs::Root` that would leave the root's directory (*A directory as a root*, below). kama raises it, so it carries
no OS code: Linux's own answer is EXDEV, which is also a rename across file systems. <!-- test: fs_root -->
`IsADirectory` is a directory where a file was asked for (EISDIR), and `NotAFile` is a root's open that met neither a <!-- test: fs_root_not_a_file -->
file nor a directory (*A directory as a root*, below), which kama raises and which carries no OS code.
The rest are Rust's kinds, each read from the code Rust reads it from, so a file server answers 404 for a path that <!-- test: io_error_path_kinds -->
names no file without matching each system's numbers: `NotADirectory` (a path through a file, ENOTDIR, Win32's
`ERROR_DIRECTORY`), `DirectoryNotEmpty` (ENOTEMPTY), `FilesystemLoop` (links that loop, ELOOP), `InvalidFilename` (a
name the system cannot hold: ENAMETOOLONG, and on Windows `ERROR_INVALID_NAME`, `ERROR_BAD_PATHNAME` and
`ERROR_FILENAME_EXCED_RANGE`), `ReadOnlyFilesystem` (EROFS, `ERROR_WRITE_PROTECT`), `StorageFull` (ENOSPC),
`QuotaExceeded` (EDQUOT), `FileTooLarge` (EFBIG), `TooManyLinks` (EMLINK), `CrossesDevices` (a rename across volumes,
EXDEV), `ResourceBusy` (EBUSY), `ExecutableFileBusy` (ETXTBSY), `NotSeekable` (a seek on a pipe, a socket or a
terminal, ESPIPE), `ArgumentListTooLong` (E2BIG), `NetworkUnreachable` (ENETUNREACH), `NetworkDown` (ENETDOWN),
`Deadlock` (EDEADLK) and `StaleNetworkFileHandle` (ESTALE). Before `0.9.1246` a seek on a pipe was `InvalidInput`, an
unreachable network `HostUnreachable`, a name Windows cannot hold `NotFound`, and the others `Other`.

**A write to a peer that has gone is an error, not the end of the program.** Writing to a socket whose peer <!-- test: net_write_closed_peer -->
closed, or to the stdin of a child that exited, returns an error of kind `BrokenPipe` (or `ConnectionReset` or `NotConnected`, as the <!-- test: proc_write_exited_child -->
kernel reports it: macOS answers ENOTCONN to every send after the first, once that one was buffered before the reset landed) — POSIX raises SIGPIPE there instead, whose default ends the process. A program ignores that
signal from the start of `main`, as Go, Rust, Python and Node do, and every socket is also made not to raise it
(`MSG_NOSIGNAL`, and `SO_NOSIGPIPE` on Apple) — TCP and Unix-domain alike — so a `--shared` kama library is covered without touching its
host's signals. Two things keep the Unix convention: **stdout and stderr** still end the program by SIGPIPE
when the reader goes away — `prog | head -n 1` stops `prog` with exit 141 — and a **child** starts with SIGPIPE
at its default (`tools/check-sigpipe.sh` holds both). Both hold whatever the program inherited: a parent that
leaves SIGPIPE ignored — the GitHub Actions runner does — used to make `prog | head` write its whole loop into a
closed pipe, and pass the ignore on to every child, until `0.9.478`. Until `0.9.471` the first write after a peer
hung up killed the process.

**`Permissions`** are the nine Unix bits — read, write, execute for the owner, the group and everyone else —
on every platform. Hand-written code names them, `Permissions::OwnerRead | Permissions::OwnerWrite` (the <!-- test: fs_permissions_api -->
constants are `comptime` values of the type itself); `has(p:)` tests, `mode()` gives the number, and `${p}`
renders `rw-r--r--` as `ls -l` does. A mode number from outside the program goes through
`Permissions.fromMode(mode:)`, which returns `Err(InvalidInput)` for any bit outside `0o777` — setuid, setgid,
the sticky bit and a raw `st_mode`'s file-type bits are not permissions kama models (they mean nothing on
Windows), and nothing drops them silently. `Metadata.permissions` replaced the lone `readOnly` bit in
`0.9.447`: `!m.permissions.has(p: Permissions::OwnerWrite)` asks the same question. On Windows the bits are
read back from the file's access list — the owner's entries, the group's, and Everyone's (with Authenticated
Users and Users, the every-user groups) — and the DOS read-only attribute clears the write bits; a list this
process may not read falls back to what the C runtime reports. An `EPERM` ("not permitted", what changing
another user's file answers) is of kind `PermissionDenied`, as `EACCES` is, and its code and message still say which.

**Setting permissions.** `File.openWith(path:, mode:, permissions:)` opens for writing with EXACTLY the
permissions given — `Write` creates or truncates, `Append` creates or appends, and `Read`, which creates <!-- test: fs_permissions -->
nothing, is `Err(InvalidInput)`. `createDirWith(path:, permissions:)` is `createDir`'s form, and
`setPermissions(path:, permissions:)` changes a path's (following a link, as `chmod` does). The permissions are
applied at creation, never by a create and then a change — the race in which a secret sits readable. EXACT
means what it says, on every platform: the umask does not narrow an explicit request (a plain create is what it
narrows, below), and a file that already exists is given the permissions before it is truncated or written, so
a secret never lands in a file someone else could already read — the gap Go documents and leaves open, since
`O_TRUNC` keeps the old mode. A file that already holds exactly the permissions asked for is left as it is, so
a group member may write a shared file it does not own; changing a file this process does not own is
`PermissionDenied`, as `chmod` is. Each call reads back what the filesystem kept and fails when it differs, so a
volume that cannot hold permissions (FAT, some network mounts) never yields a file left open, and a file or
directory the call made is removed again. What no permission can revoke is a descriptor another process opened earlier; for a secret,
write a fresh name and `rename` it into place. On Windows the bits become an access list — Cygwin's mapping:
an entry for the owner (which always keeps the right to change and delete its own file), for the file's group
and for Everyone only when they are granted something, SYSTEM always, deny entries first where an owner has
less than the others, and protected from inheriting anything wider. A private file is therefore owner + SYSTEM,
the set Win32-OpenSSH accepts for a private key; Administrators get no entry and can take ownership of any file,
as root reads any file. An owner's list is written whole there, even over bits that already match — an entry no
bit expresses, an Administrators grant say, does not survive the owner's `openWith` or `setPermissions` — so
"left as it is" is the non-owner's case. The group maps weakly there (a file's group is usually "None", which
every local user belongs to). The wasm target's virtual filesystem stores and reports the bits.

**A new file's permissions.** A plain create — `File.open` with `Write` or `Append`, `writeFile`, `writeText` —
asks for `rw-rw-rw-` and lets the process umask narrow it (`rw-r--r--` under the usual `022`, `rw-rw-r--` <!-- test: fs_umask -->
under a group-shared `002`), and a directory asks for `rwxrwxrwx` the same way: the default of C `fopen`, Go,
Rust, Python, Node, Zig, Java and .NET. Until `0.9.446` a file was a hardcoded `rw-r--r--`, which under `002`
stripped the group-write bit the user's own umask granted. On Windows a plain create inherits its directory's
access list, as in every language; the wasm target's virtual filesystem applies the umask as POSIX does.

`removeDirAll` does **not** follow a symlink: a link inside the tree is unlinked, never descended into
(the CVE-2022-21658 shape), and a path that is itself a link removes the link and leaves what it names. It removes
the tree through a `Root` of the path's parent (*A directory as a root*, below), so a directory swapped for a link
while it runs is not entered either. `exists` returns a `bool`, and is a snapshot: to *use* a file, open <!-- test: fs_remove_tree -->
it and handle the error.

**A directory as a root (`Root`).** A name that comes from outside the program, such as an archive entry, a request
path or an upload's name, is opened inside one directory and nowhere else by opening the directory first:
`Root.open(path:)`, then `root.openFile(path:, mode:)`, `root.stat(path:)`, `root.symlinkStat(path:)`,
`root.readDir(path:)` and `root.openRoot(path:)`, each the plain call of the same name with its path resolved beneath
the root. Joining the name to the directory and checking the result first is a check and then a use, and a link put
into the path between the two is followed; a `Root` asks the operating system the whole question at once. The rule is
Linux's `RESOLVE_BENEATH`, which Go's `os.Root` and Rust's `cap-std` hold too: a path may use `..` and may pass through
a symbolic link while every step of it stays beneath the root, and one that would leave answers
`Err(OutsideRoot)`. That is `..` above the root, a leading separator, and a link that points out of the root: one whose
target is an absolute path, even a path to a file inside, and one that leaves and comes back in. A link that stays
inside is followed wherever it sits in the path, forty of them at most in one resolution; a write through a dangling
link makes its target, and `CreateNew` finds the link there. `openRoot` hands back a root of its own, so what was
beneath the first root may be outside the second. `"."` names the root itself, and an empty path is `NotFound`. <!-- test: fs_root -->

A root opens regular files only. `root.openFile`, `openFileWith`, `readFile`, `readText`, `writeFile` and `writeText` <!-- test: fs_root_not_a_file -->
answer `Err(IsADirectory)` for a directory, and `Err(NotAFile)` at once for a named pipe, a socket or a device,
whatever the mode, and leave it as it was. The names a root opens come from outside the program, and the open of a
pipe nobody writes to would wait for a writer forever, holding up on a fiber every other fiber of its isolate. So the
open does not wait (`O_NONBLOCK`) and never makes a terminal the process's own (`O_NOCTTY`), and then checks the file
it opened, so that the check and the open are one file. On Windows the open itself refuses a directory, and a handle
that is not a disk file is `NotAFile`. `File.open` of the joined path is not a root's open and still waits, as C, Rust,
Go and Python do: a program handed a pipe by name means to read it.

A root makes, removes and renames beneath itself by the same rule, each call the `std::fs` call of the same name:
`root.createDir(path:)`, `createDirWith(path:, permissions:)` and `createDirAll(path:)`; `root.remove(path:)`,
`removeDir(path:)` and `removeDirAll(path:)`; `root.rename(from:, to:)`, `root.symlink(original:, link:)` and
`root.hardLink(original:, link:)`, with both names beneath the root; `root.setPermissions(path:, permissions:)` and
`root.openFileWith(path:, mode:, permissions:)`; and `root.exists(path:)`, `readFile`, `writeFile`, `readText` and
`writeText`. A call that names an entry resolves its path to the directory the entry is in, following a link on the way
while it stays inside, and acts there on the entry's own name. A link at that name is the entry: `remove` and `rename`
take the link and leave what it points at, where an open and `setPermissions` follow it. `symlink` stores its target as
written, and the target is judged when a path meets the link; `hardLink` of a link gives the link the second name.
An empty target goes to the system as written too, by path and through a root alike, and the system answers it: Linux,
Windows and wasm refuse it, and Apple's systems make a link that holds nothing (Rust's and Go's calls leave it to the
system the same way).
`root.removeDirAll` opens each directory itself beneath the one that lists it and removes its entries through that open
directory, so a link inside the tree is unlinked and never entered, a directory swapped for a link while it runs is not
descended, and a path that names a link removes the link. It holds one directory open for each level of the tree.
`std::fs::removeDirAll` is this call, on a root of its path's parent. `root.exists` answers `false` for a path that
leaves the root. On Windows a link to a directory must say so when it is made, and `root.symlink` makes one when its target names
a directory beneath the root at that moment. A target the root cannot follow (one that leaves it, or one with a drive,
a share or a leading separator) is not looked up and makes a file's link, where `std::fs::symlink` looks it up by
path. The link's bytes are otherwise the ones `std::fs::symlink` writes. <!-- test: fs_root_write -->

Each system keeps the rule with what its kernel offers. Linux asks for it in one call, `openat2`, where the kernel has
it (5.6); everywhere else, and on Android always, each directory in the path is opened in turn without following
links, a link is read and put into the path in its place, and `..` is taken out together with the directory before it.
Windows opens the whole name beneath the root's handle with the kernel told to stop at a link, and walks the name only
when it does. Paths keep each system's own meaning: on Windows a name is cleaned as every Windows call cleans one, so
`a\..\b` is `b` whatever `a` is and `/` is a separator, where on the others `..` is the parent of the directory
actually reached. On Windows a junction always points out, since it holds a full path, and a name with a `:` (a drive,
an alternate stream) or a DOS device name (`NUL`, `COM1`) answers `OutsideRoot` too. Another kind of reparse point
that redirects a name answers `Unsupported`. The calls that name an entry use the walk on every system but Windows,
and make the system's own call in the directory it reaches (`mkdirat`, `unlinkat`, `renameat`); on Windows they open the
entry itself beneath the root's handle and remove, rename or link it through that handle.

What a `Root` does not promise: a hard link inside the tree to a file outside it is that file, since nothing in a path
tells the two apart; a mount point beneath the root is crossed; if the root's own directory is moved, its paths move with it; and `Root.open`'s own path is trusted,
links and all. On wasm the same walk holds links and `..` to the root, but a directory's descriptor there is its
name, not the directory, so a rename that races the walk is not held, whether another isolate of the program makes
it or the host does under a mapped directory. That is what Go documents for `js/wasm`.

**A temporary directory (`TempDir`).** `TempDir.make(prefix:)` makes a fresh directory under `temporaryDirectory()`
(*Where a process works*, below), named the prefix and 16 random hex digits, which only its owner can enter: `mkdtemp`'s
0700, on every platform, through `createDirWith`. A separator in the prefix is `InvalidInput`, as in Go's `MkdirTemp`.
`path()` names it. Its drop removes the tree with `removeDirAll`, ignoring any error, as Rust's `tempfile` and Python's
`TemporaryDirectory` do, since a drop has no one to tell. `give t.remove()` removes it now and reports what went wrong. Go,
Java and .NET leave the removal to a `defer` or a `finally` the caller must remember. <!-- test: fs_tempdir -->

**Watching for a change (`Watcher`).** A program learns that a file or a directory changed without polling it, as
Java's `WatchService`, .NET's `FileSystemWatcher`, Node's `fs.watch` and Rust's `notify` let it. `Watcher.open()`
makes one; `watch(path:, recursive:)` adds a root, a directory or a file, and `unwatch(path:)` ends one; `next()` hands
back the next `WatchEvent`, parking a fiber or blocking a thread as a socket's read does, and `setReadDeadline(at:)`
bounds it with the socket's `Optional<Instant>`. There is no callback and no channel: a program that wants one runs
`next()` on a fiber. The events: <!-- test: fs_watch_basic, fs_watch_fiber -->

```kama fragment
type enum WatchEvent {
    Created(string root, string path, bool directory),
    Modified(string root, string path, bool directory),
    Removed(string root, string path, bool directory),
    Renamed(string root, string from, string to, bool directory),
    Rescan(string root),       // events were lost: read the root again
    RootGone(string root);     // the root was removed or moved: its watch has ended
}
```

- **Paths.** `root` is the path as `watch` was given it, and every other path is relative to it (`std::path::join` makes
  it whole). `directory` is what the OS reports without a second call, and a symbolic link is not one. `Modified` is a
  write or a metadata change. Windows also reports a directory as `Modified` when an entry inside it changes, and that is
  passed on as given.
- **A rename is paired where the OS pairs it**, within one read: on Windows the two names in one directory, on Linux by
  inotify's cookie anywhere under the watch. iOS's kqueue names no entry, so a directory is read again when it changes,
  and a name that came on the inode a name that went had is the rename. A move between two directories under one
  Windows or iOS watch arrives as `Removed` and `Created`, and a move out of the watch is `Removed` and into it `Created`
  everywhere. A half alone at the end of a read is never held back waiting for its partner (.NET waits 2 ms). <!-- test: fs_watch_rename -->
- **A file is watched through its directory**, filtered to its name, so an editor's save (a temporary renamed over the
  file) keeps reporting: `Renamed(cfg.txt.tmp, cfg.txt)`, with paths that are names in the file's directory. A file
  watched recursively is `InvalidInput`. On iOS a save whose two steps both land between two reads is
  `Removed(cfg.txt)` and then `Created(cfg.txt)`: the file's name stands on another inode, and the temporary was never
  read. A watcher waiting in `next()` reads between them, so there it is `Renamed` too. <!-- test: fs_watch_save -->
- **Recursive.** On Windows one handle watches the whole subtree. On Linux inotify watches one directory at a time, and
  on iOS kqueue one entry, so the watcher walks the tree: each new directory is watched and then read, and what it
  already holds is reported as `Created`. Without that, `a/b/f` made at once would be missed. An entry can then be
  reported twice, but never not at all. <!-- test: fs_watch_recursive -->
- **Never silence.** An overflow (Linux's queue of 16,384 events; Windows' 64 KiB of entries per root, about 600 short
  names) is `Rescan(root)`, which Node on Linux and macOS and Python's `watchdog` leave silent or only logged. A recursive root
  on Linux is walked again before the `Rescan` is handed out, so a directory made during the loss is watched. iOS's kqueue
  keeps one note per descriptor and cannot overflow, so no `Rescan` comes there; what it gives up instead is an entry
  made and removed between two reads, which is never seen, though what a directory holds when read is always right. <!-- test: fs_watch_overflow -->
- **A root that goes ends its watch.** Removed or moved, it is `RootGone(root)`. inotify and iOS's kqueue report both at
  once. Windows reports a removal at once but says nothing for a move, so the watcher compares the directory's path after each read
  completes, and a moved root is reported with its next change. <!-- test: fs_watch_root_gone -->
- **No debouncing.** Events come as the OS coalesces them; a debounce is a loop over `next()` with a deadline, which is
  the caller's policy (Rust's `notify` keeps its debouncers in separate crates for the same reason).

Errors are a `WatchError`, since two of them say what an `IoError` cannot: `Failed(IoError)` is the OS's own error, a
deadline's `TimedOut` included; `TooManyWatches` names `fs.inotify.max_user_watches`, which a recursive watch on Linux
runs out of one directory at a time, and is returned rather than a watch of part of the tree. On iOS it names the
open-file limit, which each watched file and directory takes one descriptor of: an app starts at 256, and the watcher
raises nothing by itself (see *The limit on open descriptors*), so a tree of more is refused until the program calls <!-- test: fs_watch_descriptors -->
`std::process::raiseOpenFileLimit()`; `Unreported(fileSystem)`
names a file system known to report nothing. WSL's `/mnt/c` (9p) accepts an inotify watch and then reports nothing at
all, not even this process's own writes, so `watch` there answers `Unreported("9p")`. NFS and SMB are allowed: they
report the changes this machine makes, though never another machine's (inotify(7)).

| | Linux, Android | Windows | iOS |
|---|---|---|---|
| the OS's watch | inotify, one descriptor per `Watcher` | `ReadDirectoryChangesExW`, a directory handle per root, 64 KiB each | a kqueue per `Watcher`, and a descriptor per watched entry |
| `next()` on a fiber | the descriptor in the isolate's `Poller`, as a socket's | the watcher's event as a wait packet (step 8's C3); nothing is bound to a port | the kqueue in the isolate's `Poller` |
| recursive | a watch per directory, walked | one handle at the root | an entry per file and directory, walked |
| what names a change | the OS | the OS | the directory, read again, by inode |
| what the watch pins | nothing | the watched directory's parent cannot be renamed while the watch lives | nothing: a descriptor that only listens never keeps a volume from unmounting |

A target with no backend does not derive `FILE_WATCH`, and `watch.kama` (`Watcher`, `WatchEvent`, `WatchError`) is gated
`file @compileFor(FILE_WATCH);`. wasm has none, its file system reporting no change, so there an import of `Watcher` is <!-- xfail: wasm_file_watch -->
an error at compile time: "`Watcher` needs a file watcher, and a wasm build has none". iOS has no FSEvents, and its
watcher is kqueue's (KR-281 decision 15). macOS (FSEvents) and FreeBSD (kqueue) derive it once their backends land. The rest of `std::fs`
needs only `HOSTED`. There is no polling fallback: one would be slow in silence where a refusal says why. A polling
watcher can come later, under its own name.

**Text files (`readText` / `writeText`).** The one-call form for a file that holds text, beside the
byte-level `readFile`/`writeFile` that keep working unchanged: `readText(path:) -> Result<string, IoError>`
and `writeText(path:, text:) -> Result<isize, IoError>` (the byte count, and it create/truncates like
`writeFile`). `writeText` copies nothing on the way in — `text.bytes()` is a borrow of the string's own
storage. <!-- test: fs_text -->
Both whole-file writes are all or an error: `Ok` means every byte was written, and a write the OS cut short
(a full disk, a file-size limit) is the `Err` that stopped it, never `Ok` with fewer bytes — `File.write` is the
partial-write primitive, and `std::io::writeAll` is the loop over it that both use.

⚠️ **`readText` validates, and so does every other path that builds a `string` out of foreign bytes** —
`std::io::readAll` and `BufReader.readLine`, which are where the reading actually happens. Invalid UTF-8
is `Err(InvalidData)`, not an ill-formed `string`: `string`'s UTF-8 invariant is what `.chars()` assumes
and what `substring` traps to preserve, and until `0.9.433` `readAll` was a way around it (a binary file
read as text yielded bogus codepoints from entirely safe code). Bad *input* is an error, the same way <!-- test: fs_text -->
`parse` returns one; bad *output* written into a `StringWriter` is a caller bug, so `finish()` carries a
release-stripped `debugAssert` naming `takeBytes()` instead. `readFile` still accepts any bytes — "these
bytes are not text" is a fact about the file, not a reason to refuse it.

The checked conversion itself is **`std::encoding::utf8`**: `decode(bytes:) -> Result<string, Utf8Error>`
and `validate(bytes:) -> bool` over a `ConstView<uint8>`, with `Utf8Error::Invalid(at:)` carrying the byte
offset where the text stopped being well-formed (Rust's `valid_up_to`). Rejection is full RFC 3629 — a
non-lead byte, a truncated tail, an overlong encoding, a UTF-16 surrogate, and anything above U+10FFFF.
There is deliberately **no `encode`**: a `string` *is* UTF-8 bytes, so that direction is `s.bytes()`, borrowed, or
`give s.intoBytes()`, owned (*Strings*).
<!-- test: encoding_utf8 --> For text shown to a person — a log line, a file name — `decodeLossy(bytes:) -> string`
replaces each ill-formed sequence with U+FFFD, one per **maximal subpart** (Unicode §3.9, WHATWG's decoder, Rust's
`from_utf8_lossy`): `ED A0 80` is three, a four-byte sequence cut short is one. It is named apart on purpose,
because substituting corrupts data; `decode` stays strict. <!-- test: utf8_decode_lossy -->

**Bytes already owned become a `string` without a copy.** `adopt(bytes:) -> Result<string, Utf8BytesError>` takes a
`DynamicArray<uint8>` (`give`), checks it as `decode` does, and the string takes the array's block as its own (Rust's
`String::from_utf8`). Bytes that are not text come back inside the error unchanged: `intoBytes()` moves them out,
`error()` is the `Utf8Error` with its offset, and `message()` says it, so a caller that falls back to `decodeLossy` or
reports the offset loses nothing. <!-- test: utf8_adopt --> A heap string keeps a NUL after its bytes inside its block, so an array with no
spare byte grows by one first (`reserve`, which grows in place when the allocator can and copies when it cannot); one
made with `withCapacity(n + 1)` for `n` bytes is never copied. Only an array of the default allocator converts, <!-- xfail: utf8_adopt_wiping -->
because the string frees its block through that allocator: a `Wiping` buffer would lose its wipe. `adoptUnchecked(bytes:)
-> string` skips the check, for bytes the caller made as text itself: a debug build checks them all the same and <!-- test: utf8_adopt_unchecked_invalid -->
traps, and a release build does not scan. An ill-formed string reads wrong characters, never past its end. It is the
one way std makes a string of a buffer: `StringWriter.finish` and `decodeLossy` end in it. An owned lossy decode is not
offered, since it saves a copy only for bytes that were already valid, which `adopt` covers.

**Names (`std::net`).** `resolve(host:, port:) -> Result<DynamicArray<SocketAddr>, IoError>` asks the
system resolver for **every** address a name has, IPv4 and IPv6, in the resolver's own (RFC 6724) order and
unfiltered (on macOS `localhost` is `::1` first); `resolveOne` is the first of them. `TcpStream.connectHost(host:,
port:)` resolves a name and tries each address in that order, keeping the first that connects and reporting the <!-- test: net_resolve -->
last failure otherwise, so a server bound to `127.0.0.1` alone is reached by name although `::1` is tried
first. (One after another, not raced: RFC 8305 happy eyeballs is not offered.) `connect(host:, port:)` keeps
taking numeric text and performs **no** lookup — a call that reads like a syscall must not make a network round
trip behind the caller's back, so a name is resolved by a function that says so, and a name handed to `connect`
is `Err(InvalidInput)`. `parseIp` is the strict numeric parser under every text-taking call: exactly four
decimal octets, no leading zero on a multi-digit part (C's `inet_addr` reads `010.0.0.1` as octal and `127.1`
as a packed number — the CVE-2021-29922 shape). `inet_addr` is gone from the socket seam, so `connect(host:
"010.0.0.1")`, which reached 8.0.0.1 before `0.9.375`, is now `Err(InvalidInput)`. And `resolve` never hands the
system resolver text **shaped like an address** that `parseIp` refused — a colon, or a last label that is a number
(all digits, or `0x` and hex digits; one trailing `.` ignored), the WHATWG URL Standard's "ends in a number" — since
the resolver would read it as one: until `0.9.1046` glibc's turned `127.1` into 127.0.0.1 and `010.0.0.1` into <!-- test: net_resolve_numeric -->
8.0.0.1, and Windows' and glibc's both turned `127.0.0.1.` and `fe80::1%1` into addresses. Each is
`Err(InvalidInput)`; a link-local scope is `SocketAddr.scopeId`. On wasm no lookup leaves the program: emscripten's
socket proxy answers at once with an address that stands in for the name, and maps it back to the name at connect
(*sockets need a host proxy*).

**Sockets and families (`std::net`).** A socket's family is its address's, for its whole life. The text forms
(`TcpStream.connect`/`connectNonBlocking`, `TcpListener.bind`, `UdpSocket.bind`/`connect`) each have an address
form (`connectTo`, `connectToNonBlocking`, `bindTo`, `connectTo`) taking a `SocketAddr`, which is the only
spelling that reaches a link-local address, whose interface is its `scopeId`. `""` keeps its meaning: every
IPv4 interface to bind, IPv4 loopback to connect. `"::"` is **dual-stack**: `IPV6_V6ONLY` is turned off on every
OS (Windows defaults it on), so one socket serves both families and an IPv4 peer reads as `::ffff:a.b.c.d`.
`setTtl` sets the unicast hop limit of either family. A send to an address of the other family is an error <!-- test: net_ipv6 -->
from the socket, not a silent drop.

**A TCP connect never answers connected to itself.** With nothing listening on a port of the ephemeral range, a
kernel can pick that same port for the connect's own end, and the SYN meets itself (TCP's simultaneous open): the
connect succeeds, and its writes come back as its reads. Every TCP connect answers that `Err(ConnectionRefused)`, <!-- test: net_self_connect -->
the answer any other connect to the port gets: blocking, on a fiber, or resolved by `checkConnected()`, whose
stream its caller then drops. Go detects it too and dials again; kama does not retry.

**TCP options and the two ends (`std::net`).** A `TcpStream` takes the options a long-lived client needs, one
setter per option, each returning `Result<Unit, IoError>`: `setNoDelay(on:)`; keepalive — `setKeepAlive(on:)`
and its three knobs `setKeepAliveIdle(idle:)`, `setKeepAliveInterval(interval:)`, `setKeepAliveCount(count:)` —
so a peer that vanished without a FIN (a NAT that forgot the flow, a failed-over server) is noticed; and <!-- test: net_tcp_options -->
`setUserTimeout(timeout:)`, how long written data may go unacknowledged before the connection is dropped. A
duration is **positive** and rounds **up** to what the stack takes — whole seconds for the keepalive knobs,
milliseconds for the user timeout on Linux (`TCP_USER_TIMEOUT`, which also bounds the keepalive probes there)
and whole seconds on macOS (`TCP_RXT_CONNDROPTIME`) and Windows (`TCP_MAXRT`) — so a timer never fires earlier
than asked; zero, a negative duration or a zero count is `Err(InvalidInput)`, and an option to leave at the
OS's default is simply not set. `shutdown(how:)` closes one half: `Shutdown::Write` sends a FIN, so the peer
reads end-of-file while this side still reads its reply, and a later write here is `BrokenPipe`.
`localAddr()` on a `TcpListener` is how a program learns the port the OS picked for `bind(port: 0)` — every
socket fixture binds that way, so no two can collide (`tools/check-fixture-ports.sh`) — and a `TcpStream` has
`localAddr()` and `peerAddr()`, the peer being how a server learns who an accepted stream belongs to. A
`UdpSocket` has both too, its peer being the one `connect` fixed. Asking a socket where it is changes nothing, so
every socket's `localAddr()`/`peerAddr()` is a `const fn`: a `const ref` to the socket is enough to ask. <!-- test: net_addr_const -->

**Sending a file (`std::net`).** `TcpStream.sendFile(file:, offset:, count:)` sends up to `count` bytes of a `File` <!-- test: net_send_file -->
from `offset`, and answers the count sent. It is a partial transfer, like `write`, so a caller loops and advances
`offset`. On a non-blocking stream nothing sent is `WouldBlock`, and 0 means `offset` is at or past the end. The file's
own cursor never moves, as for `readAt`. On Linux and macOS the bytes go from the page cache to the socket with no copy
through the program (`sendfile`; on macOS, about 40% fewer cycles than a read and write loop), and so they do on a <!-- test: net_send_file, fiber_sched -->
Windows server edition (an overlapped `TransmitFile`, 2.5 to 3 times one sender's throughput there), which parks only
the fiber on an isolate that runs fibers. There a stream whose write deadline passes during a `sendFile` answers
`TimedOut` and is fit only to close, since Windows refuses every later send on it. Where the OS cannot, or should not,
send that way, it copies through a small buffer with the same result: a Windows client edition, which runs two
`TransmitFile`s at a time across the whole machine, so two peers that stop reading would stall every other (Go stopped
using it there for that); a stream the program made non-blocking, on Windows; wasm; and a file the kernel has no such
path for. A peer that has gone is an error, <!-- test: net_send_file -->
never a signal, even in a `--shared` library. Python's `socket.sendfile`, .NET's `Socket.SendFile` and Java's
`transferTo` spell it the same way; Go and Rust hide it inside their generic copy.

**Listener options (`std::net`).** `TcpListener.bindWith(address:, options:)` takes a `ListenOptions`, one type on <!-- test: net_listen_options -->
every OS and each its own OS's. Every one carries `backlog`, the accept queue's length (128 by default, what `bind` uses;
the OS caps a larger one at its own maximum, and a negative one is `InvalidInput`). Where a kernel lets several
listeners share a port, the type names what that kernel then does, because the OSes differ:
- **Linux:** `balance`. The kernel spreads new connections across every listener on the port (`SO_REUSEPORT`), so
  each of several isolates accepts on its own listener.
- **macOS:** `handOff`. Every new connection goes to the listener bound last, which is a graceful restart rather than a
  balancer.
- **Windows and every other target:** the backlog alone.

Every listener on a shared port must ask for it. A port another listener holds is otherwise `AddrInUse` on every OS.
Linux and macOS set `SO_REUSEADDR` so a restarted server rebinds a port whose old connections linger in TIME_WAIT.
Windows rebinds one by default, and there the option would let a second listener take a live port, so kama does not
set it (Go and Rust set it on Unix only). `@compileFor` gates a declaration, never a statement, so code that sets
`balance` is a function gated to Linux.

**Sharing a UDP port (`std::net`).** A plain `UdpSocket.bind`/`bindTo` shares nothing: a port another socket holds is <!-- test: net_udp_share -->
`AddrInUse` on every OS, as Rust's and Go's are. (Until `0.9.785` kama set `SO_REUSEADDR` on every UDP socket, and Linux
then let a second program's plain bind take a live port's datagrams.) A socket that shares its port asks for it through
`UdpSocket.bindWith(address:, options:)`, whose `UdpBindOptions.share` is a `UdpPortShare`, one type on every OS and
each its own OS's. Every socket on a shared port must ask, and an `Alone` socket's port stays its own (on Windows,
whose `SO_REUSEADDR` lets a later socket take a held port, an `Alone` socket is bound `SO_EXCLUSIVEADDRUSE`):
- **`Group`, on every OS:** every socket on the port receives each multicast and broadcast datagram, which is what
  several programs listening to one group want. A unicast datagram reaches one of them, the one bound last on Linux and
  macOS. Go has `ListenMulticastUDP` for this, Java `MulticastSocket`.
- **`Balance`, Linux only:** the kernel spreads unicast datagrams across the sockets by their sender
  (`SO_REUSEPORT`), so each of several isolates serves its own socket, as `ListenOptions.balance` does for TCP.

**Readiness (`std::net::Poller`).** A server waits once for whichever of its sockets is ready, and the wait costs what <!-- test: net_poller_tokens -->
is ready, not what is watched. Each OS's own mechanism stands behind the one interface:
- **Linux:** epoll.
- **macOS and FreeBSD:** kqueue.
- **Windows:** AFD polling over an I/O completion port, the technique mio (tokio's), wepoll and Java's selector since
  JDK 17 use. It gives readiness, with no `FD_SETSIZE` ceiling. kama's code is its own: a runtime that embeds into
  every program carries no third-party notice. The same port will carry overlapped I/O's completions.
- **Any other POSIX target:** `poll(2)`.

It is native only: in a browser the event loop is the selector.
- `add(fd:, interest:, token:)` watches a socket's `rawHandle()` for `Interest::Read`, `Write` or `ReadWrite`. It is
  reported under a `uint64` token the caller chooses, typically an index into its own table of connections. Adding a
  watched descriptor again replaces its interest and its token.
- `remove(fd:)` stops watching it, and is `NotFound` when it was not watched. Remove a descriptor before it closes:
  epoll keeps watching one that another process (or a `dup`) still holds, under its old token.
- `add` and `remove` are `Result`s, because the OS can refuse. On Linux, epoll cannot watch a regular file
  (`PermissionDenied`). <!-- test: net_poller_tokens -->
- `wait(events:, timeoutMs:)` fills a caller-owned `Events`. `Events.withCapacity(capacity:)` allocates it once, with
  the OS's own array beside it, so a wait allocates nothing. Each `Event` is `{token, readable, writable}`: `readable`
  covers hangup and error, so the read that follows meets EOF or the error, and `writable` on a connecting socket
  means the connect resolved. A signal during the wait (`Interrupted`) resumes it with the time that is left.

**One event per descriptor per wait, on every OS.** kqueue reports reading and writing as two events, and its backend <!-- test: net_poller_tokens -->
merges them, so code tested on Linux never meets a second event for a connection it has just closed. More ready
descriptors than the list holds are reported by the next wait. It is level-triggered: a socket with unread data is
reported again by every wait, so a reader may stop part way.

**Waking a loop from another isolate.** `p.waker(token:)` answers a `Waker` (`std::concurrent`). Its `wake()`, from <!-- test: net_poller_waker -->
any isolate, ends the `Poller`'s wait, which reports an `Event` carrying that token, `readable`. It is the one place a
loop handles events, so the loop learns what woke it there.
- **Copyable, and shared.** A `Waker` is `Sendable` and `Copyable(bare: give)`: `copy w` is another handle to the same
  wake source. The state lives until the last handle and the `Poller` have both let go, so a waker that outlives its
  `Poller` wakes nothing, safely.
- **Coalesced.** Only the first of several wakes before a wait makes a system call, and the wait reports one event for
  them all. The wait clears the flag before it reports, so a wake that lands while the loop drains is reported again
  at the next wait, never lost. A busy producer pays no system call per message (Go, libuv and Java do the same).
- **Each OS's own mechanism:** an eventfd under epoll; `EVFILT_USER` under kqueue, with no descriptor of its own; a
  packet posted to the completion port under AFD; a pipe under `poll(2)`.
- **Infallible.** It fails only when the OS has run out of the resources to take the signal, which panics, as running
  out of memory does. A full eventfd or pipe is already set.

**A channel the loop waits on.** `rx.wakeOnSend(waker:)` gives a `Receiver`'s channel a waker. A send that takes the <!-- test: net_poller_waker -->
queue from empty to non-empty wakes the loop, and so does the last sender's close. Items already queued wake it at
once, so a late registration misses nothing.
- The loop drains with `tryRecv` until `Empty` (or `Closed`).
- A send to a queue that already holds items costs nothing more, and the wake is made after the channel's lock is
  released.
- So an isolate that owns a socket and serves other isolates' requests waits for both in one `wait`. Before, it had to
  alternate a channel wait and a socket wait, each with a timeout.
- `Waker` lives beside the channel, so a program that only uses channels compiles nothing more for it.

The ready list is its own value, not the `Poller`'s, because `foreach` freezes what it walks. A loop over `Events` can
therefore `add` the connection it just accepted. Raising the descriptor limit first (`raiseOpenFileLimit`) lets a <!-- test: net_poller_scale -->
loop hold thousands, and Windows, which bounds sockets by memory, past the 1,024 its `select()` held. Measured on `0.9.717`: one ready descriptor among N idle Unix-domain pairs, the best of seven
interleaved rounds of 2,000 waits. Linux ran in the arm64 container.

| N | `poll(2)`, Linux | epoll | `poll(2)`, macOS | kqueue |
|---|---|---|---|---|
| 100 | 4.0 µs | 0.16 µs | 14.4 µs | 0.18 µs |
| 1,000 | 36.7 µs | 0.14 µs | 177 µs | 0.18 µs |
| 10,000 | 1,288 µs | 0.14 µs | 7,267 µs | 0.18 µs |

**Unix-domain sockets (`std::net`).** A byte stream between two processes on one machine, named by a path:
`UnixStream.connect(path:)` and `UnixListener.bind(path:)` + `accept()`, on Linux, macOS and Windows 10 1803+.
`UnixStream` is a `ReliableStream` like `TcpStream`, with `shutdown(how:)`, `localAddr()`/`peerAddr()` (a
`UnixAddr`: a path, or unnamed, which a connecting client's own end is) and **`peerCredentials()`** — who is on
the other end: its `processId()`, `user()`, `group()` and `groups()` (every group, the primary first and each <!-- test: net_unix_peer -->
once — Linux itself lists only supplementary ones), the same members on every OS (Linux reads
what the kernel recorded at connect, macOS the peer's credentials, Windows the peer process's access token,
which a more privileged peer may refuse to show). A path is **checked before the OS is asked**: empty, holding
a NUL, or longer than `sun_path` less its terminator (103 bytes on macOS, 107 on Linux and Windows) is <!-- test: net_unix_stream -->
`InvalidInput`. **`bind` over an existing path is `AddrInUse`** — a live listener's or a stale file, which is
never removed behind the caller — and **a listener removes the socket file it made when it drops**, so a clean
restart just works (a crash still leaves the file). SIGPIPE is handled as for TCP (above).
`connectNonBlocking(path:)` / `connectToNonBlocking(address:)` never wait, for a caller holding a deadline: a
local connect completes at once, and a listener whose queue is full answers at once too — `WouldBlock` on Linux,
which started nothing (connect again), `ConnectionRefused` on macOS. Where an OS reports a connect in flight, the <!-- test: net_unix_nonblocking_connect -->
stream is returned and `checkConnected()` resolves it once it polls writable, as for TCP. Windows reports every
connect in flight, and its queue does not fill (all 400 connects to a listener nobody accepts from are made). A
path with nothing at it is `NotFound` on every OS: Windows answers it as it answers a path with no listener,
`ConnectionRefused`, so kama looks.

**A connected pair with no path.** `UnixStreamPair.open()` makes two connected `UnixStream`s and no file — the shape <!-- test: net_unix_pair -->
a parent uses to talk to a helper both ways: keep one end, hand the other to a child as its stdin and stdout <!-- test: proc_unix_pair -->
(`Stdio::Handle(descriptor: give b.intoDescriptor())`) or to an isolate. Each end is lent in place, `first()` and
`second()`, as `Process.stdin()` lends its pipe, and the pair comes apart into two owned ends with `give pair.split()`
(`match … { case Ends(first: a, second: b): … }`, KR-261); an end still in the pair closes when the pair drops. Both ends are close-on-exec, so a child holds only the end it is handed, and
each end's peer is this process. POSIX makes it with `socketpair`; Windows has none, so there the pair is a private
listener in the temp directory, connected to once and accepted, its path removed as soon as the connection is queued,
and refused unless both ends name this process as their peer — a stranger who connected first is not paired. A
socket is no child's stream on Windows (`Stdio` says why), so there a pair serves isolates. On macOS the
`SO_NOSIGPIPE` every kama socket carries travels into a child with its end, so a child writing to a parent that has
gone gets `EPIPE` there where Linux raises `SIGPIPE`. `UnixDatagramPair` is the same over datagrams (Linux and
macOS): each send arrives whole at the other end, and neither needs an address.

**A connected pair in memory.** `MemoryStreamPair.open(capacity:)` makes two connected `MemoryStream`s that hold no <!-- test: net_memory_pair -->
descriptor and run on every target, wasm included: the test pipe for protocol code written over `ReliableStream`. Each
direction holds at most `capacity` bytes (at least 1), so a partial write happens at the size the test chose on every <!-- test: trap/memory_pair_capacity -->
OS, where the kernel sizes a `UnixStreamPair`'s buffers: a write takes what fits and returns a short count. An end waits
as a socket does. On an isolate that runs fibers, a read of an empty direction parks until the far end writes or goes, and <!-- test: fiber_memory_pair -->
a write into a full one until the far end reads or goes, under the same park rule as a socket's calls; `setNonBlocking(on: true)` <!-- xfail: park_memory_stream_shared -->
makes those calls `WouldBlock` there too, and `setReadDeadline` and `setWriteDeadline` mean what a socket's do. Where no <!-- test: fiber_memory_pair_nonblocking, fiber_memory_pair_deadline -->
scheduler runs, on an isolate before its first `spawn fiber` or on the web, nothing else could ever write, so those calls
are `WouldBlock` however the end was set. A wait that nothing can end hangs, as one on a channel does. After the far end's
`shutdown(how: Write)` or drop, a read is 0 once drained, and a write after this end's own `shutdown(how: Write)` is
`BrokenPipe`, as is a write the far end shut its `Read` against. The ends are lent in place, `first()` and `second()`, as
`UnixStreamPair`'s are, or taken apart with `give pair.split()`, and are not `Sendable`: they share their buffers through a
`Shared`, so the pair is one isolate's. tokio's `io::duplex(max_buf_size)` is the model; Go's `net.Pipe` is unbuffered.

**Passing open descriptors.** `UnixStream.sendDescriptors(bytes:, descriptors:)` sends open files, sockets
and streams to the process on the other end, with at least one byte to carry them, and
`recvDescriptors(into:, descriptors:)` receives them (`UnixDatagram` has the pair too). What travels is a <!-- test: net_unix_fds -->
**`std::io::Descriptor`**, an OWNED descriptor that closes when it drops, so none can leak — one received and
never adopted is closed like any value, and a message carrying more than 253, or more than the kernel kept, is
`MessageTooLong` with every one that did arrive closed. Every handle type converts both ways: `X.adopt(descriptor:)`
(the receiver says what a descriptor IS by the type it adopts it into), `give x.intoDescriptor()`, which consumes `x`
(a use after it is a compile error, KR-261), and `x.duplicateDescriptor()`. A pipe end a `Process` lends leaves it <!-- xfail: into_descriptor_use_after -->
with `takeStdout()` (and `takeStdin()`, `takeStderr()`), which leaves an empty `File` in its place. <!-- test: proc_stdio_redirect --> Sending CONSUMES the list — each is closed once the peer holds its own — so a
sender keeps a file by sending a duplicate. A raw number from outside kama becomes a `Descriptor` through ONE named
door, `Descriptor.adopt(raw:, kind: DescriptorKind::File)` or `kind: DescriptorKind::Socket` — `adopt`, as every
ownership transfer in std is spelled — and the per-type public `make(fd:)` doors are private since `0.9.485`, so <!-- xfail: descriptor_raw_make -->
`kama query --refs` at that door finds every place a program claims a number it did not get from kama, however its
arguments are ordered. It is not checked: adopting a number something else owns (`0`, stdin) still closes it twice,
and kama's `unsafe` marks a dangerous body, never a caller, so it is no marker here. The kind changes nothing on
POSIX, where a descriptor is a descriptor; on Windows it decides how the number is closed and what it may become, and
stating it at every `adopt` keeps a program written on POSIX right there (KR-366). `d.kind()` says what one names —
the OS's answer on POSIX, the recorded one on Windows — and `give d.release()` hands the number to C, which closes
it from then on. `d.fits(kind:)` says whether it may become a handle of that kind (on Windows a file's cannot become
a socket's, nor the reverse; on POSIX anything fits): each `X.adopt(descriptor:)` asks it and answers `InvalidInput`,
and a handle type a package writes asks it the same way. Received
descriptors are close-on-exec. POSIX passes them as SCM_RIGHTS, which reaches any program; Windows has no such
message, so each handle is put into the peer process (`DuplicateHandle`, `WSADuplicateSocketW`) and a frame ahead
of the bytes tells the peer where — a convention between two kama programs there, where POSIX's is the kernel's.
A Windows file descriptor and socket close differently, so adopting one as the other is `InvalidInput` there.

Each OS keeps what is its own. **`UnixDatagram`** (Linux, macOS) sends whole messages between local processes —
systemd's notify socket, syslog's `/dev/log`: `unbound()`, `bind(path:)`/`bindTo(address:)`, `sendTo(bytes:, to:)`, <!-- test: net_unix_datagram -->
`recvFrom(into:)` → `RecvFrom<UnixAddr> { count, from }`, `connect`/`send`/`recv`, and it removes a file it bound
when it drops. It is `UdpSocket`'s shape over a `UnixAddr`, and both implement **`DatagramSocket<A>`**, the contract
over the address type `A` a datagram's peer is named by: `UdpSocket`, `WtConnection` and `RtcConnection` are
`DatagramSocket<SocketAddr>`, `UnixDatagram` is `DatagramSocket<UnixAddr>`, and `recvFrom` answers `RecvFrom<A>`. So a
syslog client that sends to `/dev/log` or to UDP 514 by configuration is one generic path — `fn emit<S:
DatagramSocket<A>, A>(ref S s, ConstView<uint8> line, const ref A to)` — and `A` is inferred from the socket where no
argument names it. The address is always spelled, never defaulted: it is what kind of socket this is, not a policy
knob. An empty `into` is `InvalidInput` from every `recvFrom`: it cannot hold a datagram, and answering would invent
a sender. Windows' AF_UNIX is stream-only, so the type is not declared there. On **Linux**
`UnixAddr.fromAbstract(name:)` names the abstract namespace — no file behind it, nothing a crash leaves, gone
when the last socket holding it closes, and, with no file, no file permissions either: any process in the
network namespace may connect — read back by `abstractName()` and rendered `@name`. An API one OS lacks is a
compile error on that OS, never a run-time one (`tools/check-target.sh` builds both for every target); a
portable program keeps its use of one in a file gated to where it exists, with a twin answering the same call
elsewhere (`tests/net_unix_datagram.d`), because an `import` of a name its build excludes is refused even when <!-- xfail: import_gated_out -->
every use is gated.

**Multicast (`std::net`).** A `UdpSocket` joins a group **per interface**, and the families name an interface
differently, so each has its own call, as in the C API: `joinMulticastV4(group:, interface:)` takes an address
the interface holds (`0.0.0.0` = the OS's choice), `joinMulticastV6(group:, interfaceIndex:)` its index (0 = the
OS's choice), with `leaveMulticastV4`/`leaveMulticastV6` beside them. `interfaceIndexOf(name:)` turns `lo0` or `eth0` <!-- test: net_udp_multicast -->
into an index, and a name that is no interface is `Err(NotFound)`. On Windows the name is the NDIS name
(`loopback_0`, `ethernet_32769`), and the friendly name (`Loopback Pseudo-Interface 1`) is `Err(NotFound)`. `setMulticastInterfaceV4`/`V6` choose the
interface sends leave by (without it the routing table picks, and a loopback-bound V4 socket's send fails on a
host with a default route); `setMulticastLoop` and `setMulticastHops` apply to either family. A group or
interface of the other family is `Err(InvalidInput)` before the OS is asked. <!-- test: net_udp_multicast -->

**Addresses (`std::net`).** `IpAddr` is `V4(uint8 a, uint8 b, uint8 c, uint8 d)` or
`V6(InlineArray<uint8>#(16) octets)`, both in network order, and `match` on one names both arms. `parseIp`
reads IPv6 text as RFC 4291 writes it — `::` once, and an optional dotted IPv4 tail under the same strict
octet rules — and an `IpAddr` renders RFC 5952's canonical form: lowercase, no leading zeros, the longest
run of two or more zero groups as `::`, and an IPv4-mapped address dotted (`::ffff:1.2.3.4`). A mapped
address stays `V6`. A zone (`fe80::1%lo0`) is **refused** by `parseIp`: the scope names an interface of this <!-- test: net_addr_v6 -->
machine rather than part of the address, so it is `SocketAddr.scopeId`, the C `sin6_scope_id` (0 when there
is none; `SocketAddr.make(ip:, port:)` leaves it 0 and `SocketAddr.scoped(ip:, port:, scopeId:)` sets it). A
`SocketAddr` renders `127.0.0.1:80`, `[::1]:8080`, or `[fe80::1%4]:22`.

**Lines and the standard streams (`std::io`).** `BufReader<R>.readLine() -> Result<Optional<string>,
IoError>` is the text-framing primitive over the byte substrate: `Ok(None)` is end of input, the
terminator is stripped, **CRLF is one terminator** and a lone `\r` is not, and a final unterminated line
is still a line. `Lines<R: Reader>` is the `foreach` form — `Lines::<File>.make(src: give f)` — and since <!-- test: io_lines -->
an `Optional`-yielding iterator cannot tell a read failure from a clean end, it records the failure for
`error()` after the loop; `readLine`'s `Result` is the spelling that cannot be ignored. `stdin()`,
`stdout()` and `stderr()` are three non-owning `Reader`/`Writer` values (no-op destructors — the
descriptors belong to the process) that compose with `pump`, `BufWriter` and serde; they do not replace
`core`'s `print` family (`import { core::println };`), which [FLOOR.md](FLOOR.md) explains.

**Subprocesses (`std::process`).** A `Command` builder — argv **vector** (never a shell string, so
injection-safe by construction; `Command.shell(line:)` is the explicit `sh -c` opt-in) with `cwd`/`env`/
`envClear` and one `Stdio` per stream — `Inherit`, `Piped`, `Null`, `Handle(descriptor:)` (any owned handle:
a file, a socket, a pipe end, another child's stdout, so a pipeline is two `Command`s) or, for stderr alone,
`Stdout` (`2>&1`) — spawns an owned, move-only `type resource Process` via `start()`, or captures via the
one-shot `run() -> Output { status, stdout, stderr }`, which drains stdout and stderr **concurrently** (so a child
that fills both pipes can't deadlock the parent). A `Handle` goes to the child: the parent's copy is closed once
the child holds it, so a reader of the other end sees end-of-file, and it serves one `start()` (a second is
`InvalidInput`). `run()` captures only what was left unset — stdout and stderr; an unset stdin is the null
device — honours every stream that was set, and leaves the `Command` as it found it. <!-- test: proc_stdio_redirect -->
The program is found as every platform's own spawn finds it: a bare name is searched for (`PATH`), and one with a
directory part (`sub/tool`, `./tool`, an absolute path) is a path, relative to the parent's current directory, never
searched for. On Windows either separator makes it one, and `.exe` is added when the name has no such ending and that
file exists, as Rust's `std::process` does. The child's `argv[0]` is the name as written. `Process` gives `wait()` (blocking reap → an `ExitStatus`, below),
`tryWait() -> Optional<ExitStatus>` (non-blocking), `kill`/`terminate`/`signal`, and — with `processGroup(group:)`
— a child in a group of its own, signalled whole by `killGroup`/`terminateGroup`/`signalGroup` so a supervisor
stops it with everything it started. `ProcessGroup` keeps each OS's own: POSIX has `Inherit`, `New` (setpgid),
`Join(group:)` (a pipeline's children share one) and `NewSession` (setsid — no controlling terminal); Windows has
`Inherit` and `New`, the child's own console group plus a Job Object that ends with its last handle, so the group
never outlives the `Process` that owns it. A child in the parent's group has none to signal (`InvalidInput`), and
a group with nobody left in it is `IoErrorKind::ProcessNotFound` <!-- test: proc_group -->; and the piped streams as
`std::fs::File`s (`stdout()`/`stderr()` read, `stdin()`+`closeStdin()` feed-then-EOF). Dropping a `Process`
**never blocks**: it reaps a already-exited child (no zombie) or detaches it (the OS reparents to init) —
explicit `wait()` is how you get the status. On a fiber `wait()` and `run()` park only their fiber (*Pipes and children
on a fiber*). **A child inherits its three streams and nothing else** of
its parent's: every descriptor kama makes is close-on-exec on POSIX (atomically where the OS can, and on macOS under a
gate a fork waits on) and non-inheritable on Windows, where the spawn also names exactly the three handles the child
may take — so no child keeps a parent's listening port, file or pipe end open (Rust, Go and Python default the same). <!-- test: proc_no_inherit -->
**POSIX and Windows both ship**: `process.kama` is byte-identical
across platforms, with the whole difference behind `kama_os.h` (fork/execvp/pipe/waitpid vs `CreateProcess`),
and `run()`'s two-pipe drain sits behind one `kama_capture2_parked` seam (`poll` on POSIX, a reader thread per pipe on
Windows, a park on both pipes on a fiber) so every platform takes the same code path.

**A target that cannot start a process refuses `Command` by name.** `process.kama` (`Command`, `Process`, `ProcessGroup`,
`Output`, `OutputParts`, `Stdio`, `ExitStatus`) is gated `file @compileFor(CHILD_PROCESSES);`, a flag derived for Linux
(Android too), macOS, Windows and FreeBSD. wasm does not derive it, having no `fork` or `exec`, and neither does iOS,
whose sandbox refuses both, so there an import of `Command` is an error at compile time: "`Command` needs a child process, <!-- xfail: wasm_child_process -->
and a wasm build cannot start one", and on iOS "an iOS app cannot start one". <!-- xfail: ios_child_process --> It used to pass `kama check` and fail at link. The user database, limits and
standard directories beside it (`identity.kama`) need only `HOSTED`, and each target answers in its values: under
emscripten the uid is 0 with no record, so `UserId.homeDirectory()` is `NotFound` while `homeDirectory()` reads `$HOME`. <!-- test: process_home -->
A library that starts a process where it can puts that code in a file gated `file @compileFor(CHILD_PROCESSES);`, where
its `import` of `Command` lives, beside a twin gated `!CHILD_PROCESSES`: an `import` takes no gate of its own, and
`kama check` analyzes both sides.

**An `ExitStatus` is each platform's own type, as `main`'s status is.** On POSIX a child either exits, with the one byte
the platform keeps, or is killed by a signal: `@nonExhaustive type enum ExitStatus { Exited(uint8 code),
Signaled(int32 signal) }`. On Windows it only exits, with all 32 bits: `Exited(uint32 code)`. Portable code reads a
code with `case Exited(code: c): …` beside a `case _:`, and `success()` asks the same question on both. Neither
needs a sentinel: a signalled child used to report `code = -1`. <!-- test: proc_exit_code, proc_run_status -->

**The CPU a process has used (`std::process`).** `processCpuTime()` answers this process's so far, every thread's
together, as a `CpuTime`: `user()`, its own code, `system()`, the kernel's work on its behalf, and `total()`, the two
summed, each a `Duration`. <!-- test: process_cpu_time --> A child's is `Process.cpuTime() -> Optional<CpuTime>`, `None` until `wait()` or `tryWait()`
reaps it, since the reap is the last moment the OS answers for it; `run()` reaps inside, so its `Output` carries the
child's as `cpuTime()`. Go's `ProcessState.UserTime` has the same shape. <!-- test: proc_cpu_time --> On POSIX a child's time counts the children it
reaped in turn, as `wait4` reports them, and on Windows it is the child's alone. The resolution is the OS's and kama
promises nothing finer: `getrusage` counts microseconds, and Windows counts timer ticks, 15.625 ms by default. A
reading cannot fail, so a failure is a broken seam and panics. Every reaped child's time together (POSIX's
`RUSAGE_CHILDREN`) is not offered: each child kama started answers for itself, and a whole group's is the group's to
answer. Only a target whose OS keeps the count derives `CPU_TIME`: Linux (Android too), macOS, iOS, Windows, the Xbox
and FreeBSD. A wasm build refuses `processCpuTime` and `CpuTime` by name, since its host answers a constant or the <!-- xfail: wasm_cpu_time -->
wall clock, and bare metal, with no OS to keep the count, refuses `std::process` whole. <!-- xfail: bare_metal_cpu_time -->

**Where a process works (`std::process`, `std::fs`).** `currentDirectory()` reads what a relative path is relative
to and `setCurrentDirectory(path:)` changes it — process-wide, so it races every isolate resolving a relative path
at the time (set it at startup, or pass absolute paths), and MAX_PATH-bound on Windows. `std::fs::canonicalPath(path:)`
resolves `.`, `..` and every link into the one absolute spelling of a file that exists (`NotFound` otherwise). On
Windows neither answer carries the verbatim `\\?\` prefix the OS hands back, except where the plain path would
name another file (a trailing `.` or space, a device name such as `CON`); kama re-adds the prefix itself past 248
characters, so nothing is lost. <!-- test: fs_current_dir -->

**Who a process runs as (`std::process`).** `currentUser()`, `currentGroup()` and `currentProcessId()` answer
for this process, and `UnixStream.peerCredentials()` (below) for the one on the other end of a socket. The
**interface is the same on every OS** and each OS keeps what is its own — the rule for every platform
difference in std: one primary interface, and the deltas in the types it returns, never a platform cut down to
the common subset. `UserId` and `GroupId` compare with `==`, name their account with `name()` (`NotFound` when <!-- test: net_unix_peer -->
no account has the id) and render with `${…}`; on Linux and macOS they are the uid and gid (`raw()`,
`of(raw:)`), on Windows security identifiers (`sid()` renders `S-1-5-21-…`, `fromSid(bytes:)` checks what it
is given, and `domain()` names the account's domain). Windows adds `AccessToken`, its own process identity:
`current()`, `openProcess(id:)`, and its `user()`, `primaryGroup()` and every one of its `groups()`. Each twin is
a whole type gated by `@compileFor`, since a member cannot be (*Conditional compilation*).
`UserId.homeDirectory()` is the home the account database records — the passwd entry on Linux and macOS, the
profile Windows records for the SID — and `homeDirectory()` is the current user's: `$HOME` (`%USERPROFILE%` on <!-- test: process_home -->
Windows) when it is set and not empty, else the account's, as Rust's `home_dir` and libpq read it.

**The per-user directories (`std::process`).** `temporaryDirectory()`, `configDirectory()` and `cacheDirectory()` name <!-- test: process_dirs -->
where a program keeps its temporary files, its configuration and its cache, each a `Result<string, IoError>`. Each names
the directory and creates nothing: the program adds its own name under it, as Go's `os.UserConfigDir`, Rust's `dirs` and
.NET's `GetFolderPath` have it. Each reads its variable first, as `homeDirectory()` does, then the platform's answer:

| | Linux, Android | macOS, iOS | Windows |
|---|---|---|---|
| `temporaryDirectory()` | `$TMPDIR`, else `/tmp` (`/data/local/tmp` on Android) | `$TMPDIR`, else the per-user one `confstr` names | `GetTempPath2W`, which reads `%TMP%` and `%TEMP%` |
| `configDirectory()` | `$XDG_CONFIG_HOME`, else `~/.config` | `~/Library/Application Support` | `%APPDATA%`, else the shell's Roaming AppData |
| `cacheDirectory()` | `$XDG_CACHE_HOME`, else `~/.cache` | `~/Library/Caches` | `%LOCALAPPDATA%`, else the shell's Local AppData |

An empty variable counts as unset, and an XDG one that is not absolute is ignored, as the XDG spec says. No answer ends
in a separator except a root (`/`, `C:\`), and `homeDirectory()` answers the same way. An Android app's runtime sets `HOME`,
`TMPDIR` and `XDG_CACHE_HOME` to the app's own directories before `main` ([targets.md](targets.md#android-apps)), so
there these read as they do on Linux. On iOS `$HOME` and `$TMPDIR` are the app's container and its `tmp/`, so the
three are the container's own.

**Another process: alive, and the same one? (`std::process`).** A pid alone is not a process — the OS reuses it — so <!-- test: process_identity -->
`processStamp(id:)` answers a `ProcessStamp`: an `Equatable`, `Hashable` value made only of what the kernel recorded
once — on Linux and macOS this boot's UUID (`boot_id`, `kern.bootsessionuuid`) and the process's start (the ticks
since boot in `/proc/<pid>/stat`; `p_starttime`), on Windows its creation time — with a text form a lock file or pid
file writes (`"${stamp}"`) and `ProcessStamp.parse(text:)` reads back. A wall-clock start is not an identity: Linux's
`btime` and macOS's `kern.boottime` are now less the time since boot, recomputed when the clock is set, so after an NTP
step a live holder's would no longer match (psutil's `(pid, create_time)` moves that way). `processExists(id:)` is the
cheap check (`kill(pid, 0)`; on Windows `WaitForSingleObject`), `processStarted(id:)` and `bootTime()` answer the wall
clock for display, and `processGroupExists(group:)` is POSIX's, beside `ProcessGroup`. An exited child not yet reaped
still exists on Linux and macOS; on Windows an exited process is gone. A pid stays an `int32`, as everywhere in
`std::process`. A lock file itself is `File.lock`, which dies with its holder; the stamp says who holds it.

**The limit on open descriptors (`std::process`, POSIX).** `openFileLimit()` answers an `OpenFileLimit`, the <!-- test: proc_open_file_limit -->
`RLIMIT_NOFILE` pair:
- `soft` is what the process can have open now; past it, a call fails with `TooManyOpenFiles`.
- `hard` is as far as `raiseOpenFileLimit()` can take `soft`. That call raises soft to hard, never lowers it, and
  answers the limit then in force.

Both are what can actually be opened. macOS enforces `kern.maxfilesperproc` whatever `setrlimit` accepted: measured on
Darwin 25, it takes any soft value up to `RLIM_INFINITY` and reads it back. A shell's 1,048,576 there is a number no
program reaches (61,440 on the measuring machine), so both values are bounded by it, which is Go's cap too. No limit at
all reads as the largest `uint64`, which compares as one.

kama never raises the limit implicitly; Go does at startup, as the JVM and Node do. The low default protects C code
that uses `select()`, which breaks above descriptor 1023, and a `csources` library may be such code, so raising it is
the program's decision. Windows bounds sockets by memory and has no such limit, so the type is absent there rather
than faked. A portable program reaches it from a file gated to POSIX, with a twin.

**The streaming byte substrate.** `std::io` also defines two contracts that unify every byte source/sink:
`type contract Writer` (the partial-write primitive `write(ConstView<uint8>) -> Result<isize, IoError>` +
`flush`) and `type contract Reader` (`read(View<uint8>) -> Result<isize, IoError>`, `Ok(0)` = EOF). Buffers
are always views (a non-owning span — zero-copy sub-slicing, no charset assumptions: binary-native, text
backends layer UTF-8 on top): the read-only `ConstView<uint8>` where the callee only reads (`write`,
`send`), the writable `View<uint8>` where it fills (`read`, `recv`). Write-all looping, `pump` (Go `io.Copy`), and `readAll` are **free helpers** over the
primitive (contracts carry no default methods: a contract is purely an interface, so conformance is total and every body lives in the implementing type — helpers compose over the primitive); `StringWriter`/`SliceReader` are the in-memory impls and
`BufWriter<W>`/`BufReader<R>` the buffering layer (each **owns** its inner sink/source by value — kama forbids
stored borrows). **A drop abandons, a consuming finish completes:** a `BufWriter` dropped with bytes buffered writes
nothing and reports nothing, since a drop has no way to report an error, and `give bw.intoInner()` flushes and hands <!-- test: io_into_inner -->
the sink back, or hands the writer itself back in `Unfinished` beside the error, so a `WouldBlock` can be finished
again; the writer is gone after the call (KR-261). `give r.intoParts()` hands a `BufReader`'s, or a `Lines`', source <!-- xfail: bufwriter_use_after_into_inner -->
back with the bytes it read ahead, and `give sw.finish()` and `give sw.takeBytes()` move a `StringWriter`'s buffer out
without a copy. `std::fs::File` implements both, and a reliable network stream is
`type contract ReliableStream for resource implements Reader, Writer` (refinement) + `setNonBlocking` — so `TcpStream` and
the web `WsConnection` are drop-in `Reader`/`Writer`s. The upshot: the serde backends and `fmt` stream over a
file or a socket with no transport-specific code (`deserializeJsonStream<T>(from: someReader)`), and unbounded data moves
in bounded memory. (Datagram endpoints — `UdpSocket`, WebTransport — are message-oriented, not byte streams, so
they take the same view buffers but do **not** implement `Reader`/`Writer`.)

```kama
import { std::fs::writeFile, std::collections::DynamicArray };
fn uint8 main() {
    DynamicArray<uint8> data = DynamicArray.empty();
    data.add(item: 104ui8);                              // "h" — a file is bytes
    match (writeFile(path: "out.txt", bytes: data)) {
        case Ok(value: n): {}
        case Err(error: e): { return 1; }
    };
    return 0;
}
```

**Compressed streams (`std::compress`).** `DeflateReader<R>` (RFC 1951), `ZlibReader<R>` (RFC 1950) and `GzipReader<R>` (RFC 1952) are `Reader`s of
the decoded bytes. Each takes its source as a `BufReader<R>` and takes exactly the stream's bytes from it, handing back what it read ahead, so streams <!-- test: compress_deflate_read --> <!-- test: compress_zlib_read -->
back to back (a gzip file's members, a packfile's objects) decode one after another. `limit`, a bound on the decoded bytes, is required, since a few <!-- xfail: compress_deflate_limit_required -->
kilobytes can decode to gigabytes: up to `limit` bytes are delivered, and the read that would deliver one more answers `LimitExceeded`. A stream that breaks <!-- test: compress_deflate_limit --> <!-- test: compress_gzip_limit -->
its format or fails a checksum is `InvalidData` and one cut short is `UnexpectedEof`, and either is final; an error from the source passes through and <!-- test: compress_deflate_invalid --> <!-- test: compress_zlib_invalid --> <!-- test: compress_gzip_invalid -->
changes nothing, so the read after a `WouldBlock` resumes where it stopped. A read of nothing is not the end. <!-- test: compress_flips -->

A checksum is verified by the read that answers `Ok(0)`. `give d.finish()` reads nothing, so it cannot block or time out: it hands the `BufReader` back at <!-- test: compress_deflate_finish -->
the first byte after the stream, and an `Ok` from it says the stream was read to its end, where Go's `Close` and Rust's `into_inner` hand a source back
whether it was or not. Before the end it answers `InvalidInput`, and after a failure that failure, each with the reader back whole in `Unfinished`, and
`give d.abandon()` takes the source back as it stands, nothing verified.

`DeflateWriter<W>`, `ZlibWriter<W>` and `GzipWriter<W>` are `Writer`s of the bytes to compress, each taking `level: DeflateLevel`, which is `Store`, <!-- test: compress_deflate_write --> <!-- test: compress_zlib_write --> <!-- test: compress_gzip_write -->
`Level1` to `Level9` or `Frozen`, and is `@nonExhaustive`. `flush` is a sync flush, so a peer can decode everything written so far. `finish` writes the end <!-- xfail: compress_deflate_level_closed -->
of the stream and hands the sink back, flushing nothing of its own; over a stalled sink the writer comes back whole in `Unfinished`, and finishing it again
writes no second end. Dropping a writer abandons its stream, which then never verifies. The bytes depend only on the input and the level, never on how the
writes were split, on every target, for one kama version; `DeflateLevel::Frozen`'s never change across versions, and are what `kama publish` writes, so a <!-- test: compress_deflate_frozen --> <!-- test: compress_gzip_frozen -->
package's sha256 can be rebuilt by std.

`GzipReader.make` takes `members: GzipMembers`, with no default: `All` reads a file's members as one stream, and `limit` counts across them, while `One` reads <!-- test: compress_gzip_read --> <!-- xfail: compress_gzip_members_required -->
the first and leaves the rest in the `BufReader`. What follows a member under `All` is another member or nothing: zeros and junk are `InvalidData`, as in Go,
where gzip(1) warns and exits 2, and Python skips zeros. `header()` reads as far as the header's end and gives the member most recently begun as a `GzipHeader`:
`mtime()`, `os()`, and `name()`, `comment()` and `extra()` as raw bytes, empty when absent. RFC 1952 says a name is Latin-1 and gzip(1) copies a file name's
bytes as they are, so nothing in a file says which it holds, and the caller decides. A name or a comment past 65,535 bytes is `InvalidData`, since neither
has a length field. `GzipWriter` writes one header for every file, with no flags, no name and no time.

**A preset dictionary** is bytes both ends agree on before a stream, which its matches may reach back into. `DeflateReader`, <!-- test: compress_dictionary -->
`ZlibReader`, `DeflateWriter` and `ZlibWriter` each take one with `withDictionary(…, dictionary:)` beside `make`, up front
as Go, Python and Node take it. Its last 32 KiB are what a match can reach, and it is copied, so the view is not kept. A
zlib stream names its dictionary by its Adler-32 (RFC 1950's FDICT): one that names another, or names one the reader was
not given, is `InvalidData`, and one that names none reads as if no dictionary were given. A raw stream cannot name one,
so its reader trusts the one it is given. An empty dictionary is none, and `ZlibWriter` then writes no FDICT. gzip has no
field for one.

**Archives (`std::archive::tar`).** `TarReader<R>` reads ustar, pax `x` and `g` records, GNU long names and v7, and hands back every entry as written, since <!-- test: archive_tar_read -->
listing a hostile archive is how one audits it: `next()` gives each `TarHeader` or `None` at the end, skipping what was left of the last body, and `read`
gives its body. `TarHeader.path()` is raw bytes, because a tar promises nothing about its names; `kind()` is a `TarKind` carrying what only that kind has <!-- xfail: archive_tar_kind_open -->
(`File(size)`, `Directory`, `Symlink(target)`, `HardLink(target)`, `CharDevice(major, minor)`, `BlockDevice(major, minor)`, `Fifo`, `Other(flag, size)`), and is
`@nonExhaustive`; `mode()` is the archive's own bits; `mtime()` is an `Optional<Timestamp>`, `None` for a time a `Timestamp` cannot hold; `owner()` is `TarOwner::None`
or `Named(uid, gid, uname, gname)`. `make` takes `endMarker: TarEndMarker`, with no default: `NotRequired` reads what GNU tar, bsdtar and Python read, where the source <!-- test: archive_tar_invalid --> <!-- xfail: archive_tar_end_marker_required -->
ending between entries or the first zero block ends the archive, and `Required` asks for what none of them offers, two zero blocks and nothing less. A header
whose checksum fails, a number that does not parse or a malformed pax record is `InvalidData`, and a source that ends inside a header or a body is `UnexpectedEof`. A
path, a link target or an owner name past 1 MiB is `InvalidData`, since each is held; a pax record of any other key is skipped without being held, however long. <!-- test: archive_tar_flips -->
`finish` and `abandon` are the decoders', and `finish` hands `R` back exactly after the end, since a reader never reads ahead; over a `GzipReader` that leaves the <!-- xfail: archive_tar_finish_consumes -->
gzip trailer to the caller, whose own `finish` then insists on it.

`TarWriter<W>` writes ustar: `begin(header:)`, exactly the size declared through `write`, and `finish`. What no ustar field holds goes in a pax record. Too long <!-- test: archive_tar_write -->
a body is `InvalidInput` with nothing taken, and too short is `InvalidInput` from the next `begin` or `finish`. Over `GzipWriter` at `Frozen`, an archive of regular <!-- test: archive_tar_frozen -->
files with `kama publish`'s fields is publish's bytes.

`extractInto(archive: ref t, dir: "out")` writes an archive under one directory and never outside it, and never traverses a link. The destination must be new or empty. <!-- test: archive_tar_extract -->
Every call it makes goes through a `Root` of the destination, so a second writer in that directory while it runs can move names around inside it and no further: a link it swaps in for a parent, pointing out, is `OutsideRoot` to the entry that meets it. <!-- test: archive_tar_extract_race -->
Each entry's parents are asked of the operating system one at a time, so a parent that is a link is refused however it is spelled, and files are opened `CreateNew`, <!-- test: archive_tar_extract -->
so nothing is written through a final link, and the same name twice is refused, where GNU tar, bsdtar and Python leave the last. It refuses, as a `TarExtractError` <!-- test: archive_tar_extract -->
naming the entry and the `TarRefusal`: an absolute path, a `..` component, a NUL, a name that is not UTF-8, a device, a FIFO or a type it does not know, a link whose target is
absolute or has a `..` anywhere but at its start or past the destination, a hard link to anything but an earlier regular file of the archive, and on Windows alone a
drive, UNC path, stream, reserved name or trailing dot. The setuid, setgid and sticky bits and group and other write are dropped, nothing is chowned, and a directory keeps
its owner's access. A hard link on a filesystem with none is a copy. What was written stays after a refusal, under a directory that was new or empty.

Every platform difference lives in one bundled C bindings header, **`kama_os.h`** (pulled in only when a
module `extern "kama_os.h";`s it — pay-for-what-you-use), which keeps OS aggregates (`struct stat`,
`sockaddr_in`, `dirent`) opaque behind `static inline` accessors — the standard FFI boundary (Rust `libc` /
Zig `@cImport`), forced by "an `extern` struct emits the literal C name." POSIX (Linux/macOS/iOS/Android) and
Windows (Winsock + CRT) both ship; under wasm the virtual FS works, sockets need a host proxy. Sockets link
`-lws2_32` on Windows (pay-for-use, like `-lm` for `<math.h>`). `examples/httpd/` is a ~200-line static-file
HTTP server built on these three modules.

**FFI data — all controlled; the only `unsafe fn` is the one every C call needs:**

```kama
extern "<stdlib.h>";                       // a C #include
type extern value div_t { int32 quot; int32 rem; }   // bind an external C struct (not re-emitted)
extern fn div_t div(int32 numer, int32 denom);

extern fn float64 frexp(float64 value, UnsafePtr<int32> exp);

unsafe fn int32 demo() {                   // calling an `extern fn` is the unsafe seam
    div_t r = div(numer: 17, denom: 5);    // r.quot=3, r.rem=2  (field access on a C struct)
    int32 e = 0;
    frexp(value: 1764.0, exp: addr(of: e));// addr(of: x) = &x  — controlled out-param
    return r.quot + r.rem + e;             // 5 + 11 = 16
}
fn uint8 main() { return cast<uint8>(demo()); }
```

`type extern value Foo { ... }` is an **external** struct provided by an included header / linked code —
kama uses its fields (all public, the C layout) but never re-emits it (so no redefinition), and its name is
the literal C name. It **may declare ctors, methods, operators and `static fn`s** — the struct is the header's,
but a member is an ordinary kama function, emitted like any other — and it is **built by a constructor like
every kama type**: bind a struct-returning C fn (`div(...)` above), call one of its ctors, or opt into
`@generate(of)` (memberwise) / `@generate(zero)` (a C struct's fields are public, so it is a data bag). The
nameless `div_t(quot: 3, rem: 2)` is refused. <!-- xfail: extern_value_nameless --> **A field a ctor does not
assign is zero**, not an error: the header owns the layout and kama may declare only the fields it uses — so
partial init of a large descriptor is `WGPUBufferDescriptor bd = WGPUBufferDescriptor.zero(); bd.size = 64;`.
The fields may be repeated in another file that declares the same struct; the members have one body each, so
they are declared once and the type is exported from there. (`tests/extern_value_init.kama`.) <!-- test: extern_value_init -->
**An `InlineArray<T>#(N)` field binds a C array member** (`float v[4]`), and is used as any kama array: read and write
an element, assign or copy the whole array, pass it, `foreach` it. C can do neither of the last as a C array, so every
use goes through the member's address as kama's array type. <!-- test: extern_value_array_field -->
The field list is a claim about the header, and **the build checks it**: each field must match the header's in
size and in kind (integer, floating, `bool`), so `int32 level` over a C `short level` is a build error naming <!-- xfail: extern_value_layout -->
the field rather than a silent truncation. Order does not matter (every read is by name) and a binding may name
a subset of the header's fields. Signedness is not compared — a C enum field is `int` or `unsigned int` by
implementation, and `int32` is how a binding spells it. The check is a C11 `_Static_assert`, because the C
compiler, not kama, reads the header's layout — so it fails at `kama build`, not at `kama check`.
`addr(of: x)` takes the address of a
real local (out-params, descriptor pointers) — a *controlled* op, though its result is a raw pointer and so lives in an `unsafe fn`. `s.cstr()` yields an
`UnsafeConstPtr<cchar>` — C's `const char*`, read-only (`cchar` is C's `char`, a pointee only — see *Numbers*).

**A struct crossing by value.** A struct passed or returned BY VALUE through an `extern fn` or an `expose fn` needs
a layout both sides agree on, and the marker on the type says **who owns that layout** — exactly as `extern fn`
and `expose fn` say who owns a body:

- **`type extern value`** — a C header owns it, and kama binds it (checked field by field, above). It crosses
  either kind of function: an `extern fn`'s prototype is the header's own, and a host calling an `expose fn`
  includes the same header.
- **`type expose value`** — kama owns it, and the generated host header publishes it (*Exposing to a host*). It
  crosses only an `expose fn`, where kama owns the function too. On an `extern fn` it is refused: that <!-- xfail: expose_value_on_extern_fn -->
  prototype comes from a C header that declares its own struct, so kama's would be a second, incompatible type.

| by value | `extern fn` (kama calls C) | `expose fn` (C calls kama) |
|---|---|---|
| plain `type value`, a `resource`, an enum with payloads, a generic instance | refused | refused |
| `type extern value` | ✅ | ✅ |
| `type expose value` | refused | ✅ |
| a plain `enum` | refused | refused |
| `type extern enum` | ✅ | ✅ |
| `type expose enum` | refused | ✅ |

A plain `type value` is refused because nothing states its layout, and marking one is what makes a layout <!-- xfail: crossing_plain_value_extern, crossing_enum_payload, crossing_generic_instance -->
a promise: an unmarked value stays free to change, which is what keeps every other value type's layout kama's
own. What passes unmarked is what is not a kama composite — a primitive, a pointer (`UnsafePtr<T>`, `ref`), an
`fnptr`, a name the header itself declares — and kama's own intrinsics,
whose layout is its ABI: `string` (the runtime header's `kama_string`, on an `extern fn`), `InlineArray`/`Simd`,
and `View`/`ConstView`. An `InlineArray` lays its elements out inline, so its element answers the same question:
an array of a plain value is refused. Fixture: `tests/extern_value_crossing.d/`, both directions against a <!-- xfail: crossing_inline_array_plain -->
real C file. <!-- test: extern_value_crossing -->

**An enum crossing to C** answers the same question for its VALUES, with the same pair. A plain enum numbers its
variants itself, so inserting one silently renumbers the rest — it is refused at the boundary: in a signature, <!-- xfail: crossing_plain_enum -->
as a field of a `type extern value` or `type expose value`, or as an `InlineArray` element. <!-- xfail: extern_value_plain_enum_field, expose_value_plain_enum_field -->

- **`type extern enum`** — an enum a C header defines. Each variant IS the C constant's name, verbatim, and kama
  writes no values; the emitted C uses those constants, so the numbers are the header's by construction. Binding a
  C enum is naming it:

  ```kama fragment
  extern "vulkan.h";
  type extern enum VkFormat : int32 { VK_FORMAT_UNDEFINED, VK_FORMAT_R8G8B8A8_UNORM }
  cfg.format = VkFormat::VK_FORMAT_R8G8B8A8_UNORM;   // C: `cfg.format = VK_FORMAT_R8G8B8A8_UNORM;`
  ```

  Writing a value is refused, since the header owns them. The width is stated (`: int32` — C leaves an enum's <!-- xfail: extern_enum_value -->
  size to its compiler) and the build holds it to the C type's size; a constant the header does not define is <!-- xfail: extern_enum_width -->
  refused by the C compiler, by name. Both are build failures, since only the C compiler reads the header. <!-- xfail: extern_enum_missing_constant -->
  `try cast<E>(n)` tests membership against the C constants, and `match` covers them like any enum. Its values
  cannot be folded at compile time — they live in the header, which kama never reads — but its size can: <!-- xfail: extern_enum_comptime -->
  `sizeof(VkFormat)` is the stated width, which the build already holds to C's. Like a `type extern value` <!-- test: extern_enum -->
  it is a module symbol (`export`/`import`) under its literal C name, and may be declared again where it is used
  only if the declarations are identical. <!-- xfail: extern_enum_disagree --> Fixture: `tests/extern_enum.d/`. <!-- test: extern_enum -->
- **`type expose enum`** — values kama owns, which the generated host header publishes (*Exposing to a host*).
  Every value is written out, so a variant cannot be renumbered under a host that compiled against it. <!-- xfail: expose_enum_missing_value -->

Either marker requires the width (`: int32`) and a payload-less enum: a tagged union has no C spelling. Neither <!-- xfail: enum_boundary_no_width, enum_boundary_payload -->
takes both markers — one side owns the values. <!-- xfail: enum_extern_and_expose --> Either may declare methods, a contract
and `@generate` like any enum: a payload-less enum is its integer whatever it declares, so what crosses is
unchanged. <!-- test: enum_boundary_members --> A C enum declared in several files takes its members on one of
those declarations. <!-- xfail: extern_enum_members_twice --> A `type expose enum` crosses an `expose fn` only, as a
`type expose value` does. <!-- xfail: expose_enum_on_extern_fn -->

**A named C constant — `extern const T NAME;`** binds a constant a header defines, by name, the way `type extern enum`
binds an enum's: kama writes no value, a use emits the C name, so the number is the header's by construction. One
spelling covers both shapes a C API uses — a typed `static const` (webgpu.h's bit flags) and a `#define` (GLFW's
keys) — and bit flags compose with the ordinary integer operators:

```kama fragment
extern "webgpu.h";
extern const uint64 WGPUBufferUsage_Uniform;      // static const WGPUBufferUsage WGPUBufferUsage_Uniform = 0x40;
extern const uint64 WGPUBufferUsage_CopyDst;
bd.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;   // C: `bd.usage = (WGPUBufferUsage_Uniform) | (…);`
```

- **The type is stated, and the build holds it to the header's** — its size and its kind (integer, floating, `bool`),
  the rule a `type extern value` field follows. A macro has a type too: `#define KEY 256` is an `int`, so it binds as
  `int32`. A mismatch is a C11 `_Static_assert` naming the kama declaration, and a name the header does not define <!-- xfail: extern_const_width -->
  is refused by the C compiler, by name — both build failures, since only the C compiler reads the header. <!-- xfail: extern_const_missing -->
- **A number or `bool` only.** A constant crosses by value, and only a primitive has a kind to check: a string macro <!-- xfail: extern_const_not_primitive -->
  is a `char[N]` and a braced `*_INIT` macro is not an expression. Bind those through a C function.
- **Never folded.** Its value lives in the header, which kama never reads — and a C `static const` is not even a C11
  constant expression — so it cannot initialize a `comptime` constant or size an array; state the number in a <!-- xfail: extern_const_comptime, extern_const_array_size -->
  `comptime` of your own there. A module `static` needs a compile-time initializer, so it cannot take one either.
- **Read-only, and safe to read.** It is never a write target, and reading one is not a call into C, so it needs no <!-- xfail: extern_const_assign -->
  `unsafe`. A `const ref` borrow of one gets a temporary, as for any constant.
- **A module symbol like every extern** — file-private, `export`ed and `import`ed, repeated in another file only if
  the declarations agree, and `@linkName("SYMBOL")` binds a C spelling that is not the kama name; one C symbol has one <!-- xfail: extern_const_disagree, extern_const_rebound -->
  kama binding in a program. Fixture: `tests/extern_const.d/`. <!-- test: extern_const -->

### Time (`std::time`) ✅

`import { std::time::Duration, std::time::Instant, std::time::BootInstant, std::time::Timestamp, std::time::Date,
std::time::Weekday, std::time::TimeError, std::time::monotonicNow, std::time::bootNow, std::time::unixNow,
std::time::sleep };` — **three clocks, and choosing between them is the only thing the module asks of a caller**,
plus the calendar the wall clock reads in.

| | type | read with | for |
|---|---|---|---|
| **monotonic** | `Instant` | `monotonicNow()` | measuring a **span**: a timeout, a frame time, a benchmark. Never runs backward; has no relation to any date. Counts the time the system is awake. |
| **boot** | `BootInstant` | `bootNow()` | measuring a span **the other side counts in its own seconds, asleep or not**: a lease, a token's lifetime, a cache entry's TTL, a rekey. Monotonic too, and counts the time the system spent asleep. |
| **wall** | `Timestamp` | `unixNow()` | stamping an **event**: a file's mtime, a log line, a protocol field. Signed nanoseconds from the UNIX epoch (1677-09-21..2262-04-11). Can jump either way (NTP, a user setting the clock), so `durationSince` may be negative — that is the clock being honest, not an error. |

**The monotonic clock counts the time the system is awake.** A suspend (a laptop's lid shut, a phone locked) does not
advance an `Instant`, as it does not advance the OS's own timed waits, so a deadline and the wait that arms it agree: a
read with 30 seconds left before the lid shut still has them when it opens, rather than every deadline failing at once,
and a frame's time after a wake is a frame's. Linux and Android read `CLOCK_MONOTONIC`; Apple reads `CLOCK_UPTIME_RAW`
(`mach_absolute_time`), as Go, Rust, Java and .NET do there, and not Apple's `CLOCK_MONOTONIC`, which counts a sleep
and steps by a whole microsecond. Windows reads `QueryUnbiasedInterruptTimePrecise`, the interrupt time less the time
asleep, and not the performance counter, which Rust, Java and .NET read there and which counts a sleep. In a
browser the clock is `performance.now()`, and what it does over a suspend is the browser's. It resolves well under a <!-- test: time_monotonic_step -->
microsecond on every hosted target.

**The boot clock is the monotonic clock with the time asleep left in**, for a span whose other side counts it: a token <!-- test: time_boot_clock -->
checked after a night asleep is a night older, where on `Instant` it would read as fresh and on the wall clock its age
would move with every NTP step. Linux and Android read `CLOCK_BOOTTIME`, Apple `CLOCK_MONOTONIC_RAW`
(`mach_continuous_time`, the continuous twin of the uptime clock `Instant` reads), Windows `QueryInterruptTimePrecise`
(the same interrupt time as `Instant`'s, without the sleep taken out, so the two differ by exactly the time asleep). It
is a type of its own, so a span from one clock to the other does not compile, and nothing converts between them; the <!-- xfail: time_boot_mixed -->
time asleep over a span is the difference of the two `Duration`s. **A target with no clock that counts a suspend
refuses a program that reaches `bootNow()`**, at its own call, with the chain, rather than answering the awake clock: <!-- xfail: wasm_boot_clock -->
wasm (a browser's `performance.now()` says nothing of a sleep), and FreeBSD, whose `CLOCK_BOOTTIME` names a clock that
leaves the sleep out. There a span that must include time asleep reads the wall clock. No wait takes a `BootInstant`
yet (KR-391): every timed wait counts awake time, so a program sleeps on `Instant` and checks `bootNow()` on waking.

`Duration` is the signed span the clocks produce (`fromMillis`/`asSecsF`/… and `+ - <`); all four implement
`Equatable`/`Comparable`/`Hashable`/`Sendable`, so a stamp is a `SortedMap` key without a comparator and
crosses an isolate.

**The calendar is the Postgres split: an instant and a day.** <!-- test: time_calendar -->

| kama | Postgres | is |
|---|---|---|
| `Timestamp` | `TIMESTAMPTZ` | an **instant**. It holds no zone and no offset; it reads its fields in UTC. |
| `Date` | `DATE` | a **day** with no time: a birthday, a due date. Years 0000–9999, the range RFC 3339 text can write. |

```kama
import { std::time::Date, std::time::Timestamp, std::time::unixNow };
fn uint8 main() {
    Date due = match (Date.make(year: 2026, month: 9ui8, day: 16ui8)) { case Ok(value: d): d; case Err(error: e): { return 1; } };
    Timestamp t = unixNow();
    Date today = t.date();                       // plus hour() minute() second() nanosecond() weekday(), in UTC
    int64 left = due.daysSince(earlier: today);
    string text = "${t}";                        // 2026-09-16T14:03:07.123Z
    return 0;
}
```

- **One timestamp type.** There is no field-holding `DateTime` beside `Timestamp`: two types for one
  instant is what Rust has in `SystemTime` and chrono's `DateTime<Utc>`, and it makes every program pick
  which to store. `Date.at(hour:, minute:, second:, nanosecond:)` goes from a day to its instant.
- **No local time, and no zoneless wall time** (Postgres `TIMESTAMP`, Java `LocalDateTime`). A wall time
  names no moment until a zone pins it, and zones are a database — a package, as `chrono-tz` is, and so
  is locale-aware formatting.
- **`Date` is always a real day.** Its fields are private and `Date.make` is the one door: a month outside
  1–12, a day past the month's length (Feb 29 only in a leap year) or a year outside 0000–9999 is
  `Err(TimeError::OutOfRange)`, and so is an `addDays` that leaves the range. `Date::isLeapYear` and
  `Date::daysInMonth` answer the rules directly; `Weekday` runs Monday–Sunday, ISO order.
- **Proleptic Gregorian, POSIX seconds.** Every day is 86,400 seconds, so there is no leap second: second 60
  is `OutOfRange`. A stamp before 1970 reads the day it falls on — one nanosecond before the epoch is
  1969-12-31T23:59:59.999999999Z.

**Text is RFC 3339, the strict profile of ISO 8601, plus exactly what PostgreSQL writes.** `"${t}"` prints `YYYY-MM-DDTHH:MM:SS`, a fraction only <!-- test: time_rfc3339 -->
when there is one (3, 6 or 9 digits, the fewest that are exact, so every stamp parses back to itself), then
`Z`; a `Date` prints `YYYY-MM-DD`. `Timestamp.parse(text:)` and `Date.parse(text:)` return
`Result<_, TimeError>`, the `Uuid.parse` shape (`Parseable` is a primitive-only contract):

- the zone is `Z` or an offset, and the offset is **applied and dropped** — `2026-09-16T16:03:07+02:00` parses
  to the instant that prints `2026-09-16T14:03:07Z`, which is what Postgres does with TIMESTAMPTZ input;
- **a Postgres text column reads directly**: a space may stand for `T` (RFC 3339 §5.6 allows it), and an
  offset may be Postgres's `±HH` or `±HH:MM:SS` as well as `±HH:MM` — so `2026-09-16 16:03:07+02` and a
  historical `1900-01-01 00:19:32+00:19:32` both parse (every form measured against PostgreSQL 17); <!-- test: time_postgres -->
- `T` and `Z` may be lowercase, and the fraction has 1–9 digits;
- nothing else parses: no week or ordinal dates, no compact `20260916T140307Z` or `+0200`, no surrounding
  whitespace, nothing trailing. A malformed byte is `TimeError::InvalidCharacter(at:)` at its offset (the
  text's length when it ends early); a field that does not exist, an offset past 23:59:59, or a value these
  types cannot hold is `TimeError::OutOfRange` — outside int64 nanoseconds, and Postgres's `infinity`,
  `-infinity`, ` BC` dates and years past 9999.

Postgres keeps **microseconds**, so a stamp written with finer digits comes back rounded and no longer
compares equal. For a binary format, `Date.fromUnixDays(days:)` and `date.unixDays()` are the day number
Arrow, Parquet, Avro and BigQuery store; Postgres's binary DATE is that minus 10957, and its TIMESTAMPTZ is
microseconds from 2000-01-01 — `Timestamp.fromUnixMicros` plus a constant.

Both types serialize as that text on every backend, as a `Uuid` does, and text that does not parse is <!-- test: time_serde -->
`DeErrorKind::Malformed`.

`sleep(d: Duration)` waits **at least** `d` — the calling thread, or on an isolate that runs fibers only the calling
fiber, while the core runs the others (KR-3; *Sockets on a fiber*). POSIX resumes `nanosleep` across a
signal (without which any program that also uses `std::process` wakes early when a child exits), and a
zero or negative span returns at once — so `sleep(d: deadline - now)` past its deadline is a no-op.
⚠️ On the web target it **busy-waits**: without ASYNCIFY (a whole-program <!-- test: time_wall_sleep -->
cost kama will not pay for one function) a wasm function cannot yield to the host, so it spins on the
monotonic clock, burns a core, and freezes a page on the browser's main thread. On an event loop,
schedule instead of sleeping.

**It sleeps for the span you asked for, not the platform's scheduler tick.** Windows `Sleep()` rounds to
the next tick — ~15.625 ms by default — so a 1 ms and an 8 ms nap cost the same and a frame loop paced
with `sleep` ran at half rate there while running correctly everywhere else. kama uses a
high-resolution waitable timer instead, per call, falling back to `Sleep` where the OS declines it
(the flag wants Windows 10 1803+). Deliberately **not** `timeBeginPeriod`, which raises the tick for
the whole process — a library may not spend a caller's power to fix its own resolution. Measured
before and after on one machine: 1 ms → 13.4 ms then 1.6 ms, 8 ms → 15.6 ms then 8.7 ms. The *at
least* guarantee is what this preserves, not what it changes. **A fiber's sleep is a thread's**, on Windows too: <!-- test: fiber_sched -->
each scheduler sets one high-resolution timer to its earliest deadline, and the timer's wait packet ends the
completion port's wait (Go's design), where the port's own timeout had held a fiber's 1 ms sleep to 15.5 ms.

### Application loop (`std::app`) and web transports (`std::net::web`) ✅

**`std::app`** is the frame loop a game or an interactive tool runs, written once for every host. The program is an
**`App`** — a contract with `fn bool tick()` (one frame; `false` ends the loop) and `fn void lifecycle(Lifecycle
event)` — handed to `run(app: give a, pace:)` as an `Owned<App>`, because the loop owns it: on wasm and in an iOS app
`run` never returns and `main`'s frame is gone once it starts. Natively the loop is a plain `while`; on wasm it is
emscripten's main loop, which **yields to the browser between ticks** so asynchronous I/O makes progress (a busy
`while` on the web never sees an event); in an Android app it pumps the activity's looper; in an iOS app `run` hands
the main thread to UIKit (`UIApplicationMain`, "this function never returns"), and a display link ticks the app.
Natively and on Android `run` returns when `tick` says `false` (or the activity ends), and the app is dropped there.
On the web and in an iOS app the code after `run` never runs, so the tick that is done ends the program with `quit`;
when `tick` says `false` there, the loop stops, the app stays on screen, and nothing is dropped. In an iOS app `run` is
called on `main`'s thread, the only one UIKit runs on. <!-- test: app_loop, app_ios_lifecycle -->

```kama fragment
type resource Game implements App {
    int32 frames;
    public ctor make() { this.frames = 0; }
    public fn bool tick() { this.frames = this.frames + 1; return this.frames < 600; }
    public fn void lifecycle(Lifecycle event) { }
}
fn uint8 main() { Owned<App> g = new Game.make(); run(app: give g, pace: Pace::EveryRefresh); return 0; }
```

`lifecycle` is called on the loop's thread **the moment the host reports a change**, between ticks, never queued for
a later one — Android waits for a destroyed window's handler to return before it destroys the window, and a hidden
browser tab runs no next tick. Every host says `Resumed`, then `SurfaceReady`, before the first tick:

| `Lifecycle` | Android app | iOS app | web | desktop |
|---|---|---|---|---|
| `Resumed` | `onResume` | the scene active: at launch, and back from Control Center or another app | before the first tick; the tab shown | before the first tick |
| `Suspended` | `onPause` | the scene resigns active (Control Center, an alert, another app): "Games should use this method to pause the game" (Apple) | the tab hidden | never |
| `SurfaceReady` | the activity's window exists | the scene's first activation, with its layer (`std::app::ios::layer()`) | once, after the first `Resumed` | once, after the first `Resumed` |
| `SurfaceLost` | the window goes: drop its surfaces before returning | the scene disconnects, as UIKit may to reclaim memory; a reconnect brings `SurfaceReady` with a new layer after the next `Resumed` | never | never |
| `FocusGained` / `FocusLost` | the activity's focus (the notification shade) | never: losing focus and the foreground are one event, `Suspended` | never (a window's) | never (a window's) |
| `LowMemory` | `onLowMemory` | a memory warning | never | never |

An iOS app's moves to the background and back say nothing more: the app is already `Suspended`, and in the background
it may commit no GPU work. <!-- test: app_ios_lifecycle -->

**The pace is stated in `run`** (KR-281 decision 4g): `run(app:, pace:)` takes a `Pace`, and there is no default, <!-- test: app_pace_idle, app_pace_rate -->
because a game and an editor want opposite ones and a reader of `run(app:)` could not tell which it got (winit
waits by default; SDL, Bevy and Godot run flat out).
- **`Pace::EveryRefresh`** ticks as fast as the host runs the loop: every display refresh in a browser, on Android
  and in an iOS app (the display link at the screen's maximum: 120 a second on a ProMotion iPad), no wait at all
  natively. A game.
- **`Pace::AtMost(hz:)`** ticks at most `hz` times a second, a wait to the next deadline after each tick: a 60 Hz
  game on a 120 Hz screen says `AtMost(hz: 60.0)`. A rate that is not above zero and finite panics where it is
  stated. Natively the wait is not aligned to the display (a cap aligned to vsync is the present's, `@kama/gpu`'s). In
  an iOS app the display link asks for the rate (from ⅔ of it to it), and a frame that comes early does not tick.
- **`Pace::OnDemand`** ticks only when something wakes the loop, and idles at no cost until then: a reader, a form,
  an editor. Four things wake it: a lifecycle event that resumes it; **`requestTick(at:)`**, one tick at the first
  refresh at or after an `Instant` (`monotonicNow()` is the next frame, a later instant a timer; requests coalesce
  and one tick answers every request whose instant has passed); **`waker()`**'s `wake()`, a `std::concurrent::Waker`
  any isolate may hold, so a channel's `wakeOnSend(waker: waker())` makes a send wake the app; and input, which <!-- test: app_pace_waker -->
  whoever delivers it wakes. The first tick after `run`, and after `setPace(pace: Pace::OnDemand)`, runs at once, so
  an app draws its first frame unasked. An app that animates asks for each frame; one that forgets freezes until the
  next event, which is Flutter's contract too.
- **`setPace(pace:)`** changes it on the loop's thread while `run` runs (from `tick` or `lifecycle`): an editor that
  plays a video asks for `EveryRefresh`, then `OnDemand` again. `requestTick` holds to the same thread; either from
  another thread, or with no loop running, is a panic. `waker()` may be called anywhere, at any time, the app's
  constructor included.

```kama fragment
fn uint8 main() { run(app: new Notes.make(), pace: Pace::OnDemand); return 0; }   // idle: no tick, no CPU
```

Where an idle app waits is each host's own, behind the one surface:

| host | an idle app on demand | a wake from another isolate | a request's deadline |
|---|---|---|---|
| native | `Atomic.wait`'s futex, or the window package's wait (below); an isolate running fibers parks its root, so its other fibers run | the futex, and the package's wake | the wait's timeout |
| Android app | `ALooper_pollOnce`, waiting for the looper's sources | `ALooper_wake` | the poll's timeout |
| iOS app | the display link paused, in UIKit's run loop | posted to the main thread, which runs the link again | one run-loop timer |
| web | emscripten's main loop paused: no frame is requested | posted to the loop's thread, which resumes it | a timeout that resumes it |

**The window package's wait.** On a desktop the OS's event queue belongs to the package that owns the window, so
`setEventWait(owner:, wait:, wake:)` installs its two halves: `EventWait`, which blocks the loop's thread until one
of the window's events arrives, its wake is called, or `until` passes (GLFW's `glfwWaitEventsTimeout`), and
`EventWake`, callable from any thread (`glfwPostEmptyEvent`). An app on demand then waits there, so input and another
isolate's wake both end its wait. The package's input wakes the app through `waker()`, as a page's script does on the
web, so a return from its wait is a tick only when something asked for one: input, another wake, or a request that is
due (KR-281 decision 5e). An `until` that has already passed asks for a poll: deliver what is queued and return at
once. One package installs it, on the thread that runs the loop: a second install panics naming both owners. On the web the page's events reach JS, so a
script that delivers one wakes the loop with `Module._kama_app_wake()`, which a program running `std::app` exports: <!-- test: net_ws_on_demand -->
`std::net::web`'s transports call it when a connection opens or closes and when a message arrives, so an app on
demand reads its socket the tick after the data comes, and a window package's DOM input calls it the same way.

Under node an app on demand whose every wake source is gone (no timer, no worker, no socket) ends as node does when
its event loop is empty; a browser keeps the page.

**Fibers beside the loop** (KR-281 decision 5). The isolate that calls `run` may run fibers too, and they run on the <!-- test: app_fiber_pace -->
loop's thread, between its ticks. Before every tick the loop runs one **pass** of the scheduler, which never waits: it
fires the due timers, polls I/O with a zero timeout, and runs each fiber that was ready as it began until that fiber
parks. One made ready during a pass runs in the next, so a fiber that yields in a loop cannot hold a tick off, and a
game at every refresh starves none. A fiber may call `requestTick` and `setPace` as the tick does. While the app idles <!-- test: app_fiber_wake -->
its fibers keep running: natively the idle wait parks the root, so the scheduler runs them, and a fiber's request ends
that wait. A window package's wait cannot see them, so their earliest timer bounds its deadline, a thread std makes at
the first such wait ends it when their I/O comes, and a pass follows every return, with no tick unless one was asked <!-- test: app_event_wait_fiber -->
for. Every other isolate's fibers are as before.

```kama fragment
fn void reader(TcpStream s, Sender<string> lines) {
    while (true) {
        … s.read(into: buf) parks this fiber until bytes come …
        _ = lines.send(item: line);
        requestTick(at: monotonicNow());          // a fiber on the loop's thread may ask for a frame
    }
}
fn uint8 main() {
    Channel<string> ch = Channel.bounded(capacity: 64);
    scope {
        spawn fiber reader(s: give sock, lines: ch.sender());
        run(app: new Chat.make(lines: ch.receiver()), pace: Pace::OnDemand);
    }
    return 0;
}
```

A fiber that computes for long between parks delays the next frame, as a long task does on any UI thread. A loop whose
isolate has no fibers pays one pointer test a tick. One whose fibers hold a socket pays a zero-timeout poll each tick:
measured at 0.17 µs on Linux (`epoll_wait`) and 12 µs on macOS (`kevent`), which is 0.15% of a 120 Hz frame. On
Android the scheduler's queue is one of the looper's sources, and in an iOS app it is a source of the main run loop
beside the one timer that carries the earliest deadline, so on both its fibers run idle or not <!-- test: app_fiber_wake -->
([targets.md](targets.md)). The web has no fibers yet (KR-3 step 10).

While suspended the loop does not tick; **`tickWhileSuspended(on:)`** keeps it ticking (an OpenXR session, polled
until it ends), on Android: a desktop is never suspended, the web runs no frame for a hidden tab, and an inactive iOS
app is told by Apple to do minimal work. While suspended an isolate's fibers still run, so a reply is not lost to a
suspension. **`std::app::android`** hands a package what C owns of the activity — `window()`, `activity()` and
`setInputHandler(handler:)` — and **`std::app::ios`** the scene's `CAMetalLayer`, `layer()`, valid from `SurfaceReady`
to `SurfaceLost`; both are documented with their apps in [targets.md](targets.md), and both hand out null in a program
that is not an app. `quit(code:)` ends the program correctly on every host; a plain exit is ignored on the web while
the loop keeps the runtime alive. iOS has no graceful exit (Apple's QA1561), so in a shipped app `quit` looks to its
user like a crash; it is what ends a program under `kama run` and on the test legs.

**`std::app::runner`** is what a program asks of the runner that started it (KR-378, KR-397): input the system takes as
the user's, for a UI test that drives its own window, since a program cannot make such input itself (a page's events
are not `isTrusted`; an app holds no permission to inject). `input(steps:)` takes the steps in order, at the viewport's
CSS pixels in a browser and the window's pixels in an Android app:
- `Move`, `Press` and `Release` of a `Pointer`: `Mouse`, `Pen`, or `Touch(id:)`, with a `Button` numbered as the W3C's;
- `KeyDown` and `KeyUp` of a key named by its `KeyboardEvent.code` (`"KeyA"`), and `Text` for what has no key (`é`);
- `Wheel` by whole pixels (in a browser its place rounds to the nearest pixel), and `Pause` for a `Duration`.

It answers a `Request` at once. Its `status()` is `Pending`, then `Done` (made, and seen: in a browser the page has
drawn since; on a device the app has handled each event) or `Refused(reason)`, a step's or the runner's, and the change
wakes the loop, so an app on demand hears it. Requests are made in order, and a button pressed stays so until a step
lets it go; in a browser a held key does too, while on a device a key is let go within its request. Two runs serve a program that can ask: `kama run --target WASM`, and `kama run` of an Android app on a
device. Everywhere else `input` answers `Err(NoRunner)` at once, and a test shared with those hosts reads that and skips
the case. What each runner makes, and what it refuses by name, is in targets.md: *`kama run` in a browser* and
*`kama run` on a device*. <!-- test: app_runner_no_runner -->

```kama
import {
    std::app::runner::input, std::app::runner::Step, std::app::runner::Pointer, std::app::runner::Button,
    std::app::runner::Request, std::app::runner::RunnerError, std::collections::DynamicArray,
};

fn Result<Request, RunnerError> clickAt(float64 x, float64 y) {
    DynamicArray<Step> steps = DynamicArray.empty();
    steps.add(item: Step::Move(pointer: Pointer::Mouse, x: x, y: y));
    steps.add(item: Step::Press(pointer: Pointer::Mouse, button: Button::Left));
    steps.add(item: Step::Release(pointer: Pointer::Mouse, button: Button::Left));
    return input(steps: steps);
}
fn uint8 main() { return match (clickAt(x: 200.0, y: 150.0)) { case Ok(value: r): 0; case Err(error: e): 1; }; }
```

**`std::asset`** reads the files a program ships with it, by name, the same way on every host (KR-283 step 3, ruled
2026-11-08). `kama.json`'s `"assets": "<dir>"` names a directory, the project's alone; an asset's name is its path
under it (`levels/1.json`). A `select` value may name one more for its builds (KR-432; targets.md, *A build variant*),
and a build's directories are one namespace: a name in two of them is refused at build time, and one a build does not <!-- xfail: asset_select_both -->
ship is `NotFound`. `read(name:)` answers its bytes, `readText(name:)` its text (`InvalidData` when it is not
UTF-8), and `Asset.open(name:)` a `Reader` that also seeks (`SeekFrom`) and knows its `length()`. Synchronous on every
host. Where the files are:
- in an Android app, the APK's `assets/`, through the NDK's asset manager;
- natively, `assets/` beside the executable, which `kama build` copies there; `kama run` reads the project's own
  directories instead;
- on the web, `/assets`, preloaded before `main`.

**Where the files did not arrive, a name is `Unsupported`**, never `NotFound`. That is the web program in an AudioWorklet,
which has no `fetch`, or in a Wasm Worker: the build ships no file there (targets.md, *An AudioWorklet fetches no file*).
Every name the build recorded answers so. A file such code reads goes in `embedFiles`, and `std::fs` reads it. What is
asked is whether `/assets` is present in that copy of the program, not where it runs. A program that records no names
answers `NotFound`, as on every host, and a malformed name is `InvalidInput` first, everywhere.

A name follows Go's `io/fs` rules on every host: `/`-separated, with no leading or trailing `/`, no empty, `.` or `..`
part, and no `\`. A name outside them is `InvalidInput`. **A name is the build's record's, exactly.** `kama build`
records every file under the directory, leaving out hidden ones (a leading `.`), and a name not in the record is
`NotFound`, case included. Android's asset manager is case-sensitive, so a desktop whose file system would open
`Levels/1.json` for `levels/1.json` refuses it as the device does: the mistake shows where it was made. What the build
holds the directory itself to is in [targets.md](targets.md#android-apps). Not `std::fs`: on Android an asset is not a
file. <!-- test: asset_read -->

**`std::net::web`** is the browser half of `std::net`, for a wasm program talking to a server:
- **The URL is a `Url`** (*URLs*, `std::url`), and a connect refuses with `Err(InvalidInput)`, before the browser <!-- test: net_web_url -->
  sees it, one it cannot open: a scheme it does not speak (`ws`/`wss`, `https`; either case), no host or an empty or
  IPvFuture one, and a fragment (RFC 6455 §3: "MUST NOT be used"; WebTransport's constructor throws on one). Until
  `0.9.1047` each connect took a `string` and answered `Other` for whatever the browser refused.
- **`WsConnection`** — a WebSocket, `connect(url:)`, with `state()` (`WsState { Connecting, Open, Closing,
  Closed }`). It is a `Reader`/`Writer`, so a serializer or `pump` streams over it as over a `TcpStream`;
  `write` sends one binary message and `read` returns the next message's bytes. Non-blocking only — the
  browser is event-driven — so `read` is `Err(WouldBlock)` until data arrives and `Ok(0)` once the peer
  closed. Closes on drop.
- **`WtConnection`** — WebTransport datagrams, `connect(url:)`, `state()` (`WtState`), and
  `send`/`recv`/`sendTo`/`recvFrom` in the `UdpSocket` shape: message-oriented, so not a `Reader`/`Writer`.
  Where WebTransport is unavailable (Safari/iOS, Node), `WsConnection` is the reliable fallback.
  `connectPinned(url:, certificateHashes:)` reaches a server whose certificate the browser's trust store does not
  vouch for, a short-lived self-signed one (a game's match server, a development server), by its SHA-256 alone:
  WebTransport's `serverCertificateHashes`. Each hash is `sha256` of a certificate's DER, an `InlineArray<uint8>#(32)`;
  more than one lets the server rotate. The browser takes such a certificate only when it is ECDSA and valid for at
  most 14 days, and an empty list is `Err(InvalidInput)`, since that is `connect`. <!-- test: net_wt_loopback -->
- **`RtcConnection`** — a WebRTC DataChannel, peer to peer between two browsers: `offer(iceServers:, delivery:)`
  opens it (`RtcDelivery::Unreliable` — unordered, never retransmitted, the UDP-like channel — or `Reliable`) and
  `answer(offer:, iceServers:)` receives it; each side's `localDescription()` (`None` until ICE gathering is done)
  travels to the other through signalling the program provides, and the offerer applies the answer with
  `acceptAnswer`. The ICE servers are a required list of `IceServer.stun(url:)`/`IceServer.turn(url:, username:,
  credential:)` — an empty one is the explicit same-machine-or-LAN choice, and no server is built in. A message is
  atomic: one bigger than the buffer is `MessageTooLong` and stays queued; `send` before the channel opens is
  `WouldBlock`; `state()` (`RtcState`) has a transient `Disconnected` beside `Closed`. It implements
  `DatagramSocket<SocketAddr>` as `WtConnection` does. <!-- test: net_rtc_smoke -->

### Paths (`std::path`) ✅

`import { std::path::join, std::path::parent, std::path::fileName, std::path::stem,
std::path::extension, std::path::isAbsolute, std::path::separator };` — six pure functions over `string`,
no I/O, and **no `Path` type**: two string-ish types is what GOALS #4 warns against, and Rust's `Path`
earns its keep through `OsString` encoding concerns kama does not have. The names are the ones every
modern successor API converged on (Rust, `pathlib`, C#), not the shell tools' `dirname`/`basename`.

```kama
import { std::path::join, std::path::parent, std::path::fileName, std::path::extension };
fn uint8 main() {
    Optional<string> dir  = parent(path: "/a/b/c.txt");     // Some("/a/b")
    Optional<string> name = fileName(path: "/a/b/c.txt");   // Some("c.txt")
    Optional<string> ext  = extension(path: "/a/b.tar.gz"); // Some("gz") — the LAST dot, WITHOUT the dot
    string full = join(path: "/srv", with: "www");          // "/srv/www"
    return 0;
}
```

**Five deliberate answers**, each a place a mainstream implementation surprises someone: <!-- test: path_basic -->
1. **`join` never discards the base.** Rust's and Python's `join` *replace* the whole path when the right
   side is absolute — the classic traversal footgun. `join(path: "/srv/root", with: "/etc/passwd")` is
   `/srv/root/etc/passwd` here. This is the one place kama disagrees with its comparator on purpose.
2. A dotfile has no extension: `extension(path: ".bashrc")` is `None`.
3. The extension excludes the dot (Rust/Go/Zig, not Node's `extname`).
4. Missing is `None`, never `""`: `parent(path: "file.txt")` is `None` (Rust says `Some("")`), and so is
   `fileName` of a root or of `.`/`..`.
5. There is **no `normalize`**: resolving `..` lexically is wrong across a symlink; the honest version
   needs the filesystem and belongs in `std::fs`.

Separators are `/` everywhere and `\` as well on Windows (both accepted on input; `join` writes `\`),
and `isAbsolute` knows the drive (`C:\`) and UNC forms. The variance is two `@compileFor` pairs, not a
runtime branch.

### Random (`std::random`) ✅

`import { std::random::Rng, std::random::range, std::random::shuffle, std::random::entropy };` — a
**seeded** generator first, OS entropy as the convenience, and neither one is a secret.

```kama
import { std::random::Rng, std::random::range, std::random::shuffle, std::collections::DynamicArray };
fn void demo(ref DynamicArray<int32> xs) {
    Rng g = Rng.fromSeed(seed: 42ui64);                       // the same stream on every platform, forever
    uint64 raw = g.next();                                  // xoshiro256**
    int32 die  = range(rng: g, lo: 1, hi: 7);               // a value in [1, 7), unbiased — T from the bounds
    isize pick = g.below(n: xs.length());                   // an index in [0, n)
    borrow xs.viewMut() as v { shuffle(items: v, rng: g); } // Fisher–Yates over any View, move-only safe
    Rng h = Rng.fromEntropy();                              // seeded by the OS — a different stream each run
}
```

**Seeded is primary**, because a deterministic stream is what most callers want: a game replays a match
from its seed, a spectator catches up by re-running it, a test pins its inputs. The generator is
xoshiro256** (Blackman & Vigna) seeded through splitmix64 — the mix `DefaultHasher` already finalizes
with — and the first outputs of two seeds are pinned against the reference C implementation, so a
change to the algorithm is a test failure rather than a silent replay break. <!-- test: random_seeded -->

**Not cryptographic.** An observer who sees a few outputs can recover the state and predict the rest.
`entropy(into: View<uint8>)` fills a buffer from the operating system's own generator (`getentropy`,
`CCRandomGenerateBytes` on macOS and iOS, `BCryptGenRandom`, `crypto.getRandomValues` under wasm) and is the
one draw here fit for a key, a nonce or a token; everything above that is a libsodium package's job, not
`std`'s. An entropy source that refuses is an environment fault, so it panics rather than returning a
`Result` (Go 1.24 drew the same line). <!-- test: random_shuffle_entropy -->

**`Rng` is a `resource`** — move-only, handed around as `ref Rng`. A copy would silently fork the stream
into two identical ones, the bug Rust's `&mut Rng`, Go's `*rand.Rand` and C#'s class all rule out the
same way. It is `Sendable`, so an isolate can own one.

**Two integer draws, two jobs.** `range(rng:, lo:, hi:)` is one generic spelling over every numeric
width — `int8`…`int64`, `uint8`…`uint64`, `isize`/`usize`, `float32`/`float64` — through the same
mechanism as `T.parse`: a contract (`Ranged`) and a constructor per width, which `range` reaches through its bound —
the free function stays because it infers its type from `lo`/`hi`, as std::math's `sqrt(x:)` does from `x`, where the
contract-first `Ranged::<int32>.between(rng: g, lo: 1, hi: 7)` names it. It is half-open, **unbiased** (rejection sampling, kept
because it is already unbiased; `std::num::mulHighU64` is Lemire's multiply-shift if the branch ever matters), and the signed span is computed in wrapping unsigned
arithmetic so `range(rng: g, lo: int64Min(), hi: int64Max())` draws without trapping. `T` comes from
the bounds: a typed one binds it and an unsuffixed literal follows (`range(rng: g, lo: 0, hi: xs.length())`
is an `isize` draw — generic inference defers an unsuffixed literal until its typed siblings have bound
`T`, and a method call on a typed local answers with its declared return type); two bare literals are
`int32`, `0.0`/`1.0` are `float64`. <!-- test: random_range, generic_infer_literal_defers, generic_infer_receiver_call -->
`g.below(n:)` stays beside it because an index and a value are different jobs.
An empty range (`hi <= lo`) panics rather than answering `lo`. <!-- test: random_range_empty -->
`nextFloat()` is a `float64` in [0, 1) from the top 53 bits, `chance(p:)` is `true` with probability `p`,
and a float `range` interpolates convexly so two finite bounds cannot overflow.

`shuffle` permutes through `View.swap`, so it works for a move-only element type, allocates nothing, and
covers a `DynamicArray`, a `FixedArray` or a sub-range alike — the `sort` shape. The platform seam is
`kama_random.h`; on a Windows target the driver links `-lbcrypt` beside `-lws2_32`.

### Digest (`std::digest`) ✅

`import { std::digest::sha256::Sha256, std::digest::sha256::sha256, std::digest::sha1::sha1 };` — three
submodules, `sha1`, `sha256` and `sha512`, each exporting a streaming hasher (`make()`, `update(ConstView<uint8>)`, <!-- test: digest_sha512 -->
`finish()`), a one-shot function of the same name as the module, its HMAC one-shot (`hmacSha1`, `hmacSha256`,
`hmacSha512`), and `DIGESTBYTES`/`BLOCKBYTES`. The digest is an `InlineArray<uint8>#(N)` — 20, 32 or 64 bytes on
the stack, no allocation anywhere, so all three are present in a `--no-heap` build.

`std::digest` itself holds what is written once over any of them. Each hasher implements the `BlockDigest`
contract (`update`, `finishInto(digest:)`, `digestBytes()`, `blockBytes()`), and over it: **`Hmac<H>`**, the <!-- test: digest_hmac -->
streaming HMAC (RFC 2104) — `Hmac.make(hash: Sha256.make(), key: k)`, `update`, `finishInto(tag:)` — keyed once,
so a copy MACs another message under the same key; and **`pbkdf2(hash:, password:, salt:, iterations:, into:)`** <!-- test: digest_pbkdf2 -->
(RFC 8018), which fills `into` with the derived key. Together they are SCRAM-SHA-256, PostgreSQL's default
authentication — `tests/digest_scram_rfc7677.kama` reproduces RFC 7677's client proof and server signature from <!-- test: digest_scram_rfc7677 -->
them. **`constantTimeEquals(a:, b:)`** checks a received tag (or a bearer token, a signed cookie) against the <!-- test: digest_constant_time -->
expected one in a time that does not depend on where they first differ. `==` stops at the first byte that differs, so
its time says how many leading bytes matched. Unequal lengths are false at once, since a length is not the secret, and
the comparison reads both inputs through `volatile` in C, so the compiler cannot turn it back into an early exit (Go's
`subtle.ConstantTimeCompare`, Python's `hmac.compare_digest`). A secret that is no longer needed is zeroed with
`std::memory::wipe` (*Wiping secrets*, below). MD5 is not here: it serves only deprecated protocols, and a package that
needs one carries it.

```kama
import { std::digest::sha256::sha256, std::digest::sha1::Sha1, std::encoding::base64::encode as b64Encode,
         std::collections::DynamicArray, std::collections::ConstView };
fn string demo(ConstView<uint8> v, ref DynamicArray<uint8> key, ref DynamicArray<uint8> guid) {
    InlineArray<uint8>#(32) d = sha256(bytes: v);          // one shot
    Sha1 h = Sha1.make();                                    // streaming: any number of updates, one finish
    h.update(bytes: key.view());
    h.update(bytes: guid.view());
    string accept = b64Encode(bytes: h.finish().view());     // RFC 6455's Sec-WebSocket-Accept
    return accept;
}
```

**Why a digest is in `std` when ciphers are not.** Ciphers, key exchange and signatures are a package,
`@kama/sodium`, because they carry the constant-time burden and that is libsodium's job. TLS is a package
too, and a different one — libsodium has no TLS: a C TLS stack behind a `ReliableStream` wrapper (the planned
`@kama/tls`, over Mbed TLS), or TLS terminated at a reverse proxy in front of a plain `TcpListener`. A digest
is what NON-cryptographic protocols need — the WebSocket handshake, git object ids, content addressing,
ETags, the registry's own `sha256-…` integrity strings — and every peer with a batteries stdlib (Go,
Zig, Python, .NET, Java, Node) ships one; only Rust leaves it to a crate, and the `sha1`/`sha2` crates
being among its most-downloaded is the argument against copying that. <!-- test: digest_sha1, digest_sha256, digest_websocket_accept -->

SHA-1 is **legacy** — not collision-resistant — and its header says so; it exists for the protocols that
still require it. Anything new is `sha256`. Both are pure kama, spell their loads and stores big-endian
by hand, and give the same bytes on every target; the fixtures pin the FIPS 180-4 vectors (including the
million-`a` message, streamed in odd-sized pieces), RFC 2202 and RFC 4231 for HMAC, RFC 6070 and RFC 7914 for
PBKDF2, and the RFC 6455 example. ⚠️ Comparing a received MAC with `==` leaks through timing how many leading bytes
matched; a verifier compares every byte before deciding.

### Wiping secrets (`std::memory::wipe`) ✅

`import { std::memory::wipe, std::memory::Wiping };` zeroes a key, a password or a token once it is no longer needed.
Zeroing with ordinary stores does not do that: a store to memory nobody reads again is dead, and the optimizer removes
it. At `-O2`, a stack key's zeroing loop was removed, and so was a `memset` just before `free`, on x86-64, aarch64 and
wasm32. **`wipe(bytes:)`** zeroes every byte of a `View<uint8>` with stores the optimizer keeps. It is a `memset` <!-- test: memory_wipe -->
followed by an empty `asm` statement that takes the pointer and clobbers memory, as BoringSSL's `OPENSSL_cleanse` and
libsodium's `sodium_memzero` do. A C compiler with no GNU asm gets a `volatile` byte loop instead, as Zig's
`secureZero` is. It allocates nothing, so `--no-heap` admits it. It takes bytes only, because wiping a value that
holds an owner would leave it pointing at nothing. No program can read a block after freeing it, so
`tools/check-wipe.sh` reads the compiled code to keep the stores in place.

**`Wiping<A: Allocator = GlobalAllocator>`** is an allocator that wipes each block before it gives it back to `A`, so
a container built on it leaves no secret behind. A secret's buffer is `DynamicArray<uint8, Wiping>`, and any other
container that takes an `A` gets the same promise. This is the shape of Botan's `secure_vector` and Crypto++'s
`SecBlock`.
- It wipes the whole block, which is the container's capacity and not only its length.
- It never asks `A` to resize. C's `realloc` may move a block and free the old one unwiped, so growth takes a new
  block from `A`, copies, and wipes the old one. A growing `Wiping` buffer therefore copies where `realloc` could
  have moved pages.
- `Wiping.over(allocator:)` wraps a caller's allocator, an arena's handle for instance.
- A `clear()` or a removal keeps the block and the bytes in it until the block is freed. Wipe them first when that
  matters.

```kama
import { std::memory::wipe, std::memory::Wiping, std::collections::DynamicArray, std::collections::ConstView };
fn void use(ConstView<uint8> key) { }
unsafe fn void demo() {
    DynamicArray<uint8, Wiping> key = DynamicArray.empty();     // over the default heap
    isize i = 0;
    while (i < 32) { key.add(item: cast<uint8>(i * 7)); i = i + 1; }   // each growth wipes the block it left
    use(key: key.view());
    wipe(bytes: key.viewMut());   // clear() keeps the block, so wipe the bytes first
    key.clear();
}                                 // the drop wipes the whole block
```

**What neither promises**, as Zig's `secureZero` and Rust's `zeroize` say of themselves:
- copies in registers, and stack spills the compiler made;
- copies the program made: a `string` built from the bytes, a `copy` of the buffer, a value passed by value;
- bytes already written to swap, a hibernation file or a core dump (`SecureHeap`, below, keeps them out);
- another process that can read this one's memory.

A `string` takes no allocator, so a secret read into one cannot be wiped. A program reads a secret into a `Wiping`
buffer instead.

### Secrets kept out of swap and core dumps (`std::memory::SecureHeap`) ✅

`import { std::memory::SecureHeap };` is an allocator whose blocks the operating system keeps in RAM and leaves out of
core dumps. A `Wiping` buffer is wiped when it is freed, but until then the OS may write its pages to swap or a
hibernation file, and a crash may write them into a core dump. A secret's buffer is `DynamicArray<uint8, SecureHeap>`. <!-- test: secure_heap_wipe, secure_heap_os -->

- **One pool for the whole process.** `SecureHeap` is a stateless handle, `Sendable` as `GlobalAllocator` is, and
  every isolate draws from one pool of locked pages under one lock: OpenSSL's secure heap has this shape. The pool
  maps a chunk at a time. A chunk is 16 KiB or a page, whichever is larger, with a guard page at each end, and a buddy
  allocator cuts it into blocks, so a 32-byte key takes a 32-byte block and no system call. A block larger than a
  chunk gets a locked mapping of its own. The first chunk is mapped on first use, so a program that holds no secret
  locks nothing. A chunk, once mapped, stays for the life of the process.
- **It wipes.** Every block is wiped before it goes back to the pool, and growth takes a new block, copies and wipes
  the old one, as `Wiping` does. `Wiping<SecureHeap>` would only wipe twice. A block is handed out zeroed.
- **A block it cannot lock is never handed out.** An operating system limits what a process may lock: by default
  176 KiB on Windows, 64 MiB on Linux, and 64 KiB for every Android app. Where a lock is refused, the pool raises the <!-- test: secure_heap_os -->
  limit once, as far as an unprivileged process may. On Windows it grows the working set's minimum and maximum, which
  is Microsoft's documented route. On POSIX it raises the soft `RLIMIT_MEMLOCK` to the hard one. Then it retries.
  Past that, `allocate` answers `None`, so a container's `add` panics and its `tryReserve(n:)` answers
  `Err(AllocError)`. libsodium and Botan carry on unlocked in silence instead, which is availability over secrecy. A
  program that prefers availability uses `Wiping` over the ordinary heap.
- **Kept out of dumps, per OS, at each chunk's creation.** An exclusion the OS refuses is a refused chunk.

  | target | locked by | kept out of core dumps by |
  |---|---|---|
  | Linux, Android | `mlock` | `MADV_DONTDUMP`, and `MADV_DONTFORK`: a child kama starts execs at once |
  | FreeBSD, OpenBSD | `mlock` | `MAP_NOCORE`, `MAP_CONCEAL` |
  | Windows | `VirtualLock` | `WerRegisterExcludedMemoryBlock`, one per chunk or larger block. Windows Error Reporting excludes 512 blocks a process, so once 512 are held a new chunk is refused <!-- test: secure_heap_os --> |
  | macOS, iOS | `mlock` | nothing: XNU has no such flag |
- **Under a sanitizer it locks nothing.** A build under a compiler-rt sanitizer (ASan, TSan, MSan) locks nothing where
  the pool locks with `mlock`: the sanitizer replaces `mlock` with a no-op that answers success. Its blocks are still
  kept out of dumps and wiped. Only test builds use a sanitizer.
- **Where it is refused.** A wasm build refuses `SecureHeap` by name: nothing in a wasm module can lock a page, and <!-- xfail: wasm_secure_heap -->
  the browser's or node's own memory is its host's to swap or dump. The Xbox target refuses it too, because its Win32 <!-- xfail: xbox_secure_heap -->
  partition has no `VirtualLock`. On bare metal nothing pages and nothing dumps, so `SecureHeap` is the ordinary heap,
  wiped, and a portable crypto package builds there unchanged.
- An `align` above the page size answers `None`. Linux's `memfd_secret` is not offered. It takes pages out of the
  kernel's own map, which is more than `SecureHeap` promises. Past its limit, though, it fails with a `SIGBUS` on the
  first touch, where an allocator needs an error it can answer with `None`. It also keeps the whole machine from
  hibernating while one exists.

```kama
import { std::memory::SecureHeap, std::collections::DynamicArray, std::collections::ConstView };
fn void use(ConstView<uint8> key) { }
unsafe fn bool demo() {
    DynamicArray<uint8, SecureHeap> key = DynamicArray.empty();
    // Ask for the whole key first: an OS that will lock no more answers here, and an `add` within it allocates nothing.
    match (key.tryReserve(n: 32)) { case Ok(value: _): { } case Err(error: _): { return false; } };
    isize i = 0;
    while (i < 32) { key.add(item: cast<uint8>(i * 7)); i = i + 1; }
    use(key: key.view());
    return true;
}   // the drop wipes the block and gives it back to the pool
```

**What it does not promise**, beside everything `Wiping` does not:
- suspend and hibernation, which write locked pages to disk (Linux's `mlock` page says so, and so does Windows);
- a virtual machine's snapshot or migration;
- a reader with the privilege to read the process: root, a debugger, the kernel;
- on Windows, a dump written by anything but Windows Error Reporting, such as Task Manager's or a debugger's;
- on macOS and iOS, a core dump.

### UUID (`std::uuid`) ✅

`import { std::uuid::Uuid, std::uuid::UuidError };` — RFC 9562 identifiers as a 16-byte **value**, made
two ways: `v7`, time-ordered and the default for a key, and `v4`, for an id that must not say when it was
made.

```kama
import { std::uuid::Uuid, std::uuid::UuidError, std::collections::Map };
type value Account { public int64 balance; }

fn uint8 main() {
    Uuid id  = Uuid.v7();                               // later ids compare greater
    Uuid tok = Uuid.v4();                               // 122 random bits, no timestamp
    string s = "${id}";                                 // "01932c07-a4b2-7c3e-8f1a-5b6c7d8e9f00"
    Result<Uuid, UuidError> r = Uuid.parse(text: s);    // either case in, strict 8-4-4-4-12
    InlineArray<uint8>#(16) raw = id.bytes();           // network order: a binary column, a wire field
    Optional<int64> ms = id.unixMillis();               // Some for a v7, None for anything else
    Map<Uuid, Account> byId = Map.empty();              // Hashable, Comparable, Sendable, serde-ready
    return 0;
}
```

**Why v7 is the default.** A v7 is a 48-bit Unix-millisecond prefix, 12 bits of sub-millisecond time and
62 random bits, so ids made later sort later and a B-tree or LSM index appends instead of splitting pages
at random. A v4 indexes like noise, and that is also its use: RFC 9562 §6.12 names the id whose creation
time must not leak. .NET 9, Python 3.14, Ruby 3.3 and PostgreSQL 18 all added v7 for the same reason;
Go, Rust and Zig leave UUIDs to a package, and the ubiquity of that package is the argument for `std`.
<!-- test: uuid_text, uuid_generate -->

**Six deliberate answers:**
1. **A type, not a `string` convention.** Two big-endian words, so `<` is exactly the RFC's byte order
   (not Java's signed-`long` order), `bytes()` is network order (not .NET's mixed-endian `ToByteArray`),
   and nothing allocates. <!-- test: uuid_text -->
2. **Text is canonical and parsing is strict.** `"${id}"` writes lowercase `8-4-4-4-12`; `Uuid.parse`
   reads either case and nothing else — braces, `urn:uuid:`, 32 bare digits and whitespace are
   `InvalidLength` or `InvalidCharacter(at:)`, the `hex` stance: the caller strips a wrapper. It is a
   `Result` because `Parseable` is a primitive-only contract. <!-- test: uuid_text -->
3. **Strictly increasing within an isolate** (RFC 9562 §6.2 Method 3). The 12 `rand_a` bits carry the
   clock's sub-millisecond fraction, and a tick that does not exceed the previous id's becomes previous + 1
   — under a coarse clock, inside one tick, and when the wall clock steps backward, where the embedded time
   runs ahead until the clock catches up (PostgreSQL 18's `uuidv7()` does the same). <!-- test: uuid_generate -->
4. **Per isolate, not process-wide.** The last tick is a module `static`. Ids from two isolates interleave
   to within a tick and never collide, since each carries 62 bits from the OS generator; a cross-thread
   order is not something a reader of the ids could observe.
5. **Every id draws from the OS generator** (`std::random::entropy`), because the random bits are only
   worth having unguessable (§6.9), and no pool keeps key-grade bytes in memory to save the syscall. An
   id is still a name, not a credential: a v7 dates itself, and anything that grants access by knowing an
   id wants a secret beside it.
6. **On the wire a `Uuid` is its canonical string, on every backend.** It is serialized to meet a
   database or an HTTP API, and text that is not a UUID fails the read as `DeErrorKind::Malformed` rather than
   decoding to some id. <!-- test: uuid_serde -->

### Encoding (`std::encoding`) ✅

`import { std::encoding::base64::encode, std::encoding::base64::decode, std::encoding::base64::encodeUrl,
std::encoding::base64::decodeUrl, std::encoding::hex::encode as hexEncode, std::encoding::hex::decode as
hexDecode };` — two submodules, `base64` and `hex`, each exporting `encode(ConstView<uint8>) -> string` and
`decode(string) -> Result<DynamicArray<uint8>, DecodeError>`. That is the shape Go (`encoding/base64` +
`encoding/hex`), Rust (`base64` + `hex`), Zig and Python all converged on; only C# prefixes
(`Convert.ToBase64String`). Both export the same two names, so a file that wants both renames at the
import — the same `as` any colliding pair uses.

```kama
import { std::encoding::base64::encode, std::encoding::base64::decode, std::encoding::base64::encodeUrl,
         std::encoding::base64::DecodeError, std::encoding::hex::encode as hexEncode,
         std::collections::DynamicArray, std::collections::ConstView };
fn void demo(ConstView<uint8> v) {
    string t = encode(bytes: v);                                    // "Zm9vYmFy" — RFC 4648 § 4, padded
    Result<DynamicArray<uint8>, DecodeError> b = decode(text: t);
    string u = encodeUrl(bytes: v);                                 // § 5 alphabet, UNPADDED — what a JWT carries
    string h = hexEncode(bytes: v);                                 // "666f6f626172", lowercase
}
```

**Five deliberate answers:** <!-- test: encoding_base64, encoding_hex -->
1. **Two named pairs, not flags.** `encode`/`decode` is the standard alphabet with `=` padding;
   `encodeUrl`/`decodeUrl` is the URL-safe alphabet without it. A call site reads which wire format it
   speaks. (The RFC's padded URL-safe form is `urlSafe` plus a stripped `=` tail; a third named pair would be a second spelling of two that exist.)
2. **Decoding is strict**, as in Rust and Go and unlike Python: a byte outside the alphabet is
   `InvalidCharacter(at:)` with its position; `=` is accepted only where padding belongs and is not a
   character of the URL alphabet at all (`InvalidPadding` / `InvalidCharacter`); a length the encoding
   cannot produce is `InvalidLength`; and the unused bits of the last character must be zero
   (`InvalidTrailingBits`), so exactly one text decodes to a given byte string.
3. **Whitespace is not skipped.** Line-wrapped MIME input is the caller's `replace`; a decoder that drops
   some bytes silently would have to decide which, and that decision is not its.
4. **Hex writes lowercase and reads either case.** An odd digit count is `InvalidLength`. This is byte
   *encoding*, not integer *formatting* — `${x}` and `parseRadix` cover the number.
5. **A decode fails, it does not come up absent** — `Result`, never `Optional`, the `parse` line.

Both directions allocate their result, so they are `@compileFor(!NOHEAP)` and absent from a `--no-heap`
build, as `sort` is. The byte substrate is `ConstView<uint8>` in and `DynamicArray<uint8>` out; a `string`'s
bytes reach `encode` through a `DynamicArray<uint8>` built by `foreach (uint8 b in s)`.

**Percent-encoding (`std::encoding::percent`)** is RFC 3986 §2.1, a byte as `%XX` so data can sit inside a URL <!-- test: encoding_percent -->
component: `encode(bytes:, set: PercentSet) -> string` and `decode(text:) -> Result<DynamicArray<uint8>, DecodeError>`,
the same pair.
- **One function, a set per component.** Which bytes stand as themselves depends on the component the text goes into,
  so `encode` takes RFC 3986's set for it: `PercentSet::PathSegment` (`/` encoded), `Query`, `Fragment`, `Userinfo`
  (`@` encoded), or `Component`, which leaves only the unreserved bytes and so is right anywhere, and is the set for
  data with delimiters of its own (`&` and `=` inside a query value). The sets are closed, where Rust's
  `percent-encoding` lets a caller build one; Go spells a function per component (`PathEscape`, `QueryEscape`).
- **Uppercase hex**, as §2.1 asks, read in either case.
- **Decoding is strict.** A `%` without two hex digits is `InvalidEscape(at:)`, where WHATWG, Python and Zig pass it
  through, and a byte no URL may hold (a space, `"`, `\`, a control, anything past 0x7F) is `InvalidCharacter(at:)`.
  `+` is a plus. The result is bytes, since a component may carry binary; text is `utf8::decode`.

**Forms (`std::encoding::form`)** are `application/x-www-form-urlencoded`, the WHATWG URL Standard's §5: what an HTML <!-- test: encoding_form -->
form posts and most query strings hold. `decode(text:) -> Result<DynamicArray<FormField>, DecodeError>` yields the
fields **in order, a repeated name kept** — WHATWG's own list of name-value tuples, where Go's `Values` is a map and
loses the order — and `encode(fields: ConstView<FormField>) -> string` writes them back. A `FormField` is
`FormField.make(name:, value:)`, read through `name()` and `value()`.
- **Decoding** splits on `&` alone, so `;` is data (Python split on it too, until CVE-2021-23336), skips an empty
  piece, splits a piece at its first `=` (none is an empty value), and reads `+` as a space. It is as strict as
  `percent::decode`, and checks UTF-8, since a name and a value are text: `InvalidUtf8(at:)` names the escape that
  starts the bad sequence. WHATWG's parser never fails; a browser never sends what this one refuses.
- **Encoding** leaves ASCII alphanumerics and `*-._`, writes a space as `+`, and every other byte as `%XX`.

### URLs (`std::url`) ✅

`import { std::url::Url, std::url::UrlHost, std::url::UrlParts, std::url::UrlError };` — a `Url` is **strict RFC
3986**: text the grammar does not allow is refused with the offending byte's offset, and nothing is ever repaired. <!-- test: url_parse -->
The WHATWG URL Standard, which browsers and Rust's `url` follow, repairs instead (it encodes a space, reads `\` as `/`,
lowercases the host), and two parsers that read one URL differently are an attack class (Orange Tsai, "A New Era of
SSRF", Black Hat 2017), so std has one grammar, the one HTTP uses (RFC 9110). Text a person typed becomes part of a URL
through `std::encoding::percent`; an internationalized host (IDNA) is a later, explicit conversion.

```kama
import { std::url::Url };
fn uint8 main() {
    Url page = match (Url.parse(text: "https://example.com/docs/a/b?q=caf%C3%A9#top")) {
        case Ok(value: u): give u;
        case Err(error: e): { return 1; }
    };
    Optional<string> query = page.query();                  // Some("q=caf%C3%A9"): as written
    Url link = match (Url.parseReference(text: "../c")) { case Ok(value: u): give u; case Err(error: e): { return 2; } };
    Url next = match (page.resolve(reference: link)) { case Ok(value: u): give u; case Err(error: e): { return 3; } };
    string shown = "${next}";                               // "https://example.com/docs/c"
    return 0;
}
```

**Eight answers:**
1. **The text as parsed, and an offset per component** (Boost.URL's and Rust `url`'s layout). `${u}` writes those
   bytes and nothing is re-serialized. A `Url` is a `Copyable` resource: `copy u` is explicit.
2. **Each component as written, absent apart from empty.** `scheme()`, `userinfo()`, `query()` and `fragment()` are <!-- test: url_parse -->
   `Optional<string>`, and `path()` is a `string`, always there and possibly empty: `http://h?` has an empty query,
   `http://h` none. `host()` is an `Optional<UrlHost>`: `Name(name)` as written, `Ip(ip)` for a dotted quad (`parseIp`'s
   strict one, so `127.1` is a name, as §3.2.2 says) or a bracketed IPv6 address, and `Future(text)` for IPvFuture;
   `mailto:a@b` has no host and `file:///p` the empty name. `port()` is an `Optional<uint16>`, `None` for an empty one
   (`http://h:/`), and a port above 65535 is `InvalidPort(at:)`. Nothing is decoded: `percent::decode` takes what an
   accessor returns, and a path is split on `/` before its segments are decoded, since decoding first turns `%2F` into a
   separator (§2.4).
3. **An absolute URL or a relative reference.** `Url.parse(text:)` wants a scheme (`MissingScheme`), as a transport or a <!-- test: url_resolve -->
   setting does; `Url.parseReference(text:)` also takes a relative reference: a `Location` header, an `href`, an HTTP
   request target such as `/a?b`. `page.resolve(reference:)` is §5.2, the strict reading (`http:g` stays `http:g`),
   and all 42 of §5.4's examples hold; a page with no scheme is `NotABase`. A result that would start its path with
   `//` and has no authority writes it behind `/.` (the WHATWG serializer's answer), so it keeps its shape.
4. **Comparison is never implicit.** `equals`, `compareTo` and `hash` read the text as written, §6.2.1's comparison. <!-- test: url_normalize -->
   `normalized()` is §6.2.2 entire: scheme and host to lowercase, escape hex to uppercase, an escaped unreserved
   octet decoded, and dot segments removed, except from a relative path reference, where they are its meaning. So
   equivalence is asked for: `a.normalized().equals(other: b.normalized())`. A scheme's own rules (§6.2.3: a default
   port, an empty path as `/`) are left to the code that knows the scheme.
5. **No IPv6 zone.** `http://[fe80::1%25en0]/` is `InvalidHost(at:)`, at the `%`: RFC 9844 (2025) withdrew RFC 6874's
   zone syntax, and the scope belongs to `SocketAddr.scopeId`.
6. **Building checks each part against its own component.** `Url.make(parts:)` takes a `UrlParts`: `UrlParts.empty()`, <!-- test: url_make -->
   then `scheme(text:)`, `userinfo(text:)`, `host(text:)`, `port(number:)`, `path(text:)`, `query(text:)` and
   `fragment(text:)`, each part as written and `Optional::None` to remove one. `url.parts()` goes the other way. A
   host of `a.com/@b.com` is refused at the `/`, where interpolating it into text parses as another URL; a userinfo <!-- test: url_make -->
   or a port with no host is `MissingHost`.
7. **`redacted()`** is the text with a password replaced by `xxxxx`, for a log line (Go's `Redacted`).
8. **On the wire, its text.** A `Url` serializes as a string, and text that is not one fails the read as `Malformed`.

Every refusal names its byte: a space, `\`, a byte past 0x7F, a bad escape, a second `@`, a colon in a relative
path's first segment, a port that is not digits.

### Command-line arguments + environment ✅

A program reads its own command-line arguments and environment through module **`core::env`**, imported by
name like any other module's symbols (`import { core::env::args, core::env::envOr };`). It is apart from `core`'s <!-- xfail: core_args_moved -->
console output because it is input from outside the program, so a module's `importsOnly` can admit printing and keep
these out (`core::args` names `core::env::args`). Like `core` it is embedded in the
compiler, so it **survives `--no-std`**. It is not a `std::` module because it cannot be one: arguments
enter through the compiler-synthesized `main` wrapper (which stashes `argc/argv` into a runtime global
before `kama_main` runs), so a `--no-std` user could not reimplement them. The user's `fn uint8 main()`
signature is unchanged.

```
import { core::env::args, core::env::Args, core::env::programInvocation, core::env::programName, core::env::programPath,
         core::env::env, core::env::envOr };

// arguments (argv[0] is excluded — see programPath())
foreach (string a in args()) { /* each user arg, in order */ }
int32 n     = args().count();              // number of user args
string first = match (args().get(at: 0)) { case Some(value: v): copy v; case None: ""; };

// program identity — three separate accessors, not part of args()
Optional<string> inv  = programInvocation();  // argv[0] verbatim, e.g. "./myapp" (exact launch string)
Optional<string> name = programName();        // basename of argv[0], e.g. "myapp" (usage text / dispatch)
Optional<string> path = programPath();        // OS-resolved absolute exe path (find files / re-exec)

// environment — a keyed lookup, not a list
Optional<string> home = env(name: "HOME");                 // None when unset
string term = envOr(name: "TERM", dflt: "dumb");           // value, or the fallback
```

- **`args() -> Args`** yields the user arguments **excluding** argv[0]. `Args` is a single value handle that
  both `foreach`-iterates (`implements Iterator<string>`) and supports random access (`count()` +
  `get(at:) -> Optional<string>`) — one handle covers both, because the floor cannot hand back a
  `std::collections` type (collections are collected *after* the prelude). Each yielded / returned string is a
  fresh **owned** copy (`give` it onward, or read it in place).
- **`programInvocation() -> Optional<string>`** is **argv[0] verbatim** — the exact string the program was
  launched with (`./myapp`, `/usr/bin/myapp`, or a bare `myapp`), unmodified. For logging fidelity or code
  ported from Go (`os.Args[0]`) / Rust (`args().next()`). `None` only where there is no argv[0] (firmware).
- **`programName() -> Optional<string>`** is the **basename of argv[0]** — the name the program was invoked
  as (`/usr/bin/app` → `app`), what usage/error messages print and what a busybox-style multi-call binary
  dispatches on. Kept separate from `args()` (it is not a user argument). Spoofable (it is whatever the
  caller put in argv[0]); `None` only where there is no argv[0] (bare-metal firmware).
- **`programPath() -> Optional<string>`** is the **OS-resolved absolute path** to the running executable —
  reliable for locating sibling files or re-exec'ing (queried from the OS via `/proc/self/exe` /
  `_NSGetExecutablePath` / `_get_pgmptr`, *not* argv[0]). `None` where there is no such notion or no portable
  query: **wasm** (a JS/browser host), **bare-metal firmware**, or an unsupported platform (a console port
  adds its own branch). The `Optional` return is what makes the MCU/wasm "not available" honest.
- **`env(name) -> Optional<string>`** is the primitive (a keyed lookup — the environment is exposed as a
  by-name query, not an enumerable list — the keyed lookup is the portable primitive; enumeration is `environ`-shaped and absent on bare metal); **`envOr(name, dflt) -> string`** is the common fallback wrapper.
- **Embedded (`--target embedded`).** There is no argv/environ on bare metal, so `kama_args_init` and the
  accessors are no-op **stubs** behind `#if KAMA_TARGET_EMBEDDED` (`args()` empty, `env()`/`programName()`
  `None`) — the surface still compiles, with **zero libc linkage** (`getenv` is a block-scope extern, elided).
- **`kama run -- <args>`** now delivers arguments end-to-end (the passthrough was inert before this landed), to a
  wasm build's page in a browser too, through its URL ([targets.md](targets.md#kama-run-in-a-browser)).

### Logging (`std::log`) ✅

Leveled, tagged diagnostics — the configurable logger, **a library over a small runtime seam, no new language
surface**. Module `core` gives `print`/`eprint` (raw console output) and the language gives `assert`/`panic` (fatal checks);
`std::log` is the tier above: filterable, taggable, redirectable output that **keeps running** (a `warn` is a
log level, never an abort). Import it — the module is the discovery unit; it is not scattered as floor globals.

```kama
import { std::log::logInfo, std::log::logWarn, std::log::logError, std::log::logDebug, std::log::logTrace, std::log::logEnabled, std::log::setLogSink, std::log::LogLevel };

@generate(Formattable, of) type value Mix { public int32 voices; public float32 gain; }
fn string dumpState() { return "voices=8 gain=0.5"; }

fn uint8 main() {
    string version = "1.2.0";
    Mix state = Mix.of(voices: 8, gain: 0.5f32);
    logInfo(tag: "boot", msg: "starting ${version}");   // tag may be "" (untagged)
    logWarn(tag: "net", msg: "returning");
    logDebug(tag: "audio", msg: "mix ${state}");        // state.format() runs ONLY if the record passes (v2)
    if (logEnabled(level: LogLevel::Debug, tag: "audio")) {   // logEnabled remains — for guarding a whole block
        string dump = dumpState();                      // a hole takes no call, so bind it first
        logDebug(tag: "audio", msg: "mix ${dump}");
    }
    return 0;
}
```

**Two axes, either suppresses a call.** `enum LogLevel { Error, Warn, Info, Debug, Trace }` (ordered — Error
most severe, Trace most verbose) is the **level**; a free-text string is the **tag**. A call at level `L`
prints when `L <= threshold(tag)`; the default threshold is **Info** (so Error/Warn/Info print, Debug/Trace are
suppressed until raised). Both are reconfigurable **at runtime on a shipped binary** — the QA/live-debug win
most compile-time loggers discard.

**Configuration (runtime).** One grammar, `warn,audio=debug,net=trace` — a leading bareword is the global
threshold, each `tag=level` overrides one tag (levels `error`/`warn`/`info`/`debug`/`trace`, plus `off`). Two
sources, `--log` **primary**, `KAMA_LOG` env **secondary**:

```sh
KAMA_LOG=debug ./app                 # env: global debug
./app --log warn,audio=debug         # flag: global warn, but the "audio" tag at debug
KAMA_LOG=info ./app --log=off         # the flag wins (overrides the env) → silence
```

The config source is the **process-global env**: every translation unit / isolate reads `KAMA_LOG` into its own
module-scoped static and gets a consistent answer (argv is a module-scoped static, so the `--log` flag is
bridged into `KAMA_LOG` once in `main` — see `kama_log_init_args`; only programs that `import std::log` emit
that call).

**Baked project default (`kama.json`).** A shipped binary has no `kama.json` beside it, so a project's default
filter is compiled in. The manifest gains a `log` section — a JSON object mirroring the same level vocabulary:

```json
{ "log": { "level": "warn", "tags": { "audio": "debug", "net": "trace" } } }
```

The compiler translates it to the canonical spec (`warn,audio=debug,net=trace`) and seeds it into `KAMA_LOG`
in `main` *only if the env is unset* — so the full precedence is **`--log` > `KAMA_LOG` env > baked `kama.json`
default > the built-in `info` floor**. Invalid level names are a manifest error at build time.

**Swappable sink.** The default sink writes `[LEVEL] tag: msg` to **stderr** (kept off stdout so a CLI's real
output stays clean), colored on a tty. Install your own — the filter runs upstream, so a sink only ever sees
*enabled* records:

```kama
import { std::log::setLogSink };
fn void mySink(int32 level, string tag, string msg) { /* route to a file / engine console / telemetry */ }
fn uint8 main() {
    setLogSink(s: mySink);   // set once at startup, before spawning isolates — like setPanicHandler
    return 0;
}
```

Modeled on `setPanicHandler` (a runtime-held slot), **not** a stored `Logger` object: a kama resource can't be
a module-static and an `UnsafePtr` to an interface isn't dispatchable, so the facade calls the extern
`kama_log_dispatch`, which invokes the C-held slot (or the built-in console default). On `--target embedded`
output routes through the same weak `kama_log_sink` as `print` (freestanding, no libc); config falls back to
the Info default (no argv/env on bare metal).

**Zero-cost when filtered (v2 lowering).** The compiler **recognizes** the five facade calls and lowers each to
a guard with the **message built inside** it — so a filtered-out record never assembles its (possibly
expensive) message:

```kama fragment
logDebug(tag: "audio", msg: "mix ${state}");   // state.format() runs ONLY if the record passes the filter
```

Two axes reach zero cost. **Level, compile-time:** under **`--release`** a `Debug`/`Trace` call is stripped
*physically* (like `debugAssert` — gone at any `-O`; `Error`/`Warn`/`Info` stay). **Level(above the floor) + tag,
runtime:** an inlined `kama_log_enabled(level, tag)` guard (the same filter, reading the process-global config)
wraps the message build. So `logEnabled` is no longer a manual necessity — it stays available, but the guard is
now automatic at every recognized call site. To make a whole subsystem *physically absent* regardless of runtime
config, gate its declarations with `@compileFor(FLAG)`. This is an **AST lowering, not a preprocessor** — typed,
hygienic, one grammar (the `"${x}"`/`assert`/`print` shape), exactly like Rust `log`/`tracing`.

### `unsafe fn` — raw pointer memory access

The **only** place kama can touch arbitrary memory through a raw pointer. Raw `UnsafePtr<T>` / `UnsafeConstPtr<T>` index/store is a
**compile error outside** an `unsafe fn` — so the entire dangerous surface is explicit and greppable, and
greppable *at the declaration* (`grep -rn 'unsafe fn'`) rather than buried in a body. Everything else
(collections, smart pointers, FFI structs/handles/out-params, `addr`) stays safe.

**`unsafe` marks the BODY, not the caller.** This is C#'s meaning of the word, not Rust's: it says *this
function does dangerous things inside*, so **calling an `unsafe fn` is unrestricted** and its visibility is
ordinary. `public unsafe fn` is the common shape, not a contradiction — the function's *signature* is the
safe boundary, so a caller needs no permission. There is no propagation and no caller obligation. (Rust's
`unsafe fn` means the opposite — *calling this is dangerous, the caller must uphold an invariant* — which is
what forces containment there. kama does not take that meaning.)

It is markable wherever a body exists: a method, a `ctor`, a destructor, an `operator`, and a free function.
It is **rejected where no body exists** — on a type, on a field, on an `abstract` method, and on a `contract` <!-- xfail: unsafe_on_type, unsafe_on_field, unsafe_on_contract_member -->
member — because there is nothing there to be unsafe. A contract member is a *conduit*: the implementation
whose signature names `UnsafePtr` must itself be an `unsafe fn`, and a caller cannot invoke the member
without holding an `UnsafePtr`. That is what keeps `A: Allocator` a perfectly safe **bound** while
`allocate`/`reallocate`/`deallocate` stay uninvocable outside an `unsafe fn`.

```kama
import { std::collections::FixedArray };

unsafe fn int32 sum(UnsafePtr<int32> p) {
    p[0] = 10;  p[1] = 32;       // raw store  (p[0] is *p)
    return p[0] + p[1];          // raw read
}
unsafe fn int32 answer() {       // no raw pointer in its signature, so a safe caller may call it
    InlineArray<int32>#(2) buf = [0; 2];
    return sum(p: addr(of: buf[0]));
}
fn int32 caller() {
    return answer();             // calling an unsafe fn needs no ceremony — the signature is the boundary
    // UnsafePtr<int32> p;       // ERROR here: "local `p` is a raw pointer, so it requires an `unsafe fn`"
}

unsafe fn void upload(const ref FixedArray<float32> verts) {
    UnsafeConstPtr<float32> data = verts.dataPtr();   // a `const fn` — Rust's as_ptr; `dataPtrMut()` is as_mut_ptr
    usize n = cast<usize>(verts.length()) * sizeof(float32);   // byte count: there is no `byteLen()` — one way, `length() * sizeof(T)`
    // ... pass (data, n) to a C upload fn
}
```

A pointer to a struct is read the same way, through its element: `p[0].x`. The pointer itself has no fields, so
`p.x` is refused with that spelling — there is no `->`, since `[0]` already is the one way to reach a pointee. <!-- xfail: raw_ptr_field_access -->
A method is reached the same way: `p[0].get()`, and `p.get()` is refused with that spelling. <!-- xfail: raw_ptr_method -->
`(*p)` and `p->x`, the C spellings, are refused with a note naming `p[0]`. <!-- xfail: raw_ptr_deref_star --> <!-- xfail: raw_ptr_arrow -->
And a pointer is never the value it points at: given where a value is wanted (a local, an assignment, an
argument, a `return`, with or without `give`/`copy`), it is refused, naming `p[0]` when that is the value asked for. <!-- xfail: unsafeptr_as_pointee -->
A **bare** pointer (`UnsafePtr`, C's `void*`, or a bare `UnsafeConstPtr`) names no element, so `q[0]` is refused on <!-- xfail: bare_ptr_element, bare_const_ptr_element -->
one, read or stored, and so is the offset `addr(of: q[1])`, which would step by bytes. The spelling is a typed pointer
first: `UnsafePtr<uint8> b = cast<UnsafePtr<uint8>>(q);`, or the element's own type. <!-- test: bare_ptr_typed_first -->

**The raw seam is a seam, not a second ownership system.** An element `p[i]` of a raw `UnsafePtr<T>` is
**untyped to ownership**: `p[i] = v` is a plain store (the old bytes are overwritten, no destructor runs),
and `nd[i] = od[i]` is a bitwise relocate — which is exactly what a collection's own buffer needs, and why
the emitter does not resolve a class for a raw element in a **store**. A **method call** on a raw element
(`p[0].m()`) is not a store: it borrows the element in place, so it resolves, through a local pointer as <!-- test: unsafe_ptr_elem_method -->
through a field one, a module `static` one, or one a call or a method returns (`pointerTo(p: p)[0].get()`), and a <!-- test: raw_ptr_element_receiver -->
bounded `T`'s method on a `T` element (`samples[0].abs()` under `T: Real<T>`) the same. Nor is a **member** of the <!-- test: raw_elem_pointee -->
element (`p[0].x`, `p[0].inner.x`), and one the pointee does not have is refused, a call's pointer too: <!-- xfail: raw_ptr_call_element_unknown_field -->
it names the pointee's field, spelled the way the pointee's type spells it — a `type extern value`'s fields
are the header's — and private to that type as it is anywhere else. <!-- xfail: raw_elem_private_field -->
Nor is a value bound to a **contract**: it borrows the element in place, as a method call does, so <!-- test: unsafeptr_contract_arg -->
`serializeJsonBuffer(v: p[0])` and `bump(b: p[0].inner)` hand over the pointee's own object. What stays
refused is a **`drop`** of the element: it takes the POINTER, not the element — `drop(ptr: p)` destroys `*p` and <!-- test: drop_raw_pointee -->
`drop(ptr: addr(of: p[i]))` destroys one element — so the thing being destroyed is named rather than
inferred from an untyped slot. To take the value out or
release it instead: **borrow it** through a `ref T` parameter (`fn f(ref T x)`, called as `f(x: ref p[0])`), or
**own it** — keep it in an `Owned<T>`, and `release()` it to a foreign API's userdata slot when it must
outlive a frame (see *Smart pointers*). A raw pointer is the foreign boundary, never general-purpose escape
(GOALS §3a/§3e). And `addr(of:)` takes the address of a **place**, never of a temporary: an element or
field whose root is a by-value call result (`addr(of: f.view()[0])`, a view minted by the call and dropped
at the end of the statement) is refused — bind the value to a local first — while a place-returning call at <!-- xfail: addr_of_temporary_element -->
the root (`addr(of: b.at(i: 0))`) is storage the callee still owns and is fine.

#### What requires an `unsafe fn` — the decision table

**One rule, and it keys on the TYPE, not the spelled token: an expression, declaration, or binding whose
type IS or CONTAINS `UnsafePtr<T>` or `UnsafeConstPtr<T>` may only occur inside an `unsafe fn`.** Plus one more: **calling an
`extern fn` requires one too.**

| construct | example | verdict |
|---|---|---|
| declare an `UnsafePtr` **field** | `UnsafePtr<T> data;` | **legal** — every container and every `type extern value` depends on it |
| module **static** of `UnsafePtr` type | `static hardware UnsafePtr<uint32> gpio;` | **legal** — the MCU path depends on it |
| **read or write** such a field or static | `this.data` | `unsafe fn` only <!-- xfail: static_raw_read_safe --> |
| a **local** of raw-pointer type | `UnsafePtr<T> p = …;` | `unsafe fn` only |
| a **signature** naming `UnsafePtr` | `fn UnsafePtr<T> dataPtr()` | legal **iff the function is `unsafe`** |
| a **contract MEMBER** naming it | `ctor adopt(UnsafePtr<T> raw)` | legal, **no marker** — bodiless; implementer and caller are each forced by their own types |
| bind one **without spelling it** | `match (a.allocate(…)) { case Some(value: p): … }` | `unsafe fn` only — the rule reads the **type** |
| a **call whose result** is raw | `kfree(p: make())` | `unsafe fn` only |
| `addr(of: x)` | `gpio = addr(of: led);` | `unsafe fn` only — it *produces* a raw pointer |
| `cast<UnsafePtr<T>>(…)` | `cast<UnsafePtr>(0x40021000)` | `unsafe fn` only; stays possible for MMIO |
| compare against `null` | `if (this.handle != null)` | `unsafe fn` only — it reads a raw-typed place |
| **declare** an `extern fn` | `extern fn int32 abs(int32)` | no marker — bodiless |
| **call** an `extern fn`, **scalar-only included** | `kama_close_socket(fd: fd)` | `unsafe fn` only |
| inline `asm(…)` | | `unsafe fn` only |

**The read-only raw pointer — `UnsafeConstPtr<T>`.** C's `const T*` (bare, `const void*`), lowered
east-const as `T const*` so that `UnsafeConstPtr<UnsafePtr<uint8>>` is `uint8_t* const*` — a pointer to a
const pointer, which is what it says. It obeys the containment rule above exactly as `UnsafePtr<T>` does,
reading through it is the same `unsafe` read, and it differs in three ways: a
**store** through it — `q[i] = x`, `q[i].f = x`, a `ref`/`out` borrow of `q[i]` — is rejected; <!-- xfail: const_ptr_store, const_ptr_store_field, const_ptr_ref_arg -->
a **non-`const fn` call** on `q[i]` is rejected as a call on a const receiver; and it <!-- xfail: const_ptr_call_nonconst -->
**does not convert to `UnsafePtr<T>`** — at a local's initializer, an assignment, an argument, a `return` — <!-- xfail: const_ptr_to_mut_local, const_ptr_to_mut_arg, const_addr -->
while `UnsafePtr<T>` → `UnsafeConstPtr<T>` is implicit, as in C, and `cast<UnsafePtr<T>>(q)` inside an
`unsafe fn` is the explicit launder. It is what a `const fn` may honestly hand out: `addr(of: …)` on a
const root yields one, and so do `dataPtr()` on every contiguous container and `string.cstr()` (the <!-- test: const_dataptr -->
writable halves are `dataPtrMut()` and `addr(of:)` on a mutable root), so a buffer held `const` reaches
a `const T*` C API with no cast and no mutable borrow — Rust's `*const T`, Swift's `UnsafePointer<T>`, the stdlib's own `get`/`getRef` split applied at
the FFI seam. A `const UnsafePtr<T>` *parameter* is unchanged: a const binding of a mutable pointer, <!-- test: unsafe_const_ptr -->
still lowered `const T*`, which is why it accepts either pointer.
| **call** an `unsafe fn` | | unrestricted |
| `unsafe` on **`main`** | `unsafe fn uint8 main()` | **rejected** — see below |

Two of these are worth their own sentence, because the obvious weaker version of each is wrong.

**The rule reads the type because a token rule leaks.** `match (a.allocate(bytes: n)) { case Some(value:
p): … }` binds an `UnsafePtr` and never spells the word — the payload's declared type is the template's
`T`. Before the type-keyed rule existed, that shape compiled into a double free with zero `unsafe` tokens
in the function.

**A generic is judged as written.** That `match` is the program's own code, so the type it binds is read with
the instance's arguments in. Inside the generic itself they are not: in `DynamicArray<T>`, `T` is never a raw
pointer, so `DynamicArray<UnsafePtr<int32>>` instantiates and its safe methods stay safe. The raw pointer is <!-- test: raw_ptr_container -->
the instantiator's: the local, the field read and the `match` binding that hold one need an `unsafe fn`, as
anywhere. What a generic spells for itself is checked all the same, by an instance over other arguments or,
when there is none, by the walk every uninstantiated generic gets. <!-- xfail: raw_generic_spelled -->

**`extern` has no scalar exemption.** `extern fn int32 kama_close_socket(isize fd)` names no pointer and is
a double-close primitive by effect; roughly half the stdlib's extern declarations are pointer-free. Danger at
this boundary is a property of the callee's *effect*, which kama cannot see, not of its signature, which it
can — so a type-based carve-out would look like a rule and behave like a hole.

**`main` returns the process's exit status, in the platform's own type.** `fn uint8 main()` is the one portable signature — the one byte Linux and macOS keep — and on the Win32 family (Windows and the Xbox) `fn uint32 main()` is accepted too, for the 32 bits it keeps; a program that wants them writes it as a `@compileFor(WIN32)` twin. <!-- test: main_status_twins -->
Any other return type is refused, and `fn int32 main()` names the fix: an `int32` status was truncated by the OS at exit with no word, so `return 256;` exited 0. <!-- xfail: main_int32, main_void -->
`fn uint32 main()` is refused off the Win32 family, where the status keeps one byte. <!-- xfail: main_uint32_off_windows -->
A literal status that does not fit is refused where it is written. <!-- xfail: main_status_literal_oob -->
A computed one narrows explicitly: `cast<uint8>(n)` traps in every build when `n` does not fit, and `truncate<uint8>(n)` keeps its low bits on purpose. <!-- test: trap/main_status_cast -->
Rust (`ExitCode` from a `u8`) and Zig (`fn main() u8`) put the range in the type the same way; every other language
inherits C's `int` and the truncation. `std::process`'s `ExitStatus` is the parent's side of the same rule.

`std::app::quit` ends the program early with a status in the same terms. `quit(code:)` takes the portable `uint8` on <!-- test: app_quit_status -->
every target, so a computed status builds everywhere, and Windows' 32 bits have their own name, `quitWindows(code:)`,
which exists only on the Win32 family, as `fn uint32 main()` does. A launcher forwarding its child's NTSTATUS imports it in a
file gated `file @compileFor(WIN32);`, beside a `!WIN32` twin, as `Command` is imported where a target cannot
start a process. Rust has the same pair, an `ExitCode` from a `u8` and a Windows-only `from_raw(u32)`. <!-- xfail: quit_windows_off_windows -->
259 is Windows' `STILL_ACTIVE`, which a parent polling `GetExitCodeProcess` cannot tell from a running process; it is
documented, not refused, since a parent that has seen the process end reads it as any other status.

**`main` may not be `unsafe`.** It encloses the whole program, so the marker would put every line in <!-- xfail: unsafe_main -->
the trusted region and stop marking anything — the same shape as an `extern fn` call that needed no
marker at all. Since calling an `unsafe fn` from safe code is unrestricted (above), the fix is always
available and always better: move the raw work into a helper `unsafe fn` and call it from `main`, so
the marker names the region that actually needs it.

**Definite assignment inside an `unsafe fn`: locals relax, `out` parameters do not.** The split is
load-bearing. Relaxation exists because a raw store is invisible to the definite-assignment walker, so an
unsafe body's own initialization dance would otherwise read as a use-before-assign. Filling an `out`, by
contrast, is a contract with the *caller* — and since safe code may call an `unsafe fn` freely, relaxing it
would hand every caller a hole full of uninitialized stack. A raw fill still counts: `addr(of: dst)` marks
its target assigned, which is how a type-erased C call satisfies the rule.

`a.dataPtr()` bridges a collection's buffer to C (safe to call; the returned `UnsafePtr` is valid only
while the collection is alive + unmodified, and dereferencing it requires an `unsafe fn`). An unlowered construct
(including a safety-gate violation) is a **hard build error** — kama never emits incomplete C and claims
success.

Moving an **owned** value into a raw slot uses `give`: `buf[i] = give w;` (inside an `unsafe fn`) stores the bytes and
**consumes** `w` (its scope-drop is skipped — a use-after-move is a compile error), the one marker that <!-- xfail: use_after_move -->
carries ownership across into unsafe manual storage. An *unmarked* `slot[i] = x` is a plain bitwise store
(the untracked raw-relocate a container uses internally, e.g. moving elements between buffers). Getting a
value back *out* is manual (bitwise-copy into a local, take responsibility) — there is no `give`-out of a
raw slot; a safe `Slot<T>`/`MaybeUninit` wrapper for both directions is a tracked design spike.

That move-out direction has one name: **`std::ptr::relocate(from:, at:, into:)`**, which bitwise-moves
`from[at]` into an `out` parameter. `std::ptr` is the raw-pointer module, kept apart from `std::memory`
(the *owning* handles `Owned`/`Shared`/`Weak`) and imported explicitly. The source is left **stale** — the
bytes are still there — so the caller must vacate it (tombstone the entry, decrement the length) or the
value is dropped twice. Every container's move-out goes through it, which is what keeps `addr(of: …)` on a
[`slot`](#uninitialized-storage--slot-) out of the call site.

The module's other member is the honest reading of a C pointer that may be null: **`std::ptr::nonNull(p:)`** <!-- test: ptr_nonnull -->
returns `Optional<UnsafePtr>` — `Some(p)` or `None`, decided once at the FFI seam, so the fact reaches a
`match` instead of a `== null` test someone can forget. An `extern fn` cannot return an `Optional` (its
prototype comes from the C header), so this is how the stdlib reads every extern that genuinely returns null
(`kama_diropen`, `kama_poller_create`, the process argv/envp builders); `readDir` on <!-- test: fs_readdir_missing -->
a missing directory is the `Err` that path produces. It is the inverse of the prelude's `unwrapPtr`/`ptrOrNull`.

### Inline assembly — `asm("...")` ✅

Some operations have **no C-level equivalent**: `wfi`/`wfe` (idle-sleep), `cpsid i`/`cpsie i`
(interrupt-masked critical sections), `dsb`/`dmb`/`isb` (memory barriers), cycle-exact delays. `asm(...)`
emits them directly.

```kama
unsafe fn void idle() {
    asm("wfi");                        // -> __asm__ __volatile__("wfi" : : : "memory");
    asm("cpsid i\n\tdsb");             // multiple instructions in one \n-separated string
}
```

- **A statement** taking exactly **one string literal** (no interpolation — the text must be literal).
- **Requires an `unsafe fn`.** Inline asm is the ultimate raw operation, so it lives in the same explicit,
  greppable seam as raw-pointer access. `asm(...)` outside one is a hard build error
  (*"inline `asm(...)` must be inside an `unsafe fn`"*).
- **Always volatile + a memory clobber.** Every `asm(...)` lowers to `__asm__ __volatile__("…" : : :
  "memory")` — never optimized away or reordered, and **also a full compiler memory barrier**, so
  `cpsid i`/`dsb`/`dmb` are correct by default (without the clobber the compiler could hoist memory ops
  across them — a silent footgun). A `nop` delay with a memory clobber is harmless. There is no
  non-volatile / no-clobber form (one way, safe default).
- **Portability is yours.** The text is target-specific; like FFI, `asm(...)` breaks "runs anywhere C
  runs." It is allowed anywhere inside an `unsafe fn` (not gated to `--target embedded`).
- Curated named helpers (`wfi()`, `disable_interrupts()`, `barrier()`) are an ordinary **library** built
  on this primitive — the unsafe-core / safe-API-as-library model. Extended asm with operand constraints
  and `@naked` functions are [KR-83](ROADMAP.md).

### Conditional compilation — `@compileFor(FLAG)` ✅

Tag a whole **declaration**; the compiler keeps or drops it for the active build. There is **no
in-body branching** — no `static if`, no `#ifdef`/`comptime-if` soup. Build-mode (`DEBUG`/`RELEASE`)
and platform (`OS_WINDOWS`/`ARCH_WASM32`/…) are the **same primitive**: a decl-level keep/drop gate.

```kama fragment
@compileFor(DEBUG)   fn void traceState(int32 s) { ... }   // gone entirely in a release build
@compileFor(!RELEASE) static int32 assertsRun;             // present in any non-release build
@compileFor(OS_WINDOWS, TELEMETRY) fn void ping() { ... }  // comma = AND (both flags active)
```

⚠️ **A platform flag is DERIVED FROM THE TRIPLE, and a built-in target NAME is not a flag.** The
derived set is `ARCH_<arch>`, `OS_<os>`, `ABI_<abi>`, the synthesized `HOSTED`, `SIMD128`, `CHILD_PROCESSES`,
`FILE_WATCH`, `LOCKED_MEMORY`, `CPU_TIME`, `DARWIN` (the Apple family: macOS and iOS, as LLVM's `isOSDarwin()` names it) and `WIN32` (the Win32
family: desktop Windows on either ABI, and the Xbox, as C's `_WIN32` names it; `OS_WINDOWS` stays desktop's), the pointer width
`PTR16`/`PTR32`/`PTR64` and the byte order `LITTLE_ENDIAN`/`BIG_ENDIAN`, plus the
name of a target the *project* declared. So `NATIVE`, `WASM`, `EMBEDDED` and `WINDOWS` are **not gates
— they are undeclared flags**, and this is deliberate: `EMBEDDED` is a
shortcut for a triple family, so gating on it would gate on how the build was *spelled* and would
silently stop applying the moment a real board triple (`xtensa-none-elf`) was used instead.
`OS_NONE` is the fact, and it holds for both. ⚠️ **Getting this wrong fails silently in a loose
build**, which reads no manifest and treats an undeclared flag as simply inactive — so the
declaration is dropped and the only symptom is a missing symbol somewhere else, or nothing at all if
both sides were gated. A manifest build rejects the name outright. These four spellings were in this
document's own examples until 2026-09-01, and a program built on kama nearly shipped them off
these pages; `tools/check-compilefor.sh` now greps the docs for them, because the half of that guard
which proves the *compiler* rejects such a name is exactly what made the docs drifting invisible.

⚠️ **A triple component must be one some target kama KNOWS can produce** — the built-in catalog, a
target the manifest declares under `select.TARGET`, or this build's own `--target` triple. Anything
else is an error naming the nearest known spelling: `@compileFor(OS_WINODWS)` is refused with *"did <!-- xfail: compilefor_component_typo -->
you mean `OS_WINDOWS`?"*. It holds **in every mode** — a loose file as much as a manifest build, <!-- xfail: file_gate_component_typo -->
because `OS_`/`ARCH_`/`ABI_` are reserved namespaces and therefore kama's names to validate rather
than a project's to declare — and **wherever the name appears**, negated included: `!OS_WINODWS` is <!-- xfail: compilefor_negated_component_typo -->
satisfied by every target there is and is the same typo, silently *keeping* the declaration
everywhere instead of dropping it. Until 2026-09-18 the prefix was a free pass: any spelling
validated, and the gate quietly deleted the declaration from every build, while `@compileFor(WINODWS)`
one level down was refused — one rule holding in one position and not its sibling.

- **Where** — any top-level decl: `fn`, `type`, `enum`, module `static`, and the three **bodyless** forms <!-- test: compilefor_extern -->
  — `extern "<header.h>";`, `extern fn` and `fnptr`. Gating the extern pair is what lets two platform
  backends each own their own C header: a gated-out `extern "<h>";` emits **no `#include`** and
  contributes no driver link hint (`-lm`, `--js-library`), so an emscripten build never reaches for
  `<CoreAudio/CoreAudio.h>`. A bodyless form accepts `@compileFor` and **nothing else** — `@noheap` <!-- xfail: attr_on_extern -->
  gates allocation *in a body* and `@interrupt`/`@section` attach to *emitted code*, and a declaration
  with no body has neither.
  ⚠️ **A class member is NOT a gate site, and saying so is a hard error** — not a silent no-op. The <!-- xfail: compilefor_on_method -->
  prune pass walks top-level declarations only, so a member's `@compileFor` would never be evaluated
  and never stripped: the conditional would fail *open* on every build. Gate the whole `type` (which
  drops every member with it), or split the member into two types. (Per-member and per-`implements`
  gating is a later stage.)
- **Logic** — flag-set membership, a leading `!` (negation), and comma = AND. **A gate is one conjunction, by
  ruling** (KR-281 decision 2): no `||`, `&&` or parentheses, since this is *tagging*, not an expression language.
  `@compileFor(OS_MACOS || OS_IOS)` is refused where it is written, naming what answers each need: a family flag <!-- xfail: compilefor_oror -->
  (`DARWIN`), `!` for every target but one, or a flag the manifest declares and the targets that need it set. One
  gate is then one search, and a platform's twin declarations sit side by side. The case that decides it is the arm
  for "the rest": with `||` the Apple arm would be `OS_MACOS || OS_IOS`, and every rest arm would have to list
  `!OS_IOS` too, and again for each Apple OS to come, where one missed still compiles and sends the new OS down the
  wrong arm. With a name, the rest arm is `!DARWIN` once. Rust has `any()` and still replaced its standard library's
  five-OS lists with `target_vendor = "apple"`, and D's `version(…)` has refused `||` for two decades. So a family of
  targets is a flag the target derives (`DARWIN`, `PTR64`), a family of a project's options is a flag the others
  `implies` (below), and code two gated arms share is an ungated declaration both call. Adding `||` later would break
  no program, so the verdict can be reopened by the program a name could not express.
- **Drop is literal** — a gated-out decl's symbol never exists; **no `#ifdef` reaches the emitted C**,
  the Kama compiler does the selection. A reference from kept code to a dropped decl is a normal
  unresolved-symbol error — gate both sides, or provide a same-named fallback for the complementary flag.
- **Platform via the contract seam** — a platform-agnostic `contract` + per-target `@compileFor`-gated
  `type` impls; exactly one survives per build. This is the tag-type abstraction boundary — one
  mechanism, not a second platform system.

```kama fragment
type contract Clock for value { fn int32 tick(); }
@compileFor(!ARCH_WASM32) type value NativeClock implements Clock { ... }   // native build keeps this
@compileFor(ARCH_WASM32)  type value WasmClock   implements Clock { ... }   // wasm build keeps this
```

A flag and its negation, rather than two positive names, because that is what makes the pair both
**exhaustive and mutually exclusive** — exactly one impl survives on every target, including ones
nobody has built yet. (`HOSTED` would not serve here: emscripten has a libc, so it is hosted too.)
The working fixture is [`tests/compilefor_platform.kama`](../tests/compilefor_platform.kama). <!-- test: compilefor_platform -->

#### The file gate — `file @compileFor(FLAG);` ✅

The same primitive applied to a whole **compilation unit**, written as its **first line**: <!-- test: file_gate -->

```kama
file @compileFor(!ARCH_WASM32);     // this file is not part of a wasm build at all

import { std::fs::exists };
fn int32 platformValue() { return 1; }
```

It exists because a package build compiles **every `.kama` under its `source` root**, whatever the import
graph — which is what lets the manifest alone prove there is no unreachable module, and what left a
native-only file with no way to sit in a project that also builds for wasm. Gating declarations was not
enough: the file still had to *analyze* on every target, so an `extern` over a platform header or a type
built on one sank a build that was never going to run the code.

- **Excluded, not deactivated** — a gated-out file is never admitted to the compilation. Its declarations,
  its `export` list, its `import`s and its contribution to its module do not exist for that build. It is
  still **parsed** (that is how the gate is read), so a *syntax* error in it is an error on every <!-- xfail: file_gate_still_parsed -->
  target — deliberately, so gating a file does not quietly stop checking it.
- **First line only**, ahead of `import { … };`. The gate decides whether the file is in the build at all, <!-- xfail: file_gate_after_import -->
  so nothing may precede it.
- **`@compileFor` and nothing else** — `file @noheap;` is a hard error, not a silent no-op, for the reason <!-- xfail: file_gate_bad_attribute -->
  a bodyless `extern` gives: `@noheap` gates allocation in a *body* and `@interrupt`/`@section` attach to
  *emitted code*, and a file is neither.
- **A file the CLI names is a direct request** — if its own gate excludes it, that is an error rather than <!-- xfail: file_gate_operand -->
  a build that quietly produces nothing. A file the build *collected* (a manifest's source root, the
  language server's workspace) is skipped silently; selecting files is what collection is for.
- **Both sides, as always.** Gate a file and its complement (`FLAG` / `!FLAG`) so exactly one is admitted
  on every target. Importing a module whose files are *all* gated out is an error that says so, <!-- xfail: file_gate_module_all_gated -->
  rather than an unresolved name later in the file that did the importing.

`file` is a **contextual** keyword: one only in this position, an ordinary name everywhere else.
[`tests/file_gate.d/`](../tests/file_gate.d/) is the working example — two implementations of one
function, one gated per platform, returning the same value on the native and wasm legs.

#### `kama check` covers every gate ✅

A gate is a *keep/drop*, so the code it drops is never analyzed — which means code for a target, a build
type or a flag you do not build every day rots in silence, and the first report comes from whoever does
build it. So **`kama check` owes every gate in your own files one analysis in which that gate is active**:

```sh
$ kama check kama.json
src/impl_wasm.kama:11:0: error: unknown type `Zork` in a parameter — …  [--target WASM]
kama: kama.json FAILED (2 configurations, 1 error)
```

It analyzes the configuration it was given, then adds configurations until each `@compileFor` and each
file gate has been active in one, and **tags** a diagnostic from any other configuration with the flags
that reproduce it. No cross toolchain is involved: this is kama's own analysis, and a `--target WASM`
check on a Mac needs no emscripten. The obligation is over the *gates the program contains*, not over the
configurations it admits — the latter is a product (TARGET × BUILD_TYPE × OUTPUT × every group × the
powerset of `flags`) and cannot be enumerated, while a gate is, by ruling, one conjunction of possibly-negated
names, which one configuration activates, so a covering set is a handful and is what "this code is checked
somewhere" means. (A gate with `||` would still be coverable, one configuration per alternative: the ruling, not
the cover, is why there is none.)

- **Any explicit configuration flag means exactly that configuration** — `--target`, `--select`,
  `--define`, `--undefine`, `--release`/`--debug`, `--no-heap`, `--shared`. That is both the fast inner
  loop and the way a tag is reproduced: the tag *is* the command.
- **The cover does not follow the host.** `kama check` reaches every target in kama's catalog on every <!-- test: compilefor_declared_target -->
  machine — both architectures, not just the one that asked — and tries them in one written order:
  declared targets, then `LINUX`, `MACOS`, `WINDOWS`, `WASM`, `EMBEDDED`, then the catalog's arch-pinned <!-- test: compilefor_negated_os_cover -->
  triples. So a gate is judged under a hosted target whenever one activates it, and as bare metal only when
  none does (`OS_NONE`, `!HOSTED`): `!OS_MACOS` checked on a Mac is judged as Linux. The default analysis
  is still the host's own, so *which* gates need a cover differs per host (`!OS_WINDOWS` is active by
  default on a Mac). *Building* follows the host and its toolchain. Until `0.9.759` the built-in names were
  tried alphabetically, `EMBEDDED` first, so `!OS_WINDOWS` checked on Windows was judged as bare metal and
  refused a `spawn fiber` that macOS and Linux passed. Until 2026-09-18 a built-in target name resolved its arch to the host's, so a type
  error behind `@compileFor(ARCH_AARCH64)` was found on an arm Mac and reported OK on an x86_64 box, and
  `ARCH_X86_64` the other way round: half of the commonest arch pair in systems code went unchecked on
  every machine, and a different half per machine.
- **A gate no known target can activate is an error**, and the error says what to do about it: <!-- xfail: compilefor_unknown_platform -->
  *"no target kama knows has `ARCH_RISCV64` — declare one under `select.TARGET` in kama.json to write
  code for it"*. Declaring the target is what building for that platform needs anyway, and it brings the
  code into the cover. ⚠️ SPEC said the opposite until 2026-09-18 — that such a gate is stub code for a
  platform you do not support yet, compiling for nobody and breaking nobody. The allowance is **lifted**:
  a rule that cannot tell that case from a misspelling (`ARCH_AARCH46`) buys silence in both, and it left
  a category of code that compiles for nobody and is analysed by nobody. There is no longer one.
- **A gate that can *never* be active is an error** — `@compileFor(DEBUG, RELEASE)` names two values of <!-- xfail: compilefor_impossible -->
  one single-select group, `@compileFor(X, !X)` contradicts itself, and `@compileFor(OS_LINUX, OS_WINDOWS)`
  names two values of one triple component; no configuration compiles what any of them gates. The refusal
  is in the prune pass itself, where every gate passes, so **every verb** says it — `kama build` and the
  language server included. A **file** gate that can never be active is refused the same way. <!-- xfail: file_gate_impossible -->
- **Only your own files owe the cover.** A dependency's gates are that package's obligation, checked by
  its own CI.
- **`kama build` is unchanged** — one artifact, one configuration, judged fully. `check` is the verb whose
  job is judgment, so the cover is its. The one exception is an Android app named for several `--target`s, its ABIs: one package,
  built as one configuration per ABI, each judged fully ([targets.md](targets.md#android-apps)).

**Your editor does the same for one file**: a source the editor's configuration gates out is analyzed under
a configuration that admits it, with its diagnostics tagged the same way — see
[editors.md](editors.md#build-configuration--the-same-file-in-every-editor).

The guard for the cover itself is [`tools/check-compilefor-cover.sh`](../tools/check-compilefor-cover.sh):
every axis, both tags, and the corpus swept; the editor half is section J of `tools/check-lsp.sh`.

**Flags** are reproducible — from the explicit build invocation, never ambient environment. They come
from two places: **single-select groups** (pick one value; its name becomes a flag) and the
**multi-select `flags` bag** (any number on at once).

- **`TARGET`** — the platform this runs on, selected with `--target`. Its value is a
  `<arch>-<os>-<abi>` **triple**, and each component becomes a flag: `ARCH_AARCH64`, `OS_LINUX`,
  `ABI_GNU`, plus `HOSTED` for any `os != none`. Built-ins: `HOST` (the default — this machine),
  `MACOS`, `WINDOWS`, `LINUX`, `WASM`, `EMBEDDED`. A project adds its own; anything containing `-` is
  taken as a bare triple, so `--target aarch64-linux-gnu` needs no config at all. A build names one, except an
  Android app, whose several `--target`s are its ABIs; two anywhere else are refused.
- **`BUILD_TYPE`** — `DEBUG` (default) / `RELEASE`, selected with `--release`/`--debug`.
- **`OUTPUT`** — `EXE` (default) / `SHARED` / `STATIC` / `OBJECT` / `AAB` (an Android app's App Bundle, for Google Play;
  [targets.md](targets.md#android-apps)).
- **User flags** — repeatable `--define NAME` / `--undefine NAME`, declared in `kama.json`.

Gate on the **derived** flag rather than a target name: `@compileFor(OS_NONE)` holds for `EMBEDDED`
*and* for a real board triple like `xtensa-none-elf`, whereas a built-in name describes only how the
build was spelled — which is why built-in target names are not flags at all.

**A derived fact is set only by what derives it.** `OS_LINUX` and `PTR64` come from the target, `RELEASE` from `--release`,
`NOHEAP` from `no-heap`, `CC_CLANG` from the C compiler (testable by a build-flag entry alone, [targets.md](targets.md)),
and nothing else can switch one on or off: `--define OS_LINUX` and `--undefine` of one are
refused, and so are a `select` value named for one, a value that `inherits` one, and a target named for one <!-- xfail: select_value_derived_name, select_inherits_derived, target_named_derived -->
(each would hold the fact in every build that chose it, so a Windows build would compile, and run, Linux's code,
which is what they did until `0.9.1083`). `BUILD_TYPE`'s own `DEBUG` and `RELEASE` are the exception a project
writes on purpose: it extends them, and a value of that group inherits them (`"FAST": { "inherits": "RELEASE" }`).
rustc refuses `--cfg target_os` for the same reason.

**`kama.json`** (a *user-project* file, named as the build's **operand** — `kama build kama.json`)
declares the valid user-flag universe and any extra groups, and turns on **strict validation** — an
undeclared `@compileFor`/`--define` name is then rejected (typo protection). A build that names `.kama`
files instead is a *loose* build: it reads no manifest at all, so it is permissive (an undeclared flag is
simply inactive) and bare single-file builds need no config. There is no auto-discovery and no
`--config` flag — the operand says which of the two you meant, which is the rule everywhere in the CLI.

```json
{ "name": "myapp", "version": "0.1.0",
  "select": {
    "TARGET":     { "RPI":  { "triple": "aarch64-linux-gnu", "cc": "aarch64-linux-gnu-gcc" } },
    "BUILD_TYPE": { "FAST": { "inherits": "RELEASE" } },
    "CONSOLE":    { "XBOX": { "default": true }, "PS5": {} }
  },
  "flags": { "TELEMETRY": { "default": true }, "PROFILING": {} } }
```

A **single-select group** takes exactly one value — `--select CONSOLE=PS5 --select CONSOLE=XBOX` is an
error — and `inherits` pulls the base in with it, so `FAST` activates `RELEASE` and gets its
optimization/stripping behavior without redeclaring it. A value may also carry **build flags** — `cflags`, `ldflags`,
`cxxflags`, `objcflags`, the names a target entry takes — added after the project's and the target's, base
first along `inherits`, to every translation unit (a dependency's included). That is where a sanitizer
build lives: `"ASAN": { "inherits": "DEBUG", "cflags": ["-fsanitize=address"], "ldflags":
["-fsanitize=address"] }` is a build type of any target, `--select BUILD_TYPE=ASAN`, beside `--target`. It may also
name an **`assets`** directory its builds ship beside the root's (KR-432, *Application loop*). `kama.local.json` overrides defaults per
machine. Precedence: CLI > `kama.local.json` > `kama.json` > the built-in default. The practical
toolchain setup is in [targets.md](targets.md).

**A flag may turn others on.** `"GZIP": { "implies": ["DEFLATE", "CRC32"] }` puts `DEFLATE` and `CRC32` in every <!-- test: flag_implies -->
build that has `GZIP`, transitively and before any gate is judged, so the code several options share is gated once
(`@compileFor(DEFLATE)`) rather than on each option that needs it: Cargo's `gzip = ["deflate"]`. It is how a family of
a project's options gets the one name that `||` would otherwise spell. An implied name is another entry of the same
manifest's `flags`: an unknown name, a `select` value (which one `--select` chooses) and a fact kama derives are each <!-- xfail: flag_implies_unknown, flag_implies_select_value, flag_implies_derived -->
refused, and so is a cycle, since flags that turn each other on are always on together, which is one flag. Turning <!-- xfail: flag_implies_cycle -->
`DEFLATE` off by hand while `GZIP` is on (`--undefine DEFLATE`) stops the build, naming `GZIP`: turn both off, which
is also how `kama check` reaches a `!DEFLATE` arm. A gate asking for `GZIP` without `DEFLATE` can never be active, so
it is refused as the typo it is. A dependency's implications hold in its consumer's build whoever turns the flag on, <!-- xfail: compilefor_implied_never -->
and even when the program declares the implied name too: they are what the package's own code needs, as Cargo's
features unify.

**A dependency's flags are the build's.** A library declares its own switches in its own `kama.json` (`"flags": {
"AUDIO_WORKLET_INSTANCE": {} }`, a `select` group of its own) and gates on them. Each name joins the build's one <!-- test: compilefor_dep_flag, compilefor_dep_flag_program_default -->
universe, so the consumer's `--define AUDIO_WORKLET_INSTANCE` reaches the library: one name, one value per build,
however many packages read it. Only the program sets one, in its `kama.json` (`default`), its `kama.local.json` or on
its command line. The library's own `default` holds when the program says nothing, and no dependency sets another
package's name, but for what its own flags `implies` (above). A name two dependencies declare is one switch only when the program declares it too, which says the
two mean the same thing by it; otherwise the build is refused, naming both manifests and the line to add. A `select` <!-- xfail: compilefor_dep_flag_unshared -->
group follows the same rules (`--select BACKEND=METAL`) and sets its own values only. A value that `inherits` a name
outside the group (a flag of its own, which the group's default would then switch on for the program) is refused, <!-- xfail: compilefor_dep_group_inherits -->
and a value that is a name the program declares, which the group's default would set for it, is refused too. <!-- xfail: compilefor_dep_group_program_name -->
`TARGET`, `BUILD_TYPE` and `OUTPUT` stay the program's: a dependency's values under them are its own for when it is
built as the root, as its `debug` is.
Each package's gates are judged against the names **its own** manifest declares, beside the build-configuration names,
so a library's `kama check` and its consumer's build agree. A library gating on a name only its consumer declares is <!-- xfail: compilefor_dep_consumer_only_flag -->
refused at the library's file, and the program reads a dependency's flag only by declaring it, which is refused <!-- xfail: compilefor_program_reads_dep_flag -->
otherwise. A dependency's gates are its own check's to cover, not its consumer's. This is Rust's `--cfg` with
check-cfg rather than Cargo's per-package features: a kama flag gates both ways (`!FLAG`), so a union of what each
dependent asked for would hand a sibling the other arm without a word. Until `0.9.953` a dependency's declared flag
was undeclared in its consumer's build: both refused its gates, and `--define` of it was refused.

`kama.json` is the project manifest — modules, dependencies, targets and build settings
([packages.md](packages.md), [targets.md](targets.md)). It is parsed by the compiler driver (C++), not by the
language's own JSON library — the compiler is not self-hosted, so its build-time config can't run kama-level
code.

### Writing a collection *in* kama — `sizeof`, `panic`/`assert`, place-returning methods ✅

The above pieces (a place-returning `operator[]`, `UnsafePtr<T>` + `unsafe`, generics, RAII) let a `Vec`/matrix
be written **in the language** rather than baked into the compiler. Three builtins complete the kit:

- **`sizeof(T)` / `alignof(T)`** — the byte size / alignment of a type (a `usize`); both monomorphize, so
  `malloc(n: n * sizeof(T))` works in a generic `Vec<T>`, and `alignof(T)` (→ C `_Alignof`) serves aligned
  DMA buffers / register-block layout asserts. **Both are compile-time values** for every type but a <!-- test: comptime_layout, sizeof_fold_const_generic -->
  `type extern value` — they drive a `comptime` initializer, a comptime argument and an `InlineArray` length
  (`InlineArray<uint8>#(sizeof(Header))`), including through a bound type parameter (`sizeof(T) * 8` inside a
  generic). A fixed-width scalar's size is the language's (`int8`…`int64`, `uint8`…`uint64`, `char`,
  `float32`, `float64`, on any target); everything else — `usize`, `bool`, `string`, an enum, a struct, a
  generic instance, a contract handle — is laid out by the C compiler, so kama folds it from a **model of
  this build's target**: the pointer width, C's `long`, every scalar aligned to its size (an `int64` or
  `float64` member at 8), a C `enum` at 4, a vector's alignment capped per arch, and the struct kama emits
  for the type (the vptr or embedded base first, then the fields in order, `@packed`/`@align` applied). **The
  C compiler checks every answer**: each baked type gets a `_Static_assert(sizeof(T) == N && _Alignof(T) ==
  A, …)` in the emitted C, once per type, so a model that disagrees with the toolchain fails the BUILD,
  never the program. The model covers x86_64, aarch64, riscv64, wasm32, wasm64, 32-bit ARM, riscv32 and
  xtensa; on any other arch (i386 puts an `int64` member at 4) the fold is refused, naming the arch, and a <!-- xfail: comptime_sizeof_unknown_arch -->
  `type extern value` — whose layout is the C header's, which kama never reads — is refused naming the <!-- xfail: comptime_sizeof_extern_value -->
  field that holds it. Both keep working everywhere a run-time value works, and a `comptime assert` over
  them goes to the C compiler, which knows. The values are per build: `sizeof(usize)` is 8 on a 64-bit
  target and 4 on wasm32, so `kama check --target WASM` judges a layout claim for wasm, and C written by
  `kama transpile` is for the target it was transpiled for.
- **The same model names the width and the order as gates.** A modelled target derives exactly one of `PTR16`, <!-- test: compilefor_ptr_width -->
  `PTR32`, `PTR64` and one of `LITTLE_ENDIAN`, `BIG_ENDIAN` (every arch above is little-endian but `aarch64_be`), so
  "64-bit code" is `@compileFor(PTR64)`, and its other arms are named too rather than written `!PTR64`, which a
  16-bit target would fall into. Before them it was spelled `!ARCH_WASM32`, which a declared armv7 target fell into.
  Two of one family can never hold (`@compileFor(PTR32, PTR64)`), nor one its arch contradicts <!-- xfail: compilefor_ptr_two_widths, compilefor_ptr_arch_mismatch -->
  (`ARCH_WASM32, PTR64`), so both are refused as gates that can never be active. On an arch the model does not know,
  the build has no width or order to judge by, and a gate naming one is refused, naming the target: it is not read as <!-- xfail: compilefor_ptr_unmodelled -->
  inactive, which would take the other arm on a guess. C has `__LP64__` and `__BYTE_ORDER__`, Rust
  `target_pointer_width` and `target_endian`, D `D_LP64` and `LittleEndian`.
- **The three conversion verbs, told apart by what each PRESERVES.** One conversion needs one spelling, so
  the verb is chosen by intent and the compiler holds you to it:

  | verb | preserves | width rule | can fail? |
  |---|---|---|---|
  | `cast<T>(x)` | the **value** | any | **yes — traps** |
  | `truncate<T>(x)` | the **low bits** | target narrower or equal | no |
  | `bitcast<T>(x)` | **all the bits** | **same width** | no |

  **`cast<T>(x)` traps on a value that does not fit `T`**, in every build — see *No undefined behavior in
  arithmetic*. `truncate<T>(x)` is the wrapping form and is **required, not a convenience**: masking first
  cannot express it (`cast<int8>(x & 0xFF)` yields 0..255, which is itself outside `int8`, so it would trap
  in turn), and every language that traps ships a named truncating form — Swift `truncatingIfNeeded:`, Zig
  `@truncate`, C# `unchecked`. A **provably widening** `truncate` is rejected: there are no high bits to <!-- xfail: truncate_widening -->
  drop, so `cast` is what was meant. **`try cast<T>(x)`** is the fallible form, yielding `Optional<T>` —
  `None` exactly where `cast` would trap: from a float, that is a NaN, an infinity or a truncation out of range
  ([tests/try_cast_float.kama](../tests/try_cast_float.kama)). Into a float it is always `Some`, since
  `cast<float32>` never traps (a value past its range is an infinity). Like `try new` it needs a **declared `Optional<T>` destination**,
  because that is where its result type comes from — a local (`Optional<int8> r = try cast<int8>(n);`), an
  argument (`f(x: try cast<int8>(n))`), or the function's return type
  (`fn Optional<int8> narrow(int32 n) { return try cast<int8>(n); }`) — and nowhere else
  ([tests/try_cast_value_position.kama](../tests/try_cast_value_position.kama),
  [tests/xfail/trycast_no_destination.kama](../tests/xfail/trycast_no_destination.kama)).
  `truncate` is a **contextual** keyword: a keyword only before `<T>(`, so `string`'s `truncate(maxBytes:)`, any
  member of that name and a binding named `truncate` all read as names.
- **A type that is not a number converts through a contract it implements: `Castable<T>`, or `Truncatable<T>` for <!-- test: cast_bound -->
  `truncate`.** The verbs above are the C conversions between numbers. A type joins them by declaring
  `implements Castable<This>`, which asks for three static members that build it from an `int64`, a `uint64` or a
  `float64` (`fromInt64`, `fromUint64`, `fromFloat64`) and four `const` members that read it back as an `int64`, a
  `uint64`, a `float64` or a `float32` (`toInt64` through `toFloat32`). Each returns an `Optional`, `None` where the
  value does not fit. So `cast<Money>(n)` calls `fromInt64` and traps on a `None`, `try cast<Money>(n)` hands the <!-- test: trap/cast_bound_none -->
  `None` back, and `cast<int8>(m)` range-checks what `toInt64` gave. The member is picked by the number's family;
  between two such types the value passes through `float64`. `Truncatable<This>` asks for
  `ctor fromLowBits(uint64 bits)` and `const fn uint64 lowBits()`; `bitcast` stays between numbers. Every number
  implements `Castable` and every integer `Truncatable`, `std::num::Fixed` implements `Castable`, and a program that
  names neither contract carries none of their code.
  **The bound is what lets a generic convert through its parameter**, checked where it is written as a member call
  is: `fn T one<T: Castable<T>>() { return cast<T>(1); }` holds at every number and at `Fixed`. Without the bound,
  `cast<T>(…)`, `try cast<T>(…)` and `truncate<T>(…)` are refused in the generic itself, naming the bound to declare, <!-- xfail: cast_unbounded, try_cast_unbounded, truncate_unbounded -->
  rather than at the first instance that is not a number. A type argument that lacks the bound is refused at the use <!-- xfail: truncate_fixed_unsat -->
  that picks it, and the bound vouches for its own end only: under `T: Castable<T>`, `cast<T>(s)` from a `string` is
  still refused. In a `comptime` initializer the members run at compile time, for all three verbs: a `None` is a <!-- xfail: cast_bound_bad_source, cast_bound_comptime_none, cast_bound_comptime_fixed_none -->
  compile error under `cast` and the answer under `try cast`, a generic type's (`Fixed<int32>#(16)`) as a plain one's. <!-- test: comptime_cast, comptime_generic_value --> Rust's `num_traits::NumCast` is the
  same shape: `from`, plus `to_i64`/`to_u64`/`to_f64`, each an `Option`.
- **An `enum` is not a `cast` target — `try cast<E>(x)` is the one door in.** The table above is about
  numbers, whose valid values are a **range fixed by width**; an enum's are a **set of names the author
  chose**, so an integer arriving from outside has no reason to name one. That makes the infallible verb
  dishonest at both ends: when the value is known the variant already *has* a name (`Color::Green`), and
  when it is not the conversion is fallible by construction. So `cast<Color>(n)` is a **compile error** <!-- xfail: cast_enum_rejected -->
  naming both answers, and `try cast<Color>(n)` yields `Optional<Color>` — `None` when the value names no
  variant, tested against the declared discriminants rather than a range, so a value *between* two of them
  (`{ Ok = 3, Bad = 200 }` given 4) is `None` too. The **`enum` → integer** direction is untouched:
  `cast<int32>(Color::Blue)` is total. Rust draws the line in the same place — `200u8 as Color` is
  rejected, and so is `0u8 as Color`, because validity does not enter into it; Swift's `Color(rawValue:)`
  likewise hands back an optional. The payoff is that an enum holding a value that names no variant is
  **unrepresentable in safe kama**, so `match` never meets one: the invalid byte is handled as a `None`
  **arm**, by the same construct that reads the enum. Fixtures: `tests/try_cast_enum.kama`,
  `tests/xfail/cast_enum_rejected.kama`.
- **`bitcast<T>(x)`** — a **same-width bit reinterpret** of a numeric scalar, distinct from `cast<T>` (a
  *value* conversion): `bitcast<uint32>(f)` exposes a `float32`'s IEEE-754 bits, `bitcast<float64>(u)` builds
  a double from a `uint64`. Source and target must be **equal-width numeric scalars** (`int8..int64`/
  `uint8..uint64`/`float32`/`float64`). The operand is any expression of such a type, a call, arithmetic or a
  `cast` as much as a variable (`bitcast<uint64>(sin(x: x))`). Lowers to a no-UB ISO-C11 union type-pun. <!-- test: bitcast_operands -->
  A width mismatch, a non-scalar (`char` among them), or an operand whose scalar type isn't statically known (bind it to a local first) is a compile error. <!-- xfail: bitcast_width, bitcast_nonscalar, bitcast_operand_char -->
  It is the safe-surface primitive for binary formats / hashing / endianness (`std::num` `byteswapF32` rides
  it); raw-memory reinterpret of composites stays behind `unsafe`/`UnsafePtr`.
- **`assert(cond:, msg:)` / `debugAssert(cond:, msg:)` / `panic(msg:)`** — a clean **trap** (writes the
  message + `file:line` to stderr, then `abort()` — not UB, the user-facing form of the built-in bounds
  trap). `msg:` is **mandatory** (empty string allowed); a failed `assert` also **auto-appends the
  condition's source text** (`assert(cond: x > 0, msg: "")` → `assertion failed: x > 0 (game/f.kama:12)`).
  The message is built only once the condition has failed, as Rust's `assert!` evaluates its format arguments: an <!-- test: assert_message_lazy -->
  assertion that holds builds nothing and reads nothing its message names.
  The `file` is **package-relative**: the owning package's name, then the path under its `source` root
  (`game/f.kama`, `std/num/ops.kama`, `@kama/sodium/sodium.kama`, `<prelude>/global.kama`; a loose file is <!-- test: panic_location, panic_location_prelude, panic_location_std -->
  named under the folder its build spans). It is the file the code was WRITTEN in, wherever it was instantiated,
  and no build machine's path reaches the binary (`tools/check-panic-locations.sh`).
  **Every trap names the same location** — a bounds miss, a narrowing `cast`, an overflow, a divide or shift <!-- test: panic_info_bounds -->
  fault, a string offset: `kama: index 8 is out of bounds for length 2 (main.kama:7)`, in every build, and a
  panic handler is handed it (`info.file()`, `info.line()`).
  **A program may leave the locations out of its release builds**: `"release": { "locations": false }` in its root
  manifest, or in one target's entry ([targets.md](targets.md#release--what-a-release-build-optimizes-for)).
  Every trap, `panic` and `assert` in such a build, std's included, then prints its message alone (`kama: index 8 is
  out of bounds for length 2`), an isolate's panic that a join raises again keeps how it came back and names no join
  (`kama: division by zero, raised again by the join`), a handler is handed `""` and `0`, and no source file's name
  is in the binary, so an edit that changes no code changes no byte (Rust's `-Z location-detail=none`, the Linux
  kernel's `CONFIG_DEBUG_BUGVERBOSE=n`). A debug build always keeps them (`tools/check-release-locations.sh`).
  **`@trackCaller`** on a function, a method or an operator makes every trap and `panic` in its body name its <!-- test: track_caller_ok -->
  CALLER's line instead — Rust's `#[track_caller]`; inside another `@trackCaller` body the location passes <!-- test: track_caller_chain, track_caller_member -->
  through, so a chain reports where it was entered. std's indexing, slicing and lookups carry it (`DynamicArray`, <!-- test: track_caller_std -->
  `FixedArray`, `Deque`, `View`, `Map`/`SortedMap`/`SlotMap` `getRef`, `SlotMap.getRefMut`, `PriorityQueue.peekRef`,
  `Template.part`; a `getRefMut` that implements `MergeByKey` cannot, below), so
  `xs[9]` past a `DynamicArray` names the line that indexed. It adds two hidden C parameters every direct call fills
  (none in a release build without locations, above, where the rules below hold the same),
  which is why it is refused where no direct call reaches: a function bound to a `fnptr`, a contract member's <!-- xfail: track_caller_fnptr, track_caller_contract, track_caller_virtual -->
  implementation, a `virtual` method, an `expose fn` (a host calls it), a destructor (nothing calls one) and a <!-- xfail: track_caller_expose, track_caller_dtor, track_caller_ctor -->
  constructor (built into storage too — a constructor whose input can be wrong returns `Result`). It takes no <!-- xfail: track_caller_args -->
  arguments. On an `extern fn` it hands the C function its caller's location as two trailing arguments
  (`const char* file, int32_t line`), which is how std's `Isolate.join()` names the join that raises a child's panic. <!-- test: trap/onpanic_isolate_join -->
  Its C takes them in every build, so a release build without locations hands it `""` and `0`.
  `debugAssert` is identical but **stripped under `--release`** (dev-only checks); `assert` is always-on.
  For a premise that can be settled before the program runs, use
  **[`comptime assert`](#compile-time-assertions--comptime-assert-)** — same arguments, checked at build. For
  a *bug that can't continue*; recoverable errors use `Result<T, E>`. A custom fatal handler (for a shipped
  game/GUI with no terminal) installs via **`setPanicHandler(handler:)`** (module `core`) — it runs for cleanup/exhibition,
  then the runtime still terminates. It is handed **`const ref PanicInfo info`**: `info.message()` is the text <!-- test: panic_info_panic -->
  stderr shows after `kama: ` (`panic: boom`), and `info.file()`/`info.line()` the location, `""`/`0` when none is
  known — all built on the panicking thread's stack, so nothing allocates on the way to the abort. One thread runs
  the hook: another that panics meanwhile waits for it, and a panic inside the hook hard-aborts. A handler written
  to the old argument-less signature is refused, naming the one it must match. <!-- xfail: panic_handler_old_signature --> (kama aborts on panic — no stack unwinding; ≈ Rust's `panic=abort`.
  The one exception is a declared **`@onPanic` region**, which recovers *before* the hook and never reaches
  it — see *Recoverable regions*.) The
  full always-in-scope surface is catalogued in **[FLOOR.md](FLOOR.md)**.
- **`drop(ptr: p)`** — destroy the POINTEE of an `UnsafePtr<T>` (a no-op for a non-destructible `T`). It is <!-- test: drop_raw_pointee -->
  one leg of the **manual-memory triad**: `Allocator.allocate` hands out raw bytes → a value is placed in
  them → **`drop` destroys the value** → `deallocate` returns the bytes. Without it you could free the
  *bytes* but never destroy what lived in them. So it reaches exactly the places RAII cannot: a heap pointee
  behind a raw pointer (`drop(ptr: this.p)` — what `Owned`/`Shared` destructors do) and an element in a
  hand-managed buffer (`drop(ptr: addr(of: this.data[i]))` — what the containers do).
  **It needs no rule of its own to stay inside `unsafe`**: an `UnsafePtr` expression already requires an
  `unsafe fn`, so `drop` sits behind the same gate as its two siblings, which is where it belongs.
  A destructor mutates what it runs on, so an `UnsafeConstPtr<T>` is refused. <!-- xfail: const_ref_drop -->
  ⚠️ **To end a LOCAL's life early, give it a scope** — `{ T x = …; }`. A local is already owned, so running
  its destructor explicitly would run it *again* at scope exit. That is why `drop` takes a pointer and not a
  place: the double drop is **unspellable** rather than diagnosed. The old `drop(value: place)` form allowed <!-- xfail: drop_value_form -->
  it, and shipped that double free in six stdlib sites until `0.9.290`.
- **The range forms — `drop(ptr: p, count: n)` and `copyElements(ptr: d, from: s, count: n)`.** The triad, a run <!-- test: range_triad -->
  of elements at a time: `drop` destroys the `n` pointees from `p` on, and `copyElements` places copies of
  `s[0..n)` into the storage at `d`, which nobody owns — whatever was there is overwritten, not dropped. The
  compiler decides per element type, exactly as it does for `drop(ptr:)`: an element with no destructor is
  dropped by doing nothing at all, an element whose copy is its bytes (a number, a `value`, an enum of those)
  is copied by ONE `memcpy`, and anything else takes its own destructor or its own `copy` per element (a
  `string`'s buffer, a `Copyable` resource's `copy` ctor, a `Shared` by one more reference). That holds in a
  debug build as much as a release one: 256 MiB of `uint8` is one ~22 ms `memcpy` in both, where an element
  loop is 1.3–2.2 s at `-O0`. This is what the collections are built on — `DynamicArray.addAll(items:)`,
  `View.copyFrom(source:)`, every collection's `copy`, `clear` and drop — and why they need no knowledge of
  their element type the language would otherwise have to expose; a type query a generic could branch on was
  declined, as the first step to the `static if` kama does not have. A raw pointer has no length, so the count
  is written here and only here; the safe surface above takes a view, which carries one.
  `from:` may be either pointer of the pair; `ptr:` must be an `UnsafePtr<T>` of the same `T`, and `count:` an <!-- xfail: copy_elements_mismatch, copy_elements_not_copyable -->
  `isize`. Each element must copy as `copy x` would (`Owned` cannot, a non-`Copyable` resource cannot). A
  negative count, or ranges that overlap, trap in every build, before anything is written: an overlap would <!-- test: copy_elements_overlap -->
  overwrite source elements that are still live.
- **`sizeof(ptr: p)` / `alignof(ptr: p)`** — the size and alignment of the object an `UnsafePtr<T>` points at: <!-- test: alloc_size_truth -->
  the pointer forms of `sizeof`/`alignof`, labelled like `drop(ptr:)`. They are what the triad's last leg must
  be given: `deallocate(pointer, bytes, align)` promises the layout the block was **allocated** with, and a
  base pointer can hold a derived object, so `sizeof(T)` would hand back a smaller block than was given out,
  and a pool that trusts `bytes` would be corrupted. For a class with virtual members they read the
  most-derived layout through the object's vtable; for every other `T` they are exactly `sizeof(T)`/`alignof(T)`.
  Read them **before** `drop(ptr:)`, which ends the object's life:
  ```kama fragment
  usize bytes = sizeof(ptr: this.p);
  usize align = alignof(ptr: this.p);
  drop(ptr: this.p);
  this.alloc.deallocate(pointer: cast<UnsafePtr>(this.p), bytes: bytes, align: align);
  ```
  That is `Owned`/`Shared`'s destructor. They take a pointer and nothing else, and never fold, since the
  answer is the object's, not the type's: `sizeof(ptr: x)` on a value is an error, as is any label but `ptr`. <!-- xfail: sizeof_ptr_not_pointer, sizeof_label, alignof_label -->
- **`addr(of: place)`** — the address of a place (a field/local/element) as an `UnsafePtr<T>`, or as an
  `UnsafeConstPtr<T>` when the place roots in a `const` binding (a const local or parameter, `this` inside
  a `const fn`). Taking an address is safe (either pointer is safe to hold); dereferencing stays `unsafe`. Lets a library type hold a live
  back-pointer to another's field (e.g. an iterator to its container's mutation counter).
- **A place-returning method** — `public fn ref T at(usize i) { … }` returns a place, exactly like
  `operator[]`, so `v.at(i) = x` works, and a store there is a store through `operator[]`: the place's old value <!-- test: ref_place_assign -->
  is dropped and the new one moved or copied in, and a named owning source says `give` or `copy`, as it does <!-- xfail: ref_place_assign_named -->
  into a field. A `ref T` result must borrow **`this`, a `ref` parameter, or static
  storage** — a module `static`, or the `@globalAllocator` instance via `global::<Pool>()`. Those three
  outlive the call; a place rooted in a **local** is refused, because it would dangle. <!-- xfail: reffn_local, reffn_static_local -->
  A static is the least conditional of the three — `this` and a `ref` param outlive the call only because the
  caller holds them — so `static Counters g; fn ref Counters counters() { return g; }` is legal, and a local
  that merely shares a static's name is not. <!-- test: reffn_at, reffn_static -->
  A `foreach (ref …)` binding and a borrowing `match` binding are not `ref` parameters: each borrows its <!-- xfail: reffn_foreach_ref_local, reffn_match_alias_local -->
  operand, so a place returned through one is judged by what the loop or the subject roots in, through any
  depth of nesting — `foreach (ref e in this.rows)` may hand `e` back, `foreach (ref e in local)` may not. <!-- test: reffn_through_bindings -->
  A place is second-class (used in-place, never stored): there is no `ref` local and no `ref` field, and a <!-- xfail: ref_local, ref_field, out_local -->
  value is read where it is or copied out. Its read-only form is
  **`const ref T`** — the place a `const fn` may return (§ `const fn` below).

**`foreach` over a user type — the iterator protocol.** A user container is `foreach`-able (not just the
built-in `InlineArray`) via a small **iterator protocol** — not indexing, so it works for any shape (list, tree,
map, range). It's zero-cost: monomorphized to **direct calls** (no vtable), and the container is
**borrowed, not consumed**. The container hands out an iterator via a nullary factory method, and that
**iterator must `implements` the matching prelude contract** — `foreach` is **nominal**: a type with the
right method shape but no `implements` is rejected (explicit over implicit). <!-- xfail: iter_no_contract -->
- **value** — `foreach (T x in v)`: `v` provides `fn <Iter> iterator()` whose iterator
  `implements Iterator<T>` (`fn Optional<T> next()` — `Some` per element, `None` at the end); or `v`
  *is* the iterator (`implements Iterator<T>` + a nullary `next()`).
- **mutable** — `foreach (ref T x in v)`: `v` provides `fn <IterMut> iterMut()` whose iterator
  `implements IteratorMut<T>` (`fn bool hasNext()` + a place-returning `fn ref T next()` — Rust's
  `iter()`/`iter_mut()` split; `Optional` can't carry a place, so mutable is a parallel iterator).
- **read-only** — `foreach (const ref T x in v)`: `v` provides `const fn <IterConst> iterConst()` whose iterator
  `implements IteratorConst<T>` (`fn bool hasNext()` + a read-only place, `fn const ref T next()`). It reads each
  element where it lives — a move-only element, or a big one, with no copy — and writes none: the binding is as
  deeply `const` as a `const ref` parameter. It is the loop a **read-only collection** has (a `const ref`
  parameter, a `const` local, a `const fn`'s fields), since its factory is a `const fn`; a `ref` loop over one is
  refused and names this form, because a `ref` binding writes. C++'s `for (const auto& x : v)`, C#'s
  `foreach (ref readonly var x in span)`. Every container with `iterMut()` has `iterConst()`, and each keyed one's
  `valuesMut()` has `valuesConst()`. A `string` is immutable and has neither: its bytes bind by value. <!-- test: foreach_const_ref --> <!-- xfail: foreach_ref_const_ref_param, foreach_ref_const_local, foreach_ref_const_fn_field, foreach_const_ref_write, foreach_ref_string, foreach_ref_comptime -->
- A borrowing iterator holds an `UnsafePtr` cursor (its own `unsafe` internals); the `foreach` surface is safe.
- The by-value and read-only factories are `const fn` (`iterator()`, `values()`, `entries()`, `iterConst()`), so a
  borrowed collection — a `const ref` parameter — is looped like an owned one, and a collection a call RETURNS
  (`foreach (int32 k in digits())`, `digits()` returning a `DynamicArray`) is kept in a temporary for the loop and
  dropped after it. <!-- test: collections_const_read -->
  A view still needs its `borrow` window, and a `ref` loop over a temporary is refused, its writes landing in a dropped value. <!-- xfail: foreach_ref_temporary -->

The prelude contracts (`type contract Iterator<T> for value, view, resource { fn Optional<T> next(); }` and
`IteratorMut<T>`) are ordinary monomorphized generic contracts, so they double as a static bound —
`fn sum<I: Iterator<int32>>(I it)` (zero-cost, direct `Concrete__next`) or a dynamic fat-pointer value
`Iterator<int32> it` (vtable). `foreach` uses the same `implements`, checked nominally.

Iterator safety: growing a collection (`add`) while iterating it would be a use-after-free when the
buffer reallocates. The library `DynamicArray` **guards against this at runtime** (C#-style): a modification
counter is bumped on every structural change (`add`), each iterator snapshots it, and `next()`/
`hasNext()` `panic`s if it changed — *before* the stale cursor is dereferenced. In-place element writes
(`foreach (ref x in list) { x = … }`) don't touch the counter and are fine — that's the point of `ref`.
The guard lives in `DynamicArray`'s own kama source (not the compiler), so it's a stdlib policy: a hand-rolled
container chooses whether to pay for it. `FixedArray`/`InlineArray` are fixed-size and can't reallocate, so they
need no guard. (The iterator's back-pointer to the counter uses the `addr(of: place)` builtin — the
address of a place as an `UnsafePtr<T>`; safe to take, `unsafe` to deref.)

**An `InlineArray`'s kind follows its element's.** Over a value — a number, a `type value`, a plain enum — it is a
value: copied bitwise, with nothing to drop, and it may sit in a `type value` or a module `static`. Over an element
that owns something — a `string`, a resource, an owning enum, an owning array — it owns its elements, as a
`DynamicArray` does, and drops each one at the end of its scope. <!-- test: inline_array_owning_drops -->
A hand-off of one says `give` (move) or `copy` (deep, element by element); a bare `b = a` is refused. <!-- xfail: inline_array_owning_bare_copy -->
`foreach (T x in a)` hands each pass a copy the pass drops, and is refused when the element does not copy (borrow with `const ref`). <!-- xfail: inline_array_foreach_not_copyable -->
`[v; N]` copies `v` into every place, and is refused when the element does not copy. <!-- xfail: inline_array_fill_not_copyable -->
Each element of a literal is handed off as `xs.add(item: …)` would take it, so a bare named `string` there is refused. <!-- xfail: inline_array_literal_bare_string -->
Such an array owns memory, so it is refused in a `type value` and as a module `static`. <!-- xfail: inline_array_owning_in_value, inline_array_owning_static -->
A contract element is refused: it has no layout to store in place. <!-- xfail: inline_array_contract_elem -->
Copies are independent: writing one never reaches the other. <!-- test: inline_array_owning_copy -->

**`InlineStorage<T>#(N)` is N places for a `T` in line that the compiler never constructs, copies as elements or drops.**
It is the in-place half of "unsafe core, safe API": what a container written in kama keeps a live prefix in, as an
allocator's block is the heap half. It is laid out and aligned as `T[N]`, so its `sizeof`/`alignof` are compile-time
facts; it is zero-filled at construction, `InlineStorage<T>#(N) s = InlineStorage.empty();` or as a field; and its kind
follows `T`'s — a value over a value, copied bitwise, and move-only over an element that owns something, though it
never drops anything either way: which places hold a `T` is the holder's knowledge. <!-- test: inline_storage_layout, inline_storage_holder -->
Its only way in is `dataPtr()`/`dataPtrMut()`, whose pointer only an `unsafe fn` may hold. <!-- xfail: inline_storage_ptr_outside_unsafe -->
It has no element operations: no index, no `foreach`, no operators. <!-- xfail: inline_storage_index, inline_storage_foreach, inline_storage_eq -->
Over an owning element it is refused in a `type value`, and `copy` does not apply to it. <!-- xfail: inline_storage_owning_in_value, inline_storage_owning_copy -->
It has at least one place, and a contract, with no layout, is refused as its element. <!-- xfail: inline_storage_zero, inline_storage_contract -->
`InlineStorage.empty()` is its one constructor, and takes its instance from where the value goes. <!-- xfail: inline_storage_empty_untyped, inline_storage_bad_ctor -->
**An `InlineArray` is `Equatable` exactly when its element is**, and compares element by element: `==`, `!=` and <!-- test: inline_array_equatable -->
`a.equals(other: b)`, a `T: Equatable<T>` bound, a field of a `@generate(Equatable)` type, a collection's `contains`.
Each element goes through its own equality — `==` for a number, so `-0.0 == 0.0` and a NaN is unequal to itself; the
element's `equals` for anything else — never a `memcmp`, which would compare padding. Rust's `[T; N]`, C++'s
`std::array` and Go's arrays compare the same way; a digest compared to a secret wants `std::digest::constantTimeEquals`.
An element with no equality is refused, naming it, and an `InlineArray` has no other operator. <!-- xfail: inline_array_eq, inline_array_order -->
`FixedArray` has `equals` too, as `DynamicArray` always had.

**Every contiguous container hands out the same two bridges, `InlineArray` included.** `dataPtr()` <!-- test: inline_array_view, const_dataptr, string_cstr_empty -->
(a `const fn`) returns an `UnsafeConstPtr<T>` for C and `dataPtrMut()` the writable `UnsafePtr<T>` —
both safe to obtain, `unsafe` to dereference; `string.cstr()` is the same read-only bridge, and never null (an empty
string's is a NUL, whether written `""` or computed) — and `view()` returns
the read-only `ConstView<T>` and `viewMut()` the writable `View<T>` for kama — which is what reaches `borrow`,
`parallel_for` (`viewMut()`) and every view-taking algorithm in the stdlib (`sort`, `sortWith`,
`binarySearch`). This matters most for `InlineArray<T>#(N)`, the one
container that is stack-allocated, fixed-size and allocation-free — so the one a `@noheap` region is
obliged to use, and until it carried these two it was the one locked out of all of the above.
`view()` is also what lets a single signature serve every size: `N` is part of an
`InlineArray<T>#(N)`'s type (and of any `contract` that mentions one), while a `View<T>` carries its
length as a value, so `fn void fill(View<float32> block)` works for a 480-frame call and a 512-frame
call alike.

⚠️ **A view over an `InlineArray` is bounded by the same rules as any other**, and needs no extra
care despite the storage being on the stack: the escape checks key on the **view**, not on where the
buffer lives. Returning one over a local is rejected, and a view local still needs a `borrow` window <!-- xfail: view_escape_inline_array, view_local_inline_array -->
(`tests/inline_array_view.kama` shows both accepted spellings). `View<T>` is a stdlib type, so a
program that never imports it has no view to mint — the diagnostic says exactly that rather than
claiming the method does not exist. `dataPtr()` is unconditional.

### Explicit SIMD — `Simd<T> comptime(int32 N)` ✅

A **lane batch**: N numbers the CPU operates on as one value. It is an intrinsic value type, monomorphized
per `(T, N)`, lowering to a C `vector_size` typedef — so `a + b` is one machine instruction, not a loop.

```kama
fn uint8 main() {
    Simd<float32>#(4) a = [1.0f32, 2.0f32, 3.0f32, 4.0f32];   // an array literal — lanes written out
    Simd<float32>#(4) k = [10.0f32; 4];                        // the fill form IS a splat
    Simd<float32>#(4) c = a * k + a;                           // elementwise; C's own operators
    float32          x = c.lane(index: 2);                    // a bounds-checked lane read
    Simd<float32>#(4) p = c.abs();
    Simd<float32>#(4) lo = c.min(rhs: k);                      // also `max(rhs:)`
    Simd<float32>#(4) rt = c.sqrt();                           // also `floor()` / `ceil()` — FLOAT lanes only
    InlineArray<float32>#(4) back = c.toArray();               // back to addressable memory
    return 0;
}
```

- **`sqrt`/`floor`/`ceil` exist on float lanes only.** They are libm on each lane (`kama_math.h`, which
  the compiler includes beside a float batch; the runtime header stays freestanding), folded to the vector
  instruction by both C compilers — `sqrt` under `-fno-math-errno`, which the driver passes on every C
  compile. An integer batch has no such method; the diagnostic says so rather than inventing a per-lane <!-- xfail: simd_int_sqrt -->
  `sqrtf(int)`. The other operations are the same on every lane type (`tests/simd_basic`). <!-- test: simd_basic -->

- **Integer lanes obey kama's arithmetic rules, lane by lane.** A signed `+ - *` or negation overflow **traps in
  debug and wraps in release**, exactly as the scalar of that type does, and a `<<` into the sign bit is
  defined the same way. `/`, `%` and the shifts are checked in **every** build, as a scalar's are: a zero
  divisor lane, `TYPE_MIN / -1` and a count outside the lane trap with the scalar's message, and `TYPE_MIN % -1` <!-- test: trap/simd_lane_div_zero, trap/simd_lane_shift -->
  is 0. The width a count is judged by is the lane's own, since a lane is never promoted. ⚠️ None of that comes
  from the toolchain: `-fsanitize=signed-integer-overflow` does **not** instrument vector arithmetic, and a vector
  `/` or shift is C's bare operator, so the compiler emits each check (`tests/trap/simd_lane_overflow`).
  Unsigned lanes wrap at every width, as unsigned scalars do (`tests/simd_int_lanes`).
- **An operator's operands are typed as a scalar's are.** Both batches are one `Simd<T>#(N)`, and a batch of
  another lane type or count is refused, where C would read one batch's bits as the other's lanes. <!-- xfail: simd_mixed_lanes -->
  A scalar is no operand, as in Rust, Zig and Go: its splat is written inline, `a * [2; 4]`. <!-- xfail: simd_scalar_operand -->
  An array literal beside a batch is typed by it (`[5; 4] - a`, `x * [1, 2, 3, 4]`). <!-- test: simd_compound -->
  A shift alone may count by one scalar of the lane type (`a << 3`), and an `int64` count is refused. <!-- xfail: simd_shift_count_kind -->
  A float lane has no `%` (a float's remainder is `fmod`), no shifts and no `& | ^ ~`. <!-- xfail: simd_float_bits -->
  A compound is its operator and a store (`a += b`, `a <<= 1`), and `++`/`--` are refused: <!-- test: simd_compound -->
  a batch is not a counter, and a compound with a splat says by how much (`a += [1; 4]`). <!-- xfail: simd_increment -->
  A comparison is a method (`equals`, `notEquals`, `lessThan`, `greaterThan`, `atMost`, `atLeast`), because a
  lane-wise answer is a `Mask`; `a == b` is refused, naming it. <!-- xfail: simd_compare -->
- **`sizeof(T) * N` must be exactly 16**, and the element must be a **numeric primitive**. 128 bits is the
  only width every kama target has — SSE2 on the x86-64 baseline, NEON on aarch64, wasm128 — and wider
  needs a `-march`-style CPU-tuning flag that does not exist yet. Both are compile errors <!-- xfail: simd_bad_width, simd_bad_elem -->
  naming the arguments, checked where the instantiation happens.
- **Construction is the array literal**, the same spelling `InlineArray` uses: one way to write "N values
  of T". `[v; N]` splats, which is the operation every other SIMD API names separately.
- **No `foreach`, no `v[i]`, no `set`.** Taking a lane batch apart one lane at a time is what the type <!-- xfail: simd_index, simd_foreach -->
  exists to avoid; `lane(index:)` is the single read and `toArray()` is the way out to memory. A `Mask` is not <!-- xfail: mask_index -->
  indexed either: its lanes are bit patterns, tested with `anyTrue()`/`allTrue()` and used by `select`.
- **A target with no vector unit is not an error.** The operations lower to correct scalar code — which is
  the whole reason kama exposes a *type* rather than per-CPU intrinsics.
- ⚠️ **Reach for it only for what auto-vectorization cannot express.** An ordinary loop over `F32Vec4`s
  already compiles to SIMD on every target kama ships, and *better*: measured, a hand-written lane batch
  was **65% slower** than the scalar source for a cross product, because the compiler de-interleaves an
  array of structs and does four at once. `Simd` is for the operations that have no scalar spelling at
  all, which are these three:

```kama
fn float32 lanes(Simd<float32>#(4) a, Simd<float32>#(4) b) {
    Simd<float32>#(4) rev = a.shuffle(pattern: [3, 2, 1, 0]);        // an arbitrary permutation
    Simd<float32>#(4) mix = a.blend(rhs: b, pattern: [0, 5, 2, 7]);  // two vectors: 0..3 from a, 4..7 from b
    Mask<float32>#(4) gt  = a.greaterThan(rhs: b);                   // a lane mask, as a VALUE
    Simd<float32>#(4) pick = gt.select(ifTrue: a, ifFalse: b);
    float32 total = a.reduceAdd();     // also reduceMul / reduceMin / reduceMax
    return total;
}
```

- **A shuffle pattern must be a literal**, and that is the hardware talking: `__builtin_shufflevector` <!-- xfail: simd_shuffle_runtime -->
  needs integer constant expressions because the CPU encodes the permutation *in the instruction*. A
  constant `wzyx` is two register ops; the same permutation from a runtime value spills the vector to
  the stack and rebuilds it with four scalar loads.
- **An out-of-range lane index is an error** — `shuffle` names one vector (`0..N-1`), `blend` names two <!-- xfail: simd_shuffle_oob -->
  (`0..2N-1`, where the upper half selects `rhs`).
- **`Mask<T>#(N)` carries `T`, not just `N`**, because a comparison's lane width follows its *operand's*:
  a `float32` compare yields 4-byte lanes and an `int16` compare 2-byte ones, identically on gcc and
  clang. A bare `Mask#(4)` would have no C type. Its lanes are all-ones/all-zeros **bit patterns**, so it
  carries **no arithmetic operators** — combine with `and(rhs:)`/`or(rhs:)`/`not()`, test with <!-- xfail: simd_mask_arith -->
  `anyTrue()`/`allTrue()`. That, and `select` living on the mask so it cannot be handed a data vector,
  is why it is a distinct type rather than a `Simd<bool>#(N)`.
- **`Simd` is not `InlineArray` and not `F32Vec4`.** An `InlineArray` is a *container* — indexed, iterated,
  lanes meaning whatever you decide. `std::math`'s `F32Vec4` is *geometry* — lanes named `x/y/z/w`, meaning
  different things, laid out for a GPU vertex buffer. A `Simd`'s lanes are *interchangeable*.

**`SIMD128` — are the lanes real?** A derived `@compileFor` flag, read off the resolved target like
`ARCH_AARCH64` / `OS_LINUX` / `HOSTED`. It is **not** "this target can compile a `Simd`" — every target
can, by degrading to scalars. It says the target has 128-bit vectors *in its baseline* (mandatory SSE2 on
x86-64, mandatory NEON on AArch64, wasm with `-msimd128`), so a library can pick a different **algorithm**
rather than hoping the fallback is fast enough (`tests/simd128_flag`):

```kama fragment
@compileFor(SIMD128)   fn int32 sum4(InlineArray<int32>#(4) a) { … Simd<int32>#(4) … }
@compileFor(!SIMD128)  fn int32 sum4(InlineArray<int32>#(4) a) { … a scalar loop … }
```

Prefer it to a target name: `SIMD128` states the capability, and a name only implies it. (Gating on a
target name is *legal* — names are ordinary flags through the `TARGET` group, and that is how platform
implementations are selected — so this is guidance about which question you are asking, not a rule the
compiler enforces.)

The codegen — that this really becomes a machine vector rather than four scalars — is asserted by
`tools/check-simd-type.sh`, because a value fixture passes just as happily against a scalar fallback.

### Function pointers — `fnptr` ✅

kama has no naked function pointers. **`fnptr`** declares an explicit, named function-pointer **type**
(independent of any user type) — **zero-cost** (a bare C function pointer, no wrapper). It is **non-null**
(must be bound; no `null`, no null-check at the call, and `cb == null` is refused), and binding a free function is <!-- xfail: fnptr_null_check -->
**signature-checked**.
(A bodiless `fn` is *not* a function pointer — a forgotten body is a clear error, never a silent type.)

```kama
fnptr int32 Comparator(int32 a, int32 b);       // an explicit function-pointer TYPE
fn int32 cmp(int32 a, int32 b) { return a - b; }

fn uint8 main() {
    Comparator c = cmp;                             // bind by name (positional, type-checked) — used directly
    int32 r = c(a: 9, b: 2);                        // named invoke through the pointer
    return 0;
}
```

A bare **function name used as a value** is its function pointer (Rust-like), so binding and passing need no
operator — `c = cmp` and `f(cb: cmp)` just work. That is the only place a function is a value: where an `fnptr`
(or a `BindableFunctionPtr` promoted from one) is wanted. Anywhere else — an operand (`a * pi`), a `float32`
local or argument — the name is refused, naming the call that was meant (`pi()`). <!-- xfail: fn_as_operand, fn_as_local, fn_as_argument --> An `fnptr` can also be a **parameter** (`fn run(Op op, …) {
op(…) }` — the core callback shape), and it can be **stored and invoked later** — in a field or a module <!-- test: fnptr_stored -->
`static` — which is the callback-registry shape: install a handler now, dispatch through it on a later
call ([tests/fnptr_stored.kama](../tests/fnptr_stored.kama)). Binding is checked in **every** one of those <!-- xfail: fnptr_bind_arg_shape -->
positions, not only in a local's initializer, a field's default and an element of a `static` table included: a <!-- xfail: fnptr_field_default_signature -->
shape-mismatched bind elsewhere used to compile, and the call through it then passed the wrong number of arguments —
an indirect call through a mismatched function-pointer type, which is undefined behavior.

Any **value** of an `fnptr` type binds another of that type — a field, an element, a module `static`, a call's <!-- test: fnptr_bind_from_expr -->
result — and a call through any of them has the signature's return type, so the numeric, kind and identity <!-- xfail: fnptr_call_result_narrowed -->
rules judge its result like any call's. The callee of such a call is the value, never a function that happens to
share its name: a parameter `decode` is called through, whatever `decode` the program compiles elsewhere <!-- test: fnptr_call_named_like_fn -->
([tests/fnptr_call_named_like_fn.kama](../tests/fnptr_call_named_like_fn.kama)).

**Any expression of an `fnptr` type is callable**: an element (`handlers[i](x: 3)`), a call's result <!-- test: fnptr_call_any -->
(`pick()(x: 1)`), a parenthesized operator (`(ready ? onOk : onErr)(x: 1)`). The callee is evaluated **first**, then
the arguments left to right, so `handlers[0](x: reinstall())` runs the handler that was there before `reinstall` did
(Rust's, Go's and Java's order; C leaves it unspecified). Two function *names* chosen by an operator have no type
until a destination names one, since `fnptr` types are nominal (below), so bind the choice first: `Op h = ready ? <!-- xfail: fnptr_callee_untyped -->
twice : thrice;`.

**An `fnptr` type is a type argument** like any other, which is what makes a registry a collection: <!-- test: fnptr_registry, fnptr_registry_imported -->
`DynamicArray<Op>`, `Map<string, Op>`, a user `Box<Op>`, a generic function over one, and `Optional<Op>`, the one
maybe-a-callback (Rust's `Option<fn>`, Swift's `(…)?`, Zig's `?*const fn`). It has no `default`, because there is no <!-- xfail: fnptr_fixedarray_make -->
null function to fill with, so a fixed array of them is `FixedArray.filled(size:, value:)`, never `make`. A bare
function name gives a generic `T` nothing to infer from: write the type argument, `id::<Op>(v: twice)`. <!-- xfail: fnptr_infer_bare_name -->
A generic function's own bare name is no value at all, since it is no one function: a value names one of its <!-- xfail: fnptr_generic_bare_name, fnptr_generic_bare_name_arg -->
instances.

**A generic function's instance is a value** once every compile-time argument is written: types in a turbofish <!-- test: fnptr_generic_instance -->
(`Op f = twice::<int32>;`), values in `#(…)` (`addN#(2)`), or both (`scaleBy::<uint8>#(3)`). A value has no run-time
list for the values to follow, so they ride the name, as on a type (`Fixed::<int16>#(8)`). It binds by its own
signature, its parameters bound (`same::<int32>` is `int32 (int32)`), in every position a function name does, and a <!-- xfail: fnptr_generic_instance_shape -->
call's inference has nothing to work from, so an omitted group is refused rather than inferred. A turbofish on a <!-- xfail: fnptr_generic_partial_args -->
function that is not generic means nothing, as on a call. (C++ takes `&f<int>`, Rust coerces `f::<T>`, Go <!-- xfail: fnptr_turbofish_plain_fn -->
instantiates `f[int]`, all three inferring arguments from the destination too; kama writes them.)

**An `fnptr` is `Equatable` and `Hashable`**, so `==` and the bound agree and a handler can be a `Map` key, be found <!-- test: fnptr_equatable -->
with `contains`, or be removed from a registry by identity. Two values are **equal when they call the same code**:
a function has one definition, so it always equals itself, wherever in the program it was named, and two <!-- test: fnptr_one_address_units -->
different functions compare equal only when a
linker folded identical machine code into one, in which case calling either does the same thing. Equality is not
"same name". The hash is the address. Both methods are reached through a bound, as a primitive's are; `==` compares <!-- xfail: fnptr_hash_direct -->
two directly. (C, Zig, Rust and C# compare function pointers the same way; Go and Swift refuse it, because their
function values are closures carrying captured state, which a kama `fnptr` never is.) A function named as a value is <!-- test: fnptr_generic_instance_units -->
one definition in every build: in a build of several C units, one the shared header would copy into each (an instance, <!-- test: fnptr_generic_member_units -->
a generic type's or a prelude type's member, a built-in module's function) is defined once, in the first, as C++'s <!-- test: fnptr_prelude_member_units -->
one-definition rule gives a template instance one address.

**`const` on a parameter that borrows is part of a `fnptr`'s signature**: a `ref` parameter, and a contract value. <!-- test: fnptr_const_param -->
A function binds only to a `fnptr` that agrees on each one, in every bind position: a local, an assignment, a call <!-- xfail: fnptr_const_ref_bind_drops, fnptr_const_contract_bind, fnptr_const_bind_field -->
argument, a field, a function promoted into a `BindableFunctionPtr` and a method bound into one. It is compared <!-- xfail: bindable_promote_const_param, bindable_bind_const_param -->
exactly, as a conformance is, so a function that is more `const` than the signature does not bind either: one <!-- xfail: fnptr_const_ref_bind_adds -->
spelling per signature, as C++'s and Rust's function pointer types have. Until `0.9.1172` it was not compared at all:
`fnptr void Looker(const ref Leaf d);` took `fn void write(ref Leaf d)`, and a call through it wrote a `const ref`
place.

A signature may carry **`@noheap`**, which makes non-allocating part of the type: `@noheap fnptr int32 <!-- test: noheap_fnptr -->
Op(int32 x);` requires every function bound to it to be `@noheap` too, and in exchange a call through the
slot is legal inside a no-heap region — the one slot whose target no build can see. See *No-heap subset*.
A signature may also carry **`@noparks`**, which lets a job call through it: `@noparks fnptr int32 Op(int32 x);` <!-- test: parfor_job_reach -->
holds every function bound to it, by a plain bind or a `BindableFunctionPtr`, to a job's rule where it is bound: no wait on
another task, no module `static`, no call through an unmarked `fnptr`. It is a proof, as `@noheap` is, so a bind that breaks <!-- xfail: noparks_bind_static, noparks_bind_method -->
it is refused whether or not a job ever makes the call. It marks a type only, and on a body or an `extern fn` it is refused: <!-- xfail: noparks_on_body, noparks_extern -->
a job reads a named function's body for itself, and C has none to read. See *Data parallelism*.

A signature may be a **`const fnptr`**, which carries the receiver's promise: `const fnptr int32 Get();` takes only a <!-- test: const_fnptr -->
`const fn` where a method is bound to it (`BindableFunctionPtr.bind`), as a `@noheap fnptr` takes only `@noheap` <!-- xfail: const_fnptr_bind_writing_method -->
functions. A free function binds to it freely, since it holds no object, and a `const fn` still binds to a plain
signature. In exchange a `BindableFunctionPtr` over a `const fnptr` may be called through a `const` place (a field in
a `const fn`, a `const` local, a `const ref` parameter), where one over a plain `fnptr` may not: a bindable holds its <!-- xfail: bindable_call_const_fn_field, bindable_call_const_local, bindable_call_const_ref_param -->
object writable, and a call runs whatever method it was bound to. `bind`'s `obj:` is a hand-off the copy rule judges
(*A copy out of a `const` place stays read-only*): a handle read through a `const` place is bound only onto a <!-- xfail: bindable_bind_const_handle -->
`const fnptr`. Until `0.9.1173` a `const fn` that called its bindable field wrote the bound object, and `bind` kept a
`const Shared` and wrote through it. C++ carried the same hole in `std::function`, whose call is `const`, until C++23's
`std::move_only_function<void() const>`; Rust splits `Fn` from `FnMut`.

**Unbound method references** — `Type::method` (zero-cost). A method lowers to `Class__method(Class* self,
…)`, so it's a function pointer whose **first parameter is the receiver**; the object is passed explicitly:

```kama
@generate(of) type value Vec2 { public int32 x; public int32 y; fn int32 dot(ref Vec2 o) { return this.x*o.x + this.y*o.y; } }
fnptr int32 DotFn(ref Vec2 self, ref Vec2 o);   // receiver is an explicit first param

fn uint8 main() {
    Vec2 u = Vec2.of(x: 1, y: 2);   Vec2 v = Vec2.of(x: 3, y: 4);
    DotFn d = Vec2::dot;            // unbound (`::` = no instance, no binding) — zero-cost
    int32 n = d(self: ref u, o: ref v);
    return 0;
}
```

A **`static fn`** reached the same way is the function itself, with no receiver: `Op f = Plain::twice;` binds it by <!-- test: fnptr_static -->
its own signature, and a receiver-first one does not match it. A generic type's member is reached the same way once <!-- test: fnptr_generic_member -->
the type's arguments are written: `Op t = Through::<int32>::twice;`, `Getter g = Box::<int32>::get;`. A
**constructor** is not a function value: `.` <!-- xfail: fnptr_static_receiver_sig -->
constructs and `::` resolves scope, and C++ takes no constructor's address either, so bind a function that calls it. <!-- xfail: fnptr_ctor -->

**`BindableFunctionPtr<Sig>`** — a callable that *captures* a receiver so you don't pass it each call. Unlike
the zero-cost `fnptr`, it carries an object (opt-in cost) and is **RAII-managed**. It's constructed like any
other object — by its constructor, `BindableFunctionPtr.bind`, whose signature comes from the local it initializes <!-- xfail: bindable_bind_not_local -->
(not `new`: a bindable is a value, and its object is already on the heap behind the pointer you hand in) — and <!-- xfail: bindable_new -->
**the ownership model follows the pointer type you hand in** — no separate keyword:

```kama
fnptr int32 Compare(int32 a, int32 b);   // NB: receiver is HIDDEN here (the inverse of an unbound fnptr)
type value Scaler { int32 k; public ctor make(int32 k){ this.k = k; }
               public fn int32 apply(int32 a, int32 b){ return (a - b) * this.k; } }
fn int32 sub(int32 a, int32 b) { return a - b; }

fn uint8 main() {
    Owned<Scaler>  s  = new Scaler.make(k: 3);     // (constructed as Owned)
    BindableFunctionPtr<Compare> c  = BindableFunctionPtr.bind(obj: s,  method: Scaler::apply);  // MOVE-in (sole owner)
    Shared<Scaler> s2 = new Scaler.make(k: 2);
    BindableFunctionPtr<Compare> c2 = BindableFunctionPtr.bind(obj: s2, method: Scaler::apply);  // RETAIN (shared owner)
    BindableFunctionPtr<Compare> c3 = sub;   // free-function PROMOTION (no object) — so this type "accepts either"

    int32 r = c(a: 9, b: 2);                 // -> Scaler::apply(boundObj, 9, 2) = (9-2)*3 = 21
    return 0;
}
```

An `Owned` `obj:` **moves in** (the bindable becomes the sole owner); a `Shared` `obj:` is **retained**
(refcount; the object lives while any owner holds it). Either way the object is released **by the box it
came from**: the bindable rebuilds that `Owned`/`Shared` and runs its destructor, so the object's own drop, its
allocator and its size are decided in one place. That rebuild uses the allocator's `default` value, so the
box must draw from a stateless allocator (`GlobalAllocator`, or any `Allocator` with a `default ctor`) — a box <!-- test: alloc_size_truth -->
in an arena (`BumpAllocator`) is refused, since a default one would point at no arena. The `obj:` is a box <!-- xfail: bindable_stateful_allocator -->
over a **concrete** type, because the method is named `T::method`. A bare `fnptr` / free
function **promotes** in with a null object — so a `BindableFunctionPtr<Sig>` parameter accepts both free and
bound callables, while `fnptr` stays the zero-cost free-only form. It is **move-only** (it may uniquely own
its object): returning one from a factory transfers ownership; the captured object's destructor runs
**exactly once** when the bindable finally drops.

Because a bound one **owns** its receiver, handing one bindable to another is an ownership transfer and
takes the same marker every other owning type takes: **`give`, and only `give`**. A bare `b = a` is <!-- xfail: bindable_bare_move_needs_give -->
refused — it would leave two handles releasing one object — and **`copy` is refused outright**, in an <!-- xfail: bindable_copy_refused -->
initializer, an argument, a `return` or a payload alike: the <!-- xfail: bindable_copy_arg, bindable_copy_return, bindable_copy_payload -->
handle is type-erased, so whether its receiver is unique or refcounted is only known at run time, and the
compiler cannot decide which of the two a duplicate would need (`Owned` refuses `copy` for the same
reason). Promoting a **free function** is not a hand-off — it transfers nothing — so it takes **no**
marker, and a `give`/`copy` there is refused rather than ignored. Reading a bindable after it was <!-- xfail: bindable_promote_takes_no_marker -->
`give`n is a use-after-move like any other, **including calling it**. <!-- xfail: use_after_move_bindable_call -->
A call through one is one call whether it holds an object or a free function: each argument is evaluated once, so <!-- test: bindable_call_args_once -->
one may be `give`n, and a value an argument builds is built and dropped once.

**FFI**: an `extern fn` may take an `fnptr` type as a param; passing it hands C the raw pointer. C requires an
*exact* function-pointer-type match (incompatible fn-pointer types are a hard error), so when the C callback
signature is one kama's `fnptr` doesn't spell identically — most commonly `const`-qualified parameters —
name the callback via a header `typedef` and **cast** to it at the edge:

```kama fragment
extern "<stdlib.h>";
extern "cb.h";   // typedef int (*CompareFn)(const void*, const void*);
@callerThread fnptr int32 Comparator(UnsafePtr<int32> a, UnsafePtr<int32> b);   // qsort calls back on this thread
extern fn void qsort(UnsafePtr buf, usize nmemb, usize size, CompareFn compar);
...
Comparator c = cmp;
qsort(buf: a.dataPtrMut(), nmemb: 4, size: 4, compar: cast<CompareFn>(c));   // qsort WRITES: the mutable half; cast to the header's fn-ptr type
```

## Exposing to a host — `expose` ✅

`extern` is the *host→kama* direction (kama calls C); **`expose` is the reverse** — it gives a **free
function** a stable, host-callable entry point, decorated with `KAMA_EXPORT` for external linkage that survives
dead-code elimination. **Its C symbol is its module path joined to its name with `_`**: `expose fn tick` in
module `game::sim` exports `game_sim_tick`. C has one flat namespace and kama's modules exist to keep names
apart, so the module travels into the symbol — two modules may each expose `tick`, and neither collides with
the other or with a libc `open`/`time` in the host's translation unit. A **loose file** is in no module, so its
file name qualifies it (`gameplay.kama` → `gameplay_update`), each character C has no letter for written `_`
(`my-app.kama` → `my_app_update`). A file name that gives no C name a host can use that way (a `_` at its edge, a `__`,
which every non-ASCII name gives, or a leading digit) is refused for an `expose fn` without `@linkName`. <!-- xfail: expose_loose_file_edge_, 1expose_loose_file_digit -->
Inside kama an exposed function is an ordinary function of its module: it is exported, imported and called by its
kama name. `_` is the join rather than kama's internal `__`, which C++ reserves in any identifier. **`@linkName("symbol")`** is the one way to fix a
symbol verbatim — Rust's `#[export_name]`, the same attribute an `extern fn` uses to bind one (*FFI — calling
C*) — for a name someone else chose: a plugin API's entry point, an interrupt vector's handler, a host that
already knows the module by `host_tick`:

```kama
// gameplay.kama — a hot-reload module (note: no `main`)
type value World { public float32 time; }
expose unsafe fn void update(UnsafePtr<World> w, float32 dt) { /* … */ }   // dlsym("gameplay_update")
expose fn int32 version() { return 3; }                                    // dlsym("gameplay_version")
@linkName("host_tick") expose fn int32 tick() { return 41; }   // dlsym("host_tick"); there is no `gameplay_tick`
```

(`tests/expose_module_scope.d/` proves two modules' symbols through the linker, `tests/linkname_expose.d/` the
`@linkName`; `tests/support/expose_shared_check.sh` both through `dlsym`.) <!-- test: expose_module_scope -->

- **Native shared library:** `kama build --shared gameplay.kama -o libgameplay.so` (→ `.dylib`/`.dll` per
  platform) builds a `-fPIC -shared -fvisibility=hidden` library where **only** the `expose`d symbols are
  visible. A host `dlopen`s it and `dlsym`s `"gameplay_update"` / `"gameplay_version"` — the reload loop
  (`dlopen`/watch/rebind over `unsafe`/`UnsafePtr`) is an ordinary library, not compiler magic. A `--shared`
  module needs no `main`.
- **WASM:** a normal `kama build --target wasm` run exports each `expose`d function from the `.wasm` module
  (`KAMA_EXPORT` → `EMSCRIPTEN_KEEPALIVE`) — `WebAssembly.Module.exports()` lists `gameplay_update`, and an
  embedder instantiating the module calls it directly — no `--shared` (it is native-only; the web host
  re-instantiates the module). It is not reachable as `Module._gameplay_update` off the generated `.js`, which
  is a program rather than a library (`tests/expose_basic.kama`).
- **The host header.** A build of a program that exposes anything also writes **`<project>.kama.h`** beside its
  output (a loose build names it for the output, less a library's `lib`): the prototype of every exposed
  function and every type they name, generated from the same tables as the definitions, so a host never
  hand-writes a declaration that can drift from the kama signature. The project's own `csources` get it on
  their include path. The `.kama.h` is a name no hand-written header takes, so a project's own `<project>.h` <!-- test: expose_own_header -->
  is never shadowed by it, as cgo's `_cgo_export.h` and Swift's `<Module>-Swift.h` are not. It is plain C (clean C11 and C++17 under `-Wall -Wextra -Werror`, with an `extern "C"`
  guard) and needs no kama header. Each type is spelled for the host: a C primitive as itself and `cchar` as
  `char`; a `type extern value` by its C name, with the header including the file that `extern`s it; a kama
  type by the same module qualification as a symbol (`geo::Vec2` → `geo_Vec2`), **opaque** when it is reached
  through a pointer or `ref` — its layout stays kama's to change; a `type extern enum` by its C name, including
  its header like a `type extern value`; a `type expose enum` as its integer typedef plus one constant per value
  (`geo_Kind_Square = 4`, or `@linkName`'s name for the type); a `fnptr` as a function-pointer typedef; and a layout kama owns and
  promises — `View`/`ConstView`, `InlineArray`, `Simd` — from its real fields (a compiler intrinsic in no module
  is prefixed `kama_`). Two types that would share a host name are refused. The header is regenerated by
  every build, removed by a build that exposes nothing, and never written over a file kama did not generate. <!-- test: expose_host_header -->
- **In a dependency.** A program that reaches a package (it imports any name from it, used or not) links the
  package's `csources`, and every `expose fn` of the package is emitted, from every module, whether the program
  calls it or not: the package's own C may call any of them, as cgo links every `//export` of a package it links. <!-- test: expose_dep_unreached_module -->
  That C includes `<name>.kama.h`, the package's name without its scope, as it does when the package is built alone:
  as a dependency, the build writes the package one of its own, holding the package's `expose fn`s and the types they
  name, where only that package's C finds it. The program's header still declares every reached package's `expose fn`s, <!-- test: expose_dep_own_header -->
  since a host calls them too. A program that reaches none of a package links none of its C, and takes nothing else the package adds to the C command line ([targets.md](targets.md), *`csources`*). <!-- test: csources_dep_unreached -->
- **`type expose value` — a layout kama owns.** A host header can only name a kama value opaquely unless kama
  promises its layout, and the marker is that promise. The header then publishes the whole struct from the kama
  declaration — the pair of `type extern value`, whose layout a C header states:

  ```kama
  @linkName("FrameStats")                       // the host's name for it; otherwise module-qualified
  type expose value Stats {
      public int32 frames;
      public float32 dt;
      public ctor of(int32 frames, float32 dt) { this.frames = frames; this.dt = dt; }
  }
  expose fn Stats frameStats() { return Stats.of(frames: 60, dt: 0.016); }
  ```
  ```c
  typedef struct FrameStats { int32_t frames; float dt; } FrameStats;   /* in the generated header */
  FrameStats game_frameStats(void);
  ```

  The rules follow from what a published layout is. It is a **`value`**, since a resource, view or contract <!-- xfail: expose_value_resource -->
  owns, borrows or dispatches, which C cannot honor. It is **not generic** — a host needs one struct. Every field <!-- xfail: expose_value_generic -->
  is **`public`**, because the header shows the whole struct and C has no `private`; and every field is <!-- xfail: expose_value_private_field -->
  something C can hold — a primitive, a pointer, a `fnptr`, a `type extern enum` or `type expose enum`, another `type extern value` or <!-- xfail: expose_value_field_type -->
  `type expose value`, or an `InlineArray` of those. It is never also `extern`: one side owns a layout. It is <!-- xfail: expose_value_and_extern -->
  built by its constructors and may have methods, like any value; `@packed`/`@align` reach the header. Within
  kama it is emitted under kama's own C name — struct tags never reach the linker, so the host's spelling and
  kama's are the same layout. `@linkName` fixes the host's name, and only on this form, since no other type <!-- xfail: linkname_on_type -->
  has a name a host sees (on an enum, likewise only on a `type expose enum`). Fixture: `tests/expose_value.d/`, <!-- xfail: linkname_on_plain_enum -->
  C building, reading and passing each shape. <!-- test: expose_value -->

**Rules** (checked at compile time — a clear error, never a silent no-op):
- **Free functions — and one type form.** `expose` is not a member modifier; on a method or field it is <!-- xfail: expose_on_method -->
  rejected. On a type it is spelled `type expose value` (below), directly after `type`.
- **C-ABI-safe signature.** A param or return may not be an owned-by-value type — a kama `string`, a <!-- xfail: expose_bad_abi -->
  collection (`DynamicArray`/`FixedArray`/`Map`/`Set`/…), or an `Owned`/`Shared`/`Weak` smart pointer — since RAII /
  refcount state cannot cross a raw C boundary; pass an `UnsafePtr<T>` or an `extern` struct instead. A struct
  passed by value must be a `type extern value` — see *A struct crossing by value* under *FFI*. <!-- xfail: crossing_plain_value_expose -->
- **No generics / no `fn ref T` place-return** (no single concrete C-ABI symbol); **exported symbols are
  unique** across the program, whether kama derived the symbol or a `@linkName` fixed it — and since the `_` <!-- xfail: linkname_dup_expose -->
  join is not injective (`a_b::c` and `a::b_c` meet), two names that produce one symbol are refused, naming both.

**The published header keeps the kama spelling of every parameter name**, while the implementation C
prefixes them (§ *C names*). A C prototype's parameter names are not part of its ABI and may differ from the
definition, and the header is documentation for the host author, compiled in the HOST's macro environment —
which kama cannot see. So a parameter named `near` reads as `near` in the header a Windows host includes,
and a clash there is the host's to resolve, exactly like a clash on an `expose`d field name.

`expose` is distinct from `export` (module public-surface visibility) and `public`/`private` (member
access): three boundaries, three keywords. *(The full 2.0 `expose` — richer wasm module exports and the
scripting-host interface — is future work; the keyword is live today for the C-ABI boundary above.)*

## C names ✅

kama lowers to C, and the C preprocessor is not scoped: a macro from any included header rewrites a
matching identifier anywhere it appears. One generated `<name>.gen.h` carries every `extern` header, so
importing `std::fs` *anywhere* puts the whole OS seam in front of **every** module's names. Measured: 4,708
macros over the shipped header set on macOS, 21,748 over one Windows TU.

**So every name kama owns reaches C in a namespace no header can rewrite.** The registers:

| register | holds |
|---|---|
| `KAMA_…` | kama's macros |
| `kama_…` | what the **compiler** owns — runtime types and their members, emitted members and temps, the prelude's own scope |
| `k_…` | what the **user** owns — fields, variant payloads and union members, parameters, locals, bindings, contract/vtable slots |
| `kF_…` | a file's **private** declarations — `kF_<file>__…`, or `<module>__kF_<file>__…` in a module |
| `kU_…` | the same, for a file whose name C cannot join as it stands — `café.kama`'s `h` is `kU_cafZC3ZA9__h` (below) |
| `kS_…` | a **scoped package's** declarations — `@south/net`'s `who` is `kS_south__net__who`, so two scopes' `net` never meet |
| `<project>__…` | an **unscoped** package's declarations — `geo__area`, `std__collections__DynamicArray…`, `core__println` |

They are disjoint by construction, not by convention: `k_` has `_` at index 1 and `kama_` has `a`, so no
user name can ever produce a compiler-owned spelling. `k`, an uppercase tag and `_` is a prefix kama
**builds** (`kF_`, `kU_`, `kS_`), set apart by its second character in turn. A user name that already starts with `k_` becomes
`k_k_…`, and the mangling stays reversible — strip exactly one `k_`. Two rules close the rest. A project's name
keeps out of `k`, `kama`, anything starting `k_` or `kama_`, and `k` plus an uppercase letter alone or before
`_` ([packages.md](packages.md)), since its `<project>__` prefix would open one of the other registers (a
project `k`'s `x` was `k__x`, which a local `_x` also emits; a project `kF_app`'s `h` would be `app.kama`'s
private `h`). And **a name may
start with `__` but not contain one** — `__` is how scopes join in C, so a type `a__b` in `geo` would be <!-- xfail: identifier_inner_double_underscore -->
`geo__a__b`, module `geo::a`'s `b`. A project's name, a scope and a module segment are held to the same,
since they are joined the same way. **Nor may a joined name start or end with `_`**: beside an edge `_` the <!-- xfail: join_edge_underscore, join_edge_underscore_member, join_edge_underscore_enum -->
join could move, so project `geo_`'s module `x` and project `geo`'s module `_x` would both be `geo___x`, and type
`T_`'s method `m` and type `T`'s method `_m` both `T___m`. The rule holds for every name kama joins: a project, a
scope, a module segment and a declaration's own name — a top-level declaration, a type's or an enum's method,
constructor or constant, and an enum's value or variant, which is joined as its methods are (`Color__Red`; through
`0.9.846` it was `Color_Red`, so `E_A`'s `B` and `E`'s `A_B` met). **A file's name is not held to it**, since no <!-- test: join_edge_underscore_file_, file_name_escaped -->
source writes one: a module is its directory, and an import names modules. Its private names are
`kF_<file>__<name>` when C can join the name as it stands, and otherwise `kU_` and the name with each byte outside
`[A-Za-z0-9]`, and each `Z`, written `Z` and two uppercase hex digits — `café.kama`'s `h` is `kU_cafZC3ZA9__h`,
`app_.kama`'s `kU_appZ5F__h` — so any name a file system holds builds, and two names never meet (`café` and `cafè`,
`my-app` and `my_app`). Through `0.9.1073` every other character was `_`, and from `0.9.829` a name that left an edge
`_` or a `__` was refused, which every non-ASCII name does.
**And a joined name may not start `kama_`**, the compiler's register, which is what keeps a <!-- xfail: reserved_kama_type, reserved_kama_function, reserved_kama_static, reserved_kama_comptime, reserved_kama_method, reserved_kama_ctor, reserved_kama_type_constant, reserved_kama_value, reserved_kama_variant -->
tagged enum's tag type, `<Enum>__kama_tag`, clear of its variants. A local, a parameter, a field and a
binding are `k_<name>` and joined to nothing, so `__ok`, a field `a_` and a local `kama_x` stay legal. <!-- test: reserved_kama_bindings_ok, enum_c_names_meet -->
Every name kama chooses on a type is in that register, `<Type>__kama_<what>`: its destructor (`~T()` is
`T__kama_dtor`), a copy kama writes (an enum's, an `InlineArray`'s, a handle's), its vtable, a contract's table
for it (`T__kama_as_C`), an operator's function (`T__kama_op_add`), a graph-serde helper and the tag type. So a
member may be named `dtor`, `vdrop`, `vtable` or `op_add` (through `0.9.847` kama's names were `T__dtor` and the
rest, which a member of that name met). What a type's author writes keeps the author's lane: a resource's `ctor <!-- test: kama_lane_meets -->
copy` is `T__copy`, and a method `@generate` derives is `T__equals`, a member like any other.
**A generic instance is named in that register too**, its arguments bracketed as the source brackets them: `Pair<int32>`
is `Pair__kama_of__int32__kama_end`, `Map<K, V>` joins its arguments with `__kama_and__`, and a generic function's
instance, an enum's, a contract's and an intrinsic's (`InlineArray<int32>#(4)`) are spelled the same way. Three markers,
not one, so `A<B<C>, D>` and `A<B<C, D>>` differ in where `and` and `end` fall. Through `0.9.849` an instance was
`Pair_int32`, a `_` join of names a user can spell, so a plain type `Pair_int32` was that instance, as was a template
`P_int32<bool>` beside `P<int32, bool>`, and `Box<Point>` met a plain type's method `Point`. <!-- test: instance_key_meets -->
With all three rules, every run of underscores longer than one in a C name is exactly one join, and `kama demangle`
reads it one way. The one place that rule meets C is the declared
surface: an `extern fn` whose C name has `__` inside it is bound with `@linkName`.

**The declared C surface keeps its spelling**, because code on the other side depends on it: `extern fn`
names, `type extern value` fields, `type expose value` / `expose enum` fields and values, and the parameter
and type names in a published host header (§ *Exposing to a host*), where an instance is still `ConstView_int32`.

None of this reaches a human: a diagnostic, a hover, a `kama query` answer and an editor completion all
show the name as written.

**Where one does reach you, `kama demangle` turns it back.** Three things read names straight out of the
binary and cannot be taught otherwise — a debugger, a C compiler's own output under `--keep-c`, and a
crash log or `objdump`:

```sh
kama demangle app.kama -- kF_app__Pair__kama_of__int32__kama_end__make     # -> Pair<int32>::make
kama demangle app.kama -- kS_south__net__who           # -> @south/net::who
```

It is a subcommand rather than a name map written beside the build, because a map is a record and a
record can diverge from the binary being debugged — a stale one renames a frame to something plausible
and wrong, silently. It runs the front end, because the reverse of
`std__collections__DynamicArray__kama_of__int32__kama_and__kama__GlobalAllocator__kama_end` is `DynamicArray<int32>`,
and the argument spellings (and the dropped default) live in the resolved program, not in the text of the name.
An instance no table holds still reads by its markers alone. Names are rewritten in place, so a whole line of C survives its
surroundings, and stdin is read as a batch so one process serves a whole debug session.

The **reversibility rule above is what makes it possible**: strip exactly one `k_`. Only a token no
table claimed is stripped, because a declaration's own leaf was never prefixed — a type the author
called `k_Box` in `kk.kama` is emitted `kF_kk__k_Box` and demangles to `k_Box`, while a local called
`k_near` is emitted `k_k_near` and demangles to `k_near`.

Values are a separate matter from names: `kama demangle --lldb-init` prints the command that loads the
LLDB formatters shipped beside the runtime headers, after which a `string` inspects as its text and an
`Optional` as `Some(…)`/`None` rather than as the lowering.

**`--table` prints every name at once.** Each name the program emits that reads differently in kama gets one
`<C name>\t<kama name>` line. An editor reads the table once per debug session, so a local's type shows
`DynamicArray<int32>`, as its frame does. The list comes from the C the analysis writes, which is the C a build
compiles, not from a binary's symbol table: a symbol table lists no types, and an MSVC image has none at all.

**The build mark** is how a tool knows a binary is kama's without reading its symbols.
- **What it is:** every program whose `main` is kama's carries one: `0xFF`, then `kama build:` and the compiler's
  version as `kama --version` prints it, NUL-terminated and padded to 16 bytes.
- **Where it sits:** in a section of its own, `.kama` on ELF and PE, and `__kama` in the `__DATA` segment on Mach-O.
- **How it is read:** by the section's name and the magic, as Go's `debug/buildinfo` finds `.go.buildinfo`. The VS
  Code extension reads it this way before it rewrites a session's names, and `strings -a <binary> | grep 'kama
  build:'` reads it by hand.
- **Why it survives a release build:** `main` reads its first byte, which keeps it through every linker's
  section GC, so it is in debug and release builds alike.
- **What has none:**
  - a library with no `main`, because the program it ends up in is not kama's;
  - a wasm build;
  - an Android app, which is a library the OS loads;
  - a bare-metal image, whose linker script places every section.

**The residual, stated.** kama compiles headers it has never seen, so a user's own `extern "<vendor.h>"`
could in principle define a macro spelled `k_…`, `kF_…` or `kama_…`. `tools/check-c-names.sh` holds the line for
the surface kama ships and the system headers its seam pulls in, re-measured wherever the suite runs —
because a macro surface moves with every SDK release. A vendor header that squats on kama's registers is
the one case this rule cannot close, and it is a bug to report rather than a hazard to live with.

## Control flow ✅

`if/else`, `while`, `do/while`, `for`, `foreach`, `break`, `continue`, `return`; the full operator set
(`+ - * / %`, bitwise, shifts, comparisons, `&& || !`, ternary `?:`), assignment ops (`= += …`), `++`/`--`,
casts. Branching on an enum is done with **`match`** (see Enums & `match` below); arbitrary-integer branching
is done with `if` / `else if`. There is no `switch` statement: `match` on an enum, `if`/`else if` on an integer — one construct per concept (GOALS 4). A value pattern (`case 1:`) and a `match` over an integer, a string or a bool are refused, naming that rule. <!-- xfail: match_integer_pattern, match_integer_subject -->
An assignment used as a value (`a = b = mk()`, `R m = (b = mkR())`) is refused when what it stores has a drop: it <!-- xfail: assignment_owning_value_used -->
would have two owners. Whether a number's assignment is a value is not yet ruled (KR-682).
`&&`, `||` and `?:` evaluate an operand only when the result needs it, so `n > 0 && a[0].isEmpty()` never
indexes an empty `a`, and the arm `?:` does not choose never runs — its calls, its temporaries, its drops. <!-- test: short_circuit_hoist -->

**`break` and `continue` act on the innermost `while`, `do`, `for` or `foreach`.** A `match` is not a loop, <!-- test: match_arm_break -->
so a `break` in one of its arms leaves the loop around the `match`, and outside any loop either word is an <!-- xfail: match_arm_break_no_loop, break_no_loop, continue_no_loop -->
error:

```kama fragment
while (true) {
    match (queue.next()) {
        case Some(value: job): { run(job: job); }
        case None: { break; }               // leaves the `while`, not just the `match`
    };
}
```

**A loop's condition and a `for`'s update hold no `break` or `continue` of their own.** One written there, in a `match` <!-- xfail: loop_head_jump -->
arm, would leave a loop the reader cannot name: kama has no labels, and the loop the header belongs to has not started
its pass. It is an error, as an unlabelled one in a `while` condition is in Rust (E0590); write the test in the body, <!-- xfail: loop_head_jump -->
`while (true) { … if (!c) { break; } … }`. A loop written inside the header is the target of the jumps inside it. <!-- test: loop_head_inner_jump -->

**A `for` clause means what the same statement means in the body.** A counter that owns (`for (string s = first(); …; …)`) <!-- test: assign_owning_drop -->
is dropped when the loop is left, by any exit; an update that stores into a place that owns drops what the place held, and
one that discards a value that owns drops it; `continue` runs the update. A store anywhere does the same: a `match` arm
written without braces, `case None: s = next();`, is the statement a braced arm would hold.

In a `parallel_for` body, `continue` ends that element's pass. `break` and `return` are errors there: the <!-- test: parfor_continue -->
elements run on several workers at once, so there is no rest of the loop to skip, and the body does not run <!-- xfail: parfor_break, parfor_return -->
in the enclosing function. A loop nested in the body is an ordinary loop.

**A `void` function's `return` takes no value**, wherever it sits, a block arm of a value `match` included, and a <!-- xfail: void_return_value, void_return_value_match_arm, void_return_value_interpolated -->
destructor's likewise. `return g();` is refused even when `g` is itself `void`: the one spelling is `g(); return;`. <!-- xfail: void_return_void_call, dtor_return_value -->

**Every branch and loop body must be braced.** `if`, `else`, `while`, `do`, `for` and `foreach` each take a
`{ … }` block — never a bare statement, and never an empty `;`:

```kama fragment
if (n > 0) { return 1; }        // ok — and a one-line body is fine, the rule is about the braces
if (n > 0) return 1;            // ERROR: the body of `if` must be braced
if (n > 0);                     // ERROR: binds the branch to nothing
```

A bare body is where `goto fail;`-shaped bugs live: a later edit adds a second statement, it indents as
though it belongs to the branch, and it does not. kama has no whitespace rule to fall back on, so the brace
is the only thing that can carry that meaning — requiring it makes the bug unrepresentable. The rule is
about **braces, not line breaks**: `if (x) { return; }` on one line stays legal, because a braced body
cannot silently acquire a second statement.

The one exemption is **`else if`**. The `else` arm accepts a block *or* another `if`, so a chain stays flat:

```kama
fn int32 rank(int32 n) {
    if (n > 100) { return 4; } else if (n > 10) { return 3; } else { return 0; }
}
```

That `if` **is** the branch — it cannot grow a sibling statement the way a bare body can — and requiring
`else { if (…) { … } }` would nest every chain for no safety gain. `scope`, `parallel_for` and
`match` are unaffected: they already require a block (a `match` arm's `case P: expr;` is an expression, not
a statement body).

**Unreachable code is an error.** A statement after one that never completes is refused, naming what leaves: <!-- xfail: unreachable_code -->
a `return`, `break` or `continue`; a `panic`; a loop that cannot exit (`while (true)`, `for (;;)`,
`do … while (true)`) with no `break` out of it; or an `if`/`else` or `match` whose every branch does one of those. Reachability is read off the structure, never off a
folded constant, so `if (true) { return 0; }` followed by code stays a debug early-out, as in Java; a `break` from a <!-- test: unreachable_structural -->
`match` arm inside an expression leaves its loop as any `break` does; and a value-producing `match` arm may end in
any of them, since it yields nothing.

```kama fragment
while (true) { if (done()) { return give xs; } step(); }
return give xs;     // ERROR: the `while (true)` above has no `break`, so nothing after it runs
```

Dead code is bug-shaped — Apple's `goto fail` (CVE-2014-1266) was a duplicated jump that left a certificate check
unreachable — and a checker that judged it would report mistakes in code that cannot run. Java and Zig refuse it
too; Go accepts it and leaves it to `vet`; Rust, Swift, C# and Kotlin warn.

**kama has errors only, never warnings.** A diagnostic refuses the program, or it is not printed. A warning is the
compiler saying it does not believe its own output: the code is wrong, and should not build, or it is fine, and
saying otherwise is noise. Treating warnings as errors does not repair that; it ties a build to one compiler's lint
set, so a newer compiler's new warning breaks code that was correct yesterday — which is why Rust discourages
`#![deny(warnings)]` in a library and caps the lints of dependencies, and why distributions patch `-Werror` out of C
packages. Every language with warnings also grows a second language to silence them (`#[allow]`, `#pragma`,
`@SuppressWarnings`). An error in kama is a rule of the language, stated here with a fixture, so it changes only when
the language does. Advice that is not a rule — an import the package does not declare — is an editor hint from the
language server, never a line on stderr.

### How far an expression may go

kama accepts or refuses a source the same way on every machine: the answer does not depend on the host's stack, on
`ulimit`, or on which C compiler is installed, and `kama check` and `kama build` give the same one. Three limits say so,
each with a message that names it:

- **A chain holds at most 10,000 links on its deepest path** (<!-- test: xfail/expr_chain_too_long -->). Each operator,
  call, member access or index is a link, so `a + b + c` is two and `x.f().g()` is four, and so is each `else if` of a
  ladder. The count passes through parentheses, arguments and bodies, so a chain inside a chain adds to it, and two
  chains side by side do not. A ladder past 64 arms lowers to one C `if` an arm, which every C compiler reads at any
  length (<!-- test: else_if_ladder_flat -->; `tools/check-ladder-limit.sh` builds 10,000 arms and refuses 10,001).
- **An expression nests at most 400 levels in the C it lowers to** (<!-- test: xfail/expr_nest_too_deep -->,
  <!-- test: expr_nest_limit -->). A chain past 64 links lowers flat, one C temporary or statement a link, so this limit
  does not reach it and it costs linear time (<!-- test: expr_chain_limit -->), and means what the nested form means
  (<!-- test: expr_chain_flat -->). The exception is a chain of calls that return a place, since a copy of a place is
  not that place: about 130 of those. Each temporary sits in the function's frame, so a very long `string` chain can
  overflow a small stack when it runs, as a large local array can: wasm's default 256 KiB holds 6,000 terms and not 8,000.
- **The parser's stack holds 1,200 grammar symbols** (<!-- test: xfail/parser_stack_depth -->): about 290 nested calls
  or 1,180 nested blocks.

Past any of them, split the expression across statements or move the inner part into a function.

## Type declarations — `value` / `resource` / `view` / `contract` / `enum` / `intrinsic` ✅

Every type declaration is introduced by the **`type` marker** followed by a *kind* — parallel to `fn` on
every function, so declarations are greppable and self-describing:

- **`type value Name { … }`** — owns nothing, **copies** freely (a `memcpy`; no hidden shared refs). Sealed
  (no `virtual`/`abstract`/`final`), no destructor. Fields default **private**; mark a field `public` per
  field (a `value` with all-public fields is a plain-old-data struct). Because it copies, a `value` may hold
  no `resource` — not an owning one, and not one that owns nothing but has identity (an `Atomic<T>`, a token),
  directly, in an enum payload, or through a generic instance: copying the holder would make two of it.
  <!-- xfail: value_owns_resource, value_holds_move_only, value_holds_move_only_enum, value_holds_move_only_generic -->
- **`type resource Name { … }`** — owns something, or has identity: **move-only**, RAII-dropped. Fields are
  **private only** (ownership stays encapsulated). An empty `type resource Token { }` is a valid move-only
  identity/token. Extensible variants add a qualifier after `type`: `type virtual resource`, `type abstract
  resource`, `type final resource`.
- **`type view Name { … }`** — a non-owning, **stack-only borrow** (a slice/span; C# `ref struct`). It
  **copies** like a value (inline, no dtor) but owns nothing and is a **second-class borrow**: the escape
  check forbids it as a field of anything but another view, a collection element, a `static` or a box — a type
  that holds one is a view itself (*Views compose*) — and allows it as a **return only
  when it borrows `this` or a `ref`/view parameter** (the same structural rule as a `ref T` place-return — no
  lifetime tracking). A **local** of the kind must root in a `borrow` window or a by-value view parameter,
  and its host is frozen for that window's extent, so it cannot outlive the storage it views — see *Slices /
  spans* for the window rule. A view is also never a `ref`/`out` parameter: it is already a borrow. A view may **not**
  own a resource field, and its fields are **private only** (its raw `UnsafePtr<T>` must not leak). It **may** declare <!-- test: borrow_view_closes -->
  a `~dtor`, which **closes its window** rather than freeing anything — see *The window* — and such a view passes
  only `ref`/`const ref`, the one exception to the rule two sentences up. A view's **conformance is checked at the
  `implements` site**: it may not implement a contract whose `ctor` **member** constructs the implementer from <!-- xfail: view_contract_ctor_infallible, view_contract_ctor_escape -->
  parameters that carry no borrow (no `UnsafePtr<T>`, no `ref`, no view) — such a constructor could only borrow one
  of its own locals, so no body could satisfy it. A member taking something borrowable is fine, and an
  *instance* method returning the self-type is always fine (it borrows the receiver, like `View.slice()`).
  The check is a signature-level pre-filter for what no body could satisfy, not a replacement for the
  body-level escape check; it is also necessarily partial, since a **marker** contract declares no members at
  all (its factory lives in the impl) and stays caught later, at the boxing site. The flagship is the stdlib
  `View<T>`; the kind is general (`type view StridedView<T>`, `Grid2D<T>`, …). See *Collections & strings*
  for `View<T>`.
- **`type contract Name for <kinds> { … }`** — a public-only guarantee (an interface); signatures only, no
  bodies, no fields, no dtor. A `ctor` **may** be required (a conformer has to supply that constructor),
  which is what lets a bound construct: `T.parse(text: …)`, and so may a `comptime` constant, which a bound reads
  as `T::NAME`. Types satisfy it via `implements`; it may refine
  another with `implements` too (`type contract Animated for value, resource implements Drawable { … }` — a
  conformer must supply Drawable's methods as well, and dispatch through `Animated` reaches them).
  The **`for` clause is mandatory** and names which kinds may implement the contract — see below.
- **`type enum Name { … }`** — a plain set of variants or a tagged union. See *Enums & `match`* below; it
  takes the same `implements` clause as every other kind.
- **`intrinsic`** — the kind a **built-in** is (`int32`, `float64`, `bool`, `char`, `string`). The language
  declares these, so no program writes `type intrinsic`; the word appears only in a contract's `for` list
  (`for value, intrinsic`).

**`type adapter <targets> implements C { … }`** is not a kind: it declares no type. It writes contract `C`'s
conformance for types declared elsewhere — a built-in, a std type, another package's type, one generic
instance, or a generic's every instance — in the module that declares `C`, one block for a whole **set** of
targets. See *`type adapter`* below.

The full model + rationale is in [TYPE_MODEL.md](TYPE_MODEL.md). The kind words `value` / `resource` /
`view` / `contract`, and `adapter`, are **contextual, not reserved** — because they appear only right after
`type` (and `intrinsic` only in a contract's `for` list), they remain ordinary identifiers everywhere else
(`int32 value = 5;`). `enum` is the one kind word that IS a
reserved keyword, for the historical reason that it predates the `type` marker; that costs nothing, since
nothing else could be spelled there. The qualifiers `virtual` / `abstract` / `final` are reserved words;
`type` itself is contextual (below).

**`type` may still NAME a binding** — a field, a local, a module `static`, a parameter or a method — and
be read, written and passed like any other name. It is a **contextual keyword**: it leads a declaration
only where a declaration can begin, and is an ordinary identifier everywhere else. That puts it beside
`copy`/`give`/`truncate`/`default`/`base`, and beside the kind words above.

This exists for the FFI and could not be worked around there: `webgpu.h` calls a field `type` in four
structs, and **an `extern` struct emits the literal C name**, so unlike a function — whose kama binding is
simply renamed — the field is assigned BY NAME and renaming it emits the wrong C. Omitting it is not a
lesser evil: the field then holds 0, and 0 *is* `WGPUBufferBindingType_BindingNotUsed`, so an explicitly
built bind-group entry for a uniform buffer or a sampler is **inert** rather than under-specified.

```kama fragment
type extern value WGPUBufferBindingLayout {
    public UnsafePtr nextInChain;
    public uint32    type;              // the literal C name — no escape, no rename
    public uint32    hasDynamicOffset;
    public uint64    minBindingSize;
}
b.type = WGPUBufferBindingType_Uniform;

fn void configure(uint32 type) { … }    // and it reads as an ordinary name everywhere else
configure(type: WGPUBufferBindingType_Uniform);
```

### The contract `for` clause — which kinds may implement it ✅

A `type contract` **must** declare its implementers: `type contract C for <kinds> { … }`. The clause takes
any combination of the **five implementable kinds**, comma-separated, meaning *any of these*:

```kama fragment
type contract Rankable for value { … }                             // one kind
type contract Iterator<T> for value, view, resource { … }          // a borrowing iterator is a view, a
                                                                   //   generating one is a value, and one
                                                                   //   that OWNS its source is a resource
type contract Hashable for value, resource, enum, intrinsic { … }  // anything that can be a Map key
```

`contract` is **not** among them: a contract implementing a contract is *refinement*, a different axis,
already spelled by `implements` on the contract itself. The separator is a comma and only a comma — `+`
was rejected because it means **conjunction** in a generic bound (`<K: Hashable + Equatable>` = satisfy
all) and would mean **disjunction** here, one symbol with opposite senses.

Every kind is enforced, and each is judged as what it was declared, not as what it lowers to: a
`type view` codegens like a `value` (same layout, same copy) but implements as a **view**, so a contract
that does not name `view` rejects it. `@generate`-synthesized conformances go through the same gate — a
`@generate(Serializable) type value` needs `Serializable` to name `value`.

Widening a clause is a **non-breaking** change and narrowing one is not, so state the kinds a contract is
*for*, not merely the ones implementing it today: the clause is a design statement, and a set narrowed to
the current corpus is easily narrower than the contract's audience. `Real` names `value` alongside
`intrinsic` for exactly that reason — nothing but `float32`/`float64` implements it yet, and a
user-defined soft-float value type is what it exists for.

*(`for both` is gone. It named an arbitrary pair the moment there were more than two kinds.)*

### What an `implements` clause is checked against ✅

An `implements` clause is a **promise about signatures**, and every part of it is verified at the
declaration — not at the call sites, and not by the C compiler:

- the member **exists**, and is **`public`** (a contract is a public guarantee; a private method
  satisfying it would be reachable through the contract but not by name);
- its **return type** matches the member's, including a `ref T` / `const ref T` place-return — exactly,
  in both directions;
- each **parameter type** matches, and so does the **arity**, each parameter's `ref`/`out`, and each
  parameter's **label** — kama call sites are label-based, so the label is part of the call surface the
  conformance promises, not decoration;
- the **receiver** matches: a contract member may be declared `static fn` (`Hasher::finish` is
  zero-state, so `H::finish(raw)` monomorphizes to a direct call), and `static` must then agree on both
  sides. A required `ctor` is exempt — one is static by construction. A static member is called on a TYPE: <!-- test: contract_static_member -->
  it has no receiver, so a contract value cannot dispatch it and has no slot for it, and `h.finish(raw: 5)`
  through a value is refused, naming the `T::finish(…)` spelling; <!-- xfail: contract_static_through_value -->
- each **required constant** is met. A contract may require one — `comptime string extension;`, of any type a <!-- test: contract_required_const -->
  `comptime` holds — and states no value for it: each implementer gives its own, so there is no default to inherit. <!-- xfail: contract_const_default -->
  The implementer declares a `public comptime` member of that type; a missing one, one of another type, a private <!-- xfail: contract_const_missing, contract_const_wrong_type, contract_const_not_public -->
  one and a field of that name are each refused. A refinement requires its parent's constants too, and a type <!-- xfail: contract_const_field -->
  missing one is told once, naming the contract it wrote. A generic reads it through its bound as `T::extension`, resolved <!-- xfail: contract_const_refined_missing -->
  per instance, and reads no constant its bound does not require. Like a static member it is the TYPE's, so it has <!-- xfail: contract_const_unproven -->
  no vtable slot: a contract value does not know which type it holds and reads none (`f.extension`), and <!-- xfail: contract_const_through_value, contract_const_through_contract -->
  `Format::extension` names a requirement, not a value. `.` on a value reads a field, never a constant, through a <!-- xfail: comptime_const_dot_read -->
  bound as on a concrete type; and a contract value has no fields at all; <!-- xfail: contract_value_no_field -->
- **`const fn`** on the member is honored, and so is **`const`** on a parameter. Only in one
  direction: an implementation may be *more* const than the member asks, which widens where it can be
  called and breaks nothing.

Matching is on the **resolved** type, so an alias, an import spelling, or a generic contract's
substituted parameter (`Iterator<T>` implemented at `T = int32`) compares equal — what differs is what
the two would lower to.

This applies to every kind that can conform, including an `enum`'s conformance and a `type adapter`
block's, to a contract-declared **operator** (`int32 operator+(int32 rhs)` — the generic-math bound
shape), and to a conformance that dispatches only statically. A **`@viewable`** contract is the one
exception: it emits no vtable and no fat-pointer type, so its members are nominal markers rather than
slots — `Iterable<T>` declares `fn Iterator<T> iterator()` and every container correctly returns its own
concrete iterator type.

**`override` keeps the same promise, and is checked the same way.** A derived method stands in for the
base's through the base's slot, so its signature must match in every position above. It is **not**
covariance-aware: a derived return type would be a language feature with its own rules and its own
lowering, and accepting "any subtype" here would let a hierarchy promise what the vtable cannot keep. It has to be checked here: a
contract's vtable slot is filled with a **cast**, so a mismatch is invisible to the C compiler at the
declaration and surfaces — if at all — at a use site, naming mangled types the author never wrote. A
mismatched member reached *through* the contract does not fail, it silently does the wrong thing
(returning `int64` through an `int32` slot yields the low 32 bits).

```kama
type value Counter {
    int32 value;                                     // fields are private by default
    public ctor make(int32 start) { this.value = start; }   // named ctor (`public` to call from outside)
    public fn void add(int32 n) { value = value + n; } // method (implicit self)
    public fn int32 get() { return value; }
}
fn uint8 main() {
    Counter c = Counter.make(start: 40);   // stack value — dot-on-type construction, not `new`
    c.add(n: 2);                            // a `value` copies on hand-off
    return 0;
}
```

Fields, methods (take an implicit `self`), named constructors, field initializers (run in the ctor),
`this.field`, `obj.method(args)`. Lowers to a `struct` + `Counter__method(Counter* self, …)` functions.
Members are **private by default**; `new` is reserved for the heap (`Owned`/`Shared` element construction), so
a stack value uses `Counter.make(start: 40)`, not `new Counter.make(...)`. A constructor may also be called
**inline in a call argument** — `f(x: Counter.make(start: 5))` — it materializes a temporary passed by value (a
`value` copies, a `resource` moves); use a local for a `ref`/`out` parameter. On a **generic** type the argument
position pins the instance just as a declaration does: the parameter's type is the destination
(`take(b: Box.empty())` at a `Box<int32>`), and with no destination the constructor's own arguments bind its
type parameters (`generic(b: Box.of(v: x))`, `Box.of(v: 8).get()`). With neither, the constructor is refused as <!-- test: generic_ctor_arg_infer -->
the mistake, the receiver of a method call included ("cannot tell which `Tag` to construct"). <!-- xfail: generic_ctor_uninferable, generic_ctor_uninferable_receiver -->

`new` builds an **enum** on the heap with the variant's own spelling — `Shared<Geo> g = new Geo::Circle(r: 4);`
(and `new Geo::Point()` for a payload-less one). <!-- test: new_enum_variant --> A value is never converted into
a heap handle over its own type: `Shared<Pt> p = Pt.make(x: 1)` and `Shared<Geo> g = Geo::Circle(r: 4)` are
compile errors that name `new`, in every position a handle is bound, a named value handed with `give` included <!-- xfail: heap_handle_bare_value, heap_handle_give_value_init, heap_handle_give_value_init_shared -->
(`Owned<Probe> o = give p;`, which through `0.9.1071` reached clang as a local's initializer). A value already made is
boxed with `new give p`, or `new copy p` for a plain value (*Allocator-aware `new`*).
(Boxing a value into a handle over a **contract** — `Owned<Hashable> h = 20`, `Owned<Error> e = ParseError.of(at: 3)`
— is a different operation, and legal: the value moves onto the heap, or is copied there, as any by-value hand-off
moves or copies it, and the handle drops it. It happens wherever a handle is bound — a local, an assignment, a
`return`, a `match` or `?:` arm, a field initializer, an argument, a variant payload. <!-- test: into_handle_every_position -->
A `?:` arm may not move a named value into the box, as no arm may move one. <!-- xfail: into_handle_ternary_move -->
A handle with its own allocator is filled with `new(allocator: …)` instead — `new(allocator: a) give v` for a value already
made, <!-- xfail: new_value_bare_stateful --> since a value boxed in place comes from the
global heap. <!-- xfail: into_handle_arena_box -->)

A type that owns a heap resource (a collection, an `Owned`/`Shared`/`Weak`, or another `resource`) is
declared **`type resource`** and is move-only:

```kama
import { std::collections::DynamicArray };
type resource Buffer {
    DynamicArray<uint8> data;                                // owns heap → resource; fields stay private
    public ctor make(int32 n) { this.data = DynamicArray.empty(); }
    public fn isize size() { return this.data.length(); }
}
```

A `value` that transitively owns a resource is a **compile error** ("declare `type resource`"), and a `~dtor` <!-- xfail: value_owns_resource -->
is allowed only on a `resource` (`~dtor` ⟺ `resource` — a `value` owns nothing to free).

**A kind that follows the type's parameters — the kind clause.** A generic type that owns nothing of its own
holds whatever its argument holds, so its right kind depends on the argument: `Pair<int32>` should copy as its
bytes and sit inside a `type value`, and `Pair<string>` should move and drop its strings. A **kind clause** after
the name says so:

```kama
type resource Pair<T> value when [T: value] {
    T a;
    T b;
    public ctor make(T a, T b) { this.a = give a; this.b = give b; }
    public const fn const ref T first() { return this.a; }
}
```

The declaration is a `resource`, and it is checked as one for every instance (its fields stay private). Each
instance whose condition holds is a **`value`** instead: copied as its bytes, with no destructor and no copy
constructor, and not `Copyable` by declaration (that contract is a resource's; a value satisfies the bound by its
kind). So a `~Pair()` and a `ctor copy` belong to the resource instances alone, and a conditional
`implements Copyable<This>(bare: give) when [T: Copyable<T>]` beside the clause serves them. <!-- test: kind_clause_value_instance, kind_clause_bounds -->
The clause narrows a `type resource` and nothing else; its word is `value`; the type is generic; and each condition
is `P: value` over one of its own type parameters. A value is sealed, so the clause takes no `extends`, `virtual`,
`abstract` or `final`. <!-- xfail: kind_clause_on_value, kind_clause_word, kind_clause_not_generic, kind_clause_bound, kind_clause_param, kind_clause_sealed -->
A value instance must own nothing: a field the clause's parameters do not decide (a `string name`) is refused at the <!-- xfail: kind_clause_owning_field -->
first instance the clause makes a value. A resource instance (`Pair<string>`) is a resource everywhere, so a `type value` may not hold it. <!-- xfail: kind_clause_resource_instance_in_value -->
An `enum` needs no clause: its kind follows its payloads by nature (`Optional<int32>` is a value,
`Optional<string>` a resource), and an `InlineArray` and an `InlineStorage` follow their element the same way. C++
makes the same property conditional (`inplace_vector<T>` is trivially copyable exactly when `T` is), as do Rust
(`#[derive(Copy)]` emits `impl<T: Copy> Copy`) and Swift (`extension Box: Copyable where T: Copyable`); each makes
the cheap property the conditional one over an owning base, which is the clause's shape.

**`value` is a structural bound.** Beside `default`, `value` asks of an argument what a kind clause asks: does it
own nothing? It holds for a primitive, a raw pointer, a `type value`, a value instance of a kind clause, an enum
whose every payload is a value, and an `InlineArray`/`InlineStorage` of values; not for a `string`, a heap
collection, a smart pointer, a `resource`, a `view` or a contract (both borrow). It gates a member or a
conformance (`fn int32 width() when [T: value]`) and bounds a type parameter (`fn void f<T: value>(T x)`), where
the body may then copy a `T` as its bytes. <!-- test: kind_clause_bounds --> <!-- xfail: value_bound_owning, when_value_method_owning -->

**A kind word names no type.** `value`, `resource`, `view`, `contract`, `adapter` and `intrinsic` say what a type
is, so none of them names a type or a type parameter: `type value value { … }` and `type contract resource for
value { }` built through `0.9.687`, and would make `[T: value]` mean two things. As a field, binding or parameter
name each stays legal — `Result::Ok(value: x)`. <!-- xfail: kind_word_type_name, kind_word_contract_name, kind_word_type_param -->

## RAII / destructors ✅

A `~Type()` destructor runs deterministically at scope exit, in reverse construction order, on every path
(block end, early `return`, `break`/`continue`). Destructible fields are destroyed in reverse declaration
order, after the destructor's own body — and a `return` in that body ends the body, not the destruction: the <!-- test: dtor_return_drops_fields -->
fields, and a base's destructor after them, still run. No GC; allocation/deallocation is predictable.

A jump out of the middle of an expression is one of those paths. When a `match` arm used as an operand ends in <!-- test: inflight_jump_drops -->
`return`, `break` or `continue`, the jump drops what the expression had already built for the operands before it,
newest first, and nothing it had not built: a local whose own initializer the jump leaves holds nothing yet, as a
`slot` holds nothing.

## Construction ✅

**A constructor is a named factory that returns a fully-initialized object, or an error.** There is exactly
one kind, spelled `ctor` (no `fn`, no `static` — it is implicitly type-associated), and *everything* is one,
including deserialization and copying.

```kama
type resource Buffer {
    UnsafePtr<uint8> data = null;                                  // a field default states the empty value
    int32 size;
    public ctor make(int32 size) { this.size = size; }        // the value under construction is `this`
    public ctor withCapacity(int32 n) { return Buffer.make(size: n); }   // reuse = an ordinary call
}
fn uint8 main() {
    Buffer b = Buffer.make(size: 8);          // dot-on-type: construction
    Owned<Buffer> h = new Buffer.make(size: 8);   // `new` composes — heap, an owning handle
    return 0;
}
```

- **Dot-on-type is construction, and only that.** `Type.name(…)` constructs; `Type::staticFn()` and
  `Enum::Variant(…)` keep `::`. So `.make(` greps for construction and catches nothing else. There is **no
  nameless `Type(…)` call form** for a kama type — it silently dropped its arguments, and it is a hard
  error in every position (`Type(…)`, `new Type(…)`, `try new Type(…)`, `new(allocator: a) Type(…)`, and a
  reassignment `x = Type(…)`) — a `type extern value` included, which kept that spelling as by-name aggregate
  init until it gained constructors. A generic ctor
  puts the turbofish on the **type**: `T::<Args>.make(…)`. A primitive has **no constructors of its own**: those its <!-- test: prim_ctor_through_bound -->
  contracts supply are the contract's, named with it — `Parseable::<int32>.parse(…)`, or `T.parse(…)` under a bound <!-- xfail: prim_ctor_bare, prim_ctor_bare_user -->
  (*`type adapter`*) — so `int32.parse(…)` is refused naming that call, and a name no contract supplies, or a member read, is refused as such. <!-- xfail: prim_ctor_missing, prim_member_read -->
- **Nothing is constructible by default.** A type with no `ctor` and no `of`/`zero` opt-in cannot be built, <!-- xfail: no_ctor_value, no_ctor_new, no_ctor_resource -->
  and the diagnostic is context-aware: it offers `of`/`zero` only for a transparent `value` (all fields
  public), never for a `resource`.
- **A constructor builds its value where it will live.** A declared local (`Buffer b = Buffer.make(…)`), a <!-- test: construct_in_place -->
  `new` block, a field under construction (`this.b = Big.make(…)`), a field initializer, a returned value and a
  `match` arm each hand the ctor their storage, so a large `type value` costs one copy in its own place rather <!-- test: construct_fallible_in_place -->
  than two or three (`tools/check-construct-frame.sh`). A fallible ctor builds in the `Ok` payload of the
  `Result` it is handed. An argument that reads the object being built (`this.c = Big.copyOf(src: this.b)`) is
  the exception: that value is built apart, then stored. A local that receives a function's result (`Big b =
  newBig(…)`) is declared with it, so the C compiler hands the call `b` as its return slot, and a `[v; N]` field
  default is written into the field element by element: neither holds a second copy, in debug or release.
- **Reuse is a visible call.** A ctor delegates by calling another (`return Buffer.make(…)`). There is no
  `init` hook, no designated/final ctor, and no mandatory funnel — shared logic lives in the ctor others
  chain to, and it is greppable.
- **Several named ctors, or one with a parameter — the rule std follows** (KR-364, KR-366). Name a ctor apart when
  its inputs differ, or when the name says what an input means that no argument could: `Duration.fromNanos` /
  `fromSecs` (the unit), `withCapacity` beside `empty`. When the inputs are the same and only a setting differs, write
  one ctor with a required parameter: the signature shows the setting, so it is found without knowing a second name
  exists; kama has no optional parameters, so every call states it; it can come from a variable (`strict:
  settings.strictReads`) with no `if`; and two settings stay one call where named ctors would multiply.
  `JsonDeserializer.make(src:, strict:)` is the model. A `bool` serves a two-valued setting whose `false` needs no
  name (`strict: false`); an enum serves the rest — a third value is plausible, `false` would hide what it means, or
  two flags could combine into a state that cannot exist. A member asks for nothing the value already knows. Finding
  every call of one ctor is `kama query --refs`'s job, not `grep`'s: named arguments may come in any order.
- **A ctor's base name says how the value is made — the names std uses, and every program copies** (KR-367).
  `make` builds from parts: the general way in, and the name when there is only one. `of` is only the memberwise
  ctor — every field, in declaration order, nothing computed — which `@generate(of)` writes, or a hand-written one
  exactly like it on a type whose fields are private (`UserId.of(raw:)`). `empty` holds nothing, and `with<Setting>`
  is a build plus one setting (`withCapacity`; a verb's `connectWith(…, options:)`). `from<Input>` is another way in,
  naming its argument — a type (`fromBytes`), a unit (`fromMillis`), an encoding (`fromSid`) or a source
  (`fromEntropy`); when a type's ways in differ only by their input, each names its own (`SliceReader.fromText`,
  `fromBytes`). `parse(text:)` reads the type's written form, the same name and label on every type that has one,
  primitives included. An operating-system acquisition is a verb — `open`, `connect`, `bind`, `adopt` — with
  `<verb>To(address:)` for a resolved address; a value that is one well-known thing is a noun (`identity`, `zero`,
  `epoch`, `nil`, `v4`); and a ctor a contract requires keeps the contract's name (`copy`, `deserialize`). std uses no
  `new`, `create`, `init`, `of<Input>` or `fromStr`, which `tools/check-ctor-names.sh` holds down.
- **A self-returning `static fn` is rejected** as a disguised constructor; so is a class-named ctor <!-- xfail: self_returning_static_fn, ctor_declares_own_type -->
  (`public Buffer(…)`). Genuine static utilities returning *other* types (`Vec3::dot` → `float`) stay
  `static fn`.
- **A contract may require a `ctor`** — `type contract HeapOwner<T> for resource { ctor adopt(UnsafePtr<T> raw); }`
  — and generic code bounded by it may construct through the type parameter, monomorphized to the concrete
  implementer. That is why there is **no privileged `Default` contract**: "default construction" is just a
  contract requiring a zero-arg ctor. The required ctor's fallibility is part of its signature, matched exactly
  in both directions: a bare `ctor make(…)` cannot fail and yields the implementing type, so an implementation <!-- xfail: contract_ctor_fallible_impl -->
  returning `Result` does not satisfy it, and a contract that wants a fallible one writes its `Result` with a pinned
  self-type (`type contract Parseable<T is This> { ctor Result<T, ParseError> parse(…); }`).

### Complete initialization — enforced ✅

**A constructor must assign every field**, checked at compile time. The returned value is complete by
delegation when the ctor's terminating move is `return Other.make(…)`, so chaining stays clean. This is
kama's answer to "a returned object is always fully initialized" — it is proven, not conventional. The proof
is definite assignment, path by path: a field assigned in both arms of an `if`/`else`, or in every arm of a <!-- test: ctor_definite_assignment -->
`match`, is assigned after it; one assigned in only some arms is not; and a `return` inside a branch is judged <!-- xfail: ctor_match_arm_incomplete, ctor_match_join_incomplete -->
by what that branch assigned. A ctor whose every path returns — a trailing `if`/`match` whose arms all
`return` — never falls off its end, so it owes `this` nothing: a fallible ctor that returns only an `Err` or a
delegated `Ok` is complete as written.

Two escape hatches, both **explicit and at the declaration** rather than hidden in codegen:

- a **field initializer** — `UnsafePtr<T> data = null;`, `int32 len = 0;` — states that field's default once, and
  it runs in every ctor (and for a bare local). Because it is stated once, it is read in the scope the TYPE was
  written in, wherever the value is made — even inside another type's body, such as std's `DynamicArray<T>`, <!-- test: field_default_in_generic -->
  and it reads nothing of the place it runs: not a constructor's parameter, <!-- xfail: field_default_reads_ctor_param -->
  not another field, <!-- xfail: field_default_reads_field -->
  and not `this`; set such a field in the constructor. What it builds for itself is dropped once it has run, as a <!-- xfail: field_default_reads_this -->
  statement's temporaries are, so before the next field's initializer runs. <!-- test: field_default_temporaries -->
  It cannot `return`, since it runs inside the making of its type: compute such a value in a function. <!-- xfail: field_default_return -->
- **`@generate(default)`** elects a data bag's default (a transparent all-public `value`), built as `T.default()`: each <!-- test: generate_default_fields -->
  field takes its own declared default, else its type's by the one rule for a default below, so an enum field is the
  case its enum elects and an `Optional` field `None`. A field with neither is refused at the bag, an enum that elects <!-- xfail: generate_default_unelected_enum, generate_default_fnptr -->
  nothing and an `fnptr` among them: zero bytes were the first member, or no member at all, and a null function. A
  generic bag's `default` holds for an instance whose every field has a default, and a call on another names the field. <!-- xfail: generate_default_generic_unmet -->
  A `type extern value`'s **`@generate(zero)`** is C's zero, `T.zero()`, and elects nothing, since the header owns its
  fields; each spelling is refused on the other kind, naming the other, as Rust's `#[derive(Default)]` stands apart from <!-- xfail: generate_zero_kama_value, generate_default_extern -->
  Zig's `std.mem.zeroes` for C interop. Until `0.9.1009` a kama bag elected with `@generate(zero)`, though nothing it
  builds need be zero.

What is exempt is not a carve-out but a guarantee the compiler supplies: a field whose type has a
**default** — `string` and the other language-owned types whose zero representation *is* their empty value
(see *Collections — the four-ctor matrix* for the one rule), and a type with a **`default` ctor**, which the
compiler calls at the fill site (element by element for an `InlineArray` of them). A number and a raw
pointer field are still assigned: their zero is a value, but a forgotten one is a bug, not a choice.

```kama
type resource Ring {
    UnsafePtr<uint8> data = null; int32 len = 0;   // stated defaults — every ctor inherits them
    int32 cap;                                // no default -> every ctor must assign it
    public ctor withCapacity(int32 cap) { this.cap = cap; }
}
```

The idiom for a raw handle follows: give the field's empty value a **niche** rather than letting zero double
as "unset". `std::fs::File` declares `int32 fd = -1`, so its destructor is `if (fd >= 0)` and descriptor 0
(stdin) is an ordinary ownable handle — Rust's `OwnedFd`.

**The value under construction is `this`, and it needs no declaration.** A constructor's whole job is to
produce the type before it returns, so the storage is implied by the function itself — and since definite
assignment already proves every field is set, a declaration would add ceremony, not proof. Declaring
uninitialized storage *of the type being built* inside its own ctor is therefore an error: `this` is the
only name it has. (An *initialized* local of the same type is untouched — it is a finished value like any
other.) Falling off the end returns that value, exactly as a `void` function need spell no return;
`return give this;` is the **early-return** form, and a bare `return;` is refused for naming nothing to return. <!-- xfail: ctor_bare_return, ctor_fallible_bare_return -->

**`this` is never assigned whole** — not in a constructor and not in a method. <!-- xfail: this_assign --> A constructor's `this`
is the value being built, so building it with another constructor is `return Foo.a(…);`, and "delegate, then
change one field" is a private constructor that takes every field. A method borrows its receiver, so it assigns
the receiver's fields, or returns the new value for the caller to assign (`l = l.next();`). Replacing a receiver
whole (C++'s `*this = …`, Rust's `*self = …`) is a non-goal: an enum's receiver is a copy, and the assignment
would change nothing the caller can see.
A `ref this` argument on such a receiver is refused for the same reason. <!-- xfail: ref_this_scalar_write -->
A `const ref this` one reads it. <!-- test: ref_this_scalar -->

**`self` is reserved inside a type body.** It is the emitted C name of the receiver pointer, so a local or
parameter called `self` anywhere in a `type` — method, constructor or `static fn` — is a compile error <!-- xfail: self_param -->
pointing at `this`. Outside a type body it is an ordinary identifier: a free `fn` or `fnptr` may name a
parameter `self` to spell an explicit receiver.

### Collections — the four-ctor matrix ✅

Every growable collection (`DynamicArray`, `Deque`, `Map`, `Set`, `SlotMap`, `BitSet`, `SortedMap`, `SortedSet`)
offers `empty()` / `withCapacity(n)` using the default `GlobalAllocator`, and `withAllocator(a)` /
`withCapacityAndAllocator(a, n)` for a caller-owned allocator; the B-tree's capacity is the spare boxes `reserve`
holds. `PriorityQueue` carries capacity on its backing array, and the always-sized `FixedArray` has its two builds (`make(size:)`
from `T`'s default, `filled(size:, value:)` from a copy) each with an allocator twin. The canonical zero-arg build
is marked **`default`**, which is what makes such a field default-fillable elsewhere.

The default-allocator conveniences are gated **`when [A: default]`** — a *structural* bound (the argument
bound to `A` must itself have a `default` ctor; there is no nominal `Default` contract; `value` is the other
structural bound, under *A kind that follows the type's parameters* above). So
`DynamicArray<T, BumpAllocator>.empty()` **does not exist**: you get a clean "not available for this
instantiation" error rather than a collection with a zero allocator. Use `withAllocator` for a custom `A`.

**One rule for a default.** `when [T: default]` holds, and `T.default()` exists, for exactly the same
types. A **language-owned** type whose all-zero bytes are a real value has its default **by nature**: the
numbers, `bool`, `char`, `UnsafePtr`/`UnsafeConstPtr` (null), `string` (`""`), `Simd`/`Mask` (zero lanes),
and an `InlineArray` whose element has one (element by element). **Every type a program declares** — a
`value`, a `resource` and an **`enum`** — has one only by **electing** it: variant order must not pick a <!-- test: default_one_rule -->
value, and `type enum Code : uint8 { Ok = 3, Bad = 200 }` has no zero member at all. An enum elects the <!-- xfail: default_plain_enum, default_enum_unelected -->
way a value does, `type enum Level { Debug, Info; public default ctor info() { return Level::Info; } }`.
A never-null handle (`Owned`, `Shared`, `Weak`), an `fnptr` and a `BindableFunctionPtr` have none: each <!-- xfail: default_never_null_handles, default_inline_array_elem -->
one's zero is a null pointer. Until `0.9.480` the bound held for every enum and every intrinsic, so
`FixedArray<Owned<Shape>>.make(size: 1)` built a null handle in safe code, and `T.default()` still refused
`int32` though the bound admitted it. The prelude's `Optional` elects `None`, as Rust's `Option` and C#'s
`default(T?)` are "no value", and a bag's `@generate(default)` is its election.

**Calling the election — `T.default()`.** The mark names *which* ctor is canonical; `T.default()` calls it
without the caller knowing the name the author chose (`empty`, `none`, `closed`, …). It works on any type
that has a default by the rule above — for one that has it by nature there is no ctor, and the value is its
zero — and it is what makes the `when [A: default]` bound usable from kama rather than only by the
compiler's field fill. A generic type named with its arguments elects the same way, `Box::<int32>.default()`, the
on-type turbofish every generic construction uses: <!-- test: generate_generic -->

```kama fragment
ctor fresh() when [A: default] { this.item = A.default(); }
```

Electing a default stays the **type's** choice: a type that never marked one has no `default()`, and the
call site is a compile error naming that choice rather than a silently synthesized zero <!-- xfail: default_ctor_missing -->
(`tests/default_ctor_call.kama`, `tests/xfail/default_ctor_missing.kama`).

### Derives — `@generate(...)` ✅

One opt-in surface. Every name is **opt-in by design**; a hand-written member always wins over the
synthesized body, and the nominal conformance is registered either way.

| Name | Synthesizes |
| --- | --- |
| `Serializable` / `Deserializable` | the reflective wire methods — see *Serialization* |
| `Formattable` | a field-dump `format(ref Formatter)` — `Type { f: v, … }` |
| `Equatable` | a memberwise `equals(ref This)`; also what gives the type `==` / `!=` |
| `Hashable` | a field-walked `hash()`, FNV-combined in declaration order |
| `Comparable` | a lexicographic `compareTo(const ref This)` over the fields in declaration order; also what gives the type `<` `>` `<=` `>=` and makes it a sorted-container key | <!-- test: generate_comparable -->
| `BytesViewable` / `Blittable` | `bytes()` / `bytesMut()`, a view of the value's own bytes — plain `value` only; see *The bytes of a plain value* |
| `of` | a memberwise ctor `T.of(f1:, …)` — **bag only** (a transparent `value`) |
| `default` | the bag's elected default `T.default()`, each field's default — bag only |
| `zero` | a C struct's zero `T.zero()`, electing nothing — `type extern value` only |

`Equatable`/`Hashable`/`Comparable` walk each field through *its own* `equals`/`hash`/`compareTo` — never a
bitwise compare, which would read padding and be wrong for any type whose equality is not its representation —
so every field must itself conform, and `@skip` is honored by all three (which is what keeps "equal values hash <!-- xfail: generate_comparable_field -->
equal" true, and `compareTo` answering `Equal` exactly when `equals` answers `true`). A float field is ordered
by its `Comparable` total order (NaN after every number), as it is in a `SortedSet`, not by IEEE `<`.

**What may carry it.** Any `value`, `resource` or `enum`, generic or not:

| Subject | Derives | Shape |
| --- | --- | --- |
| plain `value` / `resource` | all eight | `Type { f: v, … }` |
| generic `Box<T>` | all eight, **per instantiation** | as above, for each instance |
| tagged `enum` | the six contract names (`of`/`zero` are a non-goal) | per tag: `Circle { r: 2 }`, or the bare name for a payload-less variant | <!-- xfail: generate_of_on_enum -->
| payload-less `enum` | the six contract names | the bare variant name; on the wire a plain string `"Green"`, not an object | <!-- test: generate_plain_enum -->
| generic `enum` (`Optional<T>`, `Msg<T>`) | the six, **per instantiation** | as the tagged/payload-less rows | <!-- test: generate_generic_enum -->

A derive on a **generic** type is a *conditional conformance*: the instance carries it exactly when every
substituted field (or payload) conforms. `@generate(Equatable)` on `Box<T>` cannot hold for every `T`, and
the author does not write the condition because it is not a choice — it is a consequence of the fields, the
same rule Rust spells `impl<T: PartialEq>` and Haskell `instance Eq a => Eq (Box a)`. An instance that
does not qualify is refused at the **use** site, naming the field that disqualified it. <!-- xfail: generate_generic_unmet, generate_generic_enum_unmet -->
For an enum it names the variant too — "`Put`'s field `v` (`Plain`)" — because a sum type gives the
reader two places to look.

**A conditional conformance is decided by the instance's own type arguments**, never by what else the <!-- test: serde_contract_named_only, generic_site_contract_vtable -->
program imports. `DynamicArray<T>` is `Serializable` exactly when `T` is, in a program that serializes
nothing as in one that does, and a generic function may bind its `T` to the contract. A container is
`Deserializable` only when its allocator can be default-made, because deserializing builds one from <!-- test: serde_custom_alloc_containers -->
nothing. An instance that misses a gate is refused naming the condition it failed. <!-- xfail: deserialize_custom_alloc -->

A payload-less `enum` derives over its members: it serializes as the bare variant name, formats as it, and
tests equality and hashes as its integer — which it still is, with a derive or without: `==`, `cast<IntType>`,
`try cast`, its explicit member values and `match` are unchanged. <!-- test: enum_promoted_scalar_ops -->

**A derived `Comparable` orders an enum by DECLARATION**, then by the live variant's payload, field by field —
Rust's derived `Ord`, and Swift's synthesized `Comparable`. Declaration order and not the integer, for both
kinds of enum: a tagged enum has no integer to offer, and one rule beats one that changes when a member writes
`= 200`. An enum whose integers run against its declaration and that wants them as its order writes
`compareTo` itself (`implements Comparable<This>`), which is the one place that choice is spelled. Two names
for one value (`B = K::A`) take the first one's place, so they compare `Equal` as they are `==`. <!-- test: generate_comparable -->

```kama
@generate(Comparable, Equatable)
type enum Level { Low, Mid, High }

@generate(Comparable)
type enum Shape { Dot, Circle(float64 r), Rect(int32 w, int32 h) }

fn bool demo() {
    return Level::Low < Level::High                              // by declaration
        && Shape::Dot < Shape::Circle(r: 9.0)                    // the variant first...
        && Shape::Circle(r: 1.0) < Shape::Circle(r: 2.0);        // ...then its payload
}
```

`of`/`zero` on an `enum` is a **non-goal**, not a gap: a variant is already its own memberwise constructor
(`Shape::Circle(r: 2)`), and `zero` names no variant. So is `Serializable` on the prelude's `Optional`,
whose wire form is the inline `null`/value case an `Optional` field already has.

The prelude's `Optional<T>` and `Result<T, E>` carry `@generate(Equatable, Hashable, Formattable)`, which
is why `opt == opt`, an `Optional` `Map` key and `${opt}` work for a payload that supports them — and,
conditionally, why they do not for one that does not. <!-- test: generate_generic_enum -->

### Deliberately not in the model

Recorded so they are not re-proposed: a nameless `Type(…)` call shape or a `primary` keyword blessing one
ctor as nameless-callable; a compiler-synthesized memberwise as the *general* designated ctor (`of` is a
bag-only convenience — a memberwise seam breaks on complex types); a separate `init`/`onConstruction` hook
(input-blind, auto-run — it does not stop logic scattering, and chaining already reaches every path); and a
mandatory "designated"/"final" ctor every path funnels through (completeness comes from definite assignment,
not from a funnel). Constructor **overloading** is a standing non-goal — named parameters cover it.

## Immutability — `const` ✅

`const` is **runtime immutability**, and it is **deep**: neither the binding nor anything reached through
it may be mutated. (The other two axes are orthogonal — `static` is runtime associated storage, `comptime`
is compile-time evaluation; see *Compile-time constants*.) It appears in exactly seven positions:

| form | what it binds |
|---|---|
| `const T x = init;` | a **local** — no reassign, no write through it, no `++`/`--` |
| `const T f;` in a type body | a **field** — built in a constructor, and read-only from then on (see *A `const` field*) |
| `const T x` / `const ref T x` parameter | a **read-only** argument; `const ref` is a read-only borrow, and so is a `const` contract value (`const Counter c`) |
| `const UnsafePtr<T> p` parameter | lowers to C `const T*`, for const-correct FFI — a const *binding* of a mutable pointer; the read-only pointer *type* is `UnsafeConstPtr<T>` (see *`unsafe fn`*) |
| `const fn` on a method | the method does not mutate its receiver |
| `const fnptr R Name(…);` | a signature to which only a `const fn` binds, so a bindable over it may be called through a `const` place (see *Function pointers*) |
| `comptime(int32 N)` parameter list | a **comptime parameter** — a compile-time value, an unrelated feature |

A free function has no receiver, so `const fn` does not apply to one; nor to a `ctor`, a destructor, or an
`operator` member. The qualifier follows the modifiers: `public unsafe const fn` parses, `const public fn`
does not.

### A `const` field

A `const` field is built in its type's constructors and is a read-only place from then on, as deeply as a `const` <!-- test: const_field_deep -->
local is. In a method that is not a `const fn`, `this` is writable and the field is not: assigning it, writing a
field or an element of it, a call on it that is not `const`, a `foreach (ref …)` over it and a call that is not <!-- xfail: const_field_write_through, const_field_element, const_field_call, const_field_collection_call, const_field_foreach_ref -->
`const` through a `Shared` or an `Owned` it holds are all refused, through the bare field name as through `this.`. <!-- xfail: const_field_shared_call, const_field_owned_call, const_field_bare -->
A handle in it copies out as it does from any `const` place: into a `const` local, and not into a plain one or a <!-- xfail: const_field_copy -->
`return`, which no caller judges when the method is not `const`. <!-- xfail: const_field_return -->

- **A constructor builds the field,** so there it is written freely: assigned, and then filled by calls that are not
  `const` (`this.list.add(item: 30);`). That holds for the object's own fields only. Another object's `const` field is <!-- xfail: const_field_other_in_ctor -->
  read-only in a constructor too.
- **The destructor may close it** (a call that is not `const`, since the object's life is over) and may not assign it. <!-- xfail: const_field_assign_in_dtor -->
- **`const` is the field's, not the value's.** The whole object is still replaced (`h = Holder.make(id: 7);`, or an
  element of a list of them), which builds a new one in its place.

Until `0.9.1176` only assigning the field itself was refused, and every other write through one was accepted.

### `const fn` — a non-mutating method

Inside a `const fn` the receiver is immutable, deeply. Writing `this.f`, writing a bare field name, writing
through `this.a.b[i]`, `++`/`--` on any of those, and passing any of them to a non-const `ref`/`out`
parameter are all rejected. So is **moving** out of it — `give` leaves its source holding a moved-from
value, which is a mutation. `addr(of: …)` into it hands back an `UnsafeConstPtr<T>`, never a writable
pointer, and returning that as an `UnsafePtr<T>` is rejected at the `return`. <!-- xfail: const_addr -->

Symmetrically, a **const receiver** — a `const` local, a `const`/`const ref` parameter, `this` inside a
`const fn`, or a `const ref T` place (below) — may call only `const fn` methods. That gate is the point of the marker: it is what lets a
caller hold a value immutably and still use it.

```kama fragment
type value Counter {
    int32 n;
    public ctor make(int32 n) { this.n = n; }
    public const fn int32 value() { return this.n; }              // read-only
    public const fn int32 doubled() { return this.value() * 2; }  // const calling const: fine
    public fn void bump() { this.n = this.n + 1; }                // mutating
}
const Counter c = Counter.make(n: 9);
int32 v = c.value();      // fine
c.bump();                 // error: cannot call non-const method `bump` on a const receiver
```

**A copy out of a `const` place stays read-only.** A `Shared` or `Weak` is a second handle to its object, so a <!-- xfail: const_copy_local, const_copy_weak, const_copy_self -->
writable one copied out of a `const` place would write what the place only reads. A value that reaches one is
judged by its type: a writable `Shared` or `Weak`, or a writable view, through its fields, variants and type
arguments. A `Locked<T>` (each write is made under its lock), a `Shared<immutable T>` and a plain value copy freely.
Such a copy may initialize a `const` local or a `const` by-value parameter, and go nowhere else: not a plain local, <!-- xfail: const_copy_const_local, const_copy_element, const_copy_argument -->
a field or an element, an argument to a parameter that is not `const`, an operator's operand or index that is not <!-- xfail: const_copy_operand -->
`const`, or the `return` of a function that read it <!-- xfail: const_copy_return, const_copy_payload_field -->
through a `const` parameter. A variant built around it and a value-producing `match` are judged where their whole
value goes. A by-value `foreach` over a `const` place copies each element, so it borrows them instead: <!-- xfail: const_copy_foreach -->
`foreach (const ref T x in …)`. `sameObject` takes `const` handles, so it compares them too.

**What a `const fn` hands back is as `const` as its receiver** — Rust's `get(&self) -> &V`. Called on a `const` <!-- xfail: const_copy_const_fn_result, const_copy_map_get -->
place, its result is judged as a copy out of that place, and a `match` over it binds a handle `const`. Called on a
mutable receiver, the same call hands back an ordinary value. So inside a `const fn`, a `return` read through
`this` is accepted, since the caller judges it, as long as the return type shows the handle: boxed into an <!-- xfail: const_copy_boxed_return -->
`Owned<Error>`, it would reach a caller that cannot see it.

```kama fragment
type resource Holder {
    Shared<Leaf> leaf;
    public const fn Shared<Leaf> handle() { return this.leaf; }   // the caller judges it
    public const fn int32 look() {
        const Shared<Leaf> mine = this.leaf;    // fine: read-only
        Shared<Leaf> sneak = this.leaf;         // error: cannot copy `this.leaf` into the local `sneak`
        return mine.get();
    }
}
Shared<Leaf> w = h.handle(); w.bump();          // fine: `h` is held mutably
```

**`const fn` is ABI-neutral.** It is a front-end rule only — the emitted C signature is identical either
way, so marking a method costs nothing and changes no generated code.

**A `const fn` may not return `ref T`; it returns `const ref T`.** A `ref T` place returned out of a const <!-- xfail: const_place_return -->
method is a writable alias into the receiver, so `c.place() = 99` would mutate a `const` binding with no
`unsafe` anywhere. What a const method may hand out is a **read-only place** — `const ref T`, C#'s
`ref readonly`, Rust's `&T` — the fourth const-rooted place beside a `const` local, a `const ref` parameter
and an element reached through an `UnsafeConstPtr<T>`. It reads like any place (index, field, a `const fn`
call, `copy`, `addr(of:)` — which yields an `UnsafeConstPtr<T>`) and refuses every write: assignment and <!-- xfail: const_ref_write, const_ref_compound, const_ref_addr_widen -->
compound assignment, `give` out of it, passing it as a `ref`/`out` argument, and a non-`const fn` call on <!-- xfail: const_ref_give, const_ref_refarg, const_ref_nonconst_call -->
it. The root binding may be perfectly mutable — it is the call that narrowed the place, which is what a
root-const rule alone cannot see. The same form is available on a free function and on `operator[]`
(below), and a `const ref T` result must borrow `this` or a `ref`/`const ref` parameter, exactly as a <!-- xfail: const_ref_over_local -->
`ref T` must. A `?:` is judged arm by arm, each as it would be returned alone, so `return c ? a : b;` over two <!-- test: ternary_return_arms -->
`const ref` parameters, two fields or two elements is a `const ref T` result, and an arm over a local or a by-value <!-- xfail: ternary_return_place_arm_byval, ternary_return_nested_arm_local -->
parameter is refused, nested or not. A writable `ref T` result cannot be one: a `?:` is one of two places, read and <!-- xfail: ternary_return_writable_place -->
never written. Its arms are one type, the declared one or a class derived from it, and so is a place returned <!-- xfail: ternary_return_arm_types -->
alone: a place is the storage itself and is never converted, so an `int32` is no `const ref uint32`. A value a <!-- xfail: place_return_signedness -->
call hands back by value is no place to hand back, as an arm or alone, since the `return` drops it. A `borrow` or <!-- xfail: ternary_return_fresh_arm -->
`foreach` binding over a `?:` is returned as either arm would be. The place's address is taken before the frame <!-- test: ternary_borrow_value_arms -->
unwinds, so its index, a condition or an argument may read a local. <!-- test: ternary_return_hoist -->

```kama fragment
type resource Bag {
    DynamicArray<Counter> items;
    public const fn const ref Counter at(isize i) { return this.items[i]; }   // read-only place
    public fn ref Counter atMut(isize i) { return this.items[i]; }           // the writable twin
}
int32 v = b.at(i: 0).value();   // fine: reading through the place
b.atMut(i: 0).bump();           // fine: the writable twin
b.at(i: 0).bump();              // error: cannot call non-const method `bump` on a const receiver
```

**The mirror rule: a `ref T` body may not return a read-only place.** `fn ref int32 firstMut(const ref <!-- xfail: const_ref_as_mut_return, const_ref_param_as_mut_return -->
DynamicArray<int32> d) { return d[0]; }` would hand the caller a writable alias into storage it lent
read-only, and `return this.at(i: 0)` from a `ref` method would do the same through a `const ref` place.
Both want `const ref T` as their return type. Ref-constness is part of the signature in both directions: a
contract member declaring `ref T` may not be implemented as `const ref T` (every caller writing through the <!-- xfail: const_ref_contract_mismatch -->
slot would be handed a read-only place), nor the reverse, and an `override` may not change it. <!-- xfail: const_ref_override_drops -->
The same holds for a **parameter** passed `ref`/`out`: a contract member declaring `const ref T other` may not
be implemented as `ref T other` (a caller holding a `const` place hands it through the slot, and the body <!-- xfail: const_param_contract_drops -->
would write through it), nor the reverse, and an `override` may not change it either. One spelling per <!-- xfail: const_param_override_drops -->
member, so a reader knows where const is without opening the implementation. A by-value `const T x` is the
callee's own copy, invisible to every caller, and is not compared. A contract value is no copy: it borrows the <!-- xfail: const_contract_param_impl_drops, const_contract_param_impl_adds -->
caller's object (*Contracts*), so `const Counter d` is compared as `const ref` is, in both directions, at a
conformance and at an `override`. Until `0.9.1172` an implementation could drop it, and wrote the `const` place a <!-- xfail: const_contract_param_override_drops -->
caller handed through the contract.

Unlike `const fn`, **`const ref T` is not ABI-neutral**: it lowers to `T const*` where `ref T` lowers to
`T*`, so the C compiler's own pointer-qualifier check agrees with the front end, and a body that returns
`this.data[i]` out of an `UnsafeConstPtr<T>` field type-checks in C without a cast.

The standard library's two-name split — `get`/`getRef`, `iterator`/`iterMut`, `peek`/`peekRef` — is the
convention for the WRITABLE twin (Rust's `get`/`get_mut`, not C++'s const-overloading, which would need
every accessor written twice); it is no longer the only way to reach an element through a const receiver.

An operator is never written `const fn`, and need not be: it reads `this` as a `const fn` does, so it runs on a <!-- xfail: operator_reads_this -->
`const` receiver, and its body neither writes `this` nor calls a method on it that is not `const` (through 0.9.1282
`~w` on a `const ref W` whose `operator~` wrote a field of `this` changed the caller's `W`). Its caller never holds
what it returns as `const`, so a handle in a `const` field is not handed out of one. Two forms
write their operand and say so: `++`/`--`, refused on a `const` operand, and `ref T operator[]`, which reads `this`
writable and so needs a writable receiver. An operator that needs `this` writable for a call that changes nothing is
written in the free form, which takes both operands by value (`T operator+(T a, T b)`).

An operator is a call on its receiver (the method form's left operand, or the value indexed) with its operand or
index as the argument, and answers to every rule a method call's receiver does. An element receiver is the element <!-- test: operator_element_in_place -->
where it lies, as a method's is: `++vs[0]` steps the element. A writable contract operand or index
may not be the receiver again or hold it (`t + t`, `t[t]`, `g.first() + g`), a view index may not view the storage
of a receiver its operator grows, and an operand or index that moves what the receiver is in is refused <!-- xfail: operator_receiver_argument -->
(`a[0][grow(a: ref a)]`), each as `t.plus(g: t)` or `a[0].at(i: grow(a: ref a))` is. A contract value's operator is
judged so too: with `Counter c` borrowing `c0`, `c + eat(c: give c0)` is refused as `c.plus(k: eat(c: give c0))` is. <!-- xfail: contract_operator_receiver_moved -->
It is typed as that call is, so a generic call infers through it: `useT(x: ac + 1)` as `useT(x: ac.plus(k: 1))`. <!-- test: operator_contract_infers -->
A handle forwards its methods to what it holds, not its operators: `s + 2` and `!s` on a `Shared` or an `Owned` are <!-- xfail: operator_on_handle -->
refused, and `s.deref() + 2` reaches the object; `s += 1` names `s.derefMut()`, which updates it. Nor is a handle over
a contract a value of an implementer: with `fn f(C o)` and `Shared<Counter> s`, `f(o: s)` is refused, since which <!-- xfail: contract_handle_as_value -->
`Counter` it holds is known only at run time.

A type indexed through a `const` receiver declares **`const ref T operator[]`** beside it, which reads `this` as <!-- test: operator_index_pair -->
`const`. The two are one index read two ways, so they take the same index type, `const` included, hand out the same
element type, and are declared on one type: a derived type does not add one beside the other it inherits. <!-- xfail: operator_index_pair_mismatch -->
`v[i]` picks one as Rust picks `Index` or `IndexMut`: the writable one where the element is written (assigned, stepped,
handed to a writable parameter or bound to a contract value that is not `const`, an operator's operand and a <!-- test: operator_index_pick -->
constructor's argument among them, the receiver of a method that is not `const`, returned as a writable place, a <!-- xfail: operator_operand_writes -->
`foreach (ref …)` or `parallel_for (ref …)` operand, a `borrow` host, a `match` subject whose owning payload is bound in
place, `addr(of:)`), the `const ref` one anywhere else, and on a `const` receiver always that one. An element whose
type reaches a writable `Shared`, `Weak` or view (judged as a copy out of a `const` place is) takes the writable one on
a writable receiver even where it is only read: a copy of it writes what the handle reaches. Through a `const` <!-- xfail: operator_index_copy_handle -->
receiver, a type with only `ref T operator[]` is refused, naming the declaration to add. A writable `operator[]` is a <!-- xfail: operator_index_writes_receiver -->
method that is not `const` to every rule that guards a write — a frozen place, an argument a later argument writes —
except on std's buffer containers (`DynamicArray`, `FixedArray`, `InlineDynamicArray`, `Deque`, `View`), whose <!-- test: index_pair_writes_in_place -->
operator hands out a slot and moves nothing. Each of std's indexed types declares both; `View`'s second goes when
`ConstView` folds into `View<const T>` (KR-532). A type whose elements are read-only by construction declares
`const ref T operator[]` alone, as `ConstView` does.

### Constness in a contract

A contract member may be declared `const fn`, and an implementation must honor it — the promise is to
every caller bound by the contract, and dispatch goes through a slot, so the implementation is the only
place it can break. The same holds one level down for a `const ref` **parameter**. Only that direction is
checked: an implementation may be *more* const than its member asks, which merely widens where it can be
called.

This is the opposite call from `unsafe`, which is **rejected** on a contract member — and the reason is <!-- xfail: unsafe_on_contract_member -->
the difference between the two markers. `unsafe` describes a *body*, which a member does not have.
`const` constrains what a *caller* may pass as receiver, so it is signature-level and belongs on the
declaration.

An `override` may not drop `const` either: the caller sees only the base declaration, so a const receiver <!-- xfail: const_override_drops -->
that is legal there has to stay legal for whatever subclass sits behind the slot.

### What the standard library marks

The query surface: `length`/`isEmpty`/`capacity`/`count`, `contains`/`indexOf`/`test`/`isSubsetOf`/`isDisjoint`,
`get`/`peek`/`first`/`last`/`floor`/`ceil`, `iterator` (but not `iterMut`), all of `std::math`'s vectors,
quaternions and matrices and of `Duration`/`Instant`/`Fixed`, and the protocols — `Hashable.hash`, `Equatable.equals`,
`Comparable.compareTo`, `Error.message`, `Formattable.format`, `Serializable.serialize`, `Real`'s twenty-one
members. `Equatable` and `Comparable` borrow their operand `const ref`.

What it deliberately does **not** mark is as informative:

- **`viewMut()`, `sliceMut()`, `iterMut()`, `dataPtrMut()`, `getRefMut()`, `peekRefMut()`, `derefMut()`,
  `innerRefMut()`** hand out a mutable window into the receiver. Const on any of them would launder exactly
  what the rule above closes. Each has a read-only twin that IS const — `view()`/`slice()` mint the
  `ConstView<T>`, `dataPtr()`/`cstr()` hand out the `UnsafeConstPtr<T>`, and `getRef()`/`peekRef()`/
  `deref()`/`innerRef()`/`Entry.key()`/`value()`/`Output.stdout()` hand out a `const ref T` place — which
  is **the naming convention**: for a read/write pair the unmarked name is the read-only form and `Mut`
  marks the writable one (`view`/`viewMut`, `iterator`/`iterMut`, `dataPtr`/`dataPtrMut`,
  `getRef`/`getRefMut`, `deref`/`derefMut`). A lone place-returner with no
  read-only use keeps its bare name (`IteratorMut.next()`, `Child.stdout()` — every `File` op but `readAt` is non-const).
- **`Map`'s and `SlotMap`'s `hasNext()`** scan forward past empty slots, so asking the question moves the
  cursor. They are not queries — which is why `IteratorMut.hasNext` is not a const member either, even
  though the other implementations would satisfy it.
- **`Copyable.copy`** keeps a mutable borrow of its source: a retaining copy (`Shared`, `Weak`, a library
  `Rc`) bumps a refcount reached through it.
- **`Atomic<T>`** marks nothing. C++ would call `load()` const; kama does not, because this is the
  sanctioned shared-mutable cell and saying otherwise would be the one place const lies.
- **`fs`/`net`/`process` I/O** — `read`, `write`, `flush`, `accept`, `setNonBlocking` — change OS state
  even though no kama field moves. Only the true accessors (`rawFd`, `rawHandle`, `state`, `id`,
  `status`, `success`) are const.

## Consuming methods — `give fn` ✅

A method marked `give fn` takes its receiver by move: the call hands the value over, as `eat(b: give x)` hands an
argument over, and the method may take it apart. It is how a wrapper gives back what it wraps — a buffered writer
its stream, an encoder its sink — and it is Rust's `self` method and Swift's `consuming func` (KR-261).

```kama fragment
type resource Wrap {
    Box inner; Box spare;
    public ctor make(Box inner) { this.inner = give inner; this.spare = Box.make(v: 0); }
    public give fn Box unwrap() { return give this.inner; }      // `spare` drops here
}
Wrap w = Wrap.make(inner: Box.make(v: 7));
Box b = give w.unwrap();                                         // `w` is moved; using it after is an error
```

- **The call says `give`, where the move happens:** `give w.unwrap()`. A consuming call without it is refused, <!-- xfail: consume_missing_give -->
  naming it, and so is `give` before a method that does not consume, or before a free function's call, whose <!-- xfail: consume_stray_give, consume_free_call -->
  result is fresh. A fresh receiver is already the call's own and takes no marker (`Wrap.make(…).unwrap()`). <!-- xfail: consume_fresh_give -->
  Using `w` after the call is the use-after-move error, and a consuming call in a loop moves its receiver on <!-- xfail: consume_use_after_call -->
  every pass unless the body gives it a new value. A void one is a statement, `give w.close();`, and the second <!-- xfail: consume_loop_caller -->
  call of a chain takes the first one's fresh result unmarked: `(give w.intoInner()).take()`. <!-- test: consume_forms -->
  The receiver is taken when the call runs, after its arguments, so an argument that moves `w` on any path is <!-- xfail: give_consumed_receiver_some_paths -->
  refused: `give w.finish(k: c && eat(w: give w))` would run `finish` on what `eat` took whenever `c` held.
  So is an argument that borrows `w` — `w` itself as a contract, a contract local over it, a `const ref` field of <!-- xfail: consume_receiver_borrowed_arg -->
  it — since the method owns its receiver once called and may free what the argument reads. <!-- test: consume_receiver_distinct_arg -->
- **Only what the caller owns:** a local, or a by-value parameter. A field, an element, a `ref` parameter and a <!-- xfail: consume_field_receiver, consume_ref_receiver -->
  `const` binding are refused, as a `give` out of them is. A contract value is a borrow and a handle's pointee <!-- xfail: consume_const_receiver -->
  is not the caller's, so neither reaches a consuming member; a generic bound does, <!-- xfail: consume_contract_value, consume_handle -->
  `fn W finishAll<W, E: Finishable<W>>(E e) { return give e.finish(); }`. <!-- test: consume_generic -->
- **Inside, the receiver is the method's.** `give this.f` moves a field out once, and every owning field not <!-- test: consume_basic -->
  moved drops when the method returns, on every path; one moved on some paths is the error a local's is. <!-- xfail: consume_moved_some_paths, consume_store_maybe_moved -->
  A handle field over a contract is no exception to either: it is emptied where it is given, so it may be stored <!-- test: handle_store_reads_target -->
  again whichever paths gave it, and is not read after a `give`. <!-- xfail: handle_field_give -->
  `give this` hands the whole value on, and an enum's `give fn` may `match (give this)`. Once a field has left, <!-- xfail: consume_field_twice -->
  it is not read again and `this` is not used whole: a method call on it, a `copy` or a `give this` would see <!-- xfail: consume_partial_then_whole, consume_give_this_after_partial -->
  the hole. A field may not leave inside a loop that runs again, nor from under a `borrow` of it. <!-- xfail: consume_loop_field, consume_borrow_window -->
- **A type with a destructor** may hand itself on or let itself drop — its destructor then runs at the method's
  end, once — but no field may leave it, since the destructor must find every field it drops (Rust's E0509). <!-- xfail: consume_dtor_field -->
  Such a type leaves a stand-in instead, as a consuming `close()` sets `fd = -1` and lets the destructor run.
- **Where it is declared:** on a `resource` or an `enum`. Not on a `value`, which is copied and so has nothing to <!-- xfail: consume_on_value, consume_on_view -->
  consume; not on a `view`, which borrows; not on a type in an inheritance hierarchy, whose base methods see only <!-- xfail: consume_hierarchy_base, consume_hierarchy_derived -->
  the base's fields; not on a `static fn`, which has no receiver. `give const fn` is refused, and so is a place or a <!-- xfail: consume_static, consume_give_const -->
  view return, which would borrow the receiver the call consumes. A contract member may be `give fn`, and a <!-- xfail: consume_ref_return, consume_view_return -->
  conformance matches the marker exactly, as it matches `static`. <!-- xfail: consume_conform_missing, consume_conform_extra -->
- **The C is the borrow's:** the receiver stays `T* self`. The caller passes its local's address and emits no drop
  for it, and the callee drops what it did not move, statically: no flag, no copy of the receiver.

The declaration is always `give fn` and a use never is, so `grep -rn 'give fn'` lists the consuming methods.

## Methods that receive their `Shared` — `shared fn` ✅

A method marked `shared fn` receives the `Shared` that holds its object, not the object alone. Inside it `this` is
that handle, typed `Shared<This>`, so a parent can hand a child a `Weak` back to itself, and a method can hand out a
`Shared` to its own object. It is Rust's `self: &Rc<Self>` (KR-395).

```kama fragment
type resource Node {
    DynamicArray<Shared<Node>> kids;
    Optional<Weak<Node>> up;
    public ctor make() { this.kids = DynamicArray.empty(); this.up = Optional::None; }
    public shared fn void add(Shared<Node> child) {
        child.up = Optional::Some(value: this.downgrade());    // `this` is the parent's `Shared`
        this.kids.add(item: give child);
    }
}
Shared<Node> scene = new Node.make();
scene.add(child: new Node.make());
```

- **The call is the proof.** A `shared fn` is called on a place holding a `Shared` of its type: a local, a <!-- test: shared_fn -->
  parameter, a field, an element, a call's result or a `new`, and through a `Shared<Derived>` to a base's <!-- test: shared_fn_hierarchy -->
  method. Inside another `shared fn` it is called on `this`. The call changes no count, and nothing is checked
  when the program runs.
- **Everywhere else it is refused, naming why:** on a `ref T` or a `T` itself, which has no handle behind it; <!-- xfail: shared_fn_on_ref, shared_fn_on_value -->
  on an `Owned<T>`, which has one owner and no counts; on a `Weak`, which reaches its object only through <!-- xfail: shared_fn_on_owned, shared_fn_on_weak -->
  `tryUpgrade()`; and on `this` in an ordinary method, a constructor or a destructor, where no `Shared` is known <!-- xfail: shared_fn_this_plain, shared_fn_this_ctor -->
  to hold the object. <!-- xfail: shared_fn_this_dtor -->
- **`this` is the caller's handle, borrowed for the call.** Members reach the object as in any method
  (`this.kids`), and the handle's own members come first (`this.downgrade()`). `copy this` retains, as a bare
  hand-off of `this` does, and is a handle of the method's own. The borrowed one is never dropped, replaced or <!-- xfail: shared_fn_assign_this, shared_fn_give_this -->
  moved.
- **`shared const fn`** writes nothing through `this`, which is a `const` handle: `this.downgrade()` is refused as <!-- xfail: shared_fn_const_write, shared_fn_const_downgrade -->
  on any `const Shared`, and `copy this` goes only into a `const` local or parameter (*A copy out of a `const` <!-- xfail: shared_fn_const_copy -->
  place stays read-only*). A `shared fn` that is not `const` is not called through a `const Shared`. <!-- xfail: shared_fn_const_handle -->
- **The allocator.** The marker names the allocator of the `Shared` the method receives, since a copy of `this`
  frees through it: a `Shared` over another allocator is refused, naming both. Until the allocator can be <!-- xfail: shared_fn_other_allocator -->
  spelled on the marker (KR-395 step 2) it is `GlobalAllocator`.
- **Where it is declared:** on a method of any type a `Shared` can hold. Not on a `view`, which lives on the stack; <!-- xfail: shared_fn_on_view, shared_fn_static -->
  not on a `static fn`, which has no receiver. `give shared fn` is refused, since nothing takes an object out of <!-- xfail: shared_fn_give -->
  its `Shared`. In a hierarchy `virtual`, `abstract` and `override` apply, and an override matches the marker
  exactly, in both directions. A contract member is not a `shared fn` until KR-395 step 3, and a conformance <!-- xfail: shared_fn_override_drops, shared_fn_override_adds -->
  matches the marker exactly, so a `shared fn` does not answer an ordinary member. <!-- xfail: shared_fn_contract_member, shared_fn_conform -->
- **A pointer to one** is a bindable over a `Shared`, which keeps the handle for as long as it can be called: <!-- test: shared_fn_bind -->
  `BindableFunctionPtr.bind(obj: s, method: Node::add)`. Over an `Owned` it is refused, and so is `Node::add` as <!-- xfail: shared_fn_bind_owned, shared_fn_unbound_ref -->
  a plain `fnptr`, which would be handed the object alone.
- **The C is an ordinary method's:** the receiver stays `T* self`, and the handle is rebuilt from it, since a
  `Shared` keeps its counts at the head of its object's own block (`{self, kama_ctrl_of(self)}`). Nothing is added
  to the object or to the call. A call the compiler itself writes by name is held to the same rule: the build reads
  the C it produced for every use of a `shared fn` that the rule did not prove.

The declaration is always `shared fn` and a use never is, so `grep -rn 'shared fn'` lists every such method.

## Uninitialized storage — `slot` ✅

A `slot` names the storage an **`out` parameter is about to fill** — declared externally so the reader can
see the scope the value will live in. **`slot` means only this.** A contract's requirements are its
**members**, never its "slots"; the one other place the word is load-bearing is the emitted **vtable slot**,
which is always spelled with `vtable`/`vtbl`. That is the whole of it, and it is the only kind of local a kama
program may leave without a value:

```kama fragment
slot File f;                          // a HOLE: an `out` argument will fill it
openInto(path: p, dst: out f);        // now it is live, and drops normally from here
```

**Three rules, and they are what make a hole worth declaring:**

1. **Only an `out` argument fills a slot.** Not an assignment (a nested one included), not a field write, <!-- xfail: slot_assignment_fill, slot_assign_nested -->
   not a method call, not `addr(of: x)`. A value that arrives one line late is an ordinary local — `T x = …;` says so with the
   value in hand, and a branch has a stronger spelling still, since `match` and the ternary are
   value-producing and can build a `resource` (`Conn c = match (k) { case A: Conn.tcp(fd: 3); … };`).
   The pairing runs both ways: **an `out` argument fills only a hole** — a slot not yet filled, or the caller's own `out`
   parameter before its fill (*`ref` and `out`*). Through `0.9.1107` it filled a live local or a `ref` parameter too,
   and the value it wrote over was never dropped.
2. **A slot with no `out` fill anywhere is an error.** A hole nothing fills is a dead declaration, not an <!-- xfail: slot_never_filled -->
   opportunity to elide a drop.
3. **The fill sits on the same unconditional path as the declaration** — a statement of the declaring
   block, or of a nested block that always runs (a plain block, `borrow`, `scope`). Not inside an `if`, a `match` arm or a loop the
   declaration is outside of, nor in an expression's branch: the right operand of `&&` or `||`, an arm of a <!-- xfail: slot_fill_short_circuit, slot_fill_ternary_arm, slot_fill_match_arm -->
   ternary, an arm of a `match` used as a value. Measured *relative* to the declaration, so a slot declared **and** filled
   inside one branch is fine. The reason is that a conditionally-filled slot cannot be tested before use:
   slot validity is a compile-time fact, never a runtime check.

A `slot` is **illegal to read until it is filled**, and — the point — **no destructor is emitted where it is
provably still empty**. "Drop only if live" is therefore *proven*, not defended against at runtime. Move
state is tracked in emission order, so this is decided **per exit point**: a `return` that precedes the fill
drops nothing, while one after it drops normally. Rule 3 means a slot is never filled on only some paths, and a slot
**given away on only some paths** is the ordinary "moved on some paths but not others" error, exactly as for any <!-- xfail: slot_given_on_some_paths -->
local: there its storage still holds the moved bytes, and the join would free them twice (until `0.9.474` it
did, in safe code). A local with no initializer and no `slot` is a compile
error, and `slot` with an initializer is one too: each thing is said exactly one way. `slot` does **not**
run the type's `default` constructor; spell `T x = T.empty();` if that is what you want.

Rule 3 is about the slot's own declaration, not about the callee: an **`out` parameter** is still proven
filled on *every* path, so the callee may fill it through an `if`/`else`, a `match`, or an early return —
that join analysis is where conditional filling legitimately lives.

**Every read waits for the fill, whatever the slot's type.** A slot's storage is zero until the `out` fill writes
the whole value, and nothing is built in it: no read sees it, no exit before the fill drops it, and the fill drops
nothing. Through `0.9.1175` a class slot was first built from its field defaults, each field's `default` ctor <!-- test: slot_out_fill_defaults -->
included, and the fill wrote over them and leaked them. The whole value, a field at any depth, an
element, a borrow of a field (`ref p.y`), an interpolation hole, a `const` initializer, a `bitcast` operand and
a method call on it are each refused until the `out` fill has run, and so is handing it to a callee as <!-- xfail: slot_field_read, slot_read_const_init, slot_read_interpolated, slot_read_in_scope, slot_method_before_fill -->
anything but `out`. A primitive slot and an `Owned`/`Shared` one, whose zero is a null pointer, are refused the
same way. Until `0.9.479` a class slot's non-owning field read freely, and <!-- xfail: slot_read_before_assign, def_assign_bare_owning_read -->
`slot Pt p; int32 y = p.y;` returned the field's default — a value no constructor made. <!-- test: slot_reads_after_fill -->

This is **not** `Optional<T>`: a slot has no runtime tag and no drop, and it disappears entirely at
compile time. Use `Optional<T>` when emptiness is a value you carry, `slot` when it is a fact the compiler
should prove away.

## Fallible construction (no exceptions) ✅

kama has no exceptions, so a **fallible constructor returns `Result<T, E>`** (where `E: Error`) — an
infallible ctor returns the bare `T`. The fallible work lives in the ctor, and on failure it returns `Err`
*before* the object exists, so no half-constructed object can escape and `match` forces the caller to handle
the error. A fallible `new Type.ctor(...)` composes to `Result<Owned<T>, E>` — the box is allocated only on
`Ok`. **When `E` is `std::memory::AllocError`, the box answers too:** a box with no room drops the value the <!-- test: new_fallible_ctor_no_room -->
constructor built and yields `Err(NoRoom)`, into an `Owned`, a `Shared` or a contract's handle. So a construction that
draws from an arena it must not outgrow is one expression, its own allocations and its box alike. For any other `E` a box <!-- test: new_fallible_ctor_other_error_no_room -->
with no room still panics, since that `E` has no case that says so, and nothing converts into one (Zig merges error sets
implicitly). `try new` keeps refusing a fallible constructor: `new` is the one form, and its `Result` already answers.
An `Err` returned after some fields were stored drops what was stored, as the type's destructor would, so <!-- test: ctor_abandon_drops -->
failing late leaks nothing; so does any ctor `return` that hands back a value other than `this`. Where `this` is
complete — every field holds a value — it is a value like any other and is dropped through its destructor, body <!-- test: ctor_abandon_complete -->
and all, which is what releases what a collection keeps behind a raw pointer. Where a field is still missing, only
the stored fields are dropped: the destructor body would read the missing one's zero as a value.

```kama
type enum SizeError implements Error { TooSmall; public const fn string message() { return "size must be positive"; } }
type resource Buffer {
    int32 size;
    private ctor make(int32 size) { this.size = size; }                                // trivial, infallible
    public ctor Result<Buffer, SizeError> create(int32 size) {
        if (size <= 0) { return Result::Err(error: SizeError::TooSmall); }            // fail before it exists
        return Result::Ok(value: Buffer.make(size: size));                           // delegate to the base ctor
    }
    ~Buffer() { /* … */ }
}
fn uint8 main() {
    Result<Owned<Buffer>, SizeError> b = new Buffer.create(size: 8);   // fallible `new` -> Result<Owned<T>, E>
    return 0;
}
```

A type with a *meaningful* inert state may instead start valid-but-inert and expose a `bring_up():
Result<…>` method. (This reuses named ctors + `Result` + `Owned` + RAII — no dedicated feature. See
`tests/fallible_factory`, `tests/ctor_named_fallible`, `tests/dot_on_type_new_fallible`.)

## Inheritance & virtual dispatch ✅

Extensible hierarchies are a **`resource`** concern (an embedded vtable breaks a `value`'s free copy). The
extensible base opts in with a qualifier after `type`:

```kama
type virtual(maxDepth: 1) resource Shape {             // opts in to extension, and says how deep
    int32 sides;
    public ctor make(int32 sides) { this.sides = sides; }
    public fn int32 describe() { return this.area(); }   // public surface
    protected virtual fn int32 area() { return 0; }      // overridable hooks are written `protected`
}
type final resource Circle extends Shape {             // `type final resource` = sealed leaf
    public ctor make() { this.base = Base.make(sides: 1); }   // installs its base FIRST
    protected override fn int32 area() { return 42; }
}
```

Single inheritance (`extends`) — one base embedded by value at offset 0 is what keeps an upcast a no-op and the depth budget meaningful; there is no multiple inheritance — `base.m()` for non-virtual
upcalls — **subject to the same visibility rules as `this.`**, so a derived type cannot reach a `private`
base member by choosing the other spelling. `virtual`/`override` methods dispatch through a vtable. **Inheritance is
opt-in and one-way:** only a `type virtual resource`/`type abstract resource` may be `extends`-ed (a `value`,
a plain `resource`, and a `type final resource` are sealed); an overridable method is written `protected`
(never public/private — public polymorphism is a `contract`'s job); `type final resource`/`final` method seal
a leaf/slot. `virtual`/`abstract`/`final` and `protected` are meaningless outside an extensible `resource` —
they are errors on a `value`, a plain `resource`, or a `contract`. See `docs/KEYWORDS.md` for the full kind
table. A generic type does not `extends` yet, and no type extends an instance of a generic base (KR-596): hold the <!-- xfail: generic_extends, extends_generic_base -->
base as a field, and implement a contract for what the hierarchy offered.

### A derived constructor installs its base ✅

A derived type's constructor **must install its base**, as its **first statement**:

```kama fragment
public ctor make(int32 x, int32 y)
{
    this.base = Base.make(x: x);     // FIRST — the base's own ctor runs
    this.y = y;
}
```

This is not delegation. A named `ctor` is a factory with no `self` to chain into, so the base part is
built by the base's **own constructor** and then embedded whole — which is why the base's invariants hold
for every subclass, and why a base's field *initializers* reach a derived instance.

- **`Base` names the base type**, as `This` names the enclosing type, so a derived author never spells the
  concrete base name and renaming it cannot break subclasses. A real type literally named `Base` wins;
  the alias is the fallback.
- **First, and exactly once.** Until the install runs, every inherited member would read a half-built
  base. Its arguments may read this constructor's parameters but not `this.<field>` — the install is
  lowered before `this` exists, so nothing inside them can `return` either: compute such a value in a <!-- xfail: base_install_return -->
  function, and call it here.
- **A ctor call on the base type, not a general assignment.** A base part is built by its own constructor
  or not at all; base fields are private, so there is nothing to adjust afterwards.
- **`this.base` may only be assigned.** To reach an inherited member the spelling is `base.<member>`.
  `base` is `this` seen as its base, so every rule that judges `this.f` or `this.m()` judges `base.f` and <!-- test: base_field_place -->
  `base.m()`: a `const fn` writes neither, an old value is dropped, two arguments overlap and a window freezes <!-- xfail: base_field_const_fn, base_call_const_fn, base_field_overlap -->
  as they would through `this`. Its members are looked up in the base, so where a derived type declares a field of
  the same name, `base.f` and `this.f` are two places. `base.m()` calls the base's own `m`, never an override.
- **A base constructor that can fail is installed by one that can.** In a `ctor Result<D, E>`, installing a <!-- test: base_install_fallible -->
  `ctor Result<Base, E>` returns its `Err` as this constructor's, before anything is stored; an `E` that is an
  `Owned<Error>` or a `Shared<Error>` holds the base's error boxed, as `return Result::Err(error: e)` would box it.
  A constructor that cannot fail is refused the install, and so is one whose error neither is nor holds the base's. <!-- xfail: base_install_cannot_fail, base_install_error_type -->
- A ctor that delegates wholesale (`return Other.make(…);`) owes no base — the ctor it hands off to does.
- An **`abstract`** base's constructor may be called *here and nowhere else*: the value is embedded at
  offset 0 and the derived vtable is stamped over it before anything can dispatch.

Consequently **a `virtual`/`abstract class` must declare a `ctor`** — without one it can be neither
instantiated nor installed, so it and every type below it would be unconstructible. No generator can
stand in: `@generate(default)`/`of` require a transparent `value`, and a `value` is sealed.

### The depth budget ✅

An extensible type states **how many levels may still be added below it**, and a deriving type states
**at most one less** — or is `final`, which *is* a budget of 0 and the only spelling for it:

```kama fragment
type virtual(maxDepth: 2) resource Root { … }
type virtual(maxDepth: 1) resource Mid extends Root { … }
type final                resource Leaf extends Mid { … }
```

The chain's length is therefore bounded by the root's budget by construction. The point is that the limit
is met where a design **opts in** to extensibility, rather than arriving as a refusal on the third type —
by which time the design has been built around an assumption the language was never going to honour.
Inheritance is deliberately restricted here (it is a footgun more often than a tool), and a budget you
must write down is how that restriction announces itself.

`maxDepth: 0` is an error — extensible yet unextendable is a contradiction; write `final`. So is a budget <!-- xfail: maxdepth_zero, maxdepth_over_ceiling -->
above the compiler's ceiling, `KAMA_INHERIT_DEPTH` (**default 2**: a root, a middle layer and a leaf,
which is what mainstream hierarchies use). Neither bound is clamped: a clamp would hide the very surprise
the annotation exists to prevent.

### Shadowing is an error ✅ <!-- xfail: derived_shadows_base_method -->

A derived type may not redeclare a method it inherits. The only way to redefine one is `override` on a <!-- xfail: derived_shadows_base_method -->
`protected virtual` (*may* override) or `protected abstract` (*must* override) — the type designer decides
what is overridable, which is what `protected` + `virtual`/`abstract` is for.

```kama fragment
type virtual(maxDepth: 1) resource B { public fn int32 h() { return 1; } }   // no seam offered
type final resource D extends B {
    public fn int32 h() { return 2; }        // ✗ shadows B.h() — which body runs would depend
}                                            //   on the STATIC type of the receiver
```

An operator is inherited as a method is, and called on a derived value as on its base (`!d`, `d + 1`, `d[0]`). <!-- test: operator_inherited -->
It has no vtable slot, so a derived type does not redeclare one: an operator that answers differently per type calls <!-- xfail: operator_inherited_redeclared -->
a `protected virtual` hook its base declares, and the derived type overrides the hook.

This holds at **every** visibility, public included. It is a separate rule from *no widening* above, and
they divide the work rather than overlapping: widening is about a name the base does **not** have,
shadowing about one it **does**.

kama already rejects `public virtual` because a public override is a footgun; silent shadowing is the same
footgun with no keyword marking it at all (C# at least demands `new`).

**Reusing a name that is `private` in the base stays legal**, and is not shadowing: the base's member is
invisible to the derived type, so the two names are unrelated and each type sees its own. The rule asks the
same question access control does — *would the derived type even see this?* — so a `friend` grant opens no
back door either.

### A derived type may not widen the public interface ✅ <!-- xfail: derived_widens_public -->

The hierarchy's public surface is fixed at its **root**. A derived type may add **fields**, add
**private** helpers, and **override the protected seams the base sanctioned** (`virtual` = may,
`abstract` = must) — it may not add a public method, and it may not declare `implements`. <!-- xfail: derived_widens_public -->

```kama fragment
type final resource Exposer extends Base {
    public ctor make() { … }                                // ✓ ctors are exempt
    protected override fn int32 secretHook() { return 2; }  // ✓ a seam the base sanctioned
    public fn int32 hook() { return this.secretHook(); }    // ✗ republishes a protected seam
}
type final resource Icon extends Widget implements Clickable { … }   // ✗ contracts belong on the root
```

Substitutability is then **total rather than aspirational**: what a base handle can do is what *any*
subclass can do, and no more. The rule exists for the second line above — a subclass republishing an
internal seam under a new public name, handing the world a hook the base deliberately kept private.

**Constructors are exempt.** A derived type needs its own public `ctor` (`RawChannel.open(…)`), and
construction is not part of the substitutable surface — you build a concrete type, then hand it out as
its base.

**`implements` is barred on a deriving type** because a contract's methods are public and need not exist
on the base, so allowing it would widen the surface through a door the rule never looked at. If a
hierarchy conforms to a contract, its root declares it and every leaf inherits the conformance.

A leaf then goes wherever its root goes: `new Circle.make()` into a `Shared<Area>`, an `Owned<Circle>` given
into an `Owned<Area>`, a `Circle` at a `T: Area` bound or in a `Channel` when the root is `Sendable`. The box
carries the leaf's own contract vtable, so it drops a `Circle` and frees `Circle`'s size, and the contract's
methods, being the root's public ones, reach the leaf's overrides through the class vtable. <!-- test: inherit_leaf_contract -->
A leaf's own fields are held to an inherited `Sendable` as the root's are. <!-- xfail: inherit_leaf_sendable_field -->

What a leaf inherits is what its root **declares**, and what its root **derives**: a derive on an extended root
answers for every class of the hierarchy, as a C# record's members do. Each class has a body of its own, its
ancestors' fields and then its own, reached through the class vtable, so a `Circle` held as a `Shape` is written
`{"type":"Circle","value":{"side":1,"r":41}}`, shown as `Circle { side: 1, r: 41 }`, and compared and hashed with its class first: a `Shape`
never equals a `Circle`, whatever their common fields hold. <!-- test: inherit_derive_leaf -->
Swift has the trap this avoids: a subclass inherits its superclass's synthesized `Codable`, and its own properties are
not encoded. A leaf's fields are therefore the derive's, under the root's rules: a serde derive marks every one, <!-- xfail: inherit_leaf_unmarked_field -->
and a wire name or id names one field across the hierarchy, a default id counting the ancestors' fields first. <!-- xfail: inherit_leaf_wire_collision -->
A derived `Comparable` is refused on an extensible root, since two leaves held as the root have no order between them. <!-- xfail: inherit_root_derived_comparable -->
A serialized graph reads a leaf back as itself. Each entry is the object's own class, read off its vptr, behind a
`Shared<Shape>`, a `Weak<Shape>` or a `Shared<Area>` its root declares, and the reader builds that class; an entry of
a class the edge does not cover is a `TypeMismatch`. A leaf's own edges (a `Group extends Shape` holding its
`Shared<Shape>` children) make every class of its hierarchy a graph type, as an edge on the root would. <!-- test: inherit_graph_leaf -->
**An object of an extended hierarchy names its class wherever it is written**, held by value too:
`{"type":"Circle","value":{…}}`, the class by its name on every back end, since a hierarchy has no declaration order
to number its classes by. A value whose declared type does not fix its concrete one carries it, and is read back as it.
A by-value place holds exactly its declared class, so a `Circle` where a `Shape` is held by value is a `TypeMismatch`,
never a slice. A handle (an `Owned<Shape>`, an `Optional`, `DynamicArray` or `Map` of them, an `Owned<Shape>` handed to
a back end) builds whichever class under its own the data names, in a block of that class's size; a class outside it
is a `TypeMismatch`. Each class reads as itself: `deserializeJsonBuffer::<Circle>` builds a `Circle`, and a leaf meets
`Deserializable<Circle>` and `MergeDeserializable<Circle>`. A merge names the object's own class, an object being unable
to change class in place, except behind an `Owned`, where another class under the handle's replaces the object, read
whole, as a merge replaces any value it cannot merge into. <!-- test: inherit_serde_holders -->
Inside a graph the frame marks an object held inline in a node the same way, and an inline `Owned` is walked as the
class it holds, its own edges included. <!-- test: inherit_graph_holders -->
A contract over `This` is inherited as the root wrote it: `implements Equatable<This>` on `Shape` is
`Equatable<Shape>` on every leaf. That instance answers `Equatable<Circle>` too, because `Equatable` only takes its
parameter in: a member that is handed a `Shape` can be handed a `Circle`, which is Java's `Comparable<? super T>` and
C#'s `IComparable<in T>`, read off the contract rather than written. So `==`, `!=` and `<` on two `Circle`s, a
`Circle` at a `T: Equatable<T>` bound, a `Map<Circle, V>` key, a sort and an `Equatable<Circle>` value run the root's
members, which reach the leaf's overrides through the class vtable; a derived equality checks the class first, so two
leaves of different classes stay unequal. <!-- test: inherit_leaf_variance -->
A contract whose parameter comes back out does not stand for the leaf: a root's `Dup<Shape>`, whose `dup()` answers a
`Shape`, is not a `Dup<Circle>`, and a leaf at a `T: Dup<T>` bound is refused at the call. <!-- xfail: inherit_leaf_output_contract -->

### Depth — a declared budget ✅

See *The depth budget* above for the rule. `Widget -> Control -> Button -> …` — a chain that keeps adding
middle layers — runs out of budget and is refused at the type that asks for more than its base left: <!-- xfail: inherit_depth_exceeded -->

```
'Button' extends 'Control', which allows 1 more level(s) — so 'Button' may allow at most 0,
i.e. it must be `final`
```

The ceiling is `KAMA_INHERIT_DEPTH` in `kama.cemit.h`, a **compile-time constant of the compiler**, not a
per-project setting — it is a property of the language, not of a build. A hierarchy may ask for less than
the ceiling but never more, so a project can restrict itself further without rebuilding anything: a design
pattern that is only ever two layers says `maxDepth: 1` and the compiler holds it to that.

### Building kama without inheritance — `KAMA_INHERITANCE=0` ✅

```sh
make                      # inheritance in
make KAMA_INHERITANCE=0   # a compiler built without it
```

This is a **build-time switch on the compiler itself**, and it is not exposed to programs — there is no
flag or manifest key that turns inheritance off for a project. It exists for kama's own development, for
two reasons: to isolate what the feature costs the compiler (answerable only by building both ways and
subtracting), and to be the **extraction point** if inheritance is dropped — the `#if KAMA_INHERITANCE`
blocks are then the deletion list, already proven to compile without their contents.

Such a compiler rejects `extends`, a `virtual`/`abstract` class, and a `virtual`/`override`/`abstract`
method — all four, since a `virtual class` with no subclass still carries a vtable. `final` stays legal
(it seals a type; it does not extend one), and **contracts are untouched**: they are the intended way to
express polymorphism and keep their own vtables. The grammar still parses `extends`, so you get a real
diagnostic rather than a syntax error. `tools/check-no-inheritance.sh` builds the variant and exercises it.

**Owning a derived through a base handle (upcast).** A `Shared`/`Owned` over a derived class widens to one
over a base class (or a contract it satisfies) — the IS-A relationship, Liskov-style:

```kama fragment
Shared<Circle> c = new Circle.make();
Shared<Shape>  s = c;          // upcast — retain (both handles share one Circle)
Owned<Circle>  u = new Circle.make();
Owned<Shape>   o = give u;     // upcast — move (u consumed)
int32 a = s.describe();          // polymorphic: describe() calls the protected virtual area() -> Circle's
```

The widening is not a declaration's alone: a handle widens wherever one is bound — a `return`, an argument, an
assignment, a field, a payload — and a fresh handle (`shapeOf(c: makeCircle())`) widens as a named one does.

Polymorphism flows through the base's **public surface**, which invokes the `protected virtual` hooks
(Template Method) — you never call an overridable method through the handle directly. Destruction is
**virtual**: a `virtual`/`abstract resource` (and every owning contract handle) carries a vtable destructor
slot, so dropping through a base/contract handle runs the **most-derived** destructor's full chain — the
derived's owned resources are freed, never sliced, exactly once. (An upcast only ever yields an *owning*
handle or a scope-local borrow; an un-owned contract value can't be stored — see Contracts.) A slot of the base's own
type holds a base alone, so a derived value is refused there: a by-value parameter, a local, a store, an operand, and <!-- xfail: derived_value_into_base -->
each arm of a `?:` or a `match` that yields one.

## Contracts ✅

A **`contract`** is a public-only guarantee — "some type satisfying this contract." It carries signatures
only: no bodies, no fields, no dtor. Besides methods it may require a **`ctor`**, a **`static fn`** or a **`comptime` constant** (below), which
is how a bound gets to *construct* rather than only to call — `ctor T fromWide(int64 v)` on
`std::num::FixedBacking` is what lets generic fixed-point arithmetic narrow back to its backing type
(`tests/contract_requires_ctor.kama`).

```kama
type contract Shape for value, resource { fn int64 area(); }   // a public guarantee (a "type placeholder")
type value Circle implements Shape {                   // a value satisfies a contract, too
    int64 r;
    public ctor make(int64 r) { this.r = r; }
    public fn int64 area() { return r * r; }           // a method satisfying Shape MUST be `public`
}
fn int64 measure(Shape sh) { return sh.area(); }       // accept "any shape" — by value = zero-copy dispatch
```

A contract is represented as a fat pointer `{obj, vtbl}` (an implementation detail of type erasure — never
something you spell). Both a `value` and a `resource` may `implements` any number of contracts; a method that
satisfies a contract method **must be declared `public`** (the contract is public — a hidden implementer
would be reachable through the contract but not by name). The contract's own members take no visibility word: <!-- xfail: contract_member_private, contract_member_protected, contract_member_public -->
each is public by definition, so `public` is redundant and `private`/`protected` could not hold. A member
fewer callers may reach is a **non-goal**: a call through the contract reaches the member on every implementer,
so what restricts the caller is a parameter only that caller can build — a key type whose `ctor` it alone is <!-- test: contract_member_key --> <!-- xfail: contract_member_key_outsider -->
granted (`friend driver[mint]`) — and, inside a hierarchy, a `protected` method of the extensible `resource`.
A contract may **refine** another (`type contract
Animated for value, resource implements Drawable { … }`) for capability layering, without inheritance, and an
implementer of the refining contract implements its parents too, as Swift's protocol inheritance and Rust's <!-- test: contract_refinement_implies -->
supertraits do. A `Sprite implements Animated` satisfies a `Drawable` bound and binds to a `Drawable` value with
no `implements Drawable` of its own. An `Animated` value, `Owned<Animated>` or `Shared<Animated>` passes where the
`Drawable` one is wanted: the same object, with its vtable for `Drawable` read out of its `Animated` one. A
contract value whose contract does not refine the wanted one is refused, whatever object is behind it. <!-- xfail: contract_value_not_refined -->

**Passing a contract — by value vs. `ref`/`out`** (mirrors C#'s `ref` rule exactly):

- `Shape sh` (by value) — "use it as a shape." A concrete `Circle` coerces in (IS-A); zero-copy dispatch.
  This is the common path.
- `ref Shape sh` / `out Shape sh` — "I may **reseat** your handle." Requires the argument to be an actual
  `Shape` variable (its address is passed, so the reseat sticks); `out` additionally requires the callee to
  assign it and the call site to say `out`. Passing a **concrete type** by `ref`/`out`
  is a compile error — bind it first (`Shape s = c; measure(sh: ref s)`). Mutable references are *invariant*: <!-- xfail: iface_ref_concrete -->
  a `Circle` variable isn't a slot that could hold an arbitrary shape, so it can't back a `ref Shape`. An element
  of a container that grows is bound inside a window over it (`borrow xs.viewMut() as v { Shape s = v[0]; … ref s }`), <!-- xfail: ref_contract_element_advice -->
  since a contract local must not borrow storage that can move (below); one that no window holds still, such as a raw
  pointer's element, goes to a by-value `Shape sh` instead. <!-- xfail: unsafeptr_contract_ref_arg -->

**Borrow vs. storage — a contract value is second-class.** The fat pointer *borrows* its object, so a bare
contract value is fine as a **parameter or local** (the zero-copy polymorphic view above) but **cannot be <!-- xfail: iface_field, iface_return, iface_collection -->
stored beyond the call that made it** — a bare `Shape` **field**, **return type**, **collection element** or **`enum`
payload** is a compile error, because the borrowed object could die and leave it dangling. To keep polymorphism around, <!-- xfail: iface_field, iface_return, iface_collection, enum_payload_contract -->
**own the object** with a smart pointer over the contract (below). Ownership is always written explicitly —
never an implicit box. This is the language-wide rule **"a borrow lives in a parameter or a `borrow` window,
never in storage; storage requires ownership"** — the same reason a `ref` parameter can't be returned and a
returnable "reference" is always an owned smart-pointer handle.

A contract **local** borrows its object for as long as the local lives, so the object must stay where it is: a
local, a parameter, `this`, a field or an inline array's element of one, or an element a `borrow` window holds <!-- test: contract_element_borrow -->
still. A temporary is none of these:
`Counts c = W.make();` (a constructor, a call's value, an operator's, a `?:`, a `copy`) is refused in a declaration <!-- xfail: contract_local_temporary, contract_local_temporary_call, contract_local_ternary, contract_local_copy -->
and in a rebind alike, since nothing holds the value beyond the statement — bind it to a local first. A contract <!-- xfail: contract_local_temporary_rebind -->
PARAMETER takes one, since its borrow ends with the call. A move of what a contract local borrows (the object, what an
element is in, a payload binding's subject) leaves the local moved, `const` or not: a use of it after the move is <!-- xfail: contract_local_holds_move -->
refused (`const Counter c = l; eat(x: give l); c.get(k: 1)`), as is a move while a use of it is in flight
(`c.get(k: eat(x: give l))`) or inside a loop that uses it. A local used before the move, ended by its block, or bound <!-- test: contract_local_scope_move -->
again first lets the object move.
A widened scalar (`Formattable f = 5`) is a copy, not a <!-- test: contract_param_temporary, iface_arg_inline_ctor -->
borrow. Rust and C++ would keep the temporary alive to the end of the block, a hidden owner; kama writes the owner
down. Mutating a local through <!-- xfail: contract_local_over_element, contract_static -->
the contract is fine — the local never moves — but an element of a container that grows, or the value behind a
handle that can be reseated, is refused (`Formattable fo = arr[0]`, `Formattable fo = sh` over a `Shared<Box>`), and <!-- xfail: contract_local_over_handle -->
so is a `static` of a contract type. The value behind a handle is a contract through a contract PARAMETER, <!-- test: contract_param_over_handle -->
`width(f: sh)`, whose call holds `sh` still — the one way: Rust's `&*sh` freezes `sh` for the borrow's life, and
kama keeps every freeze a visible block. So does a handle over the contract itself, or over one that refines it <!-- test: contract_param_from_handle -->
(`draw(d: o)` with `Owned<Drawable> o`); a `ref` contract parameter takes no handle, since it reseats a contract <!-- xfail: contract_ref_param_from_handle -->
variable and a handle is none. A <!-- test: contract_local_rebind -->
contract local may be rebound (`fo = y`) to any object that outlives it; one declared in a block nested inside
the local's is refused, as a view store from a nested window is (rule 4 of *The window*), and so is a constant (an <!-- xfail: contract_local_store_inner -->
enum member, a `comptime` value) written there, which a contract value borrows through a copy made where it is written. <!-- xfail: contract_ref_param_lent_caller -->
A contract local of a nested block is no object of that block: it points at what it borrows, so it may be stored <!-- test: contract_local_nested_store -->
wherever that may (`{ Counter s = t; c = s; }`), and is refused wherever any object it may point at would be. <!-- xfail: contract_local_nested_store_dead -->
A `ref` contract parameter is its caller's variable, so the callee may point it only at an object the caller lent: <!-- test: contract_ref_param_lent_ok -->
a contract, `ref` or view parameter, or `this` in a method that borrows it, never a by-value parameter, a <!-- xfail: contract_ref_param_lent_callee -->
constructor's `this`, a `give fn`'s or a payload-less enum's, which is a copy, nor a local of its own, whether stored,
lent to a call that may store it, or borrowed by a contract local, nor a scalar a `type adapter` widens or a constant,
each borrowed through a copy in the call's frame, nor a contract parameter or local bound to any of those, even through <!-- xfail: contract_ref_param_lent_callee -->
another. In a loop, what a contract variable is bound to anywhere in a pass counts, in its condition or a `for`'s <!-- xfail: contract_ref_param_lent_callee -->
update as well, since a rebind after the store runs first on the next pass, a `continue`'s included; and one bound <!-- test: contract_ref_param_lent_ok -->
from another stands for what that one is bound to later in the pass, there and after the loop. And a call handed <!-- xfail: contract_window_write, contract_local_holds_move -->
`ref c` may point `c` at any object it is lent, so each lent argument and the receiver, whose type can hold the
contract's, must outlive `c` as a rebind's object must: no value, nothing of a nested block, no element of a <!-- xfail: contract_ref_param_lent_caller -->
container that grows, nothing behind a handle. A `BindableFunctionPtr` called with `ref c` lends the object it owns, <!-- xfail: contract_ref_param_lent_caller -->
which reseating it frees, so it is refused as a handle is, a field of one as well. One whose type cannot hold the <!-- xfail: contract_ref_param_lent_callee -->
contract's, a list of numbers or a contract value whose members hand back no object and point no `ref` at one, <!-- test: contract_ref_param_lent_ok -->
lends nothing `c` could be pointed at, and nor does a `const` one, read-only all the way down, a `const fn`'s <!-- test: contract_ref_param_lent_ok -->
receiver or a `const fnptr`'s object. From the call on, `c` stands for each object it was lent, as a rebind's <!-- xfail: contract_ref_param_lent_moved -->
object: giving one away leaves `c` moved, and a contract local handed `ref` is judged by them where it is stored. <!-- xfail: contract_ref_param_lent_callee -->
The call may read `c` before it points it anywhere, or not point it anywhere new, so a moved `c` handed to one by <!-- xfail: contract_ref_param_lent_moved -->
`ref` is a use of it, and is moved after. A scalar widened, or a constant borrowed, in an `if`, `while`, `do` or
`for` condition, an enum `match`'s subject or a `foreach` operand is a copy that ends with that statement, which C <!-- xfail: contract_ref_param_lent_caller -->
makes a block of its own, so it is lent to no `ref c` there; elsewhere it is a copy of the block the call is in.

**A contract value is a borrow, and is judged as one.** Made from a place (an argument, a local's initializer, a <!-- test: contract_borrow_const -->
rebinding, an operator's operand), it borrows that place for writing, as a `ref` parameter does, unless the contract
value is `const`, which borrows it as `const ref` does. So a `const` place goes only to a `const` contract value:
a `const` local, a `const ref` parameter or loop variable, `this` and a field in a `const fn`, an element of a <!-- xfail: contract_borrow_const_local, contract_borrow_const_ref_param, contract_borrow_const_loop_var, contract_borrow_const_fn_this, contract_borrow_const_fn_field, contract_borrow_const_element -->
`const ref` collection, a `const` handle, a payload a `match` binds over a `const` subject, a `const` contract value <!-- xfail: contract_borrow_const_shared, contract_borrow_const_match_binding -->
passed on, copied or rebound, a module constant a local is declared over, and an element behind an `UnsafeConstPtr`. <!-- xfail: contract_borrow_const_passed_on, contract_borrow_const_copy, contract_borrow_const_rebind, contract_borrow_comptime_constant, contract_borrow_const_raw_element -->
It holds for every contract, whatever its members: one whose members are all `const fn` is no exception, so adding a
writing member to a contract breaks its implementers and no caller. A contract value that is not `const` answers to
every other rule a `ref` argument answers to: a loop or a window that froze the place, a `scope` child reading it, a <!-- xfail: contract_borrow_frozen_loop, contract_borrow_scope_body -->
parallel body's capture. A contract local stands for the place it was made from, so a member that is not `const`, <!-- xfail: contract_borrow_parfor_capture -->
called through it, writes that place where the call is, and a rebinding adds to what the local stands for. <!-- xfail: contract_borrow_local_frozen_loop -->
A `borrow` window through a contract value views that place too: a member that is not `const`, called through a <!-- xfail: contract_window_write -->
contract parameter or local inside it, and a write of the object a contract local borrows, are writes of what it views; <!-- test: contract_window_read -->
a `const` member and a read stay legal.
A fresh value is nobody's place: a contract parameter keeps a call's result as any by-value parameter keeps one
(*A copy out of a `const` place stays read-only*), and a widened primitive is a copy. Until `0.9.1171` none of this
was judged. A contract parameter wrote a `const` place and grew a collection under the loop iterating it, a local
declared over a module constant wrote read-only storage, and four `scope` readers sharing a `const ref` place lost <!-- xfail: contract_borrow_scope_readers -->
40 to 60% of 8,000,000 increments through one.

**Owned contracts — `Owned`/`Shared`/`Weak<Shape>`.** A smart pointer *over a contract* owns the concrete
object behind a fat handle `{obj, vtbl}` (`Shared`/`Weak` add a `ctrl` block). `new Circle.make(...)` boxes a
concrete implementer into it; `p.draw()` dispatches polymorphically through the vtable; dropping the handle
runs the concrete destructor through a **virtual-destructor slot in the contract vtable**, then frees the
object. `Owned<Shape>` is move-only; `Shared<Shape>` retains/releases (`Weak<Shape>.tryUpgrade() ->
Optional<Shared<Shape>>`). Because the handle is an ordinary value type, it **stores** — as a field or a
function return:

```kama fragment
type resource Holder { Shared<Shape> shape;  public fn int64 area() { return this.shape.area(); } }
fn Owned<Shape> make(int64 s) { Owned<Shape> o = new Square.make(s: s); return give o; }
```

A `DynamicArray<Shared<Shape>>` (the engine's scene) works — polymorphic elements stored and dropped in RAII order.

### `type adapter` — a contract for a type you don't declare ✅

A type you declare lists its contracts in its own declaration (`implements C`). A type you don't declare — a
built-in, a std type, another package's type — gains one through an **adapter**, written in the module that
declares the contract: `type adapter <targets> implements C { … }`.

```kama fragment
// the module that declares DbParam
type contract DbParam for value, resource, enum, intrinsic { const fn int32 code(); }

type adapter <User> implements DbParam { public const fn int32 code() { return this.id * 10; } }   // a declared type
type adapter <int8, int16, int32> implements DbParam { public const fn int32 code() { return this; } }  // built-ins
type adapter <DynamicArray<uint8>> implements DbParam { … }                                  // one instance
type adapter <Optional> implements DbParam when [T: DbParam] {                               // every instance
    public const fn int32 code() { return match (this) { case Some(value: v): v.code(); case None: -1; }; }
}
```

**Targets.** A target is a built-in (a number, `bool`, `char`, `string`), a declared type of any kind the
contract's `for` list admits, one instance of a generic type, or a generic type written BARE, which in a target
list means every instance (the one place a bare generic is not its all-defaulted instance). A `when [T: C]`
narrows that to the instances whose arguments meet it, and names the generic type's OWN parameters. It is
refused beside a concrete target, which has no parameter for it to condition. A name that is not one of the <!-- xfail: when_on_adapter -->
type's parameters is refused rather than read as a fresh one, and so is a target that names no type. <!-- xfail: adapter_when_unknown_param, adapter_unknown_target -->
The contract's `for` list judges each target by the target's own kind, a generic one's every instance or one of <!-- xfail: contract_kind_gate_intrinsic, adapter_kind_gate_declared, adapter_kind_gate_generic_contract -->
them by the generic type's. <!-- xfail: adapter_kind_gate_template, adapter_kind_gate_instance -->

**Where.** An adapter lives in the module that declares its contract, and never over a type that module <!-- xfail: adapter_outside_contract_home -->
declares: there the declaration's own `implements` list is the one way. So a type's conformance to a contract <!-- xfail: adapter_own_type -->
is written in one of two places, the type's declaration or the contract's module. Across the modules of one
package this is how a dependency points the right way: `app::db` adapts `app::model::User` to its own <!-- test: adapter_declared_types -->
contract, and the model never imports the database layer. It also means at most one adapter for a (type,
contract) pair can exist in any program. Two packages cannot each supply one and leave an application that
owns neither unable to build, and a library that adds an adapter later can never collide with one a
consumer wrote. A program that wants a contract it doesn't own on a type it doesn't own wraps the type in
one of its own.

**Members.** Exactly one contract's members, covering all of it: its methods, constructors, statics and <!-- xfail: adapter_multi_contract, adapter_incomplete, adapter_pinned_incomplete -->
operators, each written as the type's own implementation would be — `public`, with the contract's signature. <!-- xfail: adapter_private_member, adapter_member_unmarked, adapter_pinned_signature -->
A field, a destructor or an `extends` is refused: an adapter adds a contract's members to types that already <!-- xfail: adapter_field, adapter_dtor, adapter_declared_field, adapter_extends -->
exist, never storage. So is anything else: a helper the contract does not declare, a constant, a `comptime fn`, <!-- xfail: adapter_helper, adapter_const, adapter_comptime_fn -->
a `friend` grant, a method-level `when` in a section as in the shared members. A constructor or a static is <!-- xfail: adapter_friend, adapter_section_when -->
supplied only to a contract that pins its implementer (`type contract C<T is This>`), whose `C::<X>` then <!-- xfail: adapter_ctor_unpinned -->
names it (below). Inside the block `This` is the target being adapted, resolved per member of the set, and over
a generic target the type's own parameters (`T`) are bound per instance; `this.m()` there is the target's own
member, never the contract's.

The `<…>` is a **set** because one body usually serves many targets — the prelude's numeric conformances are
one block per contract, not one per width — and a `<…> { … }` SECTION inside the body overrides it for the
targets it names:

```kama fragment
type contract Hashable for value, resource, enum, intrinsic { const fn uint64 hash(); }

type adapter <string> implements Hashable {        // a built-in gains a contract, in pure kama
    public const fn uint64 hash() {
        uint64 h = 2166136261ui64;                   // FNV-1a
        isize i = 0;
        while (i < this.length()) { h = (h ^ cast<uint64>(this[i])) * 16777619ui64; i = i + 1; }
        return h;
    }
}

type adapter <int8, int16, int32, int64, uint8, uint16, uint32, uint64>
    implements Comparable<This> { … }                // ONE body for eight widths

fn uint64 hashOf<K: Hashable>(K k) { return k.hash(); }   // `string` now satisfies the bound
```

The set form works because the bodies are **genuinely identical** across it — they use raw `<` / `==`,
which stay raw C operators for all-primitive operands. It is not a substitute for per-type dispatch: a
type list cannot serve `sqrt`, which needs a different C function per width (`sqrtf` vs `sqrt`), and kama
has no in-body type branching by design: `@compileFor` is a declaration-level gate (SPEC § *Conditional compilation*), and a body that branched on a type would be a second, hidden one.

A built-in gets **no `_classes` entry** — every "is this a user type?" test keys on that — so its
conformance hangs on a separate registry, and a **scalar** target's `this` is the value itself: the method
takes `T self` by value and the call is a plain `int32__hash(k)`. That is how `Map<int32, V>` /
`Set<int32>` get their keys. A declared target's conformance hangs on its own ClassInfo, and it gets the
ordinary `T__kama_as_C` vtable beside its other contracts, so it binds to a contract value like any implementer.

**A contract is a SCOPE.** An adapter decorates a type *within the scope of that contract*: its members are <!-- xfail: adapter_direct_call, adapter_declared_direct_call, adapter_elem_direct_call -->
the conformance's, kept apart from the type's own, and **not part of the type's API**. An adapter's member is
reached only where its contract is named — by a bound, by a contract value, or contract first for a member with
no receiver — never off the bare type or value. Without this, an adapter giving `int32` the contract `Weighable`
would put `.weight()` on every `int32` in the program, including code that never heard of it.

```kama fragment
int32 l = 3; int32 r = 7;
l.compareTo(other: r);                       // ERROR — `compareTo` is Comparable's, not int32's

fn Ordering cmp<T: Comparable<T>>(const ref T a, const ref T b) { return a.compareTo(other: b); }
cmp(a: l, b: r);                             // a BOUND — monomorphizes to a direct call, zero cost

Comparable<int32> c = l;
c.compareTo(other: r);                       // a CONTRACT VALUE — one indirect call

Parseable::<int32>.parse(text: "7");         // CONTRACT FIRST — a member with no receiver, a direct call
Codec::<int32>::width();                     // ...a static as `Box::<int32>::tag()`, a constructor as `.make`
```

| an adapter's… | concrete code | generic, one bound | generic, two bounds that both supply it |
|---|---|---|---|
| method | `Hashable h = n; h.hash();` | `x.hash()` | `A a = x; a.code();` |
| constructor | `Parseable::<int32>.parse(text: t)` | `T.parse(text: s)` | `A::<T>.parse(text: s)` |
| `static fn` | `Codec::<int32>::width()` | `T::width()` | `A::<T>::width()` |
| operator | — | `a + b` | — |

`C::<X>` names X's conformance to C, so contract first takes a contract that pins its implementer (`C<T is <!-- test: adapter_contract_first -->
This>`), a member that takes no receiver, and a type that conforms through an adapter; each is refused <!-- xfail: contract_first_unpinned, contract_first_receiver -->
otherwise. One way per situation: a type that declares `implements C` in its **own body** has its members as <!-- xfail: contract_first_own -->
its own, called bare (`Box.heavy()`), and under a single bound `T.heavy()` is the spelling — `C::<T>.heavy()` <!-- xfail: contract_first_single_bound -->
is for the generic whose two bounds both supply it, where the bare call is refused naming both. A constructor or <!-- xfail: adapter_member_two_bounds, adapter_ctor_two_bounds -->
a static off the bare type's name is refused naming the contract-first call (`int32.parse(…)`, `User.heavy()`, <!-- xfail: prim_ctor_bare, prim_ctor_bare_user, adapter_ctor_bare_declared, adapter_static_bare_declared -->
`User::width()`). Because the members are kept per conformance, two contracts' members of one name coexist <!-- test: adapter_member_per_contract, prim_ctor_through_bound -->
on one type, beside its own: two packages adapting `int32` to contracts of their own never collide. An
adapter's operator is reached under a bound, where it is the contract's (`a + b` with `T: Sat<T>` calls the <!-- test: adapter_operator_bound -->
adapter's `+`); the prelude's numeric conformances, whose bodies are the language's operators, keep those.
A compiler lowering names its contract itself: `"${x}"` reaches `Formattable`, `==` and `<` the prelude's
`Equatable` and `Comparable`.

**Widening — a primitive as a contract value.** A primitive or a `string` can be bound to a contract, as a
borrow or as an owning box, from any expression — a literal, a local, a field, a call or method result, a
cast, arithmetic — and in any position that takes a contract value: <!-- test: contract_intrinsic_box -->

```kama fragment
Hashable h = 3;                  // a BORROW — a fat pointer over block-scoped storage. Cannot escape:
fn void f(Hashable h) { … }      // the same escape check that governs every contract value applies.
Owned<Hashable> o = 42;          // an OWNING box — the form that can be a field, an element, a return.
Owned<Formattable> t = give s;   // a `string` box owns the string: a named one is handed off (`give`/`copy`)
```

The machinery is pay-for-what-you-use: the vtable and its deref thunks (a built-in's adapter method takes `self`
by value; a vtbl slot passes `void*`) are emitted only for the pairs a program actually widens. A bare named
`string` into an owning box is a compile error, as any owning hand-off without a marker is. <!-- xfail: owned_contract_string_bare -->

**History.** Before primitives had a spelling, the only way to give one a contract was `implements C for T`,
a block that reached into a type from anywhere in the program. M6 deleted it once primitives and enums got
spellings of their own. The adapter is its successor with a home: written only where the contract is
declared, and only for a type declared elsewhere. Its first form, `type intrinsic`, covered built-ins only,
and was renamed `type adapter` at `0.9.510`. <!-- xfail: intrinsic_block_renamed -->

**Coherence.** Two declarations of the same (contract, type) pair are a compile error: a declaration's own <!-- xfail: impl_conflict, adapter_dup -->
`implements` and an adapter, two adapters, or an adapter over every instance and another over one of them. <!-- xfail: adapter_overlap_instance -->
There is no specialization, and with the home rule above no such pair can span two packages. An adapter is a
declaration like any other, so `@compileFor` gates it, and coherence counts the adapters a build keeps: two <!-- test: adapter_compile_for -->
platforms may each adapt one pair. It takes no other attribute. <!-- xfail: adapter_attribute -->

## Static methods & operator overloading ✅

**Static methods** — a `static fn` has **no implicit `self`** and is called at the type level with named
args:

```kama
@generate(of)
type value Vec2 {
    public float64 x;  public float64 y;   // all-public transparent value → `@generate(of)` gives `Vec2.of(x:, y:)`
    public static fn float64 dot(Vec2 left, Vec2 right) { return left.x*right.x + left.y*right.y; }
}
fn uint8 main() {
    Vec2 a = Vec2.of(x: 1.0, y: 2.0);   Vec2 b = Vec2.of(x: 3.0, y: 4.0);
    float64 d = Vec2::dot(left: a, right: b);
    return 0;
}
```

A `static` method has no vtable slot (so it can't be `virtual`/`override`/`abstract`) and may not touch <!-- xfail: static_this -->
`this` or a bare field.

**`static` marks a method, and nothing else in a type.** A type holds no static storage, so `static` on a
field is a compile error that points at what was meant: a constant that belongs to the type is a `comptime` <!-- xfail: static_on_field -->
member (`public comptime int32 K = 4;`, read `V::K` — see *Compile-time constants*), and state every instance
shares is a module `static` (below). On a `ctor` (called on the type already), a `comptime` member or `comptime fn` <!-- xfail: static_on_ctor, static_on_comptime, static_on_comptime_fn -->
(type-associated already) and an operator (whose arity picks its form) the word adds nothing and is refused. <!-- xfail: static_on_operator -->
It used to be dropped without a word — `public static const int32 K = 4;` built a per-instance field.

**Module statics** — `static T name = const;` at module scope declares a module-level mutable variable
(MCU step 1). It is firmware's home for state that outlives any one call: ISR↔`main` flags, peripheral
handles, ring/DMA buffers, flash tables.

```kama
type value Uart { public uint32 data; }  // a peripheral's register block
static uint32 tick = 0;                          // deterministic const init at reset
static bool data_ready = false;
static InlineArray<uint8>#(256) rx_buf = [0; 256]; // a zeroed buffer: `{0}` in the C, in zero-fill
static UnsafePtr<Uart> uart = null;              // a peripheral handle, until assigned

fn void on_timer() { tick = tick + 1; } // shared with `main` in the same isolate
```

- **Per-isolate by construction.** A module `static` is *not* shared global state — each isolate gets its
  own copy (lowered `static KAMA_ISOLATE_LOCAL T name`: `_Thread_local` on native and on wasm — emscripten
  pthreads share one linear memory — and a plain zero-cost `static` on a single-core `--target embedded`). So
  a `static` **cannot be seen by another isolate → cannot race**; cross-isolate mutable sharing stays on the
  greppable `Atomic<T>` / shared-region seam (see [Concurrency](#concurrency-)). This unifies the MCU need with the threading
  model: the same declaration is race-free the day it runs multicore (proven ThreadSanitizer-clean).
  The one place the copy is a trap rather than a guarantee is a thread **kama did not create** — a C
  callback — which sees every static at its declared initialiser; that is what `@foreignEntry` regions
  check at compile time (see *Foreign entry points* under *No-heap subset*). <!-- xfail: foreign_entry_static_read -->
- **The MCU shape, deliberately.** The type must be a **value, `UnsafePtr`, `Simd`, or an `InlineArray` of values**
  (owns nothing, needs no teardown); a destructible `resource`, `string`, or smart pointer is rejected — <!-- xfail: module_static_resource -->
  and the rejection states the stance, not a queue entry: **persistence is ownership.** A resource that
  must outlive a frame lives in an `Owned<T>`, and `release()` hands it to a foreign API's userdata slot
  (see *Smart pointers*); a `static` is not a home for one.
- **Every static states its start**, as every local does (a local with no initializer is an error, above): <!-- xfail: local_no_initializer -->
  `static int32 n;` is refused, and the message writes out the zero to state where the type has one. <!-- xfail: static_no_initializer -->
  Zero bytes are a value of some types and not of others — an `fnptr` read as null
  and crashed, an enum read as its first variant, an `Optional` as `Some(0)` — and a forgotten start is a bug,
  not a choice, as it is for a field. Rust, Zig and Swift require the initializer too. A stated zero costs
  nothing: an all-zero aggregate is `{0}` in the C, which a C compiler puts in zero-fill, as it put the implicit one.
- **The initializer is a compile-time constant, evaluated as a `comptime`'s is:** a literal, `null`, `sizeof`, <!-- test: static_arith_init, static_initializers -->
  const arithmetic, an array literal or `[v; N]`, a plain enum's member, an enum's variant with its payload (a
  generic one's instance is the static's type: `static Optional<F> h = Optional::None;`), a value type built from
  constants (`Pair.of(a: 1, b: 2)`, its ctor run by the compiler: an array field set by a literal or filled in a loop, <!-- test: static_value_shapes -->
  or set whole from a local array of values, as `F32Mat3.identity()` sets its columns, <!-- test: static_array_of_values -->
  a raw-pointer field set to `null`, a field that is an enum with payloads or an `fnptr`, <!-- test: comptime_payload_enum, comptime_fnptr_field -->
  set by the ctor; its fields' types are read where the type is declared, so the static's file
  imports the type alone), another `comptime`, a `comptime fn` call, and a function's name for an
  `fnptr` (`static F f = twice;`). Each is held to the bind's own rules: a function of another shape, or a `bool`
  into a payload's `int32`, is refused. One that cannot be computed, such as a division by zero, is an error at <!-- xfail: static_init_div_zero, static_initializer_mismatch -->
  its line, and a runtime initializer (a call / `new` / `spawn`) is refused. <!-- xfail: module_static_runtime_init -->
  These restrictions are not stopgaps: const-init is the deterministic reset-time init a bare-metal target
  wants (no static-init-order fiasco, no startup hook), and value-only keeps global data off the heap. A
  `static` is **file-private**: it may not appear in an `export { … }` list, and no other file — not <!-- xfail: export_module_static -->
  even a sibling in the same module — can name it. Per-isolate storage is why: a second translation
  unit could only get its own copy, which would be a silent correctness bug rather than sharing.
  Publish a **`comptime`** if the value is constant, or a function if it is not. (Privacy is the
  language's rule, not C's: the emitted object has external linkage, declared `extern` in the shared
  header and defined once in its unit — the shape every function has — because a **generic** type's
  bodies are emitted in that header ahead of every unit, and a generic destructor counting into a
  module static in its own file is ordinary code.) A `hardware`
  static (`static hardware T name`) adds the
  `volatile` qualifier for an MMIO register or single-core ISR↔loop flag — `volatile T` for a scalar,
  `volatile T*` for an `UnsafePtr<T>` handle.

### Compile-time constants — `comptime` ✅

A `comptime` declaration is a **named compile-time constant** (const-eval 6b-2). Three keywords name three
orthogonal axes: `const` = *runtime immutability*, `static` = *runtime associated storage*, `comptime` =
*computed at compile time* (and therefore also immutable and associated — those fall out). Unlike Rust's
`const` (which fuses immutable + compile-time), Kama keeps them separate: `const` may bind a runtime value
(`const Box b = Box.make(...)`), while `comptime` must fold before the program runs.

One keyword, three scopes:

```kama
comptime int32 CAP = 64;                 // module scope — a shared named constant
comptime int32 CAP2 = CAP + 1;           // may reference an earlier comptime (folds to 65)

type value Palette {
    public comptime int32 SIZE = 4;      // type-associated — read `Palette::SIZE`
    comptime int32 SEED = 100;           // private (default for a `value`) — internal use only
}

fn void demo() {
    comptime int32 N = 8;                            // local (function or block scope)
    InlineArray<int32>#(N) a = [0; (N)];            // drives a comptime size and fill
    InlineArray<int32>#(Palette::SIZE) b = [0; (Palette::SIZE)];
}
```

- **Where it lives sets how it's reached.** A **module** `comptime` is a module-level named constant, and
  it is the one module-scope declaration that **can** be published: name it in `export { … }` and a
  consumer may `import` it, spell it `mod::NAME`, size a type with it, or take its address — the same
  file rung a function obeys, so an unexported one stays private to its file. (Contrast the mutable <!-- xfail: export_const_unexported -->
  `static` above, which is file-private and not exportable at all.) A **type** `comptime` is read as
  **`Type::NAME`**, in its own type's `comptime fn` too — via `::` <!-- xfail: comptime_fn_own_const_bare -->
  (the associated-item operator, like an enum variant `Result::Ok` or a static factory `Deque::withAllocator`);
  `.` stays reserved for constructors and instance access. Inside the type, `This::NAME` names it too (*`This`*, below), <!-- test: this_receiver -->
  and a field's store takes it as it takes any value of its type, a generic type's and an enum's included. <!-- test: type_constant_store -->
  A type `comptime` obeys **member visibility**
  (`public`/`private`/`protected`, default private for a `value`) — a private one is usable only inside the
  type's own code, its fields' types and defaults, its members' signatures and an enum's payloads and values
  included, the same rule and diagnostic as a private field, <!-- test: type_comptime_private_own_code --> <!-- xfail: type_comptime_private_field_default --> and that holds in a compile-time position
  too: another constant's initializer or an array size may not read it from outside either. (Before `0.9.444` <!-- xfail: type_comptime_private_fold, type_comptime_private_size -->
  those two read the fold directly and a private constant leaked into both.) A **local** `comptime` is scoped
  to its function or block.
- **Initializer must fold** — a literal, a `sizeof`/`alignof` (on this build's target — see *Writing a
  collection in kama*), const arithmetic, another `comptime`, a `comptime fn` call, an enum's variant with its
  payload when the enum owns nothing (`comptime Pick P = Pick::Two(a: 3, b: 4);`, as a `static`'s start), a <!-- test: comptime_payload_enum -->
  function's name for an `fnptr`, or — for an
  `InlineArray`-typed constant — an **array literal** of foldable elements (`[1, 2, 3]` or the `[v; N]` fill
  form, or values built by ctors: `[Cell.at(x: 1, y: 2), …]`), which bakes as a `static const` table. <!-- test: comptime_value_array -->
  A `comptime` whose initializer can't fold is an error **at the <!-- xfail: comptime_sizeof_extern_value -->
  declaration** (a `comptime` local's message points you back to `const` for a runtime-initialized immutable).
- **A value type.** A `comptime` may hold a `type value` whose fields are numbers, `bool`s, `char`s, raw pointers
  (whose one compile-time value is `null`: nothing at compile time allocates or takes an address), enums that own
  nothing (`Optional<int32>`, `Pick::One(v: 3)`), `fnptr`s, fixed arrays or value types of those, built by one of its <!-- test: comptime_payload_enum, comptime_fnptr_field -->
  ctors — the compiler RUNS the ctor, and a method or <!-- test: comptime_value_type -->
  operator the initializer calls, and bakes the result as a `static const` object:
  `public comptime Perm R = Perm.fromBits(bits: 4);`, then `Perm::R | Perm::W`. A constant may be of its
  own type, a private ctor builds the type's own constants, and `@generate(of)`/`zero` build one too. There is
  no marker on the ctor: the `comptime` at the use site is the explicit part, and a body that leaves the
  subset (a print, an allocation, a call into C) is an error at the constant naming the member and the <!-- xfail: comptime_value_impure_ctor -->
  construct. What cannot be a compile-time value is refused there too: a `resource`, a field the compiler <!-- xfail: comptime_value_resource, comptime_generic_value_field -->
  cannot hold, a fallible ctor, a ctor the reader may not call, and an initializer of another type. <!-- xfail: comptime_value_fallible_ctor, comptime_value_private_ctor, comptime_value_type_mismatch -->
  An enum whose payload owns memory is refused as a `resource` is, since nothing baked is ever dropped. <!-- xfail: comptime_owning_enum -->
  A constant built by a ctor or by `default` takes each field's elected default as run time does, and `match` <!-- test: generate_default_fields -->
  reads an enum constant at compile time as at run time (*The subset*, below). <!-- test: comptime_match -->
  At run time the constant reads as a value: an operator or a `const fn` gets a copy, and a method that is
  not `const fn`, a `ref` argument or a field store is refused — it is read-only storage. <!-- xfail: comptime_value_mutate, comptime_value_write -->
  So is a `ref T` result handing out a place in it, refused at the `return`; a `const ref T` result may, <!-- xfail: comptime_ref_return -->
  from a module's constant or a type's (`return Q::T[i];`), which outlives every call. <!-- test: comptime_const_ref_return -->
- **Text.** A `comptime string` holds text the compiler builds from literals, other text constants, `+`, and an <!-- test: comptime_text -->
  interpolation whose holes are all text: `comptime string BANNER = "${FORMAT} / ${FULL}";`, at a module, in a type
  (`"mesh: " + Mesh::extensions`) or in a body. It is baked once as a literal in read-only storage, and a read IS that
  literal: a hand-off takes it with no `give` or `copy`, nothing frees it, and a `ref` argument or a write is refused, <!-- xfail: comptime_text_ref_arg -->
  once. A number hole, a format spec and a `comptime fn` that returns text are compile-time formatting, which is <!-- xfail: comptime_text_number_hole, comptime_text_spec, comptime_text_fn -->
  KR-605, and each is refused naming it; so is any operator but `+` — `NAME == "glTF"` is a question for run time. <!-- xfail: comptime_text_operator -->
  Text where a number is declared, or the reverse, is one mistake and said once. A `static string` stays refused: a <!-- xfail: comptime_text_kind_mismatch, comptime_text_static -->
  `static` is a value with no teardown, and text that changes is owned.
- **A generic value type** is a value type like any other: `public comptime Metric<VirtualMachine> CPU_USAGE_AVERAGE = <!-- test: comptime_typed_metric, comptime_generic_value -->
  Metric.of(counter: 2);`. A bare ctor's instance is named as at run time — by a turbofish on the type
  (`Metric::<VirtualMachine>.of(…)`), else by the type of the place it is built for: the constant itself, a local,
  a `return`, an argument, a field, an assignment — which is the one source a phantom parameter like `E` has. Its
  members run as the instance's, every argument bound as at run time: `T` in `Box<int32>` is `int32`, a const
  parameter reads as its value (`1i64 << F`), a type parameter names its argument (`T::fromInt64(…)`, `B.fromWide(…)`),
  a turbofish on a static's owner names the instance it runs on (`Box::<int64>::width()`), and a value whose type is
  a parameter reaches what its bound supplies, a number's adapter included — so `cast` through `Fixed` folds, and a <!-- xfail: cast_bound_comptime_fixed_none -->
  `None` there is refused by name. A value of a concrete type reaches no adapter's member, at compile time as at <!-- xfail: comptime_generic_concrete_member -->
  run time. An instance whose fields are not compile-time values is refused naming the field's actual type. With <!-- xfail: comptime_generic_value_field -->
  nothing to name the instance, the ctor is refused with the run-time sentence. <!-- xfail: comptime_generic_value_unpinned -->
- **One rule at every scope.** A module, a type and a local `comptime` are folded by the same interpreter, so
  they take the same initializers and refuse the same ones — a float, a table, a `comptime fn` call, a <!-- test: comptime_type_parity, comptime_named_args -->
  later-declared constant and a struct's `sizeof` or `alignof` work at all three. Until `0.9.444` a type's <!-- test: comptime_layout -->
  constant had only an integer fold (plus C evaluating what it could not) and a local one only "C can compute
  it", so one declaration meant three things by position; that ruling refused a layout at all three until
  kama had a model of the target to fold it from, which `0.9.660` added (the C compiler re-checks each answer). A plain `const` *local* whose initializer
  happens to fold is *opportunistically* usable in a compile-time position too (mirroring C++ `const` vs
  `constexpr`: `const` works when it can, `comptime` guarantees it); at module and type scope there is no
  runtime init point, so `comptime` is the only named-constant form.
- **Lowering — real storage, baked references.** A `comptime` emits a genuine `static const T` symbol, so it
  is addressable and `@section`/flash-placeable (an MCU `.rodata` table). But a reference from *another*
  constant's initializer (`CAP2 = CAP + 1`) or a comptime size is **baked to a literal** in the emitted
  C. That sidesteps C's "initializer element is not constant" rule and, more importantly, means **there is no
  static-initialization-order dependency** — Kama has no dynamic global init to order (the C++ init-order
  fiasco cannot occur here). Constants are **order-free**, like types and functions: one may read a constant <!-- test: comptime_const_file_order -->
  declared after it, in the same file or another, whatever order the files sort in. The one reference that
  cannot resolve is a **cycle**, and it is a compile error naming the constant, not undefined behavior. <!-- xfail: comptime_const_cycle -->
  An `InlineArray` whose size does not fold is refused at its declaration, naming the size. <!-- xfail: inline_array_size_runtime_static, inline_array_size_unknown, inline_array_size_local, comptime_fn_size_failed -->
### Compile-time functions — `comptime fn` ✅

A **`comptime fn`** is a function the compiler RUNS at compile time to bake its result into a `static const`
scalar or **table** — a CRC / gamma / trig lookup table computed once, sitting in `.rodata`/flash with zero
runtime cost (const-eval 6b-3). It extends the `comptime` axis to *computation*: `comptime` constants name a
compile-time *value*; a `comptime fn` produces one. A comptime function is necessarily `static` (it has no
runtime `this` to read), so the bare `comptime fn` form is the whole story — no extra marker.

```kama fragment
comptime fn InlineArray<uint8>#(256) crcTable() {           // top-level compile-time function
    InlineArray<uint8>#(256) t = [0; 256];
    for (int32 i = 0; i < 256; i = i + 1) {
        uint8 c = cast<uint8>(i);
        for (int32 k = 0; k < 8; k = k + 1) {
            c = ((c & 1) != 0) ? cast<uint8>((c >> 1) ^ 0x8C) : cast<uint8>(c >> 1);
        }
        t[i] = c;
    }
    return t;
}
comptime InlineArray<uint8>#(256) CRC = crcTable();   // baked → static const InlineArray__kama_of__uint8__kama_and__256__kama_end CRC = {.v={…}};

type value Palette {
    comptime fn int32 sq(int32 x) { return x * x; }             // private (default) — internal helper
    public comptime fn InlineArray<int32>#(8) squares() { … }    // read `Palette::squares()`
}
```

- **A baked table is a table wherever it is imported.** A file that imports `CRC` indexes, iterates and <!-- test: comptime_table_imported -->
  `.view()`s it exactly as its own file does, in safe code; a generated table can live in a file of its own.
- **Comptime-only.** A `comptime fn` is a compile-time symbol; it is **never emitted as C**. It may be
  *called* only from a comptime context — a `comptime` constant initializer, a comptime argument, or
  another `comptime fn`. A runtime-position call is a clean error pointing at the `comptime` constant form.
  (The dual-use half is the one below: a value type's ctor, methods and operators are ordinary run-time
  code that ALSO runs at compile time when a compile-time expression calls them.)
- **Both scopes, member visibility.** A top-level `comptime fn` is a module-level compile-time function; a
  **type-associated** one is read `Type::name()` and obeys member visibility — **default private** (scoped
  and access-restricted, like any member), callable from outside only when marked `public`. A private
  type-associated comptime fn is callable from within its own type's comptime fns.
- **A function like any other.** A top-level `comptime fn` leaves its file through `export { … };` and is
  reached by `import`, exactly as a function is, `as` included; its body runs in the file that DECLARED it,
  so it may use that file's private helpers and constants wherever it is called from. <!-- test: comptime_fn_export -->
  An imported one is still compile-time only: a runtime call to it is rejected. <!-- xfail: comptime_fn_imported_runtime_call -->
  It shares the one name space of functions: kama has no overloading, so a second function of its name in
  the module — `comptime` or not — is rejected, <!-- xfail: comptime_fn_duplicate, comptime_fn_dup_runtime_fn -->
  and no binding may take its name (kama has no shadowing). <!-- xfail: comptime_fn_shadowed_by_local -->
  A compile-time expression that calls a runtime `fn` is rejected, saying so. <!-- xfail: comptime_const_calls_runtime_fn -->
- **The subset.** Integer (all widths, `isize`/`usize`/`clong`/`culong` included at the width of the target being <!-- test: comptime_target_width -->
  built), `float32`/`float64`, `bool`, `char`, an enum (one that owns nothing; a payload-less one at its declared <!-- test: comptime_match -->
  tag width, so an `: int64` one keeps all 64 bits), fixed `InlineArray<T>#(N)`, and a `type value` whose fields are
  those. **Every operation computes at its own type, as run time does:** `T op T` is a `T`, an unsuffixed literal
  takes the other operand's, unsigned wraps at its width, and a signed result past its type, which traps at run
  time, is a compile error naming the operation. So on wasm32 `(Big + 1) / 2`, with `Big` a `usize` 2^32 − 1, is 0 <!-- xfail: comptime_overflow_signed, comptime_overflow_signed_const -->
  as at run time, and a constant past the target's `usize` meets the range check a run-time literal meets, never
  baked for the C compiler to truncate (`tools/check-comptime-width.sh` holds it at wasm32, LLP64 and 64-bit
  widths). Statements: local + `const` decls, `=`
  assignment, fixed-array element writes (`t[i] = …`) and field writes (`this.f = …`), `if`/`else`,
  `for`/`while`/`do`, `foreach` over a fixed array, `break`/`continue`, `return`, and `match`. Expressions: arithmetic / bitwise / comparison /
  logical (short-circuit) / ternary / cast / `match`, array index and field reads, and calls to other comptime fns and
  to a value type's ctors, methods, operators and `static fn`s.
- **`match` runs as at run time**, as Rust's `const fn` runs `match` and Zig's comptime runs `switch`: the arm the <!-- test: comptime_match -->
  subject's case names, else `_`, its payload bound by field name, its arms held to the run-time rules (every case
  covered, one type). An arm's `return` leaves the `comptime fn` and its `break` and `continue` reach the loop around
  it, whether the `match` is a value or a statement. A compile-time initializer (a `comptime`, a `static`, a `comptime`
  local) is a typed position, as a local's initializer is, so `comptime int32 K = match (C) { … };` is one; it runs
  apart from any function or loop, so no `return`, `break` or `continue` leaves it. <!-- xfail: comptime_match_return_leaves_init, comptime_match_break_leaves_init -->
- **Checked like run-time code, on every path.** A `comptime fn` body and every compile-time initializer (a <!-- xfail: static_init_untaken_path, static_init_match_not_exhaustive -->
  `comptime`'s, a `static`'s, a `comptime` local's) answer to the rules run-time code answers to — names, types, argument labels, no implicit numeric conversion — on EVERY
  path: the branch no evaluation takes, and a `comptime fn` no constant calls, are checked like the rest, and a <!-- xfail: comptime_fn_untaken_branch, comptime_fn_uncalled_checked, comptime_init_untaken_ternary -->
  generic type's `comptime fn` with its member bodies. A call to another `comptime fn` there is a call like any <!-- xfail: comptime_generic_member_checked -->
  other. One rule at every scope, so `cast<uint8>(300)` is refused inside a `comptime fn` exactly as in a <!-- xfail: comptime_fn_narrow_cast -->
  run-time fn, while a value's cast wraps in both; and a `sizeof` is a `usize` there too. <!-- xfail: comptime_fn_numeric_conversion -->
- **Purity → reproducible builds.** A comptime fn is deterministic and effect-free: no I/O, no `new`/`spawn`,
  no FFI, no reads of mutable `static`s, no pointers/strings, and it may call **only** another `comptime fn`
  or a value type's member whose body keeps the same rules.
  These are enforced structurally, on every path of the `comptime fn` — a branch no evaluation takes too — so <!-- xfail: comptime_subset_every_path -->
  anything outside the subset is a clean diagnostic, and the same inputs always bake the same output. A value
  type's member stays run-time code that also runs at compile time: its body keeps the rules on the paths a
  compile-time call runs, and a branch only run time takes (a `panic` guard, say) is its own business.
- **Bounded.** A step budget (and call-depth cap) guarantees a runaway comptime fn can't hang the compiler
  (as C++ constexpr-steps / Zig `@setEvalBranchQuota`); exceeding it is a clean diagnostic naming the fn.

### Compile-time assertions — `comptime assert` ✅

A **`comptime assert(cond:, msg:)`** states a premise the build must satisfy. It takes the same arguments
as the runtime [`assert`](#writing-a-collection-in-kama--sizeof-panicassert-place-returning-methods-) —
`msg:` mandatory, the condition's source text auto-appended to the diagnostic — and only the `comptime`
marker differs, because only *when* it is checked differs. It emits no runtime code: an assertion that
holds costs nothing, and one that fails is a build error rather than a trap.

```kama
comptime assert(cond: sizeof(int32) * 8 == 32, msg: "int32 must be 32 bits");   // module scope

type value Fixed comptime(int32 F) {
    comptime assert(cond: F > 0 && F < 32, msg: "fractional bits must fit the backing");
}

type value Vertex { public float32 x; public float32 y; public float32 z; public float32 u; public float32 v; }
comptime assert(cond: sizeof(Vertex) == 20, msg: "vertex buffer stride");       // a layout claim

fn void render() {
    comptime assert(cond: sizeof(float64) == 8, msg: "float64 is 8 bytes");     // and inside a body
}
```

- **Three scopes: module, type member, statement.** A `comptime assert` in a **generic** — type or
  function — is checked **once per instantiation**, with that instance's arguments bound, so the failure
  names the use site (`assertion failed: F > 0 && F < 32 … [with F = 40]`). That is what lets a generic
  reject a bad argument instead of miscompiling. A member assert has no visibility: `public` on one is an
  error.
- **`msg:` must be a plain string LITERAL** — stricter than the runtime `assert`, which takes any string
  expression. The reason is the second lowering below, whose message has to be a literal; one rule for
  both beats a rule that changes with the predicate.
- **One surface, two lowerings.** Which one applies is decided by the predicate, not by the author:
  - **kama answers it** when the predicate folds — literals, `comptime` constants, comptime
    parameters, `sizeof`/`alignof` (from the target's layout model, see *Writing a collection in kama*), and
    arithmetic/comparison/logic over those. The failure is an ordinary kama diagnostic, so **`kama check` and <!-- xfail: comptime_assert_layout_false -->
    the LSP report it** — for the target being checked: a claim that holds on a 64-bit host and not on wasm32
    is reported by `kama check --target WASM`.
  - **The C compiler answers it** when the predicate turns on a layout kama has no model of — a `type extern
    value`'s, which is the C header's, or any layout on an arch the model does not cover. kama emits a C11
    `_Static_assert` carrying the message, and the target's real ABI decides; this form fails at BUILD, not
    at `kama check`, since `kama check` runs no C compiler. <!-- xfail: comptime_assert_extern_layout -->
  - Anything else — a predicate naming a runtime value, or mixing a layout fact with one — is an error. <!-- xfail: comptime_assert_runtime_cond -->
- **Not a `debugAssert`.** There is no release-stripped variant, because there is nothing to strip: a
  compile-time assertion never reaches the running program.

**MCU codegen attributes (step 4)** — `@interrupt` and `@section(".x")` are declaration attributes (the
existing `@name(args)` mechanism, extended from serialization to functions + statics). Each emits a C
`__attribute__((...))` **only** on the declaration it annotates; un-annotated code is byte-identical.

```kama fragment
@section(".isr_vector") static hardware UnsafePtr<uint32> vtor;   // -> __attribute__((section(".isr_vector")))

@linkName("SysTick_Handler") @interrupt expose fn void onSysTick() { … }   // -> __attribute__((interrupt, used))
```

- **`@interrupt`** binds a function to an interrupt vector: it emits `__attribute__((interrupt, used))`,
  the ISR calling convention on **Cortex-M / RISC-V / classic ARM** (`used` keeps it past `--gc-sections`).
  The handler must be `void h()` (no params, no return path) and must be **`expose`d** so it has an exported
  symbol the vector table can reference — which the startup code usually fixes (`SysTick_Handler`), so an ISR
  normally carries `@linkName` too; without it the symbol is module-qualified like any exposed name. AVR's `ISR(VECTOR)` macro form (`@interrupt("VECTOR")`) is a later step.
- **`@section(".name")`** places a module static *or* a function in a named linker section — the ISR vector
  table, a flash const table, a `.ramfunc`, or a DMA RAM bank. The board's linker script owns the addresses.

**Layout control — `@align(N)` / `@packed`.** The same passthrough mechanism, applied to a TYPE rather than
a declaration: `@align(N)` emits `__attribute__((aligned(N)))` and `@packed` emits `((packed))` on the
struct kama generates. They are the companion to layout *verification* — `sizeof`/`alignof` fold and
`comptime assert` checks them — and verification shipped first deliberately, because asserting a layout is
what makes stating one safe.

```kama
@packed  type value Reg  { public uint8 ctrl; public uint32 data; }   // sizeof 5, not 8 — an MMIO block
@align(16) type value Vec4 { public float32 x; public float32 y; public float32 z; public float32 w; }
comptime assert(cond: sizeof(Reg) == 5, msg: "the wire format is 5 bytes");
```

- **The C compiler owns layout; kama predicts it and is checked.** kama emits C and the C compiler lays the
  struct out. kama's compile-time `sizeof`/`alignof` come from a model of the target that applies these
  attributes as GCC and clang do (`@packed` puts every member at alignment 1, `@align(N)` raises the
  struct's), and every baked answer is a `_Static_assert` in the emitted C — so the model is never a second
  source of truth that could silently disagree: where it would, the build fails.
- **`N` must be a power of two, 1 to 4096.** Not passthrough, because gcc and clang do not *refuse* a
  non-power-of-two — they round it **up**, so `@align(3)` would compile and quietly mean 4.
- **Types with a struct only** — `type value` and `type resource`. An `enum` is refused: a payload-less one <!-- xfail: layout_attr_on_enum -->
  lowers to an integer and a tagged one to a tag plus a per-variant union, which an outer `packed` would
  not reach; an enum states its layout with `type enum E : IntType` instead. A **declaration** is refused <!-- xfail: layout_attr_on_static -->
  too, so there is one way to align an object rather than two: write `@align(64) type value Buf {…}` and
  declare the static with that type. Rust makes the same call — `#[repr(align(N))]` is types-only.
- A type may carry both, and either may sit beside `@generate(...)`. Fixtures: `tests/layout_align_packed.kama`,
  `tests/xfail/align_not_power_of_two.kama`, `layout_attr_on_enum.kama`, `layout_attr_on_static.kama`.
- **A member of a `@packed` type may sit at any address.** A compound assignment on one (`rs[1].data |= m`,
  `p.w += W.make(x: 2)`) reaches it through the packed object it is in, whose alignment is 1, and works on an aligned
  copy, so no pointer to it is made: the place is reached once, before the right side runs, and held as any place is. <!-- test: packed_compound, shared_hold_packed -->
  A `ref` to one, a method called on one and a value built into one still take its address, which is misaligned
  (KR-640).

**Operator overloading** — the sanctioned exception to named-args-only (a binary operator has exactly two
operands, positional by nature). The full overloadable set is supported: arithmetic `+ - * / %`, comparison
`== != < > <= >=`, bitwise `& | ^ << >>`, unary `- ! ~`, and `++`/`--`. **Arity picks the form:**

| params | form | example | `a op b` lowers to |
|--------|------|---------|--------------------|
| 0 | unary on `this` | `Vec2 operator-()` | `Vec2__kama_op_neg(&a)` |
| 1 | binary **method** (`this` is the left operand) | `Vec2 operator+(Vec2 rhs)` | `Vec2__kama_op_add(&a, b)` |
| 2 | binary **free** (both explicit) | `Vec2 operator*(float64 s, Vec2 v)` | `Vec2__kama_op_mul__free_lfloat64(a, b)` |

The free form handles the mixed-type case a method can't — a primitive on the **left** (`s * v`). Dispatch
prefers the method form on the left operand's type, else a free form on either operand's type. A binary or
unary expression whose operands are all primitives keeps the built-in C operator (zero overhead). A user operator's <!-- test: operator_result_type -->
result is its declared return type, whatever its operands are: `~w` with `int32 operator~()` is an `int32`, and does <!-- xfail: operator_result_type -->
not initialize a `W`.

**An operand taken by value is an argument.** The operator owns that parameter and drops it, so a named resource <!-- test: operator_resource_operand -->
operand is handed over as the same value passed to a call is: under `Copyable(bare: copy)` it is copied and stays
the caller's, and any other resource moves, so reading it afterwards is refused as after a call. The left operand <!-- xfail: operator_operand_moved -->
of the method form is `this`, a borrow, and is never moved; a temporary there (`(x + y) + z`) is dropped with the
statement's scope, as a unary operator's value is wherever it is a temporary (`-(-a)`, `(-a).get()`, `++a;`). <!-- test: operator_unary_result_drop -->
A temporary that hands out the place a store writes is dropped there too, with what the store put in it (`(-m)[i] = mkR()`, <!-- test: store_through_temporary_place -->
`(-m).at(i: 0) = mkR()`). A store back into the operand re-arms it, as it does after a call, so a resource whose operator is <!-- test: operator_free_form_update -->
the free form is updated by either spelling, `f = f + g` or `f += g`, and a compound drops the value it replaces
unless the operator took it. A compound is its operator's when either operand is a user type, so `x += w` updates a <!-- test: operator_compound_number_target -->
number through `int32 operator+(int32 a, V b)`, and what the operator returns is stored back, so it must be the
target's type: `x += 2` on a `V` whose `operator+` returns `int32` is refused, as `x = x + 2` is. <!-- xfail: operator_compound_result_type --> In a generic body an operand of the body's own type parameter is judged in each instance, where
its type is known: `a + a + a` under an `Arithmetic` bound copies a number, a value or a `Copyable(bare: copy)` resource,
and with a resource that has no `Copyable` it is refused where that instance is made. Until `0.9.960` a by-value <!-- xfail: operator_operand_moved_generic -->
operand was handed over bitwise, so `other + x` and `2.0 * x` released a reference `x` still held: a use-after-free in
safe code. Until `0.9.962` a temporary left operand (a call's or an operator's result) was never dropped.
An operand whose parameter is a contract value is borrowed, as a contract argument is: it stays the caller's, and the <!-- test: operator_contract_operand -->
operator reads and writes it in place. It says `const` as a parameter does (`Sum operator+(const Counter rhs)`), and one <!-- test: contract_borrow_const -->
that does not may not take a `const` place. <!-- xfail: contract_borrow_operand -->
An operator on a contract value calls the contract's member on the object it borrows, through its table, as a method <!-- test: contract_value_operator -->
call does, and its result is the member's declared type: with `Counter c`, `++c` writes through to the object. A
compound on one (`c += 1`) is refused, since the result is a value of its own and the binding borrows one object. <!-- xfail: contract_value_operator_compound -->
An operator is a member like any other: its visibility answers at its use, an index included, so a `private operator[]` is refused <!-- xfail: private_operator_index -->
outside its type as a `private operator+` is, each named as it is written. A view an operator hands back is in its
operands, as a method's is in its receiver and arguments: `g(v: -w, w: ref w)` is refused as `g(v: w.peek(), w: ref w)` is. <!-- xfail: operator_view_roots_at_operand -->

**Type-based dispatch.** A type may carry several `operator*` distinguished by **operand type** — `mat * vec` <!-- test: operator_operand_types -->
*and* `mat * mat`, `v * v` *and* `v * s`, `v * s` for an `s` of each width, `v * s` *and* `s * v` — exactly as
C++/C#/Rust allow. Resolution matches by the operand types: an operand of the type itself (or `This`, or a
contract's `T is This`) leaves the C name bare, and any other operand, a user type or a number of one width, adds
itself to it. A generic type's own parameter is an operand of whatever it is in each instance, so `G<T>` may carry
`This operator*(This rhs)` beside `This operator*(T s)`; two forms one instance makes the same are refused there. <!-- xfail: operator_instance_collision -->
Only two operators with the *same* symbol *and* operand types are a duplicate (a clean error). <!-- xfail: operator_dup -->
No operand converts implicitly: a typed operand meets the form for its own type or is refused, `int32` into an <!-- xfail: operator_operand_no_conversion -->
`int64` form included, and an operator taking a `string` operand is refused where it is declared <!-- xfail: operator_string_operand -->
(interpolation is the one way into text, *The `string` type*).
**A number picks its form by its width**: a typed operand takes the form for its own type. A literal written
without a suffix is typed by its destination: it takes the one number form there is, or the one form it can be
given, a float literal fitting a float form and an integer literal any number form (`float32 z = 3` is a float).
One that fits two is refused as ambiguous, the widths named — write `0.5f32` or `3i32`; kama has no default <!-- xfail: operator_scalar_ambiguous, operator_literal_fits_two -->
literal type to fall back on. A type with a single number form keeps `v * 0.5` and `v * 3` working.

**Chaining & compound assignment.** Operators chain freely (`a + b + c`, `-(a + b)`, `(a + b) * s`), in any
position including a raw `if`/`while` condition: a nested rvalue is wrapped in a C99 compound-literal array so
the method form's by-pointer `this` is legal without a statement slot (and it re-evaluates correctly each loop
pass). Compound assignment lowers to the operator — `pos += vel` ≡ `pos = pos + vel`. An **inline
constructor** is a valid operand — `v + Vec3.of(x: 1, y: 0, z: 0)` needs no separate local. It works in every
condition too, a `do … while`'s included: the condition is wrapped, or is a statement of each pass, so the temp <!-- test: dowhile_cond_temporaries -->
materializes, re-evaluates and is dropped each pass, and a `continue` reaches it.

**Comparison is a contract, not an operator.** The six comparison operators are the one place where the
operator is not declared on the type: `==`/`!=` lower to **`Equatable.equals`**, and `<`/`>`/`<=`/`>=`
lower to **`Comparable.compareTo`**. Declaring `operator==` (or any of the other five) is a compile error <!-- xfail: operator_cmp_declared -->
that hands back the `implements` form. This is what keeps `a == b` and a `<K: Equatable>` bound from ever
disagreeing — the split C# has, where `operator==`, `Equals`, `IEquatable<T>` and `EqualityComparer<T>` can
all give different answers. Rust is the same shape as kama here (`a == b` *is* `PartialEq::eq`).

The rule that falls out: **operators a generic bound has to name are contracts; operators that are pure
concrete-type ergonomics (`+`, `*`, `[]`) stay operator members.** So `Equatable` is the sibling of
`Comparable` it always should have been, and conforming to either also buys container eligibility — a
`Comparable` type is a `SortedMap`/`SortedSet` key and a `PriorityQueue` element; add `Hashable` and it is
a `Map`/`Set` key.

```kama
type value Cents implements Equatable<This>, Comparable<This> {
    public int32 v;
    public const fn bool equals(const ref Cents other) { return this.v == other.v; }          // `==` / `!=`
    public const fn Ordering compareTo(const ref Cents other) {                               // `<` `>` `<=` `>=`
        if (this.v < other.v) { return Ordering::Less; }
        if (this.v > other.v) { return Ordering::Greater; }
        return Ordering::Equal;
    }
}
```

Both contracts **borrow** their operand (`const ref This`) — a comparison never consumes or copies it. `!=` is
`!equals`; `<=`/`>=` are "not Greater"/"not Less", so there is nothing separate to define. Equality stays
**explicit**: a `value` that implements neither contract cannot be compared, and there is no auto-generated <!-- xfail: operator_missing -->
structural equality — but `@generate(Equatable, Hashable)` will synthesize the memberwise walk on request,
and `@generate(Comparable)` the lexicographic order (see *Derives*). The `true`/`false` conversion operators are out of scope: there is no implicit truthiness — `if` takes a `bool`,
and so does every condition: `while`, `do … while`, `for`'s, `?:`'s, and the operands of `!`, `&&` and `||`. <!-- xfail: cond_not_bool_statements, cond_not_bool_operators, cond_function -->
A raw pointer, `null` and a `fnptr` are not conditions either. <!-- xfail: cond_raw_pointer, cond_null_fnptr -->

**Primitives are untouched.** An all-primitive comparison keeps the built-in C operator, so `float` `<`
keeps exact IEEE semantics at zero cost and never routes through `Comparable`. (A float is deliberately
**not** `Hashable` — NaN and ±0.0 make it a bad key — while its `Comparable` impl is a *total* order with
NaN sorting last, which is what the sorted containers need. Same split as Rust's `total_cmp` vs `PartialEq`.)

A user type may define a **place-returning index operator** — `public ref T operator[](isize i)` —
whose body returns a place (`return this.cells[i]`). It lowers to `T* C__kama_op_index(C* self, ptrdiff_t i)`,
and the caller derefs the place, so `g[i] = v`, `g[i] += 1`, `m[i][j] = v`, `m[i].field = v`, and
`ref g[i]` all work — the same place semantics as a built-in collection, now expressible in the
language (so a `Vec`/matrix can be written *in* kama). The place is a **second-class borrow** of
`self`: it is used transiently and cannot be stored (there is no `ref`-local/`ref`-field to hold it — GOALS 3e, no stored borrows: a place is used where it is produced),
and where the code can name the type's fields (its own methods, a `friend`) it is somewhere in the receiver, which the <!-- xfail: own_index_element -->
body may reach as `this.cells[i]` too: `match (this[0])` is in `this`, so `this.cells[0] = …` ends its payload bindings
and is refused under a window over one or `this[0]`; outside the type `g[0]` stays an element, apart from `g[1]`, <!-- test: binding_write_ok -->
and a `const` receiver indexes through the `const ref T operator[]` declared beside it (§ `const fn`). A type whose elements are read-only by construction — a
read-only view over an `UnsafeConstPtr<T>` — declares that in the operator itself: **`const ref T
operator[](isize i)`** returns a read-only place (§ `const fn`), so `cv[i].method()` reaches only `const fn`
methods and `cv[i] = v` is refused whatever the receiver's own constness. Bounds safety is the operator's responsibility — a <!-- xfail: const_ref_index_write -->
`InlineArray`/collection-backed body is auto-checked; a raw `UnsafePtr<T>` body is `unsafe`. The index is the operator's <!-- test: operator_index_argument -->
argument, handed over as a call's is: a contract value borrows its object, for writing unless the parameter is <!-- xfail: operator_index_argument -->
written `const` (`operator[](const Key k)`), and a resource moves unless it is `Copyable`. Through 0.9.1283 it was
passed bare, so `t[k]` over a `Key` contract reached the C compiler and a resource key was dropped twice. The same place-return
works for a **named method** — `public fn ref T at(usize i) { … }` — so `v.at(i) = x` too. It also
works on a **free function** and a **`static` method** — `fn ref int32 at(ref Buf b, usize i) { return
b.d[i]; }`, called as `at(b: ref b, i: 0) = 5`. Because a free/static function has no `this`, the
returned place must borrow a **`ref`/`out` parameter** (the caller-held borrow that outlives the call);
a place into a local or a by-value param is rejected (*"would dangle"*), the same escape rule as a <!-- xfail: refreturn_local, reffn_byval -->
method borrowing `this`. Generic free functions work too (monomorphized per `T`). A `static` method's place is judged <!-- xfail: static_ref_borrow_host, static_ref_overlapping_args, static_ref_compound_grow, static_ref_const_ref_beside_ref, static_ref_ternary_arm, static_ref_match_subject -->
as a free function's: it is in its `ref` arguments, and a `static fn const ref`'s is read-only, also on a generic type <!-- xfail: static_const_ref_method, static_const_ref_ref_arg, static_const_ref_contract_arg, generic_static_const_ref_method -->
named with its arguments (`Buf::<int32>::at(a: ref a, i: 0) = 42`). A **`ref` of a <!-- test: static_ref_generic_place, static_ref_generic_compound, generic_static_const_ref_read -->
`contract`** is *not* returnable — a contract value already borrows its object, so own it
(`Shared<Contract>`) to hand polymorphism back.

Used in a `contract`, an operator becomes a **bound** for generic math (see below).

## Generics ✅

User-defined generics, **monomorphized** (one specialized copy per concrete type — elements inline, no
boxing; identical layout and cost to the built-in collections).

```kama
import { std::collections::DynamicArray };
type contract Shape for value, resource { fn int64 area(); }

type value Pair<A, B> { public A a; public B b; public ctor make(A a, B b){ this.a = a; this.b = b; } }
fn T max<T: Comparable<T>>(T a, T b) { if (a > b) { return give a; } return give b; }   // generic fn — args INFERRED from the call

fn uint8 main() {
    Pair<int32, bool> p = Pair.make(a: 1, b: true);         // generic type (args inferred from the LHS)
    int32 m = max(a: 3, b: 4);                              // -> max<int32>, a static specialized C fn
    DynamicArray<Shared<Shape>> scene = DynamicArray.empty();   // nested generics, no space (the `>>` split)
    return 0;
}
```

- **Generic functions and types**; multi-parameter (`Pair<A, B>`), nested (`Box<Pair<int32, int32>>`) — nested
  `>>` needs no space. `type value`/`resource` generics both work (a generic resource is move-only with a
  per-instance dtor). Function type args are inferred from the call — inside a generic body too, where an
  argument typed by the enclosing `T` infers per instantiation (`fn T outer<T>(T v) { return ident(x: v); }`). <!-- test: generic_infer_in_generic -->
- **A parameter named only in another's bound is read off that parameter's conformance.** In <!-- test: generic_infer_through_bound -->
  `fn A pull<S: Source<A>, A>(ref S s)` the argument binds `S`, and the one `Source<…>` its type implements binds
  `A` — the conformance is declared, so nothing is guessed (Rust infers the same from a single applicable impl).
  One binding may open the next: `<S: Source<A>, A: Boxed<B>, B>` reads `A` off `S` and then `B` off `A`. A type
  that conforms to the contract twice leaves the parameter open, and the call spells it with a turbofish. <!-- xfail: generic_infer_bound_ambiguous -->
- **Turbofish — explicit type arguments.** When inference can't determine the type args — most commonly a
  **return-only generic** whose type parameter never appears in an argument — spell them explicitly with
  `f::<int32>()` (the `::` before `<` is unambiguous). Turbofish reaches a generic *function*; a generic
  *type* is still written `Box<int32>` in type position; and a generic *constructor* spells the type args on
  the type — `Box::<int32>.make(...)` / `new Box::<int32>.make(...)` (turbofish on the type, uniform).
  ```kama
  fn T zero<T: Castable<T>>() { return cast<T>(0); }   // T appears only in the return — inference can't see it
  fn uint8 main() {
      int32 x = zero::<int32>();          // turbofish supplies it
      int64 y = zero::<int64>();
      return 0;
  }
  ```
- **Contract bounds** — `fn sort<T: Comparable>(…)`, `type value Map<K: Hashable + Comparable, V>`. `+` means
  **AND** (all listed contracts). A bound lets the body call the contract's methods on a type-param value;
  because it's monomorphized, those calls are **static direct calls** (zero cost, no vtable). Each concrete
  type argument is checked to satisfy its bounds, else a clean compile error. A bound on a generic contract names
  its **arguments** too, in a declared bound and a `when [...]` gate alike: `<P: Source<int32>>` and
  `when [P: Source<int32>]` hold for a type implementing `Source<int32>`, and not for one implementing only
  `Source<string>`; an argument may be another parameter (`when [P: Source<T>]`). <!-- test: when_generic_contract_bound -->
  <!-- xfail: bound_generic_contract_arg_mismatch --> <!-- xfail: when_generic_contract_arg_mismatch -->
  A `when` gate conditions on the declaring type's **own** parameters: naming one it does not have is an
  error, and so is a `when` on a concrete type, a `contract` member or a `type adapter` block over concrete targets, where there <!-- xfail: when_unknown_param, when_on_concrete_type -->
  is no parameter to condition on. <!-- xfail: when_on_contract_member, when_on_adapter -->
  Its bound names a contract, or a structural gate (`default`, `value`), and is judged where it is written as a
  parameter's bound is: an unknown name or a type there is an error, not a gate that silently never holds. <!-- xfail: when_unknown_bound, when_bound_type -->
  Calling a member an instance's gate removed names the gate and the argument that fails it (`` `Wrap<Plain>` <!-- xfail: when_method_unmet -->
  has no method `tag` — it is declared `when [P: Tag]`, and `Plain` (for `P`) does not satisfy `Tag` ``).

  **A bound is what the body may call, and nothing else.** Reaching a member the bounds do not declare is
  an error at the DECLARATION, naming the bound that is missing rather than the method that is not there:

  ```kama fragment
  fn T largest<T>(T a, T b) { return a.compareTo(other: b) == Ordering::Greater ? a : b; }
  // error: `T` has no bound providing `compareTo` — an unbounded type parameter promises nothing,
  //        so bound it with a contract that declares `compareTo`: `<T: …>`
  ```

  An unbounded parameter therefore promises nothing at all — it is not "anything", it is a type with no
  API — and it is treated as move-only, because an instantiation may bind it to one. A parameter whose
  bounds are all declared `for value` is a value at every instantiation, so it is copyable
  (`tests/xfail/generic_unbounded_call`, `tests/xfail/generic_wrong_bound_call`), and so is one the
  signature puts where only a value may stand: a `Simd`'s element, or the parameter a `type value` generic holds
  (`fn T unwrap<T>(Box<T> b) { return b.v; }` copies). An `InlineArray`'s element is read as a value too when the
  template is checked, and an instance over an owning element is checked as instantiated (`first<string>` refuses
  `return a[0];`), since an `InlineArray`'s kind follows its element. Copying any other `T` — out
  of a field, out of a collection — needs `T: Copyable<T>` and says `copy`, since a bare hand-off of a `T`
  whose copying is its own choice would move. Arithmetic is `T: Additive<T>` or `T: Arithmetic<T>`, comparison
  `T: Comparable<T>`.
- **What is checked at a generic's DECLARATION, versus at its instantiation.** **Every generic is analyzed
  as written** — every rule in the language applies inside its body, with each type parameter standing for a
  type that promises exactly what its bounds promise. Instantiated or not: an instance cannot vouch for its
  template, so `fn int32 feed<T>(T w) { return w.get(); }` is refused even when the program only ever passes <!-- xfail: generic_unbounded_instantiated -->
  a type that has `get`. That is what makes `kama check` on a library a real answer: a package's public
  generic cannot ship green because its own tests instantiated it with a type that happened to fit, and hand
  the next consumer the errors. It holds for a generic **function**, a generic **type** and a generic
  **`enum`** alike, and for `build`, `check` and the language server identically
  (`tests/generic_uninst_ok.kama`, `tests/xfail/generic_uninst_*`). A mistake an instance already reported
  is not reported again by the walk.

  What waits for the instantiation is only what a concrete argument decides: whether a type argument
  satisfies the bounds, which `when [T: …]` members exist for it, which instance a `friend` grant naming one
  (`friend Lens<int32>[c]`) admits, and what a comptime parameter's VALUE decides — a `comptime assert` over
  it, a constant index against a size it sets. The as-written walk holds a placeholder for a comptime
  parameter, so its types resolve, and judges nothing by the value; each instance does, at the use site that
  chose the argument, naming it.

  A conversion through a parameter is judged where it is written too: `cast<T>(…)` and `try cast<T>(…)` need
  `T: Castable<T>`, and `truncate<T>(…)` needs `T: Truncatable<T>` (see *The three conversion verbs*), so the walk <!-- test: cast_bound -->
  checks it against the bound as it checks a member call.

  The one thing neither can check is a constraint the language cannot spell. A value crossing a type-erased
  boundary is passed by ADDRESS and moved as `sizeof(T)` bytes, which converts nothing and needs no
  promise; `Atomic<T>` is written that way throughout, and its element restriction — a lock-free machine
  word: an integer, `bool` (the done-flag), a float or `UnsafePtr` — is enforced by the compiler at the use
  site, being unspellable as <!-- xfail: atomic_nonscalar -->
  a bound; so is the one operation a `bool` cell lacks, `fetchAdd`/`fetchSub` (the shim adds raw bytes, and
  `true + 1` is not a `bool`), whose flip is `swap` or `compareExchange`. A float cell lacks the same two <!-- xfail: atomic_bool_fetch_add --> <!-- test: atomic_bool -->
  (no hardware has a lock-free float add); its `compareExchange` compares bits, and the accumulate idiom <!-- xfail: atomic_float_fetch_add --> <!-- test: atomic_float -->
  is a `compareExchange` loop.
- **Comptime parameters** — a parameter may be a **value** instead of a type: `comptime(int32 N)`, in its
  own trailing list, supplied at a use site with `#(4)`. `<…>` holds types; `#(…)` holds values. Inside the declaration it reads as an ordinary value
  of its type, so a length, a shift or a scale becomes a parameter rather than part of a name:
  ```kama fragment
  type value Fixed<B: FixedBacking<B>> comptime(int32 F) {          // storage AND fraction, both parameters
      comptime assert(cond: F > 0 && F < cast<int32>(sizeof(B)) * 8, msg: "…");
      public B raw;
      public fn int64 whole() { return this.raw.wide() / (1i64 << F); }   // F is a value here
  }
  fn int32 shifted(int32 x) comptime(int32 S) { return x << S; }

  Fixed<int32>#(16) q = Fixed::<int32>#(16).one();   // Q16.16; `Fixed<int8>#(16)` is a compile error <!-- xfail: fixed_bad_pairing -->
  int32 y = shifted(x: 2)#(3);                     // the values are their own list, always last
  ```
  - The parameter's **type is declared** and the argument must be a compile-time constant — a literal or a
    expression, and it needs no parenthesis of its own — a negative one is simply `f()#(-1)`. An argument that does not fit its
    declared type is an error, not a wrap. <!-- xfail: constgen_oob -->
  - The **name is reserved for the whole declaration**: a parameter, field, local, `foreach` variable or
    `match` binding may not reuse it, and it cannot be assigned to. The value is resolved ahead of every <!-- xfail: constparam_shadow_match, constparam_assign -->
    runtime name, so a rebinding would be discarded rather than shadowed — the one case kama's general
    shadowing rules do not already cover.
  - Const parameters pair with **[`comptime assert`](#compile-time-assertions--comptime-assert-)**, which is
    checked once per instantiation with that instance's arguments bound: a generic states its own invariant
    over its own parameters, and a bad instantiation is rejected at the use site, naming the arguments that <!-- xfail: constgen_arity, constgen_count -->
    broke it. `sizeof` folding (above) is what lets that invariant mention a type parameter's width.
  - A generic **`enum`** may not declare members at all, so a const parameter there could never be read; <!-- xfail: enum_field -->
    the kind still accepts one for parity with the other type kinds.
- **`This`** — the self-type. Inside a type's **own** body it is that type (`fn This clone()`,
  `implements Comparable<This>`), as a type argument too (`fn Optional<This> half()`, and in a generic type's member <!-- test: this_type_arg -->
  the instance), and needs no declaration, because nothing is erased there. It names the type as a **receiver** too, as `Base` <!-- test: this_receiver -->
  names the base: a constant (`This::K`), a static (`This::f()`) and a constructor (`This.make()`), in a member, a field
  default, a constant's initializer and the type's own `comptime fn`; in a generic type it is the instance, so `Box<K>`
  names itself with no turbofish, and in an adapter it is the target. Code in no type has no `This`: a module function, <!-- xfail: this_outside_type -->
  and a free `comptime fn` wherever it is called from. A **contract** <!-- xfail: this_free_comptime_fn -->
  may not name `This` in a signature, bare or inside a type argument (`Result<This, E>`); it declares the <!-- xfail: contract_this_nested -->
  self-type as a **pinned type parameter** instead:

  ```kama fragment
  type contract Comparable<T is This> for value, resource, enum, intrinsic { const fn Ordering compareTo(const ref T other); }

  type value Duration implements Comparable<This> { … }     // conformance: always `This`
  fn T maxOf<T: Comparable<T>>(T a, T b) { … }              // bound: the bound's own parameter
  Comparable<int32> c = 3;                                  // use as a type: a concrete name
  ```

  The reason is erasure. `This` is a substitution, and a substitution needs something to substitute into:
  a generic bound monomorphizes and has that, a contract **value** has thrown the type away. A vtable slot
  must give `This` one concrete type, so it bound the contract while the function behind the slot had
  bound the implementing type — two bindings for one function pointer, and the cast between them was a lie
  the C compiler could not see. A pinned parameter is a real type argument that resolves identically on
  both sides, which is what lets `Comparable`, `Equatable` and `Real` be contract values at all.

  `is` is an **identity** constraint and gets its own grammar position rather than joining the `:` bound
  list, which holds contracts. At most one parameter may be pinned, it must come first, and the operand is `This` —
  `<T is Widget>` (a subtype bound) is not a thing kama has: inheritance is not a bound axis — substitutability is a contract's job (SPEC § *Inheritance*). Chosen over `Self` to pair with the `this`
  value and the PascalCase-types convention.
- **Generic math (operators as bounds)** — a `contract` may declare **operators**, giving generic code
  arithmetic over any conforming type at zero cost. The prelude's are `Additive<T>`, `+` and `-`, and
  `Arithmetic<T>`, which refines it with `*` and `/`; a generic that adds, subtracts, multiplies or divides its
  `T` says so, and is checked where it is declared: <!-- test: arith_bound -->
  ```kama
  // in the prelude: type contract Additive<T is This> for value, resource, intrinsic { T operator+(T rhs); T operator-(T rhs); }
  //                 type contract Arithmetic<T is This> for value, resource, intrinsic implements Additive<T> {
  //                     T operator*(T rhs); T operator/(T rhs); }
  fn T sum<T: Additive<T>>(T a, T b) { return a + b; }   // `a + b` -> the primitive `+`, or Concrete__kama_op_add(&a, b)
  ```
  Every number implements `Arithmetic` with its own operators, so `sum<int32>` is the bare `+`, overflow check
  and all. `std::num::Fixed` implements `Arithmetic`, and `std::math`'s vectors and `Duration`, which add and
  subtract but do not multiply by their own type, implement `Additive`. Any type that declares the operators and
  `implements` the contract does the same (bounds are nominal). Neither unary `-` (an unsigned number has none) nor `%` (a
  float's is not an integer's) is in it; a contract of one's own may declare those, or `+` alone
  (`tests/generic_arith`). `x + x` on an unbounded `T` is refused with the bound to write. <!-- xfail: arith_unbounded -->
  A contract declares `ref T operator[](isize i)` and `const ref T operator[](isize i)` as a type does, so a generic <!-- test: contract_index_operator -->
  indexes its `T` through them (`fn int32 at1<T: Indexed>(const ref T b) { return b[1]; }`), and an implementer
  declares each form its contract does: one with only the `const ref` form is refused as missing the `ref` one. <!-- xfail: contract_index_operator_form -->
- **Generic contracts** — a `contract` may itself be parameterized (`type contract Iterator<T>`), and is
  **monomorphized per use** just like a generic type (`Iterator<int32>` → a specialized `Iterator__kama_of__int32__kama_end`).
  It has **full value + bound parity** with a plain contract: usable as a static bound
  `fn sum<I: Iterator<int32>>(I it)` (zero-cost, direct calls) *and* as a dynamic fat-pointer value
  `fn drain(Iterator<int32> it)` (vtable dispatch). A type opts in with `implements Iterator<int32>`.
  ```kama fragment
  type contract Iterator<T> for value, view, resource { fn Optional<T> next(); }
  type value IntRange implements Iterator<int32> { /* … fn Optional<int32> next() … */ }
  fn int32 sum<I: Iterator<int32>>(I it) { /* it.next() → static IntRange__next(&it) */ }
  ```
  (Both dispatch modes coexist by design — monomorphization can't express a heterogeneous
  `DynamicArray<Iterator<int32>>` or open-world runtime choice; the fat pointer can. See **Contracts**.)
- **Default type parameters + named type-arg override** — a **trailing** type parameter may carry a default
  `= DefaultType`, filled in when the use site omits it. So a library can grow parameters (a pluggable hasher,
  a custom allocator) without breaking existing call sites: `Map<string, int32>` keeps meaning
  `Map<string, int32, DefaultHasher, GlobalAllocator>`. Overriding a *later* default without spelling an
  earlier one uses Kama's **named argument model applied to type args** — name the arg to skip a default
  (`Map<int32, Entity, A: ArenaAllocator>`). Leading args stay positional; a positional arg may not follow a <!-- xfail: default_positional_after_named -->
  named one; the `:` is unambiguous at use sites (contract bounds appear only in *declarations*). Defaults +
  named overrides resolve to one canonical positional tuple **before** monomorphization, so the omitted,
  named, and fully-spelled forms all dedup to a single specialized instance.
  ```kama fragment
  type value Wrap<T, U = int32> { public T first; public U second; /* … */ }
  Wrap<bool>          a = Wrap.make(a: true,  b: 7);     // U defaults to int32
  Wrap<bool, float64> c = Wrap.make(a: true,  b: 3.5);   // U overridden positionally
  Wrap<bool, U: int32> d = /* … */;                 // named override — same instance as `Wrap<bool>`
  ```
  A generic whose parameters ALL default is a complete type spelled bare — `BitSet` is `BitSet<GlobalAllocator>`, <!-- test: contract_default_bare -->
  and with `type contract Dg<A = SocketAddr>`, `implements Dg`, a `Dg` parameter, field or local all name
  `Dg<SocketAddr>`. A generic with a parameter that has no default names no type when spelled bare, and is <!-- xfail: generic_bare_use, bare_generic_contract_param, bare_generic_contract_field, bare_generic_contract_return, bare_generic_contract_type_arg, bare_generic_contract_local, bare_generic_contract_implements -->
  refused in every position, naming what is missing. A bare **bound** is the one exception, and a different
  reading: `fn f<S: Src>(S s)` accepts an `S` implementing `Src` at any argument.
  Defaults are a **`type`** feature — a `type value`/`resource`/`contract` or a `type enum`. A default
  fills in an argument the *use site* omitted, and a **function's** type arguments are not written at the
  use site at all: inference reads them off the arguments, or a turbofish spells them. So there is nothing
  for a default to fill in, and `fn f<T = int32>()` is an error naming that <!-- xfail: fn_type_param_default -->
  (`tests/xfail/fn_type_param_default`).

  Default **function/constructor** parameters are a deliberate non-goal (one way to do a thing) — a
  self-documenting named `ctor` (`Map.withAllocator(allocator: …)`) covers that need instead.
- **A type parameter may not shadow a visible type.** A type parameter is a binder, so `fn area<Point>(…)` <!-- xfail: type_param_shadows_type -->
  would declare a fresh `Point` and make the real one unreachable inside that declaration — legal in Rust
  and C++, and silent in both. kama rejects it and says so, because the failure otherwise surfaces as a
  C-compiler error about the substituted type. Visibility is the declaration's own: a type it declares,
  imports, aliases or gets from the prelude all count (`tests/xfail/type_param_shadows_type`).
- **A name is declared once per module** — kama has no overloading, so a second `fn` of the same name
  is an error naming both declaration sites, for a plain function and a generic template alike. `extern` <!-- xfail: dup_fn, dup_generic_fn -->
  is exempt on both sides: re-declaring a C entry point in each module that calls it is what an `extern`
  is for (`tests/xfail/dup_fn`, `tests/xfail/dup_generic_fn`).
- **A member name is declared once per type** — a second field or a second method of the same name is <!-- xfail: dup_field, dup_method -->
  an error at the second declaration, for the same reason. A duplicate field used to reach the C compiler
  as `duplicate member`; a duplicate method used to compile with the LAST body silently winning
  (`tests/xfail/dup_field`, `tests/xfail/dup_method`). Redeclaring an *inherited* method is the separate
  rule under Inheritance.
- **Specialization is a non-goal.** There is no way to give one generic function a second body for a
  particular concrete type argument, and there will not be — the mechanism for a per-type body is a
  `contract` (plus a `type adapter` for a type the contract's author does not declare), which is what
  `std::math`'s `Real` is. Reasoning in [ROADMAP_DETAIL.md](ROADMAP_DETAIL.md) § *Deferred language bits*.

## Access control ✅

Encapsulation is compile-time only (the emitted C is unchanged) and stricter than C#:

- **Private by default.** A member with no modifier is private; `public`/`protected`/`private` set it
  explicitly. `protected` = the owner or a subclass; external code sees `public` only.
- **Field visibility is per field on a `value`.** A `type value` marks each field `public` (externally
  accessible) or leaves it private (default, reached through accessors) — a `value` with all-public fields is
  a plain-old-data struct. A `type resource` keeps **all fields private** (ownership stays encapsulated); a
  `type contract` has no fields at all (an interface owns nothing; state lives in the implementing type).
- **Overridable methods are written `protected`** (public polymorphism is a `contract`'s job); a type opts
  into extension as a `type virtual(maxDepth: N) resource`/`type abstract(maxDepth: N) resource` and seals as
  a plain `resource`/`type final resource`. `protected` and `virtual`/`abstract`/`final` are errors outside an extensible `resource`.
- **`~dtor` ⟺ `resource`** — a destructor is allowed only on a `resource` (a `value` owns nothing).
- **A member modifier means something on its member, or it is a compile error.** The modifier words are one <!-- xfail: extern_on_member -->
  list shared by every member form, so each parses everywhere, and a word the member cannot use is refused <!-- xfail: dtor_modifier, default_on_non_ctor -->
  with what the word is for — never dropped. `static` marks a method (a type holds no static storage — see
  *Static methods*); `extern` marks a type; `virtual`/`abstract`/`override`/`final` mark a method of an
  extensible `resource`, so a field, a `comptime` member, an operator, an enum's method and a contract member <!-- xfail: hierarchy_word_on_field, enum_hierarchy_word, contract_member_hierarchy_word -->
  refuse them; `default` marks the zero-arg `ctor`; `unsafe` marks a body, which a `const` field, a <!-- xfail: unsafe_on_const_field, unsafe_on_comptime_fn, contract_operator_unsafe -->
  `comptime` member, a `comptime fn` and a contract operator lack; `immutable` marks a whole type; and a <!-- xfail: immutable_on_const_field -->
  destructor, which no code names, takes nothing but `unsafe`. Until `0.9.443` a word its member's arm did
  not read vanished: 100 of 195 modifier × member-kind cells built, most of them meaningless.
- **One name is one member, across inheritance too.** A derived type may not reuse the name of a method it
  inherits — an `override` of a `protected virtual` is the one redefinition, and a `static fn` or a `ctor`
  under that name is refused as well, since it would give the type two members spelled the same. <!-- xfail: static_shadows_inherited -->
- **`friend`** grants are granular and owner-declared: `friend <accessor>[members];` (or `[...]` for all
  privates), where the accessor is a type, a free function, or a `Type::method` (a named `ctor` included) —
  greppable and explicit. **Member visibility is per TYPE, by design**: a non-`public` ctor or method is
  reachable only inside its type, not by a free function in the same file — a type's invariants are
  enforced by the type, never by file layout — and a grant is how the type names the exceptions, which is
  more granular than C++'s `friend` since it names members. **A grant crosses generics, to the
  CORRESPONDING instance**: `friend Tree[m];` in `Node<K,V>` lets `Tree<A,B>` reach `Node<A,B>`, and a <!-- test: friend_generic -->
  sibling instance is refused — which is what `private` already does between siblings, a method of <!-- xfail: friend_generic_sibling -->
  `Node<int32>` having no reach into `Node<int64>`'s private field either, so a grant is never broader
  than the rule it relaxes. With only one side generic there is nothing to correspond to, and the grant holds for
  every instance of that side. The two argument lists must be able to correspond, so differing arity is
  refused **where the grant is written** rather than becoming a grant that never fires. <!-- xfail: friend_generic_arity -->
  A grant reaches across files and modules by
  **qualified path** for every accessor kind (`friend other::mod::Holder::build[key];`), with no `import` <!-- test: friend_cross_module -->
  needed to name the friend; and a grant whose path names a module that is **not part of this program** is
  **inert** — the code it names is not being compiled, so it grants nothing — which is what lets a root
  module grant to siblings a given consumer never imports. So is a grant naming a declaration in a file of a
  present module that this build leaves out, since importing from a dependency compiles only the files the <!-- test: friend_left_out -->
  import needs: a grant to a type in a sibling file of the module still builds for a consumer that never reaches
  that file. A file its `file @compileFor(...)` gate keeps out of this build is left out the same way: `std::fs::File`
  grants `std::process::Process`, which a wasm build does not have. A grant naming a symbol no file of a present
  module declares stays a compile error. <!-- xfail: friend_present_module_typo -->
  A grant names **members** — fields, methods, named `ctor`s and `static fn`s — and a type of any kind may
  write one, an `enum` included; a `contract` may not, since every member is already public. <!-- xfail: friend_on_contract -->
  A **generic free function** accessor reaches the corresponding instance, by the same rule a generic type
  accessor does: `friend reader[v]` on `Box<T>` admits `reader<int32>` into `Box<int32>` and no sibling
  instance. <!-- test: friend_holes --> <!-- xfail: friend_fn_generic_sibling -->
  The grant reaches the generic function's own body too, which is checked once before any instance exists, <!-- test: friend_generic_fn_template -->
  so a library's generic accessor that only its users instantiate passes the library's own check, while a
  generic function the type never named is refused there. <!-- xfail: friend_generic_fn_ungranted -->
  **Type arguments on the accessor** name one instance and are honored: `friend Lens<int32>[c]` admits
  exactly `Lens<int32>`. <!-- xfail: friend_inst_sibling -->
  An argument may be one of the owner's own type parameters — `friend Tree<K,V>` is the corresponding
  instance, the same grant the bare name makes — and the two may be mixed, which nothing else can say:
  `friend Tree<K, int64>` inside `Node<K,V>` reaches `Tree<int32,int64>` from `Node<int32,float32>`.
  They are refused on a **function** accessor, whose type arguments are inferred at its call, so there is
  no instance for a grant to name. <!-- xfail: friend_inst_on_fn -->
  The member list names a member the way it is **declared**, so it takes the `copy` ctor, an operator
  (`operator+`, `operator[]` — which grants every overload of that operator, since the operand-type suffix
  is not something the grant can spell), and both `comptime` member kinds: a type-associated constant and
  a `comptime fn`. <!-- xfail: friend_comptime_fn_nongranted -->

See [TYPE_MODEL.md](TYPE_MODEL.md) § *Access control* for the full kind × visibility table.

## Enums & `match` ✅

A **`type enum`** declares either a plain (payload-less) set of variants or a **tagged union** (variants
carry payloads, and the enum may be generic):

```kama
type enum Color { Red, Green = 5, Blue }     // plain: Red=0, Green=5, Blue=6
type enum Shape { Circle(float64 r), Rect(float64 w, float64 h) }   // tagged union (payloads)

fn uint8 main() {
    Color c = Color::Blue;                    // variants are scope-resolved with ::
    return 0;
}
```

**A member's value is a compile-time integer expression.** It may combine integer literals, the enum's
own members, another enum's members, `comptime` constants and `cast<…>` with `+ - * / % << >> & | ^ ~`,
and it is folded by the compiler — what reaches C is a number. A member without a value is one more than
the member before it (the first is `0`), so a derived member may be followed by implicit ones, and a
member may refer to a sibling declared after it:

```kama
type enum Flag : uint8 { None = 0, Read = 1, Write = Flag::Read << 1, All = Flag::Read | Flag::Write }
comptime int32 BASE = 100;
type enum Code { Ok = BASE, Warn, Bad = Code::Ok + 50 }        // 100, 101, 150
```

A sibling is spelled `Flag::Read`, as a variant is everywhere else — the bare `Read` C allows is an error. <!-- xfail: enum_member_bare_sibling -->
The value must fit the tag — the pinned `IntType`'s range, or `int32` when unpinned — so `: uint8 { A = 300 }` is an error, not a silent 44. <!-- xfail: enum_member_out_of_range -->
A member defined in terms of itself is an error, <!-- xfail: enum_member_cycle -->
and so is an initializer that does not fold or is not an integer. <!-- xfail: enum_member_not_const, enum_member_float -->
Two members may share a value (`B = K::A` is an alias). This is the one place enum arithmetic is written:
a *value* of the enum is still not a number, and `Flag f = Flag::Read + 1;` stays refused (see *Type identity*). <!-- xfail: identity_enum_arith -->
(`tests/enum_derived_member.kama`.)

An enum is a type kind like any other, so it **declares its contracts inline** and carries the methods that
satisfy them — the variants come first, then a `;`, then ordinary members:

```kama
type enum FetchError : uint8 implements Error {
    NotFound, Denied(int32 code);

    public const fn string message() {
        return match (this) { case NotFound: "not found"; case Denied(code: c): "denied"; };
    }
}
```

A method is called on any value of the enum, a member written in place included (`Light::On.lit()`). A generic <!-- test: enum_member_receiver -->
enum's payload-less member names no instance (`Slot::Empty` is a `Slot<what>`?), so it is a receiver only once <!-- xfail: enum_member_receiver_generic -->
something gives it a type, as everywhere else it is read.

The `;` separating variants from members is **mandatory**, and it is what makes the body unambiguous: a
bare `Foo` variant and a `Foo bar;` field are indistinguishable until it appears. An enum may declare
methods with or without a contract — private unless written `public`, like any member, and `public` when <!-- xfail: enum_method_private, enum_contract_method_not_public -->
they satisfy a contract — and named `ctor`s and `friend` grants, as a type does <!-- test: enum_ctor, friend_enum --> <!-- xfail: friend_enum_nongranted, friend_enum_unknown, enum_ctor_optional -->
(one of those ctors may be marked `default`, the enum's only way to have a default — see *Collections — the <!-- xfail: default_enum_ctor_args -->
four-ctor matrix*)
— and its own `comptime` constants and `comptime fn`s, read `E::NAME` and `E::name()`, and `comptime assert`s, <!-- test: comptime_enum_resource_members -->
which are checked like a type's (all three parsed and did nothing before `0.9.443`) — <!-- xfail: enum_comptime_assert -->
but **not a field (a `const` one included), a destructor or an operator** — its layout is its tag plus its
variant payloads, and it owns nothing beyond them; an operation on an enum is a named method. <!-- xfail: enum_field, generic_enum_field, enum_const_field, enum_operator -->
A variant may not share a name with a member of its enum: `E::B` beside `e.B()` would name two things, and C spells <!-- xfail: enum_value_member_name -->
both `E__B` (§ *C names*). A method `@generate` derives is a member too, written or not:
under `@generate(Equatable)` a variant `equals` is refused. <!-- xfail: enum_variant_derived_name -->
**Operators on an enum are a non-goal**, declared or built in. An enum's values are named variants, so `+`,
`|` or `<<` over them names no variant; a user `operator|` would reopen exactly the hole the built-in refusal
closes (`Flag::Read | Flag::Write` is no `Flag`). The two needs that look like operators each have a home
already. **Order** is a contract, as it is for every type: `@generate(Comparable)` or `implements
Comparable<This>` gives an enum `<`, and `==` is the one operator it keeps without asking. **A set of flags**
is a `type value` holding the bits, with `comptime` constants for the members and its own `operator|` and
`has()`, as `std::fs::Permissions` is — the result of `a | b` is then a value of the type, which is what an
enum's could never be. C#'s `[Flags]` enum is the shape this rejects: there, `Read | Write` is an enum value
no member names, and `switch` cannot be exhaustive over it. Members never change
what an enum IS in C: a payload-less enum stays its integer (`typedef int32_t Color`), and its methods take it
by value (`bool Color__isWarm(Color self)`), the way a `type adapter` method takes a primitive; a contract
reaches them through the ordinary vtable. An enum with payloads is a tag plus a union either way.

A **generic** enum declares members and contracts the same way, and — like a generic `value` — each
instance takes them **per instance**: a `when [...]` gate on a method or on an `implements` entry is judged
against that instance's own arguments.

```kama
type contract Tag for value, resource, enum { fn int32 tag(); }
type enum Maybe<T> implements Tag when [T: Tag] {
    Has(T v), Nope;
    public const fn bool has() { return match (this) { case Has(v: v): true; case Nope: false; }; }
    public fn int32 tag() when [T: Tag] { return match (this) { case Has(v: v): v.tag(); case Nope: 0; }; }
}
```

`Maybe<Tagged>` implements `Tag` and has `tag()`; `Maybe<Plain>` has neither, and binding it to a `Tag` is <!-- xfail: generic_enum_implements_unmet -->
refused. A missing contract method is reported once, at the template. (`tests/generic_enum_members.kama`, <!-- xfail: generic_enum_missing_contract_method -->
`tests/generic_enum_members_cross_module.d/`.)

**`type enum E : IntType`** pins the tag to a fixed-width integer — `uint8` for a wire format or a packed
MMIO field, where the default (a compiler-chosen `enum` width) is not something you can serialize against.
It is the only part of an enum's layout kama lets you state, and it changes the lowering: ISO C cannot set
an enum's underlying type, so a pinned enum emits `typedef <IntType> E;` plus an anonymous `enum` carrying
the constants, where an unpinned one emits a real C `enum`. That is a genuine difference in what the C
compiler can prove — with a plain integer tag it cannot see a `switch` over every variant as total — and it
is why the `default:` arm of a **value-producing** `match` over a pinned enum diverges (a `kama_panic`)
rather than falling through. Every other `match` emits `default: break;` unchanged. Fixture:
`tests/enum_match_intty.kama`.

An unpinned plain enum lowers to a C `enum`; a tagged union lowers to a tag + payload union. Enum variants are
scope-resolved with `::` and constructed with named args (`Shape::Rect(w: 3.0, h: 4.0)`). A variant is
**not a type** — `Rect r` does not name anything, and an enum cannot nest type declarations — so `Rect` is a
member of `Shape`'s scope, reached with `::` like any other scope member; supplying its payload yields a
`Shape`. That is why construction's dot-on-type rule does not apply here: there is no type to dot.

**`match`** is the **one** construct for branching on an enum — payload-less enums, tagged unions, and the
`Optional`/`Result` prelude types alike — and an enum behind an `Owned`/`Shared` handle, which it matches <!-- test: match_heap_handle -->
through the handle, borrowing the payloads in place (not `give`, and not a `Weak`, which must be upgraded first). It is **value-producing**<!-- xfail: match_handle_give, match_handle_weak --> (usable in statement or expression
position), enforces **compile-time exhaustiveness**, and accepts a `_` wildcard for the catch-all case.
**An enum that means to grow says so: `@nonExhaustive`.** Outside the PACKAGE that declares it, a `match` on one <!-- xfail: nonexhaustive_std_closed_match, nonexhaustive_package_outside -->
needs `case _:` even when it lists every case today — the package may add a case in a later release, and a match
with no `_` would then stop compiling. Inside the package the match stays exhaustive, so the package handles each <!-- test: nonexhaustive_package -->
case it adds. std's error kinds and growable options carry it — `IoErrorKind`, `DeErrorKind`, `SerError`,
`ParseError`, the `DecodeError`s, `Utf8Error`, `UuidError`, `TimeError`, `FileKind`, `OpenMode`, `Stdio`,
`ProcessGroup` (whose cases already differ by OS), `SqlValue`, `Interest` — while closed sets (`Optional`,
`Result`, `Ordering`, `Weekday`, `SeekFrom`, …) stay exhaustive everywhere. Any enum may carry it, a registry
package's included. It takes no arguments, and it is an error rather than a warning: kama has none. <!-- xfail: nonexhaustive_args -->
In a pattern, `_` in place of a binding discards that payload field — as often as the pattern needs it, <!-- test: match_discard_bindings -->
`case Rect(w: _, h: _)` — and a discarded owning field of a consumed subject is dropped at the arm's end.
It is also the only construct that *reads* an enum, which is why the only way to *build* one from an
integer — `try cast<E>(x)`, above — hands back an `Optional<E>`: a value that names no variant arrives as
a `None` **arm** of the same construct, never as a trap.

**A subject that names storage is borrowed where it lives**: a local, a field, an element, or a call that
returns a place (`fn ref T`, `const fn const ref T`), so its payload bindings read storage the owner keeps. <!-- test: match_place_subject -->
In an `unsafe fn` that includes what a raw pointer points at, `match (p[0])`, whether `p` is a field, a local, a <!-- test: match_through_ptr -->
parameter or an element of an array of pointers, and `borrow p[0] as v` names it the same way; through an
`UnsafeConstPtr` the subject is const, so its owning payloads are const aliases. <!-- xfail: match_const_ptr_payload_mutate -->
Only a fresh value, such as a constructor or a by-value call result, is held in a temporary, and the `match` OWNS <!-- test: match_call_result_move -->
it, as `match (give x)` owns a local: nothing else does, so an arm may `give` an owning payload out, and the
payloads it leaves drop at the arm's end: `match (resolve(host: h, port: 443)) { case Ok(value: list): addrs = give
list; … }` needs no local to hold the result first. A fresh subject takes no `give` (`match (give f())` is refused, as `T x = give <!-- xfail: match_give_call_result -->
f();` is). Through a storage-naming subject, a binding of an OWNING payload (a collection, a `string`, a resource, a handle) <!-- test: match_payload_alias -->
is an alias of the subject's slot, as a `foreach (ref …)` binding is of an element: a change through it changes
the subject's payload, and it cannot be `give`n away (`match (give x)` hands the arm the payload to own); a <!-- xfail: match_place_call_give_payload -->
place-returning call is storage-naming, so its payload stays where its owner keeps it. A
`const` subject's alias is `const`. A binding of a plain value is a copy the arm may change, as a by-value <!-- xfail: match_const_payload_mutate -->
`foreach` binding is — and costs no copy when nothing could tell: a payload with no destructor, out of the <!-- test: match_binding_in_place -->
`match`'s own temporary or a local (a by-value parameter is one) that the arm never writes, in an arm that never
writes, `ref`s or `give`s the binding, is read where it lies. A 16 KB `case Ok(value: b): b.last()` then holds one
`Big` in its frame, not two (`tools/check-construct-frame.sh`). The binding still means a copy: an arm that writes it
gets one, and so does a `const ref` parameter's payload, which code the arm calls could change.

**Writing the subject ends its aliases.** The arm may write the subject — `state = State::Ready(…)` is the
commonest arm there is — but the write replaces the payload an alias points into, so from that write on the <!-- test: match_alias_subject_write_ok -->
alias is gone, and a use of it is refused, a store into it too, which would land in what replaced the payload. <!-- xfail: match_alias_store_after_subject_write -->
A write is an assignment, a `ref`/`out` argument, or a non-`const fn` <!-- xfail: match_alias_after_subject_write, match_alias_subject_write_ref_arg, match_alias_subject_write_method -->
on the subject or on what contains it (`this.reset()` writes `this.state`), an element's included (`arr[0] = …`, <!-- xfail: match_element_assign_in_arm, match_element_ref_arg_in_arm, match_replace_element_in_arm, match_element_receiver_in_arm -->
`junk(e: ref arr[0])`), through a handle or a contract (`o.junk()`, `k.junk()`), and a `give` of either, which <!-- xfail: match_owned_receiver_in_arm, match_contract_receiver_in_arm, match_give_subject_in_arm, match_give_container_in_arm -->
takes the payload with it; a call's writes are read off its signature, the `ref` marker being optional. <!-- xfail: match_unmarked_ref_in_loop, match_element_write_in_loop --> What contains the subject is what it is
read from: an element's container (`arr.add(…)` in `match (arr[0])`), the receiver and `ref` arguments of a call <!-- xfail: match_element_subject_grow, match_call_subject_write -->
that hands back a place (`h.junk()` in `match (h.get())`), and the outer subject of a payload binding matched in <!-- xfail: match_nested_payload_write -->
turn (`o = …` in `match (i)` inside `case Box(inner: i)`), a place a call hands back from it included (`give o` in <!-- xfail: payload_through_call -->
`match (v.items()[0])` inside `case Some(value: v)`, read first and then moved: <!-- test: payload_through_call_ok -->
legal), and a call through a contract local is in the objects the local borrows (`h = …` in `match (pk.pick())` <!-- xfail: payload_through_call -->
with `Picker pk = h`). A write through a binding is a write of what the binding stands for: `c = E::B(…)` under <!-- xfail: payload_write_through_binding -->
`foreach (ref E c in xs)` writes an element of `xs`, ending a payload of `match (xs[0])`, and `v = E::B(…)` writes
the payload a second binding of `v`'s subject is matched on; a write through the alias's own binding, or one of its
payload's, ends nothing. A write after the alias's last use is legal. <!-- test: binding_write_ok --> It counts on every path it may <!-- test: match_payload_place_read -->
have taken, and inside a loop a use anywhere in the loop is refused when the loop writes the subject, because <!-- xfail: match_alias_subject_write_branch, match_alias_subject_write_loop -->
the next pass runs it after the write. Read what you need first, or `match` again. Writing THROUGH the alias,
and writing a disjoint sibling field, stay legal. A `borrow` window over an alias views the payload as well, so the <!-- xfail: borrow_payload_subject_write -->
subject is frozen while it is open, and written freely once it closes: `borrow v.view() as w { o = Optional::None; }` <!-- test: borrow_payload_subject_after -->
is refused at the write, and so is a write of a binding's outer subject, of either place of a subject with two <!-- xfail: borrow_payload_subject_write -->
(`match (c ? o1 : o2)`), under a place `borrow v[0] as p`, and through a second binding of the same subject
(`u = …` in a `match (o)` inside the window). Outside every window, writing through either binding stays legal, and so
does writing one element of the payload in place inside it (`v[0] = 2`), as in a window over a plain local. <!-- test: foreach_ref_element_subject -->
A payload whose subject a call hands back (`match (this.pick())`, `match (xs.viewMut()[0])`) is somewhere in the call's
roots, so a window over it refuses any write inside them, an element written in place too. <!-- xfail: payload_call_rooted_window -->
A call judges a binding as a place in its subject too, so handing a binding and a `ref` of its subject to one call
is two overlapping borrows and is refused, as an argument (`inner(d: v, o: ref o1)`) or as the receiver <!-- xfail: borrow_payload_subject_write -->
(`b.drain(o: ref ob)`).

**A pattern NAMES the fields it binds** — `field: local` — exactly as a call names its arguments; there is
no positional form, and kama no more exempts a one-field variant here than it exempts a one-argument call
from a label. The label is the variant's field; the identifier after it is the local it introduces, and it
may be called anything. Because the label decides, **order does not**: `case Rect(h: y, w: x)` and
`case Rect(w: x, h: y)` are the same pattern. Positional binding is how `case Rect(height, width)` compiled
clean and silently returned the wrong values — the bug class named arguments exist to remove. Three
mistakes are compile errors, each naming the fields the variant actually has: binding an **unknown** field
(`tests/xfail/match_label_unknown.kama`), binding one **twice** (`…/match_label_duplicate.kama`), and
leaving one **unbound** (`…/match_label_missing.kama`) — a pattern names every field of its variant, just as
construction supplies every one. The label is also a *reference* to the field, so hover, go-to-definition
and rename reach it. Pinned by `tests/match_named_bindings.kama`.

```kama fragment
int32 area = match (sh) {                     // expression position — yields a value
    case Circle(r: r):              cast<int32>(r * r * 3);
    case Rect(w: width, h: height): cast<int32>(width * height);
};

match (color) {                               // statement position — a plain enum works too
    case Red: fire();
    case _: hold();                           // wildcard catch-all
};
```

An arm is either a **single expression** (`case X: <expr>;`) or a **block** (`case X: { … }`). A block
arm names the value it produces with a **`:= <expr>;`** statement, which must be the block's **final**
statement (single-exit) — it accepts any expression, and reads as "bind this value out" (a `match` in a
typed position *is* an assignment from the outside, `x = match … { … := v; }`). `:=` is distinct from
`return`, which leaves the enclosing function. An arm of a value-producing `match` must therefore either
end in `:=` or **diverge** (`return`, a `break` / `continue` of the loop around the `match`, a `panic`, or anything
else that never completes — see *Unreachable code*); in particular a block arm cannot be *empty*, <!-- xfail: match_empty_arm -->
since it would leave the match's value unset:

```kama
fn string describe(Optional<int32> reading) {
    string label = match (reading) {
        case Some(value: c): {
            string name = "mild";
            if (c < 0)  { name = "freezing"; }
            if (c > 30) { name = "hot"; }
            := give name;                         // the arm's value (must be last) — an arm is a hand-off
        }
        case None: "unknown";
    };
    return label;
}
```

The block's locals are dropped where the arm ends, before its value is read, so a view of one is refused <!-- xfail: match_arm_view_of_local -->
(`case A: { DynamicArray<int32> t = …; := t.view(); }`): declare `t` before the `match`.

The `match` subject can be a variable, a method call, a static-method call, a free-function call
(`match (File.open(path: p, mode: OpenMode::Read)) { … }`), or a value-producing variant constructor
(`match (Optional::Some(x)) { … }` — the concrete instance is inferred from the payload). Arbitrary-integer
branching (not on an enum) is done with `if` / `else if` — there is no `switch`.

## Error model — `Optional` / `Result` ✅

The prelude provides two tagged-union types, so error handling needs no exceptions and no `null`:

- **`Optional<T>`** — `Some(T)` or `None`. A value that may be absent.
- **`Result<T, E>`** — `Ok(T)` or `Err(E)`. A value or an error.
- **`Unit`** — a single-variant enum (`Unit::Unit`), the empty value. It is the payload for a fallible
  operation that succeeds with nothing to return: `Result<Unit, E>` (the analogue of Rust's `Result<(), E>`),
  so **one** error convention — always `Result` — covers valued and void operations alike, with no
  placeholder payload. Example: `fn Result<Unit, IoError> remove(const ref string path)` in `std::fs`.

Both are ordinary tagged unions consumed by `match`, so the caller is *forced* to handle the empty/error
case (exhaustiveness):

```kama fragment
fn Optional<int32> find(const ref DynamicArray<int32> xs, int32 target) { … }

int32 idx = match (find(xs: list, target: 7)) {
    case Some(value: i): i;
    case None: -1;
};
```

A yes/no question needs no `match`: `isSome()`/`isNone()` on an `Optional`, `isOk()`/`isErr()` on a `Result`,
each a `const fn` (`if (cache.lookup(key: k).isNone()) { … }`). They take nothing apart — the value, or a default
in its place, is still `match`'s, the one way; there is no `unwrap`, `unwrapOr` or `map`. <!-- test: optional_result_queries -->

**A `Result` is never discarded silently.** A call whose `Result` a statement would throw away is refused — `f();` names the fix: handle it with `match`, or write `_ = f();`. <!-- xfail: discarded_result -->
The same holds for the arm of a statement `match` and for a `for` clause, which discard their values too. <!-- xfail: discarded_result_match_arm, discarded_result_for_clause -->
`_ = expr;` is the one explicit discard: it evaluates `expr` and drops what it produced, owning or not, at the end of the statement. <!-- test: discard_underscore -->
It takes what an expression produces: a named local is dropped by the end of its scope, and a `{ … }` block ends one sooner, so `_ = x;` is refused. <!-- xfail: discard_named_value -->
`_` is the discard in a pattern and as that target, so nothing may be named `_`. <!-- xfail: underscore_binding -->
An `Optional` stays discardable — absence is not failure — and so does any other value: a statement drops what it discards, so `xs.remove(index: i);` drops what it removed. <!-- test: discard_drops -->
Zig refuses every ignored value, and Rust and Swift warn on an unused `Result`; kama has no warning channel, so the
choice was an error or nothing, and a `Result` nobody looks at is a failure nobody handles.

`Weak<T>.tryUpgrade()` returns `Optional<Shared<T>>`; a fallible `static fn` factory returns `Result<T, E>`
(see Fallible construction above). A `Weak<T>` is never handed over as its `T`, since it may be dead: the refusal <!-- xfail: ref_through_weak -->
names `tryUpgrade()`.

A value is wrapped by naming its variant — `Optional::Some(value: x)`, `Result::Ok(value: x)`,
`Result::Err(error: e)`. Nothing converts a `T` into an `Optional<T>` on its own, so handing one where the
wrapper is expected is refused at every crossing, with the variant to write: <!-- xfail: optional_given_element -->
an initializer, an assignment, an argument, a return, a field. The same holds for either arm of a `Result`. <!-- xfail: result_given_element -->
A variant written without its type arguments takes them from where it goes, and an argument goes to its parameter,
whatever receives the call's result: in `Optional<int32> n = read(at: Optional::Some(value: copy path));` the argument is <!-- test: arg_case_param_typed -->
the parameter's `Optional<string>`. A value `match` or a ternary of variants is typed the same way.

**A boxed error — `Owned<Error>` — and `.as<T>()`.** Where a failure can come from more than one error type, the
error is boxed: reading data returns `Result<T, Owned<Error>>`, because the format reader fails with its own
error and a type's hand-written `deserialize` may fail with another. `e.message()` reports any of them. To branch <!-- test: as_downcast_value -->
on one, `e.as<T>()` asks whether the box holds a `T` and answers `Optional<T>`: `Some` with a copy when it does,
`None` when it holds something else. It is a checked test, never a reinterpretation, and the box keeps what it
holds. `T` is any concrete type implementing `Error` — an enum, a value such as `IoError`, a copyable resource such as
`DeError` (the last two have a `kind()`, which is what code branches on). A type that owns something and cannot be copied is refused, since a <!-- xfail: as_downcast_uncopyable -->
bitwise copy would alias the box's.

## Modules ✅

A **module is a FOLDER**, and a file's identity is **where it sits** — never anything it declares. A
project's `kama.json` lists its modules in a nested `modules` map mirroring the source tree, and a module's
name is the chain of keys read down to it, rooted at the project's `name`
(the *Modules* section above). `import` names a module by that full name; the
compiler resolves it through the manifest, compiles the module's files, and scopes their public symbols.
There is one keyword for depending on another module — `import` (it replaced `using`).

`geometry/kama.json`, where `"."` is the files of `src/` (module `geometry`) and `"graphics"` those of `src/graphics/`
(module `geometry::graphics`):

```json
{ "name": "geometry", "version": "0.1.0", "kind": "library",
  "modules": {
    ".":         { "visibility": "public" },
    "graphics":  { "visibility": "public" },
    "internals": { "visibility": ["graphics"] }
  } }
```

```kama fragment
// geometry/src/graphics/texture.kama   — in module `geometry::graphics`, because of WHERE IT IS
export { Texture, scale };             // the public surface, at a glance — mirrors `import`

type resource Texture { ... }          // declarations carry NO visibility modifier
fn int32 scale(int32 x) { ... }
type resource GpuHandle { ... }        // unlisted → module-private

// main.kama
import {
    geometry::graphics::Texture,      // -> bare `Texture`
    geometry::graphics::scale,
    physics::Body as PhysBody,        // `as` renames
};
fn uint8 main() {
    Texture t = ...;                    // imported, bare
    PhysBody b = ...;                   // renamed with `as`
    int32 n = scale(x: 3);
    return n;
}
```

**There is no `namespace` declaration.** A file used to name its own scope; the declaration and the path
could then disagree, so a file could be *compiled* into one scope and *imported* as another. Deleted
outright — `namespace` is not a keyword and writing one is a syntax error.

**One `import { … };` block per file, and every entry names a SYMBOL.** `a::b::X` is symbol `X` of module
`a::b`, always — there is no whole-module import, so the entry is never ambiguous. `as` renames
(`a::b::X as Y`), and an entry with **no scope** (`X`) names a symbol of this file's own module, because
there the scope is the only candidate. There is no glob — unqualified-everything is not offered: explicit over implicit, and per-symbol imports are what the LSP's auto-import and closure pruning ride on.
**A module path is written only in an `import`** (KR-87) — every name a file uses is in its import list, and
every use of it is bare. `geo::area()` is refused in every position, naming the import that fixes it or, for <!-- xfail: module_path_fn_call, module_path_local, module_path_ctor_call, module_path_static_call, module_path_variant_expr, module_path_already_imported -->
a symbol already imported, the spelling to write. Importing one symbol used to open every export of its
module to a qualified spelling, which was a qualified glob and a second way to name each thing. `::` stays
for a TYPE's scope (`Color::Blue`, `Ordering::Less`), which names no module; the one other place a module
path is written is a `friend` grant, a module relation like an import entry rather than a use (§ *Access
control*). Two imports binding the same bare name is a compile error — disambiguate with `as` — and so is one <!-- xfail: import_repeated -->
entry written twice, and so is an import of a name the file also declares: a file binds a name once, as Rust's <!-- xfail: import_declared_here -->
`use` and Go's file block do, and `as` keeps both (`std::collections::View as Seq` beside a `type View`). <!-- test: import_as_beside_declared -->
An `as` alias may **not** claim a name that already roots a project <!-- xfail: import_alias_claims_global -->
this file can reach, which would leave the original unspellable
(`tests/xfail/import_alias_shadows_project.kama`). An entry the build refuses (a name its module does not export, <!-- xfail: import_missing_symbol_module, wasm_child_process, bare_metal_isolate -->
or one a gate keeps out of this build) is one error, at the entry: the file's uses of the name, under its `as` if it
has one, say nothing more, as rustc's `use` does.

**A type the file never names needs no import.** A function's, a ctor's, a method's and an operator's signature is
read in the file that declares it, so the result of `num(v: 2) * other(v: 5)` is that file's `Other`, and
`.value()` on it builds in a file that imports only `num` and `other`. <!-- test: ctor_result_foreign_err, operator_result_foreign -->
A contract member's signature is the contract's file's on every road to it — the concrete type, a generic bound, a <!-- test: contract_member_names_home -->
contract value, a generic contract's instance wherever it was first met — so a dependency's `fnptr Callback` is what
`d.open(callback: count)` passes and `d.handler()` returns in a file that imports only `Device`.

**A file's header comes first, in one order:** `file @compileFor(…);` if the file is gated, then its one
`import { … };`, then its one `export { … };`, then its declarations. An `extern "h.h";` is a declaration, so <!-- xfail: export_after_extern, import_after_decl -->
it follows both blocks.

**`visibility` decides what a module reaches beyond itself**, in four widening forms — a **list** of
modules in this project, `"children"` (every module nested under it, at any depth), `"internal"` (every
module in this project) and `"public"` (plus **dependent projects**, and the only form that crosses a
project boundary). ⚠️ **Nesting determines NAME, never ACCESS**: a narrow parent does **not** confine a
`public` child, which follows Go rather than Rust's implicit downward grant. A module's own files always
see each other, so a list never names itself. **`importsOnly` is the importer's half** (KR-308): a module that <!-- test: mod_imports_only_ok -->
writes it imports only the modules it lists, and an import must pass both halves, so a <!-- xfail: mod_imports_only_refused, mod_imports_only_empty -->
`public` module can still be kept from a sibling (one engine system from another). The list holds every import, <!-- xfail: mod_imports_only_std, mod_imports_only_core_env, mod_imports_only_dep -->
not only its own package's: std's, `core`'s and a dependency's modules are spelled as an `import` spells them
(`"std::time"`, `"core::env"`), so a deterministic simulation can be kept from the clock and the environment, and
`[]` imports nothing (KR-344). It is optional, and like `visibility` it does not nest: a child module is held by
its own list alone, and a listed module admits its own symbols, not its children's.

**Visibility is per FILE. A file may name only what it DECLARES or IMPORTS** — `export { … };` is the
outbound half and `import` the inbound one, and the symmetry is the rule. A top-level `type`/`fn` leaves its
file only by being named in that file's one `export` block; a listed name must be a top-level declaration of
that same file, so a directory-module's files each state their own surface.

**Every name in a type is held to this, at any depth — not only the name that IS the type.** A type argument <!-- xfail: reach_optional_param_unimported, reach_nested_local_private -->
(`Result<Uuid, HidErr>`, `Optional<Result<int32, X>>`), a `#(K)` constant, a bound and an `implements` <!-- xfail: reach_const_generic_arg_unimported, reach_bound_fn_unimported, reach_implements_unimported, reach_implements_arg_unimported -->
entry with its own type arguments, a module `static`'s type, and every type a body writes — a `cast<…>`, <!-- xfail: reach_static_decl_private, reach_cast_arg_private, reach_sizeof_private, reach_as_downcast_private -->
`sizeof(…)`, an `.as<…>()` target, a turbofish argument, a variant expression's enum — is refused the same <!-- xfail: reach_turbofish_unimported, reach_variant_expr_unimported -->
way, and inside a generic body whether or not anything instantiates it. A name that is not in reach is <!-- xfail: reach_generic_body_unimported -->
reported by kama, never left for the C compiler, and a name another module EXPORTS is reported with the <!-- xfail: reach_result_local_std_unimported, reach_local_private -->
import that fixes it (`add import { std::uuid::UuidError };`); a private one says which file keeps it,
because no import can reach it. A bound or an `implements` entry must name a contract: a type there is <!-- xfail: bound_names_a_type, implements_names_a_type -->
refused at the declaration, even on a generic nobody calls.

**The FFI seam keeps its C spellings, and only those.** An `extern fn` signature names types its header owns,
so a BARE name there is the header's literal C spelling and is not resolved; a module path is never a C
spelling and is refused there as everywhere. <!-- xfail: module_path_extern_sig --> A body may name the C spellings its own file's `extern fn` signatures
introduced — `cast<CompareFn>(c)` beside `extern fn void qsort(…, CompareFn compar)` — and no other <!-- xfail: extern_c_spelling_other_file -->
unresolved name: another file's extern does not introduce it here (`tests/callback_qsort.d`).

**A sibling in the same module is imported like anything else**, and needs no path to do it, because there
is exactly one candidate: `import { DynamicArray };`, then the bare name at every use. A module's files
share their **exported** names but not a scope, so `export` offers a name and `import` accepts it — which is <!-- test: mod_private_perfile -->
what lets a reader name the source of every symbol in a file without leaving it. A name a file does not
export is the file's alone: two files of one module may each declare a private `helper`, a private
`static n`, a private `type T`, and neither shadows the other's — the compiler keys them by file, and only
an exported name may be declared once per module. This is the rung **Go** does not have
(any file of a package reaches any unexported identifier in it) and the reason **Java** needed sealed JARs
and then JPMS. What `visibility` in `kama.json` governs is reach **beyond the module** (the *Modules* rules above) — it says nothing about files.

**An exported symbol may not name an unexported type of its own file.** A project's API is derived, never <!-- xfail: export_leak_field, export_leak_return -->
written down — the `public` modules of `kama.json` crossed with its files' `export` blocks — and that
enumeration is only usable if every name in it can be spelled by whoever reads it. Rust calls the family it
rules out `private_interfaces`. Publicly reachable positions only: a `private` field's type is not part of
what the export offers.

Declarations carry **no** visibility keyword, keeping `type`/`fn` syntax uniform, and the manifest
reads as the mirror of `import`. Member access (`public`/`protected`/`private`) is a separate axis; the
kama→host/WASM boundary (`expose`) is a third. **The prelude floor and the built-in `std::memory` triad are
intrinsics** — always in scope, never imported, outside the rung entirely. A file in **no** module — a loose
file the build was handed directly, sitting in the operand set's own root — keeps its symbols file-private,
so single-file scripts need no boilerplate and cannot be imported.

**Resolution.** `import { a::b::c::X }` names symbol `X` of project `a`'s module `b::c`, and the answer comes from a manifest,
never from a search: the project being built, then its declared dependencies, then the **stdlib bundled with
the compiler** (located relative to the binary like the runtime header, so `std::*` resolves on any install
regardless of cwd). `std`, `core` and `global` are reserved roots. A module already in the compilation
satisfies an import without a disk lookup. **A build with no `kama.json` does no searching at all** — you
pass every source file, and each one's module is its directory below the operand set's deepest common
ancestor, which makes `kama build a.kama b.kama` a genuine subset of a project build rather than a second
dialect. Loading is transitive and deduped by path, so import cycles load once. The stdlib is **optional on disk**:
no `import std::…` means the resolver never touches it, and nothing is auto-linked — a `no_std`-like floor
(only `kama_runtime.h` is mandatory; the prelude `Optional`/`Result`/`Deref`/`HeapOwner` is baked into the
compiler).

**A module import compiles only what it needs.** `import { a::b::X, a::b::Y }` resolves to the files of that module
which *declare* `X` and `Y`, plus their transitive closure within it — not to every file of the module. The
closure follows **references**, not `import` edges. That was once forced: a sibling was reachable with no
`import` at all, so an import-edge closure would have under-computed. It no longer is — every sibling
reference now carries an `import { … };` — but reference-following is kept because it is a **superset** of
the import graph and cannot under-compute even when the two disagree. A name a file declares itself is
satisfied there and pulls in no sibling, which is what keeps a repeated `extern fn memset` from tying three
files together — and is why an `extern` name, which keeps its literal C spelling and so is never
scope-prefixed, sits outside the file rung.

Anything the resolver does not fully understand loads the **whole** module, so the diagnostics are
unchanged: a bare `import a::b;` (nothing pins a file — and a type reached only through inference is never
spelled, so the importing file's own text cannot be used to seed one), a symbol the directory does not
declare, and a file whose declarations are
nameless but program-wide — a `type adapter` conformance on a primitive, or the `extern` seam that
`spawn`/`parallel_for` require.

Two consequences, both deliberate and both pre-1.0: a defect the compiler would report in a sibling file
nothing imports no longer fails the build, and a conformance that was arriving only because the whole directory loaded must
now be reachable. `KAMA_NO_PRUNE=1` restores whole-directory loading; `KAMA_PRUNE_TRACE=1` reports each
import's decision and `=2` names the reference that retained each file.

Passing several files to one build still works (`kama build a.kama b.kama -o app`); the compiler emits a
shared header (`<out>.gen.h`) + one `.c` per unit — imports just add the resolved module files to that set.

**Scope resolution uses `::`** (modules, qualified types, enum variants: `Color::Blue`); `.` is
**instance/value access only** (`obj.field`, `obj.method()`). The two are *syntactically* distinct, so
there's no module-vs-object precedence rule — a `::` head is always a type/module, a `.` head always a
value. This is **enforced**, not merely conventional: a `::` whose head is a local, a parameter or a field
is rejected with a message naming the `.` spelling, so field access has exactly one spelling <!-- xfail: scope_op_on_value -->
(`tests/xfail/scope_op_on_value.kama`). The one deliberate crossover is **dot-on-type for constructors** —
`Vec2.make(...)` constructs, `Vec2::dot(...)` calls a `static fn` — and the split is **enforced in both
directions**, so it is a real greppability guarantee rather than a convention: a `static fn` called with a
dot is rejected (`tests/xfail/dot_on_type_not_ctor.kama`) and a `ctor` called with `::` is rejected <!-- xfail: dot_on_type_not_ctor, scope_op_on_ctor -->
(`tests/xfail/scope_op_on_ctor.kama`), each naming the other spelling. The same holds for a *read*: a
variant, a field, a `comptime` constant or a static reached through a type with `.` (`Color.Blue`, `V.N`)
is rejected naming the `::` spelling <!-- xfail: enum_variant_dot, union_variant_dot, dot_on_type_const_read, dot_on_type_field_read, dot_on_type_static_read -->
(`tests/xfail/enum_variant_dot.kama`). And a name that resolves to *nothing* — a bare `Nope`, a `Foo::Bar`
with no such member, a `K::ZZZ` with no such variant, a type where a value is expected, and likewise a
member that does not exist (`v.zz` on a type with no such field, `a.foo` on an `int32`) — is kama's own
error: it is rejected by `kama check`, in kama's vocabulary, before any C compiler runs <!-- xfail: unresolved_name, unresolved_qualified_name, enum_unknown_variant_scope, enum_type_as_value, bare_variant_name, no_such_field, field_on_primitive, method_as_field -->
(`tests/xfail/unresolved_name.kama`). A `ctor` is static (it takes no
`self`), so it would otherwise answer to both and `grep '\.make('` would miss half the construction sites.
The rule holds through a generic type parameter too — `T.deserialize(...)` for `T: Deserializable` — and contract
first, for an adapter's member: `Parseable::<int32>.parse(…)` constructs, `Codec::<int32>::width()` calls a static
(*`type adapter`*). Every spelling is pinned by
`tests/ctor_spelling_edges.kama`.

On a **generic type** both forms take a turbofish, and the same `.`-vs-`::` split applies:

```kama fragment
Box::<int32>.make(v: 5)     // ctor   — dot
Box::<int32>::tag()         // static — colon-colon
```

Here the turbofish is **mandatory**, unlike for a ctor: a ctor can infer its instance from its arguments,
but a static has no receiver and its parameters need not mention `T`, so there is nothing to infer from.
(`Box<int32>::tag()` cannot be the spelling — in expression position `Box < int32 >` is two comparisons,
which is why kama has a turbofish at all.) Pinned by `tests/generic_static.kama`. Relatedly, a **self-returning `static fn` is rejected as a disguised <!-- xfail: self_returning_static_fn -->
constructor** (`tests/xfail/self_returning_static_fn.kama`): if it returns the enclosing type or
`Result<This, E>`, declare it a `ctor`.

**`main` is the entry point, not a symbol.** It is reached below the visibility system — every `main`
emits as the same C symbol, and the generated C `main` calls it directly — so **calling `main` is an
error**, **`main` may not be exported**, and it must be **unique per PROJECT** rather than per module: <!-- xfail: main_exported -->
two collide where `a::helper` and `b::helper` do not. Its location is unconstrained; location simply does
not scope it, which is exactly why it is not callable.

**There is no `global::`** (retired with KR-87). It named the floor, and nothing is left for it to do: the
intrinsics are keywords (`global::assert` is refused, naming `assert`), the runtime capabilities are module <!-- xfail: global_retired_intrinsic, global_retired_capability -->
`core`, imported by name, and nothing may shadow a name in scope, so there is no local to reach past.
`global` stays a reserved project name, like `std` and `core`.

## Concurrency ✅

Kama earns data-race freedom the way it earns null-safety: by making the hazard **unrepresentable**
rather than checked. Where Rust proves exclusivity *over* shared memory (borrow checker, lifetimes,
`Send`/`Sync`, `Pin`, `async` colouring), kama **removes the shared mutable state**, so there is
nothing to prove — and where several isolates must change one value, a `Locked<T>` owns it, reachable only inside a
window that holds the lock and can neither wait nor take another. There is no `async`, no `await`, and therefore no function colouring: an ordinary
function is the only kind of function.

Five forms start work, and every one reuses the ownership rules already in this document. Which one is a question of
what the work waits on:

| you want | reach for | runs on | may wait on | what it costs |
|---|---|---|---|---|
| many things waiting at once: connections, timers | `spawn fiber` | this isolate's thread, taking turns | anything; a wait parks only the fiber | a pooled stack |
| one even split of a container | `parallel_for` | the job pool | the OS, never another task | nothing allocated; 2–9 µs a hand-out |
| a few different CPU tasks, or a recursion | `spawn job` | the job pool | the OS, never another task | nothing allocated |
| a thread of its own: a service, its own statics, a scheduler | `spawn` | a new thread | anything | a thread start |
| one thread per worker, running beside the code after it | `parallel_spawn` | a new thread each | anything | a thread start each |

<!-- test: fiber_scope_basic, parfor_job_reach, spawn_job_frame, isolate_basic, parallel_spawn_pool -->
`scope { }` is every child's barrier, and between them sit `Channel`, `Atomic`, `Locked`, `ReadWriteLocked` and
`ConcurrentMap`.

### Isolates — `spawn` ✅

An **isolate** is a unit of shared-nothing execution: a real OS thread natively, a Web Worker on
wasm. It has its own stack, heap and module statics, and communicates only through channels, the
`Atomic<T>` seam and a `Locked<T>`. Isolates are meant to be *coarse* — roughly one per core, or a handful of
long-lived service isolates — which is what makes it honest for one to block.

**There are two spawn forms, and what separates them is who owns the join.**

```kama fragment
import { std::concurrent::Isolate };

scope { spawn worker(p: give payload); }     // the SCOPE owns the join — at its closing brace
Isolate h = spawn worker(p: give payload);   // the HANDLE owns it; starts now, joins later
give h.join();                               // explicit join, consuming `h`; `~Isolate()` also joins (RAII)
```

`spawn` is the language's, and it runs on the isolate seam `std::concurrent` brings in (its <!-- xfail: spawn_needs_concurrent -->
header and, natively off Windows, `-lpthread`), so a program that uses it imports from it — `import { std::concurrent::Isolate };`
when it names nothing else there. A `parallel_for` needs no import: its chunks run on the job pool, `std::concurrent`'s, <!-- test: parfor_no_import -->
which the compiler loads into a program that holds one.

A bare `spawn` **must** appear inside a `scope { }`. <!-- xfail: parallel_spawn_no_scope --> The
handle form need not, and that is its reason to exist: `Isolate` is a `resource`, so its join
travels with the handle, which may be moved into a **field**. That is how a long-lived service
isolate is written — its join is owned by an object rather than by a block, and shutdown falls out
of RAII in field order (dropping the `Sender` closes the channel, which ends the worker's `recv`
loop, which the `Isolate` drop then joins). Either way a forgotten join is impossible: there is no
detach-by-forgetting. (A handle held in a `Shared` cycle is never dropped, as nothing in a cycle is; `Weak` breaks it.)
An isolate handed its own handle that joins it would wait for its own end forever, so the join panics instead. <!-- test: trap/isolate_join_self -->
Its drop waits the same way, inside a destructor, so the process ends even under a boundary, which keeps the join's <!-- test: trap/onpanic_isolate_join_self -->
panic and then drops the handle: a handle is never its own isolate's to hold.

#### An isolate that panics ✅

A panic ends the process, as everywhere (*Recoverable regions*), unless the isolate's entry is `@onPanic`. Then the
entry is the isolate's **boundary**: a panic in it, at any depth, drops what every frame owns (its `Sender`s close
their channels, its sockets close), and the isolate ends. Its own stack, heap and statics are gone with it, so nothing
it half-wrote outlives it. The panic is not lost: **whoever joins the isolate is told.**

```kama fragment
@onPanic
fn void worker(Job j) { … }                    // a panic in here ends this isolate, not the process

Isolate h = spawn worker(j: give job);
give h.join();                                 // raises the worker's panic again, here
```

- **`join()` raises it again**, with the child's own message and place, so the joiner's boundary keeps the original <!-- test: trap/onpanic_isolate_join -->
  fault and the process's panic hook is handed it. Stderr shows the child's line where it happened, then the join's: <!-- test: trap/onpanic_isolate_hook -->
  `kama: division by zero (worker.kama:6), raised again by the join at main.kama:11`.
- **`joinResult()` answers `Result<Unit, Panicked>`** instead, for a spawner that contains the panic, and raises <!-- test: onpanic_isolate_result -->
  nothing. `Panicked` holds what `PanicInfo` held in the isolate that panicked, owned (`message()`, `file()`,
  `line()`; a message the fault leaf's 1 KiB line cut ends at the last whole character, and the file is kept whole), implements `Error`, `Formattable` (`division by zero (worker.kama:6)`) and `Sendable`, and is a
  `resource`, since it owns its strings. The discarded-`Result` rule holds a caller to handling it. <!-- xfail: onpanic_isolate_result_discarded -->
- **Dropping the handle unjoined raises it too.** The raise is inside a destructor, so it ends the process (*Recoverable <!-- test: trap/onpanic_isolate_drop -->
  regions*: a panic while a destructor runs is never recovered); only an explicit join can be caught by the joiner's
  own boundary.
- **A `scope`'s brace waits for every child, then raises the panic recorded first.** The others were each written to <!-- test: trap/onpanic_isolate_scope -->
  stderr where they happened. Rust's `thread::scope` likewise panics once every thread has joined.
- **Only the entry's own region is the boundary.** A region the isolate enters and recovers itself (a callback's) <!-- test: onpanic_isolate_result -->
  returns its value and the isolate goes on, under a boundary or not.
- **Only a boundary keeps a record of its panic.** The record, about 1.6 KiB (the message's 1 KiB line and the file), <!-- test: global_allocator_isolate_cell -->
  is taken with the handle, in one block, from the program's allocator at the spawn (a `@globalAllocator`'s, when it
  declares one). An isolate whose entry is not `@onPanic` takes only its handle, as in a program with no boundary.

The boundary is the isolate's because the isolate is what discards everything a panic may have damaged: Rust's
`JoinHandle::join` answers `Err` when "the associated thread panics", and Erlang's supervisor restarts a process
"if something goes wrong".

**The boundary's gate is the isolate's, not a region's.** A region is held to its rules because its caller goes on
after it; nothing of the isolate goes on after its boundary, so:

- **It writes the isolate's own statics**, which end with it. `global::<T>()` is not one: it is the program's one pool <!-- test: onpanic_isolate_gate -->
  or board clock, which every isolate shares, and a boundary is held to it as a region is. <!-- xfail: onpanic_boundary_pool_write -->
- **It waits for an isolate.** A `scope`'s children and a `parallel_spawn`'s are entries of its frame, and a held <!-- test: onpanic_isolate_gate -->
  `Isolate` is an owner, so a landing joins each before it leaves the frame they were started from, where a child <!-- test: onpanic_boundary_reach -->
  may still be writing, however that frame's body was reached (a `fnptr` in a field's default or a `static` table
  included). A spawn that fails (the thread is refused) panics, and what was moved into it is dropped with the rest <!-- test: onpanic_spawn_failed -->
  of what the boundary owned. It raises nothing more: the boundary keeps its own panic, and a child's was written to stderr
  where it happened, as Rust's `thread::scope` resumes its closure's panic and not a thread's. The children are
  joined before anything older in the frame is dropped, as at a `scope`'s brace on every exit, so a child waiting for
  what an older owner would send (a `Sender` the boundary was handed) waits forever, as it would after a `return`
  out of the `scope`, and as a thread of Rust's `thread::scope` would.
- **It may run fibers, and wait in them.** Each fiber keeps its own frames and its own landing, which a switch saves and <!-- test: onpanic_isolate_fibers -->
  restores, so a panic on any fiber of the isolate ends the isolate: every other fiber ends where it waits, on its own <!-- test: onpanic_isolate_fibers_drops -->
  stack, its frames dropping what they own (a region one of those drops calls returns as it would), a `scope`'s fibers <!-- test: onpanic_fiber_drop_wait_heads -->
  ending before the locals of its body drop, as at its brace. A wait for something that may hold pointers into the
  frame (a `join`, a `scope`'s close, an isolate's join) keeps waiting until that has ended too. A wait on a channel <!-- test: onpanic_fiber_channel_wait -->
  or an `Atomic` takes nothing as it ends: a wake it was handed (an item sent, room made, a `notifyOne`) goes on to the
  next waiter, on this isolate or another, and a rendezvous `send` whose value was taken as the landing came has
  delivered it, so its fiber ends at the end of that statement. So does a rendezvous receive, the last one waiting,
  left holding what a `trySend` placed for it: `trySend` answered that a receive took the item, so this one does, and
  its fiber drops it as it ends, rather than leave it to a later receive. A wait on a socket (an `accept`, a <!-- test: onpanic_fiber_socket_wait -->
  `connect`, a read or a write, a datagram's), on a `Poller` where it parks (not Windows', whose wait blocks the
  thread, so no fiber runs to land), or on standard input or output (a terminal, a pipe, a
  FIFO the program was started with) answers as its deadline would, its registration taken back, and its fiber ends
  there; a socket a `connect` was making is closed with it, since the stream owns it before the connect waits. On
  Linux's io_uring the kernel's operation is cancelled and waited out first, so it writes into nothing the landing
  drops, and bytes a read had already received are dropped with its buffer. A wait inside a destructor keeps waiting
  while the other fibers end; its fiber then finishes the destructor and ends at the end of <!-- test: onpanic_fiber_drop_wait_ends -->
  the statement the drop was in (or at a wait that statement still makes, which it does not enter), where every owner
  is set or dropped. What a compound statement runs before its body ends as a statement does, so the body never <!-- test: onpanic_fiber_drop_wait_heads -->
  starts: an `if`'s or a loop's condition, a `for`'s update, a `foreach`'s operand and each step (`hasNext()` and
  `next()`), a `match`'s subject, a `borrow`'s host (before any lock it takes, which no landing enters). So do each
  pass of a loop and each field a constructor fills, a generated one's and a derived reader's included; the last field
  ends once the value is whole, so the landing runs the type's destructor. A drop as a function
  returns counts as its caller's, and so does every drop in a function marked `unsafe`, up to the first caller in safe
  code; an `unsafe` fiber entry, which has none, runs on to its return or its next wait. A held fiber whose entry
  dropped as it returned ends at its start, returning nothing, and what it returned is dropped. Its own code after
  that statement never runs. A fiber a destructor starts is that destructor's: the landing does not
  end it, and a panic in it ends the process, as one in the destructor would. A fiber the landing reached before it
  started never runs, and what was moved into it is dropped. A body C can call (an `expose fn`, or one bound to a
  `@callerThread` or `@foreignEntry` signature) runs with recovery off, as C's frames allow no landing, so no landing
  can end a wait in it, and one is refused under a boundary. The <!-- xfail: onpanic_boundary_c_callable_wait -->
  isolate keeps the first panic. A `Fiber` that ended at the landing returned nothing, so its handle's drop frees an empty
  cell, and a join still running then is in a destructor (every other wait has ended its fiber), where `join()` panics
  and `joinResult()` answers `Result<R, Panicked>`, its `Err` holding the isolate's panic, so the destructor goes on. <!-- test: onpanic_fiber_join_result -->
  Kotlin's coroutines, Tokio's tasks and Java's `StructuredTaskScope` end the same way: each task where it waits, its
  cleanup there, and the failure reported once every one has ended.
- **Its inputs are its spawn's**: moved in, or lent by the `scope` that started it, whose brace raises its panic <!-- test: onpanic_isolate_gate -->
  again, so the frame that lent them is abandoned too. A scope child that is its own boundary may take `ref`.
- A region it calls is a region, held to every rule above.

**A boundary has no other use.** Anywhere else it would be a region that recovers into its caller, held to rules the
boundary is not, so one function would have two rule sets and its verdict would turn on who uses it. A call (its <!-- xfail: onpanic_boundary_called, onpanic_boundary_bound, onpanic_boundary_recursive -->
own to itself included), a `fnptr` bind (an element of a `static` table included), a fiber's or a job's start, and a <!-- xfail: onpanic_boundary_static_table, onpanic_boundary_fiber, onpanic_boundary_job -->
body C can call are each refused, naming the spawn; what both want goes in a plain function each calls. <!-- xfail: onpanic_boundary_exposed -->

Not yet: a job (a `parallel_for`, a `spawn job`) under a boundary is refused as it is in a region (KR-563), and so, in <!-- xfail: onpanic_boundary_parallel_for -->
a program that runs fibers, is a wait its landing cannot yet leave (KR-502 step 2 item 3, being built). An in-memory <!-- xfail: onpanic_boundary_fiber_park -->
stream's is one, and so is each wait whose Windows arm parks on a handle it holds: a child process's (its exit, its <!-- xfail: onpanic_boundary_fiber_child -->
captured output), a `File`'s (a pipe, a FIFO, a terminal opened by path), a name's lookup (`resolve`, <!-- xfail: onpanic_boundary_fiber_file, onpanic_boundary_fiber_resolve -->
`connectHost`) and `sendFile`'s. The refusal reads every target's arm of the C runtime at once, so it holds on each <!-- xfail: onpanic_boundary_fiber_sendfile -->
target until the last arm can leave the wait, and it follows a call through a contract to every type that implements
it: `writeAll` takes any `Writer`, a `File` among them, so it is refused too, where a socket's own `write` is not. <!-- xfail: onpanic_boundary_fiber_writeall -->

#### The stack ✅

**An isolate's stack is stated, and it is the main thread's.** On a 64-bit native target that is **8 MiB** — <!-- test: isolate_stack -->
what Linux and macOS give a main thread, and what kama links Windows' main thread up to from its 1 MiB
default. A 32-bit native target gives **2 MiB**, since its address space would not hold many 8 MiB
reservations. Natively the size is reserved, not committed, so an isolate that never recurses deeply touches a
few pages of it. On wasm nothing is merely reserved: every stack is carved out of the module's one linear
memory. So kama states **256 KiB** there for the main thread and, by inheritance, every isolate (emscripten's own
default is 64 KiB). A project that sets `STACK_SIZE` in `emSettings` moves both together, so the rule holds there
as well. In a debug build a wasm frame lives in that stack, so it bounds call depth just as it does natively. Before `0.9.529` an isolate
took the OS's thread default instead: 512 KiB on macOS, 8 MiB with glibc, 128 KiB with musl. A recursion
that worked on the main thread then crashed in an isolate on two of the three.

Where the stated size is not enough, the spawn site says so — the one place that knows the depth it needs:

```kama fragment
scope { spawn(stack: 64 * 1024 * 1024) walk(tree: ref deep); }      // 64 MiB for this isolate
Isolate h = spawn(stack: 256 * 1024) worker(p: give job);            // or less
scope { spawn job(stack: 64 * 1024 * 1024) walk(tree: ref deep); }  // 64 MiB for this job
parallel_for (ref Node n in nodes, chunks: cpuCount(), stack: 16 * 1024 * 1024) { … }   // and for each chunk
```

`stack:` is a `usize` byte count, rounded up to a multiple of 64 KiB, the largest page any target uses, and <!-- test: isolate_stack -->
never below the platform's thread minimum (64 KiB, or 128 KiB on Linux arm64). A constant `stack: 0` asks for no
stack and is a compile error, on every form. `parallel_for` and <!-- xfail: spawn_stack_zero, spawn_job_stack_zero -->
`parallel_spawn` take it as a clause beside `chunks:`, applying to each chunk or worker, and each clause is said at
most once. <!-- xfail: parfor_clause_twice -->

**A job or a chunk that states `stack:` runs on a stack of that size,** wherever the pool runs it, a worker or the <!-- test: spawn_job_stack, parfor_stack_pool, spawn_job_stack_caller -->
thread that handed it out. The stack is made as a fiber's is: a reservation rounded up to a page, with a guard page below
it, mapped the first time a thread runs a task of that size and kept by that thread for the next. The task runs on it to
its end before the thread goes on, so a stated stack changes where a job's frames live and nothing else: it starts, is
taken and is waited for as any job is (*Tasks that differ*, below). One that states none runs on its pool thread's own
stack, which is an isolate's (8 MiB natively). On a target with no stack switch (wasm, until fibers run there, and an <!-- test: job_stack_cross_unit -->
architecture kama has no switch for) a stated stack is a thread of that size instead, started by the task's caller and
joined where the pool would join it. Bare metal has neither a switch nor a second thread yet, so both forms are refused <!-- xfail: bare_metal_spawn_job_stack, bare_metal_parallel_for_stack -->
there (KR-233), and since the stack is mapped, so is `stack:` on either form in `@noheap` code. Before `0.9.1090` a <!-- xfail: noheap_spawn_job_stack, noheap_parallel_for_stack -->
`parallel_for` that stated `stack:` started a thread per chunk, and `spawn job(stack: …)` was refused.

**An isolate that outgrows its stack says so** and names the clause that raises it, where it was a bare segfault: <!-- test: trap/isolate_stack_overflow -->
``kama: isolate stack overflow (256 KiB; `spawn(stack: …)` to raise it)``, then the process aborts. A guard-page hit
runs on a signal stack of the thread's own on POSIX, and in a vectored exception handler with a stack guarantee on
Windows (Rust's std reports a thread's overflow the same way there); a fiber's stack is covered by the same handler.
A job's or a chunk's stated stack names its own clause, ``kama: job stack overflow (256 KiB; `spawn job(stack: …)` to <!-- test: trap/job_stack_overflow, trap/parfor_stack_overflow -->
raise it)`` or ``kama: parallel_for chunk stack overflow (256 KiB; `parallel_for (…, stack: …)` to raise it)``, and a
pool thread's own names the clause a task takes, since a pool's threads are no program's to size: ``kama: job stack <!-- test: trap/pool_worker_stack_overflow -->
overflow (8 MiB, a pool thread's own; `stack:` on its `spawn job` or `parallel_for` to raise it)``. Before `0.9.1090` that
one named `spawn(stack: …)`, which a job cannot take.
The main thread is not: covering it would install a handler in every program, isolates or not, and its overflow is
the platform's own crash. On wasm a stack is emscripten's, and its overflow is emscripten's to report.

#### The arguments ✅

An isolate entry is an ordinary top-level `fn` that returns **`void`** and takes **any number** of parameters, none <!-- test: spawn_several_args -->
included. <!-- xfail: parallel_spawn_no_scope --> It is `void` because there is no channel to hand a result back over.
Each argument crosses by its own rule, as it would alone: `spawn integrate(p: ref this.pos, v: ref this.vel, dt: dt)`
borrows two places and copies a value. They are lowered as the entry's own call would lower them, so labels, `give` and
`copy`, and a literal typed by its parameter all hold. A scope child's arguments sit in one record on the parent's frame
until the join; a held `Isolate`'s are boxed and freed by the child. A fiber's are boxed too, since its spawn only queues
it, and the next pass of a loop would overwrite a record on the frame before the fiber read it. <!-- test: fiber_several_args -->
Everything an isolate receives, it receives here.

The entry may be a generic function, with its type arguments written or inferred as in a call:
`spawn work::<int32>(j: give j)`, and `spawn fiber` the same. <!-- test: spawn_generic_entry --> <!-- test: fiber_generic_entry -->
A `spawn`, a `parallel_for` and a `BindableFunctionPtr.bind` may each be written in a generic's body. <!-- test: generic_body_parallel --> <!-- test: generic_body_helpers -->

An argument has two forms, and the choice is not a style preference — they restrict on **opposite
axes**:

| | restricts | is free in |
| --- | --- | --- |
| a value the child owns — `give x`, `copy x`, a primitive | **the type** — it must declare **`implements Sendable`** | **lifetime** — the child may outlive the parent's frame, which is what the handle form needs |
| `ref T` — a borrow | **the lifetime** — only from a bare `spawn` inside a `scope`, over a place that scope outlives | **the type** — any place, of any size, `ref int32` included |

So a moved argument transfers ownership (the parent provably cannot touch it afterwards), while a
borrowed one leaves the parent owning the storage — which makes `ref` the only way an isolate can
mutate something the parent goes on using, since `join()` returns `void` and a moved value never
comes back. Each `ref` argument is its own child to the scope's rules (*What a child may borrow*), so two arguments of
one spawn may not overlap when either may write, <!-- xfail: spawn_args_overlap -->
and a later child is judged against every argument of an earlier one. <!-- xfail: spawn_args_sibling_overlap -->
A held `Isolate` takes no `ref` argument, beside a moved one or not, since it may outlive the place. <!-- xfail: spawn_held_ref_arg -->
A bare contract value, which may borrow for a window the child could outlive, is refused as an argument; <!-- xfail: spawn_contract_arg -->
a view is held by its storage (*What a child may borrow*).

**How state reaches an isolate — the whole surface, in four rows.**

| | who may touch it | lifetime | why it is sound |
| --- | --- | --- | --- |
| a moved `resource` | the child, exclusively | unbounded | ownership transferred |
| `ref T`, **disjoint** places | one child per place | the `scope` | no two children see the same bytes; the join orders the parent's read |
| `const ref T`, the **same** place | every child that only reads it | the `scope` | `const` is deep, so nothing a reader can call writes it |
| `ref Atomic<T>`, the **same** place | every child | the `scope` | atomic operations do not race |
| `Shared<immutable T>` | every isolate | unbounded | nothing can change |
| a copy of a `Locked<T>` handle | every isolate, one window at a time | unbounded | the value is reachable only inside a window that holds the lock |

Rows 2 to 4 are what a `scope` licenses, and they are the reason it exists: its closing brace
joins **every** child before any local declared in it drops, so a borrow provably cannot dangle,
the child's writes are ordered against the parent's next read with no atomic at all, and the scope
is the domain over which "no two children overlap" is decided. Rows 1 and 5 need no scope because
they are self-sufficient — one transfers exclusivity, the other removes writing from the picture.

**The scope body is one more party.** It runs beside its children until the closing brace, so a place a
child holds is out of its reach in the statements after the `spawn`: held by `ref`, it may not be used at all, <!-- xfail: scope_child_ref_use, scope_child_ref_whole -->
read or write; held by `const ref`, it may be read but not written. The same holds for the collection whose <!-- xfail: scope_child_constref_write -->
elements a `parallel_spawn` hands its workers. A disjoint sibling field stays usable, and so does an <!-- xfail: parallel_spawn_body_use -->
`Atomic<T>`. Before the `spawn` and after the `scope`, the place is the parent's as always. <!-- test: scope_child_borrow_ok -->
A place reached through a binding or an alias is held as what it stands for: a child of `ref c`, `c` a `foreach (ref …)`
binding over `dd`, holds an element of `dd`, so the body's `dd[0] = mk()` is refused beside it, and so is a write of <!-- xfail: scope_child_binding_borrow -->
a `match` payload's subject or a read of a `borrow` alias's place beside a writing child. A field apart from the
child's stays usable through the alias, and the place is the parent's again once the `scope` joins. <!-- test: scope_child_binding_ok -->

**Sendability applies to every argument**, exactly as it does to a channel element: each argument's type must
declare `implements Sendable` (see *Channels* below for the whole rule), and the error names the argument; <!-- xfail: sendable_undeclared_spawn_arg -->
a declaration over a
`Shared`/`Weak` with a **mutable** payload is rejected, naming the offending field, because both <!-- xfail: spawn_bundle_shared -->
isolates would release one non-atomic control block.
The same shape over a deeply-`immutable` payload is legal <!-- test: spawn_bundle_immutable --> —
that is the case whose control block switches to an atomic refcount, and it is what lets many
isolates share one large read-only asset with no copy.

**An `unsafe` body that writes under a `const fn` of a `Sendable` type must make that write safe to race.** Readers on
several isolates may call it at once — `const ref` children of one `scope`, and the workers of a
`parallel_for (const ref …)` — and the compiler cannot see through `unsafe` to prove the write harmless.

### Channels ✅

A `Channel<T>` is a typed pipe. `Channel.bounded(capacity:)` sets the buffer depth; capacity `0`
is a rendezvous channel. `sender()` and `receiver()` hand out owned endpoints you move to whoever
needs them.

```kama
import { std::concurrent::Channel, std::concurrent::Sender, std::concurrent::Receiver, std::concurrent::Isolate };
fn void producer(Sender<int32> tx) { _ = tx.send(item: 1); }

fn uint8 main() {
    Channel<int32> ch = Channel.bounded(capacity: 4);
    Sender<int32>   tx = ch.sender();
    Receiver<int32> rx = ch.receiver();

    Isolate h = spawn producer(tx: give tx);     // the sender is moved into the isolate

    Optional<int32> v = rx.recv();               // blocks; None once closed AND drained
    return 0;
}
```

`send(item:)` returns `Result<Unit, Undelivered<T>>` — a channel whose receivers are all gone hands the item
**back** in the `Err` (`Undelivered<T> { Item(T item) }`, taken apart with `match (give e) { case Item(item: x): … }`)
rather than dropping it on the floor, so nothing is lost, and since a discarded `Result` is refused, nothing is lost <!-- xfail: discarded_result -->
silently: the sender decides what to do, or says `_ = tx.send(…);`. `recv()` returns `Optional<T>`: `None` means the channel is
closed and empty, which is why dropping the last `Sender` is how a producer signals end-of-stream.

**A receive can decline to wait.** `tryRecv()` takes a value only if one is buffered, and <!-- test: channel_try_and_timed_recv -->
`recvTimeout(timeout:)` waits at most a `Duration` for one; both answer `Result<T, RecvError>`, with `RecvError
{ Empty, Closed }` — `Empty` when none was there, or none arrived before the deadline, while a sender is live;
`Closed` is `recv`'s `None`. "Not yet" and "never" are two answers because they want two responses: a connection pool shared
by worker isolates retries `acquire` on one and gives up on the other, which a blocking `recv` could not express
(an exhausted pool waited forever). The deadline runs on the monotonic clock, so moving the wall clock neither
stretches nor cuts it, and a zero timeout is a `tryRecv`. A lock (`Mutex`/`Condvar`) is still not in `std` — the
shared-nothing model makes a channel the seam, and this is that seam's missing half.

**So can a send.** `trySend(item:)` moves the item in only if there is room now, and `sendTimeout(item:, timeout:)` <!-- test: channel_try_send -->
waits at most a `Duration` for room; both answer `Result<Unit, SendError<T>>`, with `SendError<T> { Full(T item),
Closed(T item) }`, and the item comes back either way. `Full` is "no room, or none before the deadline, while a receiver
is live"; `Closed` is "every receiver is gone", and it wins over a full ring, since the item could never be delivered.
`send` waits for room, so it can fail only the second way, and keeps `Undelivered`. A broadcaster with a channel per
client sends with `trySend`, so a slow reader misses an item instead of holding every other, and `trySend` is the send a
job has (*A job is held to a chunk's rule*, below). A rendezvous channel has room only for a receive already waiting, as
in Go and crossbeam: with nobody waiting `trySend` is `Full`, and a `sendTimeout` whose item nobody takes by the deadline
keeps it.

**Endpoints are counted, so a channel is many-to-many.** `sender()` and `receiver()` may each be
called any number of times; every call registers another endpoint, and a *side* closes only when its
last endpoint drops. Several `Receiver`s over one channel is a **worker pool** — each item goes to
exactly one of them <!-- test: channel_pool_recv --> — and several `Senders` is a fan-in,
<!-- test: channel_multi_send --> rendezvous included <!-- test: channel_rendezvous_multi -->. The
count moves exactly where ownership does, the same way a `Shared<T>` control block works, so the
last holder to drop — endpoint or the `Channel` itself — is the one that frees the queue. There is no `clone()` on an endpoint and none
is needed: a `Channel<T>` is itself a move-only `resource`, so it can be moved *into* an isolate
whose worker then mints its own endpoint there. <!-- test: channel_mint_in_isolate -->

**On a fiber, a channel's wait parks the fiber.** A `recv` with nothing queued, a `send` into a full channel — or a <!-- test: fiber_channel_pingpong, fiber_channel_backpressure -->
rendezvous send, until its value is taken — and a `recvTimeout` or `sendTimeout` park only the fiber that makes them, on an isolate
that runs fibers, and the core runs its others meanwhile (KR-3, `docs/design/fibers.md` decision 8). So two fibers on
one isolate can talk over a channel, which deadlocked the core until `0.9.751`. A send from another isolate wakes a
receiver parked there, <!-- test: fiber_channel_remote --> a timed receive's or send's deadline is the scheduler's timer, <!-- test: fiber_channel_timeout, fiber_channel_send_timeout -->
and a side's close wakes every fiber parked on the other. <!-- test: fiber_channel_close --> The same calls block the
thread on an isolate that runs no fibers, so a function is written once for both. A wait that parks is held to the
park rule: on an isolate that runs fibers, no channel wait inside a lasting access to `Shared` storage or inside an
`@onPanic` region (*Smart pointers*, the access model's **Fibers** item).

A side is also open **before it is ever claimed**, which is what lets that last pattern work: a
receiver may call `recv()` before the isolate holding the `Channel` has minted its `Sender`, and it
blocks rather than reading "no senders yet" as end-of-stream. That lasts exactly as long as the
`Channel`: dropping it closes every side nobody claimed, so a receiver whose sender can no longer be
minted sees `None`, a send nobody can receive comes back as an `Undelivered` error, and a channel dropped before
minting both sides frees its queue (until `0.9.477` it blocked, and leaked, forever). <!-- test: channel_factory_drop -->

**Sendability is declared, and verified — the `immutable` model at the isolate seam.** A type says
`implements Sendable`, and the compiler checks the claim over every field, base and variant payload; a
crossing — a `spawn` argument, a `Channel<T: Sendable>` element — **requires** the declaration. Both mistakes
are errors: the **lie** (`Bad implements Sendable` over a `Shared<Leaf>` whose `Leaf` is mutable — a
non-atomic refcount two isolates would release) is refused where it is made, naming the member and the <!-- xfail: channel_send_shared, spawn_bundle_shared, sendable_lie_shared_field -->
reason; the **omission** (a plain `Quiet { int32 n; }` handed to `spawn` or put in a `Channel`) is refused <!-- xfail: sendable_undeclared_spawn, sendable_undeclared_channel -->
at the crossing. So the whole set of types that may leave an isolate is one grep away, and no type is
sendable by accident: a `resource` wrapping a thread-affine C handle whose author wrote nothing is not
Sendable, and nothing holding it may claim to be. <!-- xfail: sendable_undeclared_field -->

What may cross **without** a declaration is exactly what cannot carry one: a primitive and `string`
(declared for them in the prelude, like `Hashable`), a payload-less `enum`, a bare `fnptr` value, and the C
seam — `UnsafePtr` and an extern struct. A **generic enum** is not on that list: it declares, per instance,
like a generic `value` — the prelude's `Optional<T> implements Sendable when [T: Sendable]` (and `Result`'s, <!-- test: generic_enum_sendable -->
over both parameters) — so `Msg<int32>` with no declaration is refused as a channel element, and an <!-- xfail: generic_enum_sendable_undeclared -->
unconditional `Msg<T> implements Sendable` is still verified over each instance's payloads. <!-- xfail: generic_enum_sendable_unmet --> The stdlib
writes its own rules in the same words — `Sendable when [T: Sendable, A: Sendable]` on every container, so <!-- test: sendable_when_gate -->
an arena-backed `DynamicArray<T, BumpAllocator>` cannot cross (its allocator points into the parent's <!-- xfail: sendable_arena_container -->
arena), and `Sendable when [T: Immutable]` on `Shared`/`Weak`, which is the rule "a shared handle may cross
exactly when its payload cannot change" written down rather than built in. <!-- test: spawn_bundle_immutable -->

Two shapes are **never** Sendable, because their types hide what they hold. A `BindableFunctionPtr` bound
from a `Shared<T>` retains that receiver — a non-atomic refcount — and its type names only the signature. <!-- xfail: sendable_bindable_field -->
A boxed contract `Owned<C>` erases the concrete type behind it, so it is Sendable only when the contract
**requires** it of every implementor — `type contract Job for resource implements Sendable` — after which <!-- xfail: sendable_boxed_contract, sendable_contract_refine_bad -->
each `implements Job` must declare `Sendable` too and is verified like any other; that is what lets a job
queue of `Owned<Job>` cross. <!-- test: sendable_contract_refine -->
A `view` and a bare `contract` value need no rule here: neither can be a field at all, so neither ever
crosses inside a value. <!-- xfail: view_field, iface_field -->
**The stdlib's I/O vocabulary is Sendable**, because a descriptor, a socket and a process handle are process-wide <!-- test: net_stream_to_isolate -->
rather than bound to a thread, and each owning type is move-only: `File`, `TcpStream`, `TcpListener`,
`UnixStream`, `UnixStreamPair`, `UnixListener`, `UnixDatagram`, `UnixDatagramPair`, `UdpSocket`, `Poller`, `Process`, `Command`, `Output`,
`StringWriter`, `SliceReader`, `PeerCredentials`, `Descriptor`, and the values `SocketAddr`, `UnixAddr`,
`IpAddr`, `RecvFrom<A>` (for a `Sendable` address), `Event`, `Events`, `Waker`, `Metadata`, `Permissions`, `ExitStatus`, `UserId`, `GroupId`. So a connection accepted on one isolate is
served on another, and a connection pool is shared by workers. The `ReliableStream` contract does not require it
of an implementor: the browser's `WebSocket` is a JavaScript object bound to one thread, and a `MemoryStream` shares its
buffers with its peer through a `Shared`. A channel element is
dropped exactly once — received, or buffered when the queue's last holder goes — and never as a zeroed copy: a type's <!-- test: channel_resource_drop_once -->
empty value is the one it states (`fd = -1`), not zero, and until `0.9.474` every send closed descriptor 0.

A raw **`UnsafePtr` does cross**, and that is the `unsafe` seam working as designed rather than a hole: the
argument is built in an `unsafe ctor` and read through an `unsafe fn`, and **joining the child** — `scope`'s
closing brace, or an explicit `give h.join()` — is what orders the write against the parent's read. It is the
primary isolate idiom, not an edge case. <!-- test: isolate_basic -->

### Structured concurrency — `scope` ✅

A `scope { }` block joins every child spawned inside it at its closing brace. It is RAII applied to
tasks: deterministic lifetimes, no orphans, and — because a child is guaranteed to be joined before
the scope exits — a child may safely borrow from the enclosing scope.

```kama fragment
scope {
    spawn writer(s: give sa);     // a bare `spawn` inside a scope is a deferred-join child
    spawn writer(s: give sb);
}                                 // BARRIER: both joined here, before anything below runs
```

A bare isolate `spawn` and a `spawn job` must each be a **direct statement of its scope**; one inside a nested block or a loop is rejected. <!-- xfail: spawn_in_if_block, spawn_in_nested_block, spawn_job_in_block, spawn_job_in_loop -->
So a scope's isolates are exactly the `spawn`s written in it, and can be counted by reading the
block. That matches the coarse-isolate model above: roughly one isolate per core, not one per work
item. A conditional child puts the `if` *outside* the scope <!-- test: scope_spawn_conditional -->,
an isolate per element of a collection is `parallel_spawn` (*Worker pools*, below), and per-item work over a container
is `parallel_for`. A **fiber** child, `spawn fiber work(job: give j);`, is the
one exception: it may sit anywhere in its scope's body, loops and a `match` expression's arms included, because the scope keeps a runtime list of <!-- test: fiber_scope_basic, fiber_spawn_loop, fiber_spawn_in_match_expr -->
its live fibers and its closing brace waits for the list to empty (KR-3, being built: `docs/design/fibers.md`). That
wait is a park, so a scope with fibers may not close inside a window over `Shared` storage (*Smart pointers*, the
access model's **Fibers** item).

**On a fiber, a join parks the fiber.** A `scope`'s close over its isolates and an `Isolate`'s `join()` or drop, made on <!-- test: fiber_isolate_join -->
an isolate that runs fibers, park only the joining fiber until the isolate has ended, and the core runs its other fibers
meanwhile (KR-3, `docs/design/fibers.md` decision 8); on an isolate that runs none they block the thread as before. A
`parallel_for` there hands every chunk to the job pool and parks at its brace, since a chunk run on the core would stall
its other fibers. Each is then a park, held to the same rule as a fiber's own join. <!-- xfail: park_window_isolate_join -->

**Beside an app's loop, fibers run between its ticks.** `std::app`'s `run` owns its thread's loop, so the loop hands the
thread to that isolate's fibers itself: a pass of the scheduler before every tick, and while the app idles the host's
wait is theirs too (*Application loop*, **Fibers beside the loop**).

#### What a child may borrow

A child borrows a **place** — a local, or a chain of field names on one: `spawn step(a: ref w.bodies)`
beside `spawn step(a: ref w.springs)` gives two children two disjoint fields of one world.
<!-- test: scope_borrow_disjoint_fields --> Two children may not borrow **overlapping** places when
either may write, and two places overlap exactly when one is a prefix of the other, so `ref w` beside `ref w.bodies`
is refused <!-- xfail: scope_borrow_nested_prefix --> and so is the same local twice.
<!-- xfail: scope_borrow_same_root --> An `Atomic<T>` is exempt — it is the sanctioned shared-mutable
cell, so several children may share one.

**A child holds its place until its own `scope`'s brace,** so everything that starts before that brace is judged against it:
a later child of the same scope, a child of a nested `scope`, isolate or fiber, <!-- xfail: scope_borrow_outer_child, scope_borrow_outer_child_reader, scope_borrow_outer_child_fiber -->
and the value a later `spawn` hands over, bare or held, which is read at the `spawn`. <!-- xfail: scope_child_ref_by_value, scope_child_ref_held_arg -->
A `parallel_spawn`'s workers hold the collection they split, and read what their body captures, for as long: a later child <!-- xfail: parallel_spawn_then_spawn, parallel_spawn_then_nested_spawn, parallel_spawn_then_spawn_value -->
may not take the one, and neither a child nor the scope's body may write the other. <!-- xfail: parallel_spawn_capture_write, parallel_spawn_capture_spawn -->
Through `0.9.1044` a child was judged against its own scope's `ref` children alone. What only reads is shared, as below, and
a `Locked<T>`, a `ReadWriteLocked<T>`, a `ConcurrentMap` or a `Waker` that a child reads to `copy` its handle may be used by <!-- test: scope_nested_children -->
the body beside it, since their methods synchronize; replacing the handle is a write. <!-- xfail: parallel_spawn_capture_handle -->

**Readers share.** Children whose entries take a place `const ref` may all hold it at once, and a reader of `w` may sit
beside a reader of `w.bodies`. <!-- test: scope_shared_readers --> <!-- test: fiber_shared_readers --> The spawn still
writes `ref`, as every call to a `const ref` parameter does; the signature says the child only reads. A writer beside a
reader is refused in either order, <!-- xfail: scope_borrow_reader_writer --> <!-- xfail: scope_borrow_writer_reader -->
and so is a writer of a field beside a reader of the whole. <!-- xfail: scope_borrow_reader_field_writer -->
A reader also shares with a window or a loop that only reads, and is refused inside one that may write. <!-- xfail: scope_borrow_reader_window -->
It is sound because `const` is deep: a write through `const this` or a `const ref`, to a collection's element too, is refused, <!-- xfail: const_this_write, const_ref_write, const_ref_index_write -->
and the only safe interior mutability is `Atomic<T>` and `Locked<T>`, both safe to share. What a `const fn` may still
write — a `Shared` count — is answered by the `Sendable` gate, which a `const ref` argument meets too. <!-- xfail: sendable_undeclared_spawn_ref -->
Rust needs a second trait for this (`Sync`), because its safe code can mutate through `&`; kama's cannot.

**A view is held by its storage** (KR-3 decision 17). A child of every `spawn` form may take a `View` or a `ConstView`, <!-- test: spawn_view_children -->
given by a name whose storage the compiler can tell apart: a `borrow` alias, which stands for its window's host; a view
parameter, which stands for the caller's storage; or a half of `splitAt` (`case Halves(before: l, after: r)`), which
stands for its receiver's storage narrowed by that split, so the two halves of one split are disjoint and go to two
children: <!-- test: spawn_job_split_sort -->

```kama fragment
match (v.splitAt(index: m)) {
    case Halves(before: l, after: r): { scope { spawn job sortPar(v: l); sortPar(v: r); } }
};
```

A `View` writes what it covers and a `ConstView` reads and shares, by the rules above: one half to two writers, halves of <!-- xfail: spawn_job_view_half_twice, spawn_job_view_two_splits -->
two different splits of one view, and a writer beside a reader of one half are refused, <!-- xfail: spawn_job_view_writer_reader -->
and while a child holds a half the scope's body may not use it, the view it was split from, or their host; the other half <!-- xfail: spawn_job_view_body_use -->
stays usable. A view made by `slice` or another call is refused: it names no storage the compiler tells apart from the <!-- xfail: spawn_job_view_slice -->
view it came from, and any range of a view is two `splitAt`s away. The name must outlive the wait, so a window opened <!-- xfail: spawn_fiber_view_bundle -->
inside the `scope` is refused; a held child takes no view, as it takes no `ref`; a `View` child in a loop is refused as a <!-- xfail: spawn_view_held, spawn_fiber_view_loop -->
`ref` one is; and an isolate's view meets the `Sendable` gate on its element, as a `parallel_for` chunk's does. <!-- xfail: spawn_view_not_sendable -->
**A package splits its own storage the same way: `@disjoint`.** A `match` on a call over places, the call itself and not a
value held first, binds each view payload to the storage the call covers (its receiver's, each `ref` and view argument's);
a `match` on a by-value parameter binds them to the caller's. On an enum marked `@disjoint` each `View` payload of a case
is its own part of that storage, so the parts go to different children. The attribute says the `View`s of each case never
overlap, and building a case checks them pairwise when it runs, trapping at that line as an index out of range does, so <!-- test: disjoint_split -->
every value of the type is apart wherever it travels. std's `ViewHalves` is one such enum, checked the same way: <!-- test: disjoint_overlap -->

```kama fragment
@disjoint type enum RowHalves { Halves(View<int32> top, View<int32> bottom); }

public fn RowHalves rowsAt(int32 at) {   // a method of a grid that owns `cells`
    isize split = cast<isize>(at * this.width);
    return RowHalves::Halves(top: this.cells.viewMut().slice(from: 0, count: split),
                             bottom: this.cells.viewMut().slice(from: split, count: this.cells.length() - split));
}

match (g.rowsAt(at: 2)) { case Halves(top: t, bottom: b): { scope { spawn job blur(rows: t); blur(rows: b); } } };
```

Without the attribute an enum's payloads each stand for the whole storage, so two writers of them are refused; two <!-- xfail: views_enum_not_disjoint -->
views of one buffer in one case, one of them written, are refused where it is built, as two in one call's arguments <!-- xfail: variant_view_payload_alias -->
are, and on a `@disjoint` enum only its `View`s are checked apart, so a `ConstView` beside them is refused too, and <!-- xfail: variant_view_payload_alias -->
so are two `View`s one of which views storage an element of the other's holds (`g.viewMut()` beside <!-- xfail: variant_view_payload_alias -->
`g[0].viewMut()`), whose bytes are apart while a write through the first frees what the second views. Where an element
of one could own the other's buffer, the two are apart only when each is minted where the case is built from a place the <!-- test: variant_view_payload_ok -->
compiler names (a container, a field or element of one, a window, a split's part, `this`) and neither place holds the
other, the two parts of one split holding neither; a function's result, a `match` expression's value, a view local, <!-- test: variant_view_payload_ok -->
a `match` or `foreach (ref …)` binding or a handle's storage is refused beside it, as is an element of any of them; two <!-- xfail: variant_view_payload_alias, view_through_binding -->
`ConstView`s read and share, so `@disjoint` on an enum no case of which holds two `View`s claims nothing and is refused, <!-- xfail: disjoint_claims_nothing, disjoint_args -->
as are arguments to it. A split held in a local before its `match` names no place, as a view held in a local does, <!-- xfail: disjoint_split_in_local -->
and nor does a split of a view held in a local, whose later uses would not be told from its parts; <!-- xfail: disjoint_split_over_local -->
and a call holds two `@disjoint` values of one buffer apart as it holds two views (above). The check is a few <!-- xfail: disjoint_two_args_one_buffer -->
comparisons a case: in a release build `splitAt` keeps two of them, since an empty `slice` points at its view's start.
Through `0.9.1099` only std's `ViewHalves` and `ConstViewHalves` were trusted to split, by name. The parts are made by
std's mints, the methods it declares that hand back a view (`d.sliceMut(from: 0, count: 1)`), and a view's own <!-- test: variant_view_payload_ok -->
methods, from a place its indices name without running code, so parts of `rows[0]` build as parts of `d` do <!-- test: disjoint_element_mint -->
and trap alike when they overlap. A program's own mint is a body like any other, which may grow the storage a part <!-- test: disjoint_element_overlap -->
made before it views, so two parts minted by it are refused; a type splits its storage in a method over std's <!-- xfail: variant_view_payload_written -->
containers, as `rowsAt` does.

**A call holds the views it is handed apart,** as it holds its `ref` arguments, since its callee may hand two view
parameters to two children. A written view may share its buffer with no other view, `const ref` argument or `const fn`
receiver of the call unless the compiler sees them apart: two hosts, two parts of one split, two view parameters of the <!-- test: view_call_exclusive -->
caller, each held apart by that caller's own call. So one window handed twice, two slices of one window, and a written <!-- xfail: view_call_same_window, view_call_two_slices -->
view beside a reader of its host are refused, as two windows of one buffer at a receiver are (*Bulk copies*); the parts <!-- xfail: view_call_writer_reader, view_const_receiver_writer -->
of a `splitAt` never overlap. A program's own `type view` is a writer unless each of its fields is a reader, a <!-- xfail: readonly_view_type_writer -->
`ConstView` or a `type view` that is one, or a plain scalar: one holding a `ConstView` reads and shares as that does <!-- test: readonly_view_type_ok -->
(`twoArgs(a: RO.over(v: d.view()), b: d.view())`). A view held in a local stands for what it was made from and every view stored into it, <!-- xfail: view_window_overlap_locals -->
a store later in a loop included, since that runs first on the loop's next pass. A view parameter or a part of a split <!-- xfail: view_call_local_loop -->
may be narrowed from itself (`v = v.slice(…)`), never pointed at another view, which would name that storage too once <!-- xfail: view_param_repoint, view_half_repoint -->
the call or the split had held them apart. An element reached through a view is in the storage that view covers: a
window's host (`rv[0]` in `borrow g.viewMut() as rv` is an element of `g`), whatever a view local or a `type view`
local was made from and stored, and the place a `borrow` of a place names (`e` in `borrow rv[0] as e`). A `match`
payload binding is in its subject, a `foreach (ref …)` binding in its operand's element, and a contract local is each
object it borrows, so a view through one shares storage with a view or a `ref` argument of that, as two arguments <!-- xfail: view_through_binding -->
or two payloads, `@disjoint` or not (`Seer k = h; rows2(a: k.rows(), b: h.rows())` is refused). So a window <!-- xfail: view_through_binding -->
beside its element's view, two nested windows, and a window's element as the receiver beside the window are refused, <!-- xfail: view_args_through_window -->
through a view local or a `borrow` alias as well; an element a program's own `operator[]` hands back stands for its
receiver whole, as a view, a `ref` argument and a receiver alike, and an element of a view payload binding, or a view <!-- xfail: view_args_through_window -->
a `BindableFunctionPtr` hands back, for storage the compiler cannot name. A view a call hands back is in what its
receiver and its `ref` arguments are (`firstOf(r: ref rv[0])` is in `g`), and one a `match` expression yields is in <!-- xfail: view_args_through_window -->
what each arm's is: a split's part in the split's host, and a view payload of a value subject in storage the
compiler cannot name. A `ref` or contract argument that is written may name no element a view argument or a view <!-- xfail: view_args_through_window -->
receiver covers, read-only or not, as a written view may not: the callee could replace the element through one and
read what it held through the other.
Through `0.9.1097` only a view beside a mutable `ref` was judged, and one window handed twice ran two writers over one
buffer.

This needs no lifetime analysis, and that is the point. A field's storage is **inside** its root's
storage, so it is created and destroyed exactly with the root; bounding the root bounds the field.
The prefix test is the same `placesConflict` the `borrow` window uses, so one rule serves both.

Two shapes are refused because they are not places. An **element** (`ref xs[0]`) has a runtime index
no static rule can pin <!-- xfail: scope_borrow_element --> — splitting a buffer across workers is
`parallel_for`'s job, which supplies the proof this rule cannot. A **call result** designates no
place at all.

A place may project through an indirection only when the handle is **unique**. An `Owned<T>` is —
nothing can copy one — so distinct roots really are distinct objects and its fields are borrowable.
<!-- test: scope_borrow_owned_fields --> A `Shared`/`Weak` is not: another handle may name the same
object, so `a.bodies` and `b.springs` could be one cell under two non-prefix names, and it is
refused. <!-- xfail: scope_borrow_through_shared --> So is `ref s` on the handle itself, which would
borrow that object. <!-- xfail: spawn_ref_shared_handle -->

A `ref` argument is lowered as the entry's own call would pass it, and every rule of a call's
`ref` holds. `ref this` borrows the object and `ref o` on an `Owned<T>` the object it holds,
<!-- test: fiber_ref_bundle --> for both kinds of child. <!-- test: spawn_ref_bundle --> The label names
the parameter, <!-- xfail: spawn_ref_bad_label --> the argument is what the parameter takes,
<!-- xfail: spawn_ref_wrong_type --> and a read-only place cannot go into a parameter that may write it.
<!-- xfail: spawn_ref_const -->

### Data parallelism — `parallel_for` ✅

`parallel_for (ref T e in coll, chunks: K) { … }` splits `coll` into K non-overlapping sub-`View`s, its **chunks**,
runs the body over each in place on the job pool, and returns at its own closing brace once every chunk has run. It is
safe **by disjointness** — two workers never touch the same element — so it needs no lock and no
borrow checker. Workers that only READ say so — `parallel_for (const ref T e in coll)` — and then the operand may
be read-only (a `const ref` parameter): the slices are `ConstView`s through `view()`, and each binding is a
read-only place. A `ref` worker over a read-only operand is refused, naming that form. <!-- test: foreach_const_ref --> <!-- xfail: parfor_ref_const_ref -->
A container a call returns, or a view minted from one (`parallel_for (const ref int64 x in totals(), chunks: 4)`), is
kept for a loop that reads it and dropped once every chunk has run, as `foreach` keeps one; a loop that writes needs a <!-- test: parallel_temporary_operand -->
place, since what its workers wrote would be dropped unread. <!-- xfail: parfor_ref_temporary -->

```kama
import { std::collections::DynamicArray, std::concurrent::cpuCount };
fn void doubleAll(ref DynamicArray<int32> xs) {
    parallel_for (ref int32 e in xs, chunks: cpuCount()) { e = e * 2; }   // closing brace is the barrier
}
```

**`chunks:` is mandatory — there is no default.** kama has no optional parameters (a user `fn` cannot
declare one), so a built-in construct does not get one either. Write `chunks: cpuCount()` for one chunk
per core, `chunks: 4` for a fixed width, or any expression: `chunks: cpuCount() - 2` to leave headroom.
`cpuCount()` counts what this process may use, read once: on Linux that is the online CPUs, narrowed by its affinity mask and by a <!-- test: cpu_count_limits -->
cgroup's CPU quota rounded up, on it or any ancestor (Rust's `available_parallelism` and Go's `GOMAXPROCS` read the same); on
Windows its affinity mask, narrowed by its job object's CPU rate cap rounded up, which is what a container's `--cpus` sets (Go reads
the mask alone there, and Rust neither).
It is *exactly* what you asked for, capped only by `length` (more chunks than elements would leave some
with no element) — not silently reduced to the core count, since oversubscription is the caller's call.
A literal `chunks: 0` or negative is a compile error. <!-- xfail: parfor_no_chunks --> A second clause,
`stack:`, sizes each chunk's stack (see *The stack* above). The clause was `workers:` until `0.9.884`, a name a
pool sized to the machine would make a lie, and that spelling is refused with a sentence naming `chunks:`. <!-- xfail: parfor_workers_label -->

Stating it is the point: how many pieces a loop splits into used to be invisible, which is what made the
chunking below surprising. Now `grep 'chunks:'` finds every parallelism-width decision in a codebase.

`ref` is mandatory: disjoint *mutable* access is the entire point. The input is a `View<T>` or any
contiguous container that exposes `.viewMut()` (`DynamicArray`, `FixedArray` are auto-viewed); a
non-contiguous container such as a `Map` has no `.viewMut()` and is rejected, and so is a read-only <!-- xfail: parfor_noncontiguous -->
`ConstView<T>` (nothing to bind `ref` to). <!-- xfail: parfor_const_view -->
The element and every captured local reach the workers by `ref`, which is the borrow form of a `spawn`
argument, so each faces the same sendability gate: a user element type must declare `implements Sendable` <!-- xfail: parfor_elem_undeclared -->
(a primitive needs nothing — see *Channels* below for the whole rule), and `parallel_spawn` shares the gate. <!-- test: ecs_pattern, parallel_spawn_pool -->

A body reads a capture wherever a local can be named: a `match` arm, an interpolation hole, an index, a nested form. <!-- test: parfor_capture_shapes -->
It writes none but an `Atomic<T>`. An assignment, `++`, a non-`const` method, a `ref` argument, a `foreach (ref …)`, a mutable view, a nested
`parallel_for (ref …)` and a `give` each write what they reach, since every worker would reach the same place, and each is refused. <!-- xfail: parfor_write_capture, parfor_write_capture_arm, parfor_foreach_ref_capture, parfor_viewmut_capture, parfor_nested_ref_capture, parfor_give_capture -->
In the body a capture is a place that is only read, as a `const` one is, so a write of any other spelling is refused too: <!-- xfail: parfor_ref_unmarked_capture, parallel_spawn_ref_unmarked_capture -->
a `ref` argument written without its optional marker, and a member that is not `const` called on a captured contract <!-- xfail: parfor_contract_capture -->
value or through a captured `Owned`. Until `0.9.1170` the body's writes were read off eight spellings, and those three <!-- xfail: parfor_owned_capture -->
built: eight chunks each calling `bump(d: m)` a million times, where `bump(d: ref m)` was refused, ended at 1,704,985.
A `Locked<T>` is shared as it is anywhere, by a `copy` of its handle, taken here in the body.
What a `ref` split splits, the body reaches only through its element: naming the container, a place overlapping it, or the <!-- xfail: parfor_read_split, parfor_read_split_whole, parfor_read_split_host -->
host of a view it splits reads what another worker writes, and is refused, read or write. A disjoint sibling field, a `copy` <!-- test: parfor_split_reads -->
taken before the loop and a `const ref` split's own container stay readable.

**There are usually FEWER chunks than elements** — `chunks: 8` over 30 elements is 8 chunks of 4 elements (the last of
2), each running its elements one after another. That is the point of the construct: the work is finite and independent,
so 40,000 elements need not become 40,000 tasks.

**A chunk may be bound in place of an element** (`0.9.891`). `parallel_for (View<T> part in coll, chunks: K)` runs the body
once per chunk, with `part` that chunk's view, and `ConstView<T> part` reads it as `const ref` does. What a chunk keeps for
itself is then a local of the body: scratch made once per chunk, or a sum added to a captured `Atomic` once per chunk rather
than once per element, which over 10,000,000 `int32` on 10 cores is 0.35 ms against 250 ms. <!-- test: parfor_chunk -->

```kama
import { std::collections::DynamicArray, std::collections::ConstView, std::concurrent::Atomic, std::concurrent::cpuCount };
fn int64 sum(const ref DynamicArray<int32> xs) {
    Atomic<int64> total = Atomic.make(value: 0i64);
    parallel_for (ConstView<int32> part in xs, chunks: cpuCount() * 4) {
        int64 s = 0;                                        // this chunk's own, on its stack
        foreach (const ref int32 e in part) { s = s + cast<int64>(e); }
        total.fetchAdd(delta: s);                           // one add per chunk
    }
    return total.load();
}
```

The binding is the chunk's view, so it is written as the view the operand splits into, and another is refused; so is a <!-- xfail: parfor_chunk_mismatch -->
binding that is neither an element by reference nor a view (`int32 e`). It holds what an element does: a `View<T>` chunk <!-- xfail: parfor_chunk_not_view -->
writes its operand, which must then be writable, a `ConstView<T>` chunk only reads it, and the body reaches what a <!-- xfail: parfor_chunk_const_operand, parfor_chunk_reads -->
`View<T>` split splits only through its own chunk. A `View<T>` chunk may split again. Where one chunk ends and the next <!-- xfail: parfor_chunk_operand_use -->
begins follows `chunks:`, so a body whose answer depends on it gives one that depends on `chunks:` too. `parallel_spawn`
gives each worker one element and binds no chunk. <!-- xfail: parallel_spawn_chunk -->

**The job pool** runs the chunks, and every `spawn job` (below; KR-3, `std::concurrent`). It is one per process, with a thread for
each CPU the process may use, counting the caller, and starts at the first hand-out that runs: a program that never reaches one
starts nothing. A hand-out allocates nothing — the chunks share one record on the frame that waits for them — and costs no thread
start once the pool runs: on an Apple M4 with 10 cores a hand-out with no work takes 2.6 µs at 2 chunks and 8.5 at 40, where a
thread per chunk took 23 and 242, and a 56 µs phase split 4 ways takes 28 µs (`bench/jobs`, ROADMAP_DETAIL `s6-pools`).
`setJobThreads(count: n)` sizes it before it starts and starts it then, which is where a program
pays the start when it chooses; `count: 1` runs every chunk on its caller, in order, so one binary runs serial or parallel. <!-- test: parfor_job_threads -->
Once a pool runs it is not resized: `Err(Started)`, and `Err(BelowOne)` for a count below one.
- **Who runs a chunk.** A thread outside the pool takes chunks of its own `parallel_for` beside the workers, so nothing waits
  on a chunk nobody took. A fiber takes none and parks at the brace (*On a fiber*, above). A chunk that hands out again <!-- test: parfor_pool_nested -->
  runs its inner chunks on the pool too. While its thread waits for them it takes only work of the same tree, the chunks one
  isolate's or one fiber's `parallel_for`s led to: a chunk of another tree may wait in the OS on the very isolate this one <!-- test: parfor_wait_own_tree -->
  serves, a read of a socket that isolate writes once its loop returns, and the two would hang (`0.9.904`). An idle worker
  takes any work.
- **`count: 1` on a fiber.** With no worker, a fiber runs its own chunks, and a chunk that waits blocks the thread as it would <!-- test: job_inline_fiber -->
  on a worker; it never parks the fiber, so a chunk means the same at every thread count. That thread's other fibers wait until
  the chunks return, and the chunks run on the fiber's stack (256 KiB unless it stated another), or on their own if the loop states
  `stack:`. A `spawn job` there does the same.
- **What it costs to wait.** The brace polls for 50 µs, then sleeps until the last chunk wakes it; an idle worker looks for
  work for 50 µs, then sleeps until a `parallel_for` wakes it. A `parallel_for` wakes no more workers than its chunks can use:
  all of them at once when that is three or fewer, and otherwise two, which wake more as they start. There is no knob.
- **`@noheap`.** Starting the pool allocates, so a program whose `@noheap` code reaches a hand-out starts it before
  `main`, and `setJobThreads` then answers `Err(Started)`; a build with no `main` refuses such a body. <!-- test: parfor_noheap -->
- **`@onPanic`.** A `parallel_for` in a region is refused: its chunks hold pointers into the frame, and a recovered panic <!-- xfail: onpanic_parallel_for -->
  is a longjmp past the brace.
- **`fork`.** A child starts with no pool, and its first `parallel_for` starts one of its own; `Atomic.wait`'s table starts <!-- test: pool_fork -->
  empty there too.
- **`stack:`** runs each chunk on a stack of that size, on the pool like any other chunk (*The stack*, above); on wasm, each on a <!-- test: parfor_stack_pool -->
  thread of that size. On bare metal, where a `parallel_for` runs on the core, it is refused. <!-- xfail: bare_metal_parallel_for_stack -->
- A process ends with its workers asleep; they are never joined.
- **On wasm** each pool thread is a Web Worker, and a page creates them at its first `parallel_for`: under node the first
  takes 13 ms, and ten take 66–77 ms until all run. A build that sets `KAMA_PTHREAD_POOL` (`docs/targets.md`) has that
  many ready when the page loads.

**A chunk is a job, and the compiler holds it to a job's rule,** over everything the body reaches, naming the chain
when it refuses. A chunk runs beside others it cannot see, and on any thread, its caller's included, so:
- **It may not wait on another task**: a channel's `send`, `sendTimeout`, `recv` or `recvTimeout`, an isolate's join, a fiber's join or <!-- xfail: parfor_job_recv, parfor_job_isolate_join -->
  a `scope` holding fibers, `Atomic.wait`. Once chunks outnumber the threads running them, a chunk waiting on work queued <!-- xfail: parfor_job_fiber, parfor_job_fiber_join, parfor_job_atomic_wait -->
  behind it never wakes. A wait on the OS is allowed: a file, `sleep` or a socket holds one thread until the call <!-- test: parfor_job_reach -->
  returns. So are output, an allocation, an `Atomic`, a `Locked` window, `tryRecv`, `trySend` and a nested `parallel_for`, whose
  waiter takes work.
- **It may not read or write a module `static`**, its own or a library's (`Uuid.v7()` keeps its last tick in one), since <!-- xfail: parfor_job_static_read, parfor_job_static_write, parfor_job_std_static -->
  what it found there would depend on which thread ran it. Per-chunk state is a local of a chunk binding's body (above),
  and shared state a captured `Atomic` or `Locked`.
- **It may not call through a `fnptr` whose type is not `@noparks`**, directly or through a field, since the compiler <!-- xfail: parfor_job_fnptr, parfor_job_fnptr_field -->
  cannot see the target. A `@noparks` type holds every function bound to it to this rule (see *Function pointers*). A
  `BindableFunctionPtr` cannot reach a chunk at all: one cannot be handed in, since it may hold a `Shared` receiver, <!-- xfail: sendable_bindable_field -->
  and one made inside is refused where it is dropped, since its release runs the receiver's destructor through a pointer. <!-- xfail: parfor_job_bindable -->

The rule is stated where it bites hardest: a body that blocks until *all* elements have reached some point would wait
forever. When you genuinely need all N running at once — a pool whose members rendezvous — that is `parallel_spawn`
below, whose workers are isolates and not jobs, which is also why `parallel_for` cannot build one.
<!-- test: parallel_spawn_oversubscribed -->

### Tasks that differ — `spawn job` ✅

`spawn job f(…);` starts `f` on the job pool, and the enclosing `scope`'s brace waits for it. It is the form for a few different
CPU tasks and for a recursion, where `parallel_for` is one even split.

```kama fragment
fn void step(ref World w, float32 dt) {
    scope {
        spawn job integrate(p: ref w.pos, v: ref w.vel, dt: dt);   // writes pos, reads vel (`const ref` in its signature)
        spawn job steer(a: ref w.ai, v: ref w.vel);                // reads vel too: two readers share it
        spawn job mix(e: ref w.emitters);
    }                                                              // BARRIER: all three have run
}
```
<!-- test: spawn_job_frame -->

**It starts at its own line,** beside the code after it, so a recursion hands one half out and runs the other itself: <!-- test: spawn_job_starts_now -->
`scope { spawn job fib(n: n - 1, to: ref a); fib(n: n - 2, to: ref b); }`. <!-- test: spawn_job_recursion -->
Nothing is allocated: the job's record and its arguments sit on the frame that waits for it, so it is a direct statement of its <!-- test: spawn_job_noheap -->
`scope`, as an isolate's `spawn` is, and work whose count is known only at run time is `parallel_for`. <!-- xfail: spawn_job_in_loop, spawn_job_in_block, spawn_job_no_scope -->
Every way out of the scope waits for the jobs posted so far. <!-- test: spawn_job_exits -->

**What it may be given is what an isolate's `spawn` may** (*What a child may borrow*, above): any number of arguments, each `ref` a place
disjoint from every other child's, readers sharing, each type `Sendable`. <!-- xfail: spawn_job_overlap, spawn_job_body_use, spawn_job_sendable -->
Its entry is a bare top-level function that returns nothing; a result comes back through a `ref` argument. <!-- xfail: spawn_job_receiver, spawn_job_returns -->
A held job is refused for now (KR-3). <!-- xfail: spawn_job_held --> `stack:` sizes the job's stack (*The stack*, above). <!-- test: spawn_job_stack -->

**A job is held to a chunk's rule** (above), over everything its entry reaches: it may wait on the OS, output, allocate, take a <!-- test: spawn_job_reach -->
`Locked` window, hand out again, send with `trySend`, and wait on no other task, <!-- test: spawn_job_try_send --> <!-- xfail: spawn_job_recv, spawn_job_send, spawn_job_send_timeout, spawn_job_isolate_join, spawn_job_fiber, spawn_job_fiber_join, spawn_job_atomic_wait -->
touch no module `static` and call through no `fnptr` that is not `@noparks`. <!-- xfail: spawn_job_static_read, spawn_job_static_write, spawn_job_fnptr -->
Nor may one be started inside a lock window, an `@onPanic` region, or, on an isolate that runs fibers, a window over `Shared` storage. <!-- xfail: lock_window_spawn_job, onpanic_spawn_job, park_window_spawn_job -->

**Who runs it.** Any worker, from its line on; the brace takes whatever nobody has.
- A thread outside the pool waits for its jobs **newest first** and runs each one no worker has taken. Workers take the oldest <!-- test: spawn_job_newest_first -->
  first, so it never waits on one while another of its own stands untaken.
- A fiber takes none, and parks at the brace. Whether the caller is a fiber is asked there, so one that started fibers after its <!-- test: spawn_job_fiber, spawn_job_then_fiber -->
  jobs parks too.
- A job that opens a `scope` of its own posts on its worker's deque, and while it waits that worker takes only work of the same <!-- test: spawn_job_deep -->
  tree. A job posted from outside the pool is a tree of its own: its caller runs on beside it, and a worker waiting in the <!-- test: spawn_job_wait_own_tree -->
  caller's next `parallel_for` must not take what waits in the OS on that caller.
- `setJobThreads(count: 1)` runs each job at its line, in order, and so does a bare-metal target, whose core is its one thread. <!-- test: spawn_job_order -->

**What hangs, stated.** A job that waits in the OS on its own caller (a pipe, a socket) needs a worker free to take it: with no worker,
`count: 1` included, it runs at its line, before the caller can answer. So does one whose other end is another job of the same tree. A
child process made by `fork` between a spawn and its brace must `exec` or exit, since the parent's workers are not in it.

### Worker pools — `parallel_spawn` ✅

`parallel_spawn (ref T w in coll) { … }` starts **one long-lived isolate per element** and hands the join
to the enclosing `scope { }`. That second half is the whole point: the children run *alongside* the
statements after it.

```kama fragment
scope {
    parallel_spawn (ref Worker w in workers) { w.run(); }   // K = workers.length()
    {
        Sender<int32> tx = ch.sender();                     // …and this runs WHILE they run
        int32 n = 0;
        while (n < 100) { _ = tx.send(item: n); n = n + 1; }
    }                                                       // sender drops: every worker wakes and finishes
}                                                           // BARRIER: all K joined here
```
<!-- test: parallel_spawn_pool -->

This is what makes a pool sized to the machine writable — `workers` is built by an ordinary loop, so
`cpuCount()` elements means `cpuCount()` isolates. A bare `spawn` cannot: it must be a direct statement of
its scope, so K `spawn`s means K typed statements. `parallel_for` cannot either, for a different reason —
it spawns *and joins* in one statement, so the producer above would never run and the program would hang.

**Two differences from `parallel_for`, and both are load-bearing:**

- **K is `length()` exactly — never capped at the core count.** A cap does not skip the extras, it runs
  several per isolate *in turn*, and a pool worker blocks until its channel closes. A capped worker would
  therefore never start, and it would fail *silently*: the running workers drain the queue, the producer
  closes, they exit, and only then do the rest begin and immediately see the closed end.
  <!-- test: parallel_spawn_oversubscribed -->
- **No `chunks:` clause** — its count IS the container's length, so a second count could only contradict
  it. To choose how many, size the container. <!-- xfail: parallel_spawn_chunks -->
- **The join is the `scope`'s brace**, on every exit path, before any local drops — the same
  join-before-drop guarantee a bare `spawn` gets. So it needs an enclosing `scope`
  <!-- xfail: parallel_spawn_no_scope --> and must be a direct statement of it, in no nested block or loop.
  <!-- xfail: parallel_spawn_nested_block, parallel_spawn_in_loop -->
  A container a call returns, or a view minted from one, is the `scope`'s for the same span: built where the statement
  stands and dropped after the join. Workers that write need a place, as `parallel_for`'s do. <!-- test: parallel_temporary_operand --> <!-- xfail: parallel_spawn_ref_temporary -->

⚠️ **The coarse-isolate rule still binds, and this construct makes it easy to break.** An isolate is an OS
thread (a Web Worker on wasm), so `parallel_spawn` over a container of *work items* is the anti-pattern
named above — one isolate per item — now spelled in one line. The container should hold **workers**: a
`cpuCount()`-sized pool, one per GPU device, one per shard. Oversubscription itself is fine and sometimes
right (blocked workers cost nothing but stack), which is why there is no cap; the cost that bites is stack
reservation per thread and, on wasm, Worker exhaustion. The compiler cannot tell a worker from a job, so
this is a rule you keep, not one it checks.

### The four sharing seams ✅

Cross-isolate state is confined to four greppable seams, the same way raw memory is confined to
`unsafe fn`:

| Seam | Meaning | Native | wasm | Bare metal |
| --- | --- | --- | --- | --- |
| module `static` | **per-isolate** state — each isolate gets its own copy | `_Thread_local` | `_Thread_local` (emscripten pthreads share one linear memory, so TLS is what makes it per-isolate) | a plain C `static`, zero cost (one core = one isolate) |
| `hardware` | `volatile` MMIO and the single-core ISR↔loop flag | `volatile T*` | n/a | the register/ISR seam — *not* cross-isolate |
| `Atomic<T>` | cross-isolate mutable sharing of a scalar | `_Atomic` / `<stdatomic.h>` | Atomics over a SharedArrayBuffer when the program creates a thread; otherwise the build is single-threaded and needs neither | atomics, if multicore |
| `Locked<T>` | cross-isolate mutable sharing of any `Sendable` value, inside a lock window | `os_unfair_lock`, a futex mutex, `SRWLOCK` | a pthread mutex over `Atomics.wait` when the program creates a thread; a flag otherwise | a flag (one core = one isolate) |

The load-bearing rule: **a module `static` is per-isolate by construction, so it cannot be observed
by another isolate and therefore cannot race.** To share mutable state you must reach for
`Atomic<T>` or `Locked<T>`, which are visible in a grep.

That is the rule about *storage*. For the rule about how state **reaches** an isolate in the first
place — a spawn's arguments, and the four ways anything crosses — see [The arguments](#the-arguments-) above; the
two answer different halves of the same question and neither is complete alone.

### `Atomic<T>` ✅

```kama
import { std::concurrent::Atomic, std::concurrent::MemoryOrder };

fn uint8 main() {
    Atomic<int32> counter = Atomic.make(value: 0);
    counter.fetchAdd(delta: 1);
    int32 now = counter.load();
    return 0;
}
```

`load` / `store` / `swap` / `compareExchange` / `fetchAdd` / `fetchSub`, all sequentially consistent
by default. Each has an `…Explicit` form taking a `MemoryOrder` for the expert case. Atomics and `Locked`
(below) are the whole shared-mutable surface; general shared mutable memory stays outside the safe language.

**Every width works on every target that can make it atomic.** On a hosted target each operation is the C compiler's
lock-free instruction, and a target with none of the cell's width refuses the cell at compile time: a 32-bit RISC-V <!-- xfail: atomic_width_hosted -->
running an operating system has no 8-byte atomic, and the C compiler's answer there would be a lock, which an `Atomic` is
not. On bare metal, where the chip lacks the instruction, the operation masks interrupts for its few instructions instead:
every read-modify-write on a Cortex-M0, an rv32imc (an ESP32-C3) or an ESP32-S2, an 8-byte one on a Cortex-M3, M4, M7 or
M33, an ESP32 or an ESP32-S3. That is sound because kama runs on one core of a board; a second core (KR-346) replaces the
mask. Masking needs privileged mode, so on an Arm M-profile core an operation that masks reads the mask back and panics
in unprivileged Thread mode, where an RTOS runs its tasks and the mask instruction is silently ignored; on RISC-V it
needs machine mode, outside which the access traps; an Xtensa core has no unprivileged mode. On a core kama has no mask
for, an Arm core older than v6, the C compiler stops the build at each cell whose width the chip lacks, naming it.
`tools/check-mcu.sh` runs every width on emulated Cortex-M3, Cortex-M0, RISC-V, ESP32 and ESP32-S3 cores ([mcu.md](mcu.md#atomic-on-a-chip-without-the-instruction)).

**A task can sleep until a cell changes**, which is what a pool's idle worker, a `Once` or a countdown is built from:

```kama fragment
uint32 seen = epoch.load();
seen = epoch.wait(whileEquals: seen);        // sleeps until another task moves the epoch, and answers the new one

epoch.fetchAdd(delta: 1);                    // the task that moves it
epoch.notifyAll();
```

- **`wait(whileEquals:)` answers the first other value it loads, and never early:** a wake that finds the same value <!-- test: atomic_wait_threads, atomic_wait_pingpong -->
  waits again, so a caller writes no loop for that. A change and a change back between two looks go unseen, as in C++.
  The compare is bitwise, as `compareExchange`'s is, on every element an `Atomic` takes. <!-- test: atomic_wait_widths, atomic_wait_float_bits -->
- **`waitUntil(whileEquals:, deadline:)` gives up at an `Instant`,** answering `Err(WaitError::TimedOut)`. It takes a <!-- test: atomic_wait_deadline -->
  deadline rather than a span, as a socket does: a caller waiting for more than "any change" loops, and a span would
  start again at every change.
- **A notify is never implied.** A write that should wake a waiter is followed by `notifyOne()` or `notifyAll()`; one
  nobody waits on costs a fence and a load.
- **On an isolate that runs fibers, only the waiting fiber parks,** and its siblings run, so one may change the cell. <!-- test: fiber_atomic_wait -->
  A thread polls the cell for a microsecond before it sleeps.
- **It is a wait, so a lock window cannot reach it,** as it cannot reach `recv`. <!-- xfail: atomic_wait_in_lock_window -->
- **Where nothing else can run, it says so.** In a wasm build with no threads, a wait that nothing could ever end
  panics, and one with a deadline waits it out. On bare metal an interrupt handler may change the cell, so the wait
  polls it.

### Shared mutable state — `Locked<T>` ✅

A cache several isolates write, a connection table, a metrics registry: state many isolates change, with no owner
isolate worth a channel round trip per access. `std::concurrent::Locked<T>` is a lock that OWNS its value, and the value <!-- test: locked_basic -->
is reachable only inside a `borrow` window over the guard its mint returns:

```kama fragment
fn void hit(Locked<Map<string, int64>> cache, string path) {   // each isolate is handed its own copy of the handle
    borrow cache.lock().value() as m {                         // acquires
        m.put(key: give path, value: 1);
    }                                                          // the window's close releases, on every path out
}
```

- **The window's rules give Rust's `MutexGuard` guarantee, with no lifetimes.** The alias cannot be stored, returned <!-- xfail: borrow_closing_chain_return_place -->
  or put in a collection, and the guard is a view that closes its window (*The window*), so nothing reaches the
  value once the lock is released. There is no poisoning: a panic aborts, so no window is left half-done for another.
  An `@onPanic` region does not change that: a panic while this thread holds a lock that may write its value (an <!-- test: trap/onpanic_lock_window -->
  exclusive window, alone or in a group) is not recovered, since the value it may have half-written is every handle's,
  and no boundary short of the process discards it. A shared window cannot write, so a region inside one recovers. <!-- test: onpanic_shared_window -->
- **A handle is two pointers**, the cell and the value inside it, `Sendable` and `Copyable(bare: give)`: `copy cache` <!-- test: locked_isolates, locked_cache -->
  is a second handle to the same value, which is what each isolate is handed, and the last handle to go drops it.
  The value must be `Sendable` too, as Rust's `Mutex<T>: Sync` needs `T: Send`: a non-atomic `Shared` inside it <!-- xfail: locked_payload_not_sendable -->
  would race through the window.
- **`ReadWriteLocked<T>`** adds `lockShared()`, a `const fn` whose window's `value()` is a `const ref`: any number of <!-- xfail: locked_shared_value_write -->
  readers at once, and a `const ref ReadWriteLocked` can read but not write. Reach for it when reads are long or
  dominate; for a short section the readers' shared count costs more than an exclusive lock does.
- **The value comes back out with `give h.intoInner()`**, a `give fn Optional<T>` on both: it consumes the handle, and <!-- test: locked_into_inner -->
  the one whose release is the LAST gets `Some(value)`, any other `None`, the value living on in the handles that
  remain. So the workers' result leaves once they are joined (`give hits.intoInner()` after the `scope`), and when every
  holder calls it, exactly one gets the value, race or not: Rust's `Arc::into_inner` then `Mutex::into_inner`, which
  Rust added beside `try_unwrap` because two last handles that each try, fail and drop destroy the value unseen. There
  is no "try, and keep the handle if not": that answer is stale the moment it is given.

**Deadlock-free by construction.** A lock window may reach no wait and take no other lock, so a critical section never
waits on anything, and taking a lock blocks only for as long as some other section's CPU work:

- **No wait:** the window may reach no `@parks` function — a channel's `send` or `recv`, a join (a `scope`'s close, an <!-- xfail: lock_window_sleep, lock_window_parks_chain, lock_window_scope_join, lock_window_isolate_drop -->
  `Isolate`'s drop), `sleep`, the poller, a file, a socket, DNS, stdio, a child process, the print family or a log <!-- xfail: lock_window_println, lock_window_log -->
  line. The walk is the one `--no-heap` runs, so a refusal names its chain (`drain` -> `Receiver.recv` ->
  `Receiver.recvInto`), and a call through a contract is judged against every implementer. Take what you need out <!-- xfail: lock_window_contract_call -->
  of the window, and wait after it.
- **No other lock:** a lock window inside another is refused, since two isolates taking `a` then `b` and `b` then `a` <!-- xfail: lock_window_nested_lock -->
  would deadlock. Several locks are taken together, in one `borrow`: <!-- test: locked_two_locks -->

  ```kama fragment
  borrow from.lock().value() as a, to.lock().value() as b { a.balance = a.balance - n; b.balance = b.balance + n; }
  ```

  Its locks are taken in the address order of their cells whatever order it names them in, so two `borrow`s naming
  `from, to` and `to, from` cannot each hold one and wait for the other. The order is decided as the program runs:
  copies of a handle held by different isolates have unrelated addresses. Two locks reached through one array or one <!-- test: locked_two_elements_one_borrow -->
  holder are named the same way, `accounts[i].lock().value() as a, accounts[j].lock().value() as b`: taking a lock
  only reads its handle, so the two windows do not hold the array twice. A `borrow` that takes a lock holds only <!-- xfail: lock_window_with_closing_view, lock_group_sibling_receiver -->
  locks: any other window beside one — a view, a place, a transaction — is refused, since the locks are taken before <!-- xfail: lock_window_with_view, lock_group_place_before_locks -->
  any place is made, and what it evaluates would run under them, out of the order written. A window that does not need
  the lock opens in a `borrow` around it, so it is made first; one that reads through the lock goes in the body. A <!-- xfail: lock_window_place_through_lock -->
  window holds a lock when its mint returns a lock guard: a transaction whose mint takes and releases a lock of its own <!-- xfail: lock_window_with_locking_transaction -->
  returns no guard, so it is another window beside a lock, and on its own its body may wait. Two handles to one lock <!-- test: lock_transaction_locks_inside -->
  named in one `borrow` trap, "a lock is taken twice by one `borrow`", rather than take it twice. <!-- test: locked_twice_in_one_borrow -->
- **No call it cannot see:** a call through a `fnptr` or a bound function inside a lock window is refused, since its <!-- xfail: lock_window_fnptr -->
  target could wait or lock.
- **A mint written in kama only forwards one.** A method that returns a lock guard opens a lock's window when it is
  called, and outside `unsafe` code its body is `return <place>.lock();` (or `lockShared()`), so a type stands for a <!-- test: lock_mint_forwards -->
  lock it holds, `borrow account.lock().value() as a`, and runs none of its own code inside the window. The place is <!-- xfail: lock_mint_own_code, lock_mint_same_line -->
  reached through fields and indexes alone, from plain values: a call, a `Deref` or an `operator[]` that is not <!-- xfail: lock_mint_call_in_place, lock_mint_through_deref -->
  `unsafe` (std's are, `Owned` and `Shared` among them, and only find what they hold) and an operator of a type all run <!-- xfail: lock_mint_index_operator, lock_mint_type_operator -->
  code, and are refused; a generic mint is read in each instance. A wrapper that counts or logs does it in a function <!-- xfail: lock_mint_generic_instance -->
  called before the `borrow`. An `unsafe` mint is trusted to keep the rule, as std's own `lock()` is: it takes no lock
  but the one it returns, and waits on nothing. A forward's index can still miss, and in a `borrow` of several locks the <!-- test: lock_mint_index_panic_lands -->
  panic lands before any of them is taken.

**What the walk cannot see, stated.** It reads what kama compiles. A foreign call that blocks with no `@parks` wrapper
is invisible to it — it sits in `unsafe`, the trusted set — and so is a spin on an `Atomic` waiting for a thread that
needs the lock. The runtime backs the first: a lock taken while the thread holds one, which only C calling back into <!-- test: locked_held_trap -->
kama inside a window can do, traps instead of deadlocking.

**The bytes.** A handle is two pointers, 16 B: the cell, and the value's place in it. The cell is a 32 B header (the
count, the kind, the value's offset, its size and alignment), the lock and the value. The lock is `os_unfair_lock` (4 B)
on macOS, glibc's futex-backed `pthread_mutex_t` on Linux (40 B on x86-64, 48 B on arm64) and `SRWLOCK` (8 B) on
Windows; `ReadWriteLocked`'s is `pthread_rwlock_t` (200 B on macOS, 56 B on glibc, set to prefer writers, since glibc's
default starves a writer under a steady read load) or `SRWLOCK`. Uncontended, a window is one atomic read-modify-write
to acquire and one to release, where the channel round trip to an owner isolate it replaces is about 3 µs. On a target
with no threads — unthreaded wasm, `--target embedded` — the lock is a flag.

### A concurrent map — `ConcurrentMap<K, V>` ✅

One `Locked<Map<K, V>>` makes every access from every isolate take the same lock. `std::concurrent::ConcurrentMap` holds <!-- test: concurrent_map_basic -->
N of them — shards — and a key's hash picks one, so isolates working on different keys rarely meet. Java's
`ConcurrentHashMap`, C#'s `ConcurrentDictionary` and Rust's `dashmap` answer the same need:

```kama
import { std::concurrent::ConcurrentMap, std::concurrent::Locked };

type value Stats implements Sendable { public int64 hits; public ctor zero() { this.hits = 0; } }

fn void hit(ref ConcurrentMap<string, int64> counts, ref ConcurrentMap<string, Locked<Stats>> stats, const ref string path) {
    bool done = false;
    while (!done) {                                                   // a counter: swap until it lands
        int64 now = counts.getOrPut(key: path, value: 0);             // inserts if absent; returns what is there
        done = counts.compareAndSwap(key: path, expected: now, desired: now + 1);
    }
    Locked<Stats> s = stats.getOrPut(key: path, value: Locked.make(value: Stats.zero()));
    borrow s.lock().value() as st { st.hits = st.hits + 1; }          // its own lock, after the shard's
}

fn uint8 main() {
    ConcurrentMap<string, int64> counts = ConcurrentMap.empty();     // cpuCount() × 4 shards, a power of two
    ConcurrentMap<string, Locked<Stats>> stats = ConcurrentMap.empty();
    hit(counts: ref counts, stats: ref stats, path: "/a");
    Optional<int64> n = counts.get(key: "/a");                         // a copy, taken under that shard's lock
    return match (n) { case Some(value: v): v == 1 ? 0 : 1; case None: 2; };
}
```

- **Each method takes one shard's lock for its own extent and nothing else,** so the map adds no lock order of its
  own, and a method called inside another lock window is refused as any lock is. Nothing hands a shard out, so no <!-- xfail: concurrent_map_in_lock_window -->
  caller can insert a key that hashes elsewhere.
- **A value leaves only by copy.** `get` and `getOrPut` copy out (`V: Copyable`), `remove` hands the value back, and <!-- test: concurrent_map_isolates -->
  `compareAndSwap` replaces it only while it equals what the caller saw (`V: Equatable`). There is no `compute`:
  kama has no closures, and a lock window refuses a `fnptr` call. An entry changed in place is a `Locked<V>` value,
  copied out under the shard's lock (a handle copy) and locked on its own once that window has closed — two windows
  in sequence, never nested, as `hit` does above.
- **A handle is shared as a `Locked` handle is:** `Sendable` and `Copyable(bare: give)`, so `copy counts` is a second <!-- xfail: concurrent_map_key_not_sendable -->
  handle to the same shards, which is what each isolate is handed. Keys and values must be `Sendable`.
- **`length()` counts shard by shard,** under each shard's lock in turn, so it is the count at some moment, as Java's
  `size()` is; `keys()` and `entries()` are snapshots taken the same way, each pair copied once. `drain()` moves <!-- test: concurrent_map_drain -->
  every pair into one `Map` the same way, each shard empty after its turn: a `put` that lands in a shard already
  drained stays for the next drain, so drains together take every pair exactly once. A value may own memory <!-- test: concurrent_map_string_values -->
  (`ConcurrentMap<string, string>`).
- **The shard count is `cpuCount() × 4`, rounded up to a power of two** (dashmap's rule) and fixed for the map's life.
  `withShards(count:)` states it; `withAllocator(allocator:, shards:)` gives each shard's `Map` its own copy of an
  allocator; `reserve(n:)` spreads room for `n` entries over the shards. The hasher `H` and allocator `A` default as
  `Map`'s do.
- **The key is hashed once.** The hash's top bits pick the shard, and the same hash goes to that shard's `Map`, whose <!-- xfail: map_hashed_private -->
  low bits pick the slot: the same bits twice would cluster every shard's table. The `Map` methods that take a
  precomputed hash are private and granted to `ConcurrentMap` alone, since a wrong hash would lose the entry.

**The bytes.** A handle is an array of shard handles, 16 B each. A shard is one `Locked` cell: a 32 B header, the lock
and a 56 B `Map` — 96 B on macOS and Windows, 128 B on Linux x86-64 — and an empty `Map` allocates nothing, so an empty
map on a 10-core machine is 64 shards and about 7 KiB. Copying the handle costs one array allocation and an atomic
increment per shard, once per isolate it is handed to. An uncontended `get` hashes once, takes one lock, probes one
`Map` and releases. Contended, the shards are the point: eight isolates making 400,000 calls each on 1,024 string keys,
one in ten a `put`, take 61 ms through a `ConcurrentMap` and 360 ms through one `Locked<Map>` on a 10-core M4 (the
minimum of interleaved runs, `bench/concurrent_map/run.py`).

### Immutable sharing — `type immutable` ✅

The other way to share safely is to share something that cannot change. `type immutable value T` (or
`type immutable resource T`) marks a type **deeply** immutable, which the compiler verifies: every
field, base and variant payload must itself be a primitive, a `string`, an `enum`, or another deeply
immutable type. A mutable member is a compile error naming that member. <!-- xfail: immutable_mutable_field -->
**A primitive means every primitive**, the platform-varying `isize`/`usize` included — they are scalars <!-- test: immutable_size_types -->
with no interior mutability, so they are as shareable as `int64`. That half went unenforced and was
wrongly rejected until `0.9.144`: the compiler's own list said "a primitive" while its check read an
ordered span of builtin type values that `isize`/`usize` are deliberately appended *after*.

It is a **type** qualifier and nothing smaller. `immutable` on a field or a method is a hard error, not <!-- xfail: immutable_on_field, immutable_on_method -->
a silent no-op: the guarantee is deep and whole-type — one mutable field anywhere breaks it — so a
per-member spelling could promise nothing. `const` is the per-field promise (built in a
constructor, read-only after) and `const fn` the per-method one.

A `Shared<T>` over a deeply-immutable `T` is Sendable — `std::memory` writes it as `Sendable when
[T: Immutable]` on the type itself — so any number of isolates can hold and read
the same asset with no copy. Its control block switches to an atomic refcount only in that case, so
an ordinary single-isolate `Shared` pays nothing. This is distinct from a `const` binding, which
only promises *this* alias will not mutate and therefore cannot license cross-isolate sharing.

### Why fibers and not `async`/`await`

Both exist to serve "proceed until ready". `async`/`await` colours every function and drags in pinning, and kama
takes neither. Its fibers are stackful instead: `spawn fiber` runs ordinary blocking-shaped code, and a socket read, a
channel wait, a join or a `sleep` parks only that fiber while its thread runs the others (KR-3,
`docs/design/fibers.md`), so one function serves a fiber and a thread alike and is never written twice. A thread is
still the unit of parallelism: an isolate per core, each its own scheduler, with CPU work split across the cores on the
job pool, whose chunks wait on the OS and never on another task. Fibers run natively on x86-64, arm64, x86 and riscv64
today; on wasm they wait on JSPI, a later step of KR-3, and on bare metal on KR-233. The premise this section first
answered, that a stackful fiber on wasm needs Asyncify, no longer holds (`docs/design/fibers.md` decision 4).

## Serialization — `@`-attributes + `@generate` ✅ (by-value + object graphs + polymorphic `Shared<Contract>` on every backend; see [ROADMAP_DETAIL.md](ROADMAP_DETAIL.md) §4)

Opt-in, compile-time serialization. The **user-facing surface is just contracts + attributes**; the *wire
format* is library; the *object-graph algorithm* is library; **what the compiler contributes is reflection,
still opt-in** — the per-type field walk, synthesized only for a `@generate` type, as a lowering to C.
Nothing is a runtime type registry: a type that did not opt in gets nothing.

**Three layers.**
- **User-facing (opt-in):** the contracts `Serializable` / `Deserializable<T is This>`, the attributes
  `@generate(Serializable, Deserializable)` (per-direction) + `@field` / `@field(name: "wire")` /
  `@field(id: N)` / `@field(default)` / `@deprecated` / `@skip`, and one
  entry pair per backend and source, e.g. `serializeJsonBuffer(v:)` / `deserializeJsonBuffer::<T>(src:, strict:)` (table below). A **hand-written `serialize`/`deserialize` wins** — the derive
  only synthesizes for a `@generate` type that supplies none (override = implement the contract yourself).
- **Library (wire backends, swappable):** the `Serializer` / `Deserializer` contracts (`writeInt32`/`readInt32`/…,
  `beginObject`/`field`/`variant`/…) + `DeError`. That token vocabulary is the WHOLE protocol — an object graph
  is written in it too — so a type opts into serialization ONCE (`@generate(Serializable, Deserializable)`) and
  works with every backend automatically; yaml/xml/user backends are just new implementors — no compiler change.
  **The object-graph walker is the compiler's**, and it emits nothing but those same tokens: the id table is
  framed with `beginArray(count)` and a pointer written as `writeU64`, so a backend that carries values
  carries graphs — positional and numbered included — with no graph member on either contract and no
  per-backend graph code. What only the compiler can do (reflect over a node's fields, and dedup by object
  identity) stays with it; everything above that is the ordinary vocabulary.
  **Four back ends ship, and the three binary ones differ by ADDRESSING, not by medium** — so they live in one
  module, `std::serialization::binary::kbin`, and each entry point names its addressing (`serializeKbinNamedBuffer`,
  `…NumberedBuffer`, `…PositionalBuffer` — none is the default). Every binary form is byte-oriented: its `serialize…Buffer`
  yields a `DynamicArray<uint8>` and its `deserialize…Buffer` takes bytes, not a `string`, since binary isn't valid UTF-8. All four stream over the same
  `Writer`/`Reader` substrate, so any of them flows to a file or socket.

  **Entry points are `serialize…`/`deserialize…`, and name the FORMAT and the SOURCE.** The verb matches the
  contracts and the methods the derive emits (`Serializable.serialize`), and it leaves `encode`/`decode` to
  mean what they mean in `std::encoding::base64` and `::hex` — a bytes-to-bytes transform, not a typed value
  going to a wire form. The format is in the NAME because kama has no module-qualified call — a module
  path is written only in an `import`, so it never reaches the call site and the name must carry
  everything. `…Buffer` works on a value already in memory; `…Stream` works on a `Reader`/`Writer` (a file, a
  socket). Every back end offers all four, so the read and write sides are symmetric, and a merge pair beside them
  (below).

  | back end | addressing | buffer | stream | what it is for |
  |---|---|---|---|---|
  | `std::serialization::text::json` | named | `serializeJsonBuffer` / `deserializeJsonBuffer` | `serializeJsonStream` / `deserializeJsonStream` | text, human-readable, UTF-8 in and out |
  | `binary` — **KBIN** | named | `serializeKbinNamedBuffer` / `deserializeKbinNamedBuffer` | `serializeKbinNamedStream` / `deserializeKbinNamedStream` | self-describing save/load: order-independent, unknown fields skip (a strict reader refuses them) |
  | `binary` — **KNUM** | numbered | `serializeKbinNumberedBuffer` / `deserializeKbinNumberedBuffer` | `serializeKbinNumberedStream` / `deserializeKbinNumberedStream` | schema evolution: protobuf-shaped keys, so unknown ids skip (a strict reader refuses them) and reordering survives |
  | `binary` — **POS** | positional | `serializeKbinPositionalBuffer` / `deserializeKbinPositionalBuffer` | `serializeKbinPositionalStream` / `deserializeKbinPositionalStream` | smallest: only values on the wire, shape agreed in advance |

  A keyed back end's reads — JSON, KBIN and KNUM, every `deserialize…` above — take a required `strict:`, which
  decides what an unknown or repeated key does (*A key no field claims*, below); a positional read has no keys.

  **Merge — into a value the program already holds.** Each back end also offers `merge…Buffer(src:, into:)` and
  `merge…Stream(from:, into:)` (`mergeJsonBuffer`, `mergeKbinNamedBuffer`, …; a keyed one with `strict:` too), for data that changes some settings on
  top of what the program has — a layered config file, a live reload, a remote change of one setting. A full read
  builds a NEW value, so every field the data leaves out takes its declared default; a merge writes only what the
  data carries: <!-- test: ser_merge_json -->

  ```kama
  import { std::memory::Owned, std::serialization::text::json::mergeJsonBuffer };
  @generate(Deserializable)
  type value Mix {
      @field(default) public float32 gain = 1.0; @field(default) public float32 pan = 0.0;
      public ctor of(float32 gain, float32 pan) { this.gain = gain; this.pan = pan; }
  }
  @generate(Deserializable)
  type value Settings { @field(default) public int32 voices = 8; @field(default) public Mix mix = Mix.of(gain: 0.8, pan: -0.5); }
  fn void reload(ref Settings s, string file) {          // voices 12, gain 0.8, pan -0.5 before
      Result<Unit, Owned<Error>> r = mergeJsonBuffer(src: give file, into: s, strict: false);   // {"mix":{"gain":0.25}}
  }                                                      // voices 12, gain 0.25, pan -0.5 after
  ```

  - **A field whose type is a derived record merges** into what the field holds, recursively — through an `Owned`
    too. **A map keyed by text merges PER KEY** (`Map`, `SortedMap`, through the prelude's `MergeByKey`): each key <!-- test: ser_merge_map -->
    the document names merges into its entry when the entry's value merges in place (a derived record, or another
    such map) and replaces it otherwise, a new key is added, a key left out is kept, and `null` removes the entry —
    RFC 7396: `{"limits":{"cpu":4,"mem":null}}` sets `cpu`, drops `mem`, keeps the rest. A map written as its pair
    array, and every map on KBIN, is replaced whole; a map can also be merged into directly
    (`mergeJsonBuffer(src:, into: limits, strict: false)`). **Every other field the data names is replaced whole**: a number, a
    `string`, an enum, an `Optional` (`null` is `None`), a list. A key the data leaves
    out is untouched, and an unknown key is skipped, as in a full read — or refused, through a strict reader. No
    field is required.
  - **Atomic.** If the data is wrong anywhere, the value is left as it was, and the error still names where: <!-- test: ser_merge_json -->
    `{"voices":99,"mix":{"pan":"left"}}` is ``type mismatch at `mix.pan` `` and `voices` keeps what it held. Each
    new value is staged as it is read and written into place once the whole input has been.
  - `@generate(Deserializable)` on a `value` or `resource` writes it, as the member `mergeFrom(r)` of the prelude
    contract `MergeDeserializable<T>`, which refines `Deserializable<T>` and is what the entry points bound. An enum
    is replaced whole, and a type with a hand-written `deserialize` has no field walk to merge; each is refused at <!-- xfail: ser_merge_not_record -->
    the call, saying so. A graph is not merged into either: a node's wire id is assigned per write, so a node on <!-- xfail: ser_merge_graph -->
    the wire names nothing the program holds. KBIN's positional form carries every field, so its merge writes <!-- test: ser_merge_kbin -->
    every field — in place, all or nothing.

  A `…Stream` encoder hands its sink back: `Result<W, Unserialized<W>>`, the sink in the `Ok` once the value is <!-- test: io_into_inner -->
  written and in the error beside why when it is not, so one connection carries many messages (KR-261). To write
  several values with one serializer, construct it, call `encodeValue`, and `give w.intoInner()` when done. A
  `…Stream` decoder drains its reader fully before parsing (Go's buffer-a-value model) — nothing seeks, so
  the streaming form is a convenience, not laziness.

  KBIN stores raw IEEE-754 bits (NaN/Inf round-trip) and is self-describing, so `skipValue` works and unknown
  fields skip cleanly. KNUM keys each value with `(id << 3) | wireType` and zigzag-varints its integers, so a
  small negative costs one byte; the wire type is what lets an unknown id be measured and stepped over. POS
  writes no names, no tags and no object framing at all — a six-field `int32` record is 24 bytes — and therefore
  cannot skip: a stream that does not match the type is `DeErrorKind::Malformed`. It carries an object graph all the
  same (`tests/ser_pos_graph`): the envelope is ordinary tokens, whose shapes it can count. <!-- test: ser_pos_graph -->
  <!-- test: ser_pos_size -->
  All three readers answer bad bytes with an `Err`, never by ending the program: a field id or variant index past
  `uint32`, a length past `isize` or a `char` that is no scalar value is `Malformed`, and a length that fits but runs <!-- test: de_kbin_malformed -->
  past the input is `UnexpectedEnd`.
  **The untyped value — `JsonValue`.** A document whose KEYS are data (glTF's `extensions`, a response keyed by <!-- test: json_value -->
  ids), or whose shape a program only partly knows, is read without a schema into
  `std::serialization::text::json::JsonValue`: `Null`, `Bool(bool value)`, `Number(JsonNumber value)`,
  `String(string value)`, `Array(DynamicArray<JsonValue> items)`, `Object(OrderedMap<string, JsonValue> members)`.
  It is an ordinary `Serializable`/`Deserializable` type, so there is no second parser —
  `deserializeJsonBuffer::<JsonValue>(src:, strict:)` is the read, with the typed reader's RFC 8259 numbers, 128-level limit,
  errors and paths — and a typed schema may hold a `JsonValue` field to keep a subtree it does not model.

  ```kama
  import { std::memory::Owned, std::serialization::text::json::deserializeJsonBuffer,
           std::serialization::text::json::JsonValue };
  fn int64 lightCount(string gltf) {
      Result<JsonValue, Owned<Error>> r = deserializeJsonBuffer::<JsonValue>(src: give gltf, strict: false);
      JsonValue doc = match (give r) { case Ok(value: v): give v; case Err(error: _): JsonValue::Null; };
      if (!doc.has(key: "extensions")) { return 0i64; }
      return cast<int64>(doc.getRef(key: "extensions").getRef(key: "KHR_lights").getRef(key: "lights").length());
  }
  ```

  - **An object keeps document order** (it is an `OrderedMap`), so a document reads and writes back byte for byte;
    a key the document repeats keeps its first position and takes its last value, as a typed read's last wins (a
    strict reader refuses it, `DuplicateKey`).
  - **A number keeps its text** (`JsonNumber`): `18446744073709551617`, `1e400` and `1.50` all survive, and the
    program picks the width it reads one at — `asInt64()`, `asUint64()`, `asFloat64()` answer `None` when the
    number does not fit (a fraction is no integer, `1e400` is no `float64`). A `JsonNumber` is made from an
    integer, a finite float (`fromFloat64` refuses NaN and the infinities) or valid text (`parse`), so an invalid
    number cannot exist.
  - **Navigating** mirrors `OrderedMap`: `has(key:)`, `getRef(key:)` (in place; panics on a missing member or a
    value that is not an object), `get(key:)` (an `Optional` copy), `at(index:)` (an element in place), `length()`,
    and `match` for the kinds themselves.
  - **It needs a self-describing back end**: JSON, or KBIN named. The read asks the reader what comes next
    (`Deserializer.peekKind()`, answering a prelude `ValueKind`) and reads a number as its text (`readNumberText()`);
    the write hands the text back (`Serializer.writeNumberText(text:)`). KBIN carries that text under its own tag, <!-- test: json_value -->
    `0x18`, and reads it into a typed field as JSON does. KNUM and POS cannot say what comes next — POS has no tags,
    KNUM's wire types do not separate an integer from a `bool` — so a read fails `TypeMismatch` and a write of a
    number fails `NotRepresentable`, rather than producing a stream nothing could read.
  - JSON's literals are read whole: `{"a": nada}` and a `bool` spelled `tzzz` are `Malformed`, in a typed read as in
    an untyped one. (Only their first byte used to be looked at.)
  - **A tree reads into a typed value in place.** `v.reader(strict:)` hands out a `JsonValueReader`, a `Deserializer` <!-- test: json_value_reader -->
    that walks the tree where it lies, so a program that holds a document as a tree, because its keys are data,
    lays one subtree over a value — `t.mergeFrom(r: doc.getRef(key: "Transform").reader(strict: true))` — or builds
    one (`T.deserialize(r: v.reader(strict: false))`) with nothing written out and nothing parsed again. It refuses
    what the text reader refuses, with the same paths (``type mismatch at `stops[1]` ``, ``unknown field `smal` ``
    when strict), and a tree nested past 128 levels is `TooDeep`. A tree holds no repeated key, so a strict parse of
    the document is where one is refused. <!-- test: de_strict_duplicate -->
    The reader is a view (`Deserializer` is a contract `for resource, view`): the tree mints it, it borrows the tree,
    it cannot outlive it, and it allocates nothing of its own.

  **JSON is UTF-8 in and out.** `string`/`char` are written as raw UTF-8 bytes — JSON is a UTF-8 format
  (RFC 8259 §8.1), so escaping buys nothing — and only `"`, `\` and the control bytes are escaped. On
  READ, `\uXXXX` is decoded to UTF-8, **including surrogate pairs**: JSON inherited UTF-16 escapes from
  JavaScript, so a codepoint above the BMP arrives as a `😀` pair, which is the ordinary shape
  of JSON produced elsewhere (Python's `json.dumps` escapes *all* non-ASCII by default). The pair is
  combined at the wire edge and nothing above it ever sees a UTF-16 code unit — kama stays UTF-8
  everywhere. An **unpaired** surrogate is malformed input and is rejected, not encoded as WTF-8. <!-- test: ser_json_unicode -->
  (Fixture: `tests/ser_json_unicode`.)
- **Compiler (opt-in reflection + the walk):** the per-type field walk — the by-value
  `serialize`/`deserialize` for a tree type; for a node type, that pair IS the graph walker, over internal
  C helpers (visit/write/read/re-wire its edges) and a pure-C id table. Zero-cost — emitted **only** for
  `@generate` types, and only the half a type needs. A node carries no extra public surface: no wrapper
  type, no adapter members, no runtime type registry.

**Two modes, gated by whether `T` reaches a `Shared`/`Weak` field** — a precomputed per-type flag (the
tighter sibling of the `destructible` transitive-ownership walk): true iff `T` transitively reaches a
`Shared`/`Weak` field, recursing through by-value fields, **a generic instance's type arguments** —
collection elements and `Owned`/`Optional` payloads alike — and enum variant payloads
(strings/scalars/enums add nothing). You get back exactly what you name:

| You name | reaches `Shared`/`Weak` | Result |
|---|---|---|
| `int32` / `MyEnum` / `MyValueType` | — / false | by value (stack) |
| tree `resource` (`User { string name }`, `DynamicArray<int32>`, `Tree { Optional<Owned<Tree>> left }`) | false | by value (stack) |
| graph type (`Node` reaches a pointer) | true | heap graph — written from that root, read back as `Shared<Node>` |
| `Shared<T>` where `T` reaches nothing | false | by value: the handle is walked through, byte-identical to a bare `T` |
| `deserializeJsonBuffer::<Shared<T>>` where `T` reaches nothing | false | **compile error** → "reaches no `Shared`/`Weak` field, so it is not a graph" <!-- xfail: graph_handle_not_a_node --> — also when another type's edge points at `T`, which makes `T` an entry in that type's graph and nothing more <!-- xfail: graph_handle_edge_pointee --> <!-- test: ser_graph_edgeless_node --> |
| a collection of edges (`DynamicArray<Shared<Node>>`), as a field or on its own | true | heap graph; the collection itself has no identity, so it is written **inline** and read back **by value** <!-- test: ser_graph_coll --> |
| a hand-written `Serializable`/`Deserializable` holding edges | true | the same — no `@generate` required <!-- test: ser_graph_handwritten --> |

- **By-value (tree):** a `value` type (owns nothing) or a `resource` reaching no `Shared`/`Weak` (strings,
  collections, nested owned data — a tree, no aliasing) serializes to a bare object/array and
  `deserializeJsonBuffer::<T>` returns it **by value**. **An `Owned<X>` field is a unique subtree, so on the
  wire it is exactly an `X`** — byte-identical to a by-value field of that type; absence is spelled
  `Optional<Owned<X>>`, like every other field. The compiler recognises the handle **by identity** and walks
  through it; the triad carries no `serialize` of its own, because a method on a handle would shadow the
  pointee's through auto-deref. One consequence worth having: a field may change between `Owned<X>` and a
  bare `X` and still read data written by the other. <!-- test: ser_owned_tree -->
  (Fixture: `tests/ser_owned_tree`; KBIN: `tests/ser_bin_owned_tree`.)
  **A value whose declared type does not fix its concrete type is written with it**, `{"type":"Circle","value":{…}}`,
  and read back as it: an object of a class others extend, however it is held (see *Inheritance*), so an
  `Owned<Shape>` reads back the `Circle` it held. The form is the class's own, so an `Owned<Shape>` and a bare `Shape`
  field still share it, the bare field's object always being a `Shape`. **A contract in an `Owned`** (`Owned<Area>`, a
  field, an element of a container, or handed to a back end) is written the same way with the class it holds, and read
  back as the class the data names, over the program's implementors of `Area`, which kama knows without a registration
  list; a name no implementor has is a `TypeMismatch`. Every implementor needs the half being asked for, so an
  implementor with no `Serializable` refuses the field, naming it. <!-- test: contract_owned_serde --> <!-- xfail: contract_owned_unserializable -->
  A box whose implementor holds a `Shared`/`Weak` is part of a graph, which walks it inline, framed the same way.
- **Graph (heap):** anything reaching a `Shared`/`Weak` is a graph — it can alias, cycle, or hold a
  `Weak` back-edge, none of which survive a by-value return — so it is **always heap**, even a single node.
  **There is no wrapper type: what you hand a backend IS the root.** `serializeJsonBuffer(v: root)` on the
  way out, `deserializeJsonBuffer::<Shared<Node>>` on the way in — the read gives back a **handle**, because
  a cycle cannot be returned by value. The wire is the id-table envelope
  `{"objects":[…,{"id":1,"type":"Node","value":{…}}],"root":1}`, every frame an ordinary token (the table an
  array, an entry a fixed `{id, type, value}` object with the type as its name, a node's fields its own
  object), which is why the positional and numbered backends carry a graph too. A live pointer field in a
  `value` type is a compile error (pointers need a graph). <!-- xfail: value_owns_resource --> <!-- test: ser_graph_shared -->
- **An edge does not have to be a field, and a body does not have to be derived.** A `@generate` type's
  edges are found by walking its fields, which is the only thing `@generate` buys: any `Serializable` that
  reaches a `Shared`/`Weak` takes part in the graph on the same terms. A **collection** of edges works
  (`DynamicArray<Shared<Node>>`, as a field or handed to a backend on its own) — its edges are its
  ELEMENTS, so they are not fields at all <!-- test: ser_graph_coll --> — and so does a **hand-written**
  `serialize`/`deserialize` that holds handles directly <!-- test: ser_graph_handwritten -->. The compiler
  emits such a body a second time carrying the graph, and an edge inside it interns its pointee and writes
  its **id**; reading back, ids are resolved by walking the type's fields and then iterating its elements.
  **A container says which members the graph routes through — it is never guessed** (see
  *`@serializedGraphEdges`* below). **Identity is the thing that decides the `root` slot:** a node
  can be pointed at, so the root carries its **id** and reads back as `Shared<T>`; a collection or a
  hand-written holder cannot be pointed at, so the root carries its **value** inline and reads back **by
  value** — there is no cycle through it to close. A hand-written type can be a graph **node** too, not
  only a holder of edges: a cycle through one round-trips, with the `Weak` back-edge that keeps an
  ownership cycle leak-free. <!-- test: ser_graph_handwritten_node --> What a pointee must have is a serde
  half at all — derived or hand-written; one with neither would be silently dropped from the wire, and is a
  compile error at the edge field. <!-- xfail: poly_edge_nongenerate -->
- **`@serializedGraphEdges` — a container MARKS the members the graph routes through.** Serde walks what
  you mark, never what it guesses, which is the rule `@field` already applies to a `@generate`d product's
  fields. The attribute goes on a **method**, and the **signature it sits on says which of two roles it
  plays**:
  - **an accessor** — nullary, returning an `IteratorMut<T>`: *these are the elements carrying my edges;
    rewire them through here* on the read pass. A KEYED container cannot answer this structurally — `Map`'s
    `Iterable` yields KEYS while its edges live in VALUES — which is why it is marked rather than looked up
    by name, and marking is also what FREES the name: a container may call its accessor anything and
    implement as many other iterators as it likes. <!-- test: ser_graph_map --> <!-- xfail: graph_coll_unmarked -->
  - **a delegate** — a method taking a `ref Serializer`/`Deserializer`: *the element write is handed to me*.
    A container that writes its elements in its own body (`Map`, `SlotMap`) needs no delegate; one whose
    write recurses through a helper does. `SortedMap` is a B-tree, so its entries are spread over a tree of
    nodes and the element write lives in `BTreeNode`. <!-- test: ser_graph_sortedmap --> <!-- xfail: graph_delegate_unmarked -->

  **The rule that bounds both: the graph's object table travels with the serializer, and nowhere else.** A
  method can carry it only if it is the contract `serialize`/`deserialize` or is a marked delegate; a call
  threads it only when it passes the caller's **own** serializer (build a fresh one and you are writing a
  different document, which gets no table); and handing your own serializer to an unmarked, eligible method
  is a **compile error** — never a silent inline write. <!-- xfail: graph_delegate_unmarked --> That last one matters because the failure it
  prevents is invisible at the site: every pointee below such a call is written inline and duplicated, and
  it surfaces far away as *"unresolved reference"* from the READER.
- **A keyed container's edges live in its VALUES only.** A key cannot be rewired in place — that would move
  it in the ordering or the hash — so `Map<Shared<K>, V>` is a **non-goal**, not a "not yet". (C++ encodes
  the same rule independently: `std::map`'s iterators yield `pair<const Key, T>`.)

**Common rules (both modes).**
- **Per-field marks are mandatory** on a `@generate`d product: each field is `@field`, `@field(name: "wire")`,
  or `@skip` — an unmarked field is a **compile error** (no silent omission). <!-- xfail: ser_unmarked_field -->
- **Field addressing — every key carries a NAME and an ID, and the backend keeps the one it is.** `name`
  defaults to the property name and `id` to the field's **declaration index**, counting `@skip`ped and
  `@deprecated` fields too (indexing among only the serialized fields would renumber every later field the
  moment a `@skip` was inserted — the exact silent wire break ids exist to prevent). An author may override
  `id` with a stable, sparse protobuf-style number. **The derive emits fields in ascending id**, which is
  what makes ids and positions one thing: a *named* backend (JSON, KBIN) writes the name, a *numbered* one
  writes the id, a *positional* one writes neither and relies on the order. So a type opts in ONCE and every
  addressing works — there is no capability query and no generic `Serializable<K>`, which could not exist
  anyway (two `field` bodies differing only in a parameter type is overloading). Within one type a duplicate
  wire name is refused, <!-- xfail: ser_dup_field_name --> and so is a duplicate id — including an explicit
  one colliding with another field's default. <!-- xfail: ser_dup_field_id_default --> `@field(id: N)` needs
  a literal number <!-- xfail: ser_field_id_not_literal --> and cannot cover several declarators at once. <!-- xfail: ser_field_id_multi_declarator -->
- **`@deprecated`** on a field: **read when present, never written.** Its name and id stay RESERVED — it
  still takes part in duplicate detection, which is the whole of that guarantee — so a stream written by an
  older version still decodes while new writes drop the field. It REFINES `@field` rather than replacing it,
  so a field marked only `@deprecated` is still unmarked <!-- xfail: ser_deprecated_alone --> and combining
  it with `@skip` is refused, since `@skip` is absent from every backend while `@deprecated` is still read. <!-- xfail: ser_deprecated_and_skip -->
  (Fixture: `tests/ser_field_id`.) <!-- test: ser_field_id -->
- **A field the data leaves out is a `MissingField` error naming it** unless the data may leave it out. An `Optional` <!-- test: ser_missing_field -->
  absent is `None`; a `@deprecated` field and a `@field(default)` field absent keep their DECLARED value.
  `@field(default)` is schema evolution's ADD, the counterpart of `@deprecated`: a field added to a type
  whose data is already stored is marked so that older records still read (`tests/ser_num_evolve`). It needs <!-- test: ser_num_evolve -->
  a declared value to keep: an initializer, or a type whose default is its value. So does a `@deprecated` field, <!-- xfail: ser_field_default_no_value -->
  and a `@skip` field, which is never on the wire and keeps its declared value on every read. A field of the three <!-- xfail: ser_deprecated_no_value, ser_skip_no_value -->
  with no value to keep is refused, in each instance of a generic type, where its `T` is known: `Box<int32>`'s <!-- xfail: ser_skip_no_value_generic -->
  `@skip T` keeps zero, and `Box<Handle>`'s has nothing to keep. A key that arrives twice keeps its last value,
  unless the read is strict (below). A record that needs different handling for old data implements
  `Deserializable` by hand.
- **A key no field claims is skipped — unless the READ is strict.** Skipping is what lets an older reader load a <!-- test: de_strict -->
  newer writer's data. A hand-written file wants the opposite, so a reader made with `strict: true` refuses the
  first such key with a `DeError` of kind `UnknownField` naming it: ``unknown field `server.prot` ``. The read
  decides, not the type — one type is read leniently from a peer and strictly from a config file — and **every keyed
  read says which it is**: `JsonDeserializer.make(src:, strict:)` and every `deserialize…`/`merge…` entry point of a
  keyed back end take a required `strict:`, so no read is lenient without the program saying so (KR-364):
  ```kama
  import { std::memory::Owned, std::serialization::text::json::JsonDeserializer };
  @generate(Deserializable)
  type value Limits { @field(default) public int32 voices = 8; }
  fn Result<Limits, Owned<Error>> load(string text) {
      JsonDeserializer r = JsonDeserializer.make(src: give text, strict: true);   // `strict: false` would skip the key
      return Limits.deserialize(r: r);   // {"voicez":12} -> unknown field `voicez`; `x.mergeFrom(r: r)` merges strictly
  }
  ```
  `KbinNamedDeserializer` and `KbinNumberedDeserializer` take the same `strict:` (a numbered key is named by its
  id); a positional stream has no keys to be unknown, so its reader and entry points take none. A `@skip` field's key is unknown, since it is not part of the
  wire form; a `@deprecated` field's key and a renamed field's wire name are known; a map's keys are data, never
  unknown. A record nested in the one being read, an element and an enum payload are read through the same reader,
  so they are strict too — `backups[1].hots`, `shape.Rect.hh`. **A strict read also refuses a key the object <!-- test: de_strict_duplicate -->
  already gave**, a `DeError` of kind `DuplicateKey`: ``duplicate key `title` ``, where a lenient read keeps the last
  value and a hand-written file would lose the first with no word. That holds for a record's field, a map's key in
  either form (compared as keys, so `"1"` and `"01"` are one `int32` key: ``duplicate key `ids.01` ``, a pair array's
  ``duplicate key `caps[1]` ``), a `JsonValue`'s member, a strict merge, and both KBIN readers. A set's repeated
  element loses nothing, so it is not refused. A back end written outside the stdlib implements
  `Deserializer.unknownField()` — skip the value, or fail `UnknownField` — and `Deserializer.duplicateKey()` — do
  nothing, or fail `DuplicateKey`.
- **A read's error says where.** A failed read returns a `DeError`: its `kind()`, a `DeErrorKind`, is what a <!-- test: de_error_paths -->
  caller branches on, and its `field()` is the path from the value read to the part that failed, in the names
  the data uses: `server.port`, `backups[1].port`, `limits.cpu` for a map entry by its key (`limits[1].value` in a
  map's pair array), `Circle.radius` for an
  enum payload, a renamed field by its wire name. `message()` says both — "missing field `server.port`",
  "type mismatch at `backups[1].port`" — and `field()` is `None` for a failure of the value as a whole. The path
  is the schema's, not the wire's, so a positional backend, which carries no names, reports the path a named one
  does. A derived reader builds it at no cost until a read fails; a hand-written reader over a collection adds
  its element with `DeError::inElement(error:, index:)` (a field with `DeError::inField(error:, name:)`) and
  raises its own with `DeError.make(kind:)` or `DeError.at(kind:, field:)`. A value of another type where the
  schema wants one — `"port": "x"` — is a `TypeMismatch`, input that ends early is `UnexpectedEnd`, and the
  first failure is the one reported. A failed read constructs nothing, so the type's destructor never runs for
  it: what the reader read in full is dropped field by field, and a collection drops the elements it holds.
  A failed **graph** read hands out no node but has built some, and drops them by the rule of *Fallible <!-- test: ser_graph_failed_read, onpanic_graph_failed_read, onpanic_graph_failed_read_frames -->
  construction*, an edge counted as a field: a node is complete when every field holds a value and every edge holds
  a complete node. Only a complete node is dropped through its destructor, body and all; any other drops what it
  holds, field by field, so no node's destructor reads a field that never arrived, an edge left unresolved, or a node
  that reaches one. A node counts the edges among its collections' elements as its own, since its destructor may <!-- test: ser_graph_failed_read_parts -->
  read them; a collection's elements are not its fields, so a collection is dropped through its destructor, the one
  drop that frees what it keeps behind a raw pointer, and that destructor drops its elements as the read left them. A
  declared value that holds a node holds a live, complete one. An expired `Weak` is written as id 0 and read back
  holding no block, and upgrades to nothing.
- **Enums** serialize externally-tagged: `{"tag":"V"}` (no payload) / `{"tag":"V","value":{fields…}}` (payload);
  deserialize reads the tag, dispatches, constructs; an unknown tag → `DeError` of kind `UnknownCase`, whose message <!-- test: de_unknown_case -->
  names the value and the cases: "`Updte` is not a `Phase` (at `phase`): expected `Input`, `Update` or `Output`". The **variant selector** has
  its own contract member (`variant(name, index)` / `variant() -> FieldKey`) rather than riding `writeString`:
  a discriminant is one of `n` known alternatives, not a string, so a positional or numbered backend spends
  one byte on it where a name costs the whole string. A named backend writes the name, unchanged.
  A payload's fields are matched **by key**, as a record's are — by name, by id (a payload field's id is its <!-- test: ser_enum_payload_by_name -->
  place, since a payload field takes no attributes), or by rank — so `{"h":2,"w":3}` reads into `Rect(w, h)`
  correctly; a repeated key keeps its last value (a strict read refuses it), an unknown one is skipped, and a missing one is a
  `MissingField` naming `Rect.h` (an `Optional` one is `None`).
- **A map keyed by text is an object.** On a back end that writes keyed maps — JSON — a `Map` or `SortedMap` whose <!-- test: ser_map_object -->
  keys each write one `string` or one integer is written as an object keyed by that text, as every other JSON
  producer writes one: `"limits":{"cpu":2,"mem":512}`, `"ports":{"80":"http"}`. Its keys are in order — integers
  numerically, strings bytewise — so a `Map` and a `SortedMap` holding the same entries write the same bytes, and
  insertion order changes nothing. Any other key (a struct, an enum) has no object form, so that map is an array of
  `{"key":…,"value":…}` pairs; KBIN writes every map as pairs. Which keys are text is the keys' own answer — a map
  cannot ask what `K` is, so it asks each key what it writes, as Rust's `serde_json` does — so an EMPTY map, with no
  key to ask, is `{}` on JSON whatever its key type. That is the answer, not a gap: deciding by the key TYPE was
  weighed and declined, since it needs a branch on a type inside a generic body (the second body per type that
  *Specialization is a non-goal* rules out) or a shape descriptor on `Serializable`; Python's `json` writes `{}` for
  every empty map too. Reading takes either form for any map, so data written before the
  object form still loads; an integer key is parsed from its text, and one that is not an integer of that width is a
  `TypeMismatch` at that key (``type mismatch at `ports.80x` ``).

**Graph specifics.** `Shared`/`Weak` fields serialize as `u64` ids into the table (an absent `Optional` edge
is `null`; an expired `Weak` is `0`), 1-based in discovery order, the root's id 1. `Shared`/`Weak` dedup by
pointee identity; a `Weak` is interned only while a strong handle exists. **A `Shared` edge names an earlier entry**: <!-- test: ser_graph_strong_order -->
the table lists each node after every node its `Shared` edges reach, and the `root` follows the table, so a read
resolves a `Shared` as it reads it, to a node it has read whole. A hand-written `deserialize`, and whatever it hands
the edge to, holds a live node. A `Weak` may name any entry and is wired once the table is read; until the read
returns, `tryUpgrade` on one answers `None`, as a `Weak` does in Rust's `Rc::new_cyclic`. Cycles ride `Weak`
back-edges: a cycle of `Shared` edges is refused at write with `SerError::StrongCycle`, since no read could rebuild <!-- test: ser_graph_strong_order -->
it and reference counting already leaks it. So no read builds a strong cycle, and a read that fails frees every
node it built. A graph written by `0.9.1277` or earlier, with the root before the table, no longer reads. A `Shared`
naming a later entry, its own, one whose read failed or none at all → `DeErrorKind::UnresolvedReference`, as does a
dangling `Weak`; a table id seen twice → `DeErrorKind::DuplicateId`. A polymorphic
edge — `Shared`/`Weak<Contract>` — reconstructs the concrete type from each entry's `type` tag and re-forms
the fat handle with that concrete's vtable; a tag naming a type that doesn't implement the contract →
`DeErrorKind::TypeMismatch`. Any other failure inside an entry is reported as a by-value read of the same data <!-- test: ser_graph_error_kept -->
reports it: the error the failing read built, whole — an enum's unknown case naming the value read and the cases, a
hand-written `deserialize`'s own — under the path of the fields that hold it within the entry (``missing field
`inner.y` ``). A node's nested parts are walked inline: a by-value field whose type itself reaches
a `Shared`, or an `Owned` pointee that does, contributes its edges to the OWNER's entry — one table, one id
per pointee. <!-- test: ser_graph_nested_reach --> An **enum** takes part on the same terms as a type: a
`Shared`/`Weak` in a variant's payload is an edge (written as an id inside the ordinary `{"tag":…,"value":{…}}`
frame), and a `@generate` enum may be a node — an edge's pointee, or the root — built on the heap with
`new Geo::Circle(r: 4)`. <!-- test: ser_graph_enum --> <!-- test: ser_bin_graph_enum --> Every nominal implementor of a contract used as a graph
edge, and every pointee of a concrete one, **must** be `@generate(Serializable, Deserializable)` — this is
**compile-enforced**: a non-`@generate` implementor (which would have no adapters and be silently dropped
from the wire) is a compile error at the edge field. <!-- xfail: poly_edge_nongenerate -->
`DeErrorKind` = `{Malformed, UnexpectedEnd, TypeMismatch, MissingField, UnresolvedReference, DuplicateId, UnknownField,
TooDeep, TooMany, UnknownCase, DuplicateKey}`, the kind a `DeError` carries beside its path (`TooMany`: a bounded list given more than it holds). **Every reader stops at 128 nested objects and arrays** with <!-- test: serde_depth_limit -->
`TooDeep`: untrusted input must not decide how deep a read recurses, through a typed schema that holds itself or
the skip of an unknown field, and 128 fits the smallest stack kama runs on. A JSON number is read by RFC 8259's <!-- test: json_number_grammar -->
grammar, and an integer field takes only an integer that fits it — `1.5`, `1e3` and a value past the range are
`TypeMismatch`, never a truncation, a wrap or a trap. Its commas are RFC 8259's too: one between each two members or <!-- test: json_comma_rules -->
elements and nowhere else, so `{"a": 1 "b": 2}`, `[,1]` and `[1,]` are `Malformed`, strict or lenient.
The write is two passes (discover every pointee and the order of the table, so its length is exact before the first
entry — a positional array carries its length up front; then write), the read two passes with no rewind (allocate
each shell, resolve its `Shared` edges and stash its `Weak` ids; then wire those). An entry's `type` is the node
type's NAME on every back end, positional and numbered too, so a program that gains, loses or reorders graph types <!-- test: ser_graph_type_name -->
reads what an earlier one wrote while each type keeps its name. A number would cost fewer bytes, but the only one a
type has is its place in the program's set of node types, which every new graph type moves.

The `Owned`/`Shared`/`Weak` triad is **prelude / built-in** (always in scope, no `import`) — RAII-over-GC is the
core model; see [TYPE_MODEL.md](TYPE_MODEL.md).

```kama
import { std::serialization::text::json::serializeJsonBuffer, std::serialization::text::json::deserializeJsonBuffer,   // wire backend (library)
         std::memory::Shared };                                                                             // a graph root comes back as a handle

// by-value (tree): a resource reaching no Shared/Weak round-trips on the stack — an Owned child included
@generate(Serializable, Deserializable)
type resource User { @field(name: "user_name") string name; @field int32 age;
    public ctor make(string name, int32 age) { this.name = give name; this.age = age; } }

// graph (heap): reaches a Shared -> what you pass IS the root; cycles rebuilt through the Weak back-edge
@generate(Serializable, Deserializable)
type resource Node { @field int32 id; @field Optional<Shared<Node>> next; @field Optional<Weak<Node>> back;
    public ctor make(int32 id) { this.id = id; this.next = Optional::None; this.back = Optional::None; } }

fn uint8 main() {
    Result<string, Owned<Error>> r = serializeJsonBuffer(v: User.make(name: "ada", age: 36));   // Ok: {"user_name":"ada","age":36}
    string j = match (give r) { case Ok(value: x): give x; case Err(error: e): ""; };
    Result<User, Owned<Error>> u = deserializeJsonBuffer::<User>(src: give j, strict: false);                   // by value

    Shared<Node> a = new Node.make(id: 1);
    Result<string, Owned<Error>> w = serializeJsonBuffer(v: a);   // Ok: {"objects":[{"id":1,"type":"Node","value":{…}}],"root":1}
    string wire = match (give w) { case Ok(value: x): give x; case Err(error: e): ""; };
    Result<Shared<Node>, Owned<Error>> g = deserializeJsonBuffer::<Shared<Node>>(src: give wire, strict: false);   // read back as a handle
    // the whole graph is read before anything is usable; a dangling id is DeErrorKind::UnresolvedReference
    return 0;
}
```

## Building & debugging ✅

```sh
kama build app.kama                          # this host, debug (-g, breakpoints in .kama via #line)
kama build app.kama --release                # optimized, stripped, NDEBUG
kama build app.kama --target wasm            # browser: .html + .js + .wasm
kama build app.kama --target EMBEDDED        # bare-metal: a -ffreestanding -nostdlib object (.o)
kama build app.kama --target aarch64-linux-gnu --cc "zig cc"   # cross-compile to any triple
kama build lib.kama --select OUTPUT=STATIC   # a static library (libapp.a)
```

Toolchain setup per platform lives in **[targets.md](targets.md)**.

**`--target`** takes a built-in name (`HOST`, `MACOS`, `WINDOWS`, `LINUX`, `WASM`, `EMBEDDED`), a target
your `kama.json` declares, or a bare `<arch>-<os>-<abi>` triple. Every compile and link flag follows the
selected target rather than the machine you are building on, so cross-compiling is a matter of having a
C compiler that can reach the target: `zig cc` does out of the box (it ships musl/mingw-w64/wasi-libc),
or declare a `cc` for the target in `kama.json`. Without one, `kama transpile --target …` always works —
emit the C and build it with someone else's toolchain.

**A bare-metal target** (any triple with `os=none`, of which `EMBEDDED` is the shortcut for this host's
arch) compiles to a `-ffreestanding -nostdlib` **object** rather than a linked executable, or with `--select OUTPUT=STATIC`
an archive, which a program importing std needs, since it is several units. Name the board's triple directly
(`--target thumbv7em-none-eabi`, with a `cc` that can reach it): kama lays a type out for the target it is told and asserts
each layout in the C, so `EMBEDDED` handed a Cortex-M compiler stops there. The synthesized entry becomes `int main(void) {
kama_main(); for(;;){} }` — no `argc/argv` (there is none), and `main` never returns (a startup/crt0 calls it and it spins).
Link with the chip's startup object and linker script as a separate step; [mcu.md](mcu.md) has one for QEMU. A module
`static hardware UnsafePtr<T>` lowers to a `volatile T*` MMIO register, and module `static`s become plain zero-cost
`static`s (one core = one isolate).

**std on bare metal.** A bare-metal build reads no C library header, only the compiler's own (`stdint.h`, `stddef.h`):
it builds with clang or zig and no sysroot, and links with no C library at all. kama declares the few C functions it calls
and defines `memcpy`, `memmove`, `memset` and `memcmp` once, weak, so a board's own win where it links them as objects;
`std::math` is musl's, compiled in, with the exact functions (`sqrt`, `floor`, …) the compiler's builtins, one instruction
where the FPU has it. Float parsing still calls the C library's `strtod` there (kama's own is KR-348). What needs an
operating system is refused by name at the import: `std::fs`, `std::process`, `std::app`, `std::asset` and `std::net::web` throughout, and <!-- xfail: bare_metal_channel, bare_metal_isolate -->
`std::io`'s standard streams and `lastError`, `std::net`'s sockets and resolver, tar extraction, `Channel`, `Fiber` and
`Isolate` — "`TcpStream` needs an operating system, and a bare-metal build has none". The rest builds: `Atomic` (whose
`wait` polls, since an interrupt handler is the only other party), `Locked` with no lock, collections, `fmt`, `math`, `time`'s
values, the digests, encodings, compression, serialization, `IoError`, `IpAddr`. `tools/check-embedded.sh` builds every
std module that way. A form that starts a thread is refused there, as `spawn fiber` is: `spawn` and `parallel_spawn` because <!-- xfail: bare_metal_spawn, bare_metal_parallel_spawn -->
one core is one isolate, and `cpuCount()` is 1. A `parallel_for` runs its chunks on the core, in order, as a job pool of one
thread does (`tools/check-mcu.sh` runs one on an emulated Cortex-M3); one that states `stack:` is refused, as is `spawn job(stack: …)`, <!-- xfail: bare_metal_parallel_for_stack, bare_metal_spawn_job_stack -->
since a stack of its own needs a stack switch or a thread, and bare metal has neither yet (KR-233).

**A board's hooks.** What an operating system would supply, a board declares in kama, in the shape of `@globalAllocator`:
one type each, whose instance is a C global that starts as zero bytes. `@monotonicClock` on a `type resource` implementing
`std::time::MonotonicClock` is what `monotonicNow`, `sleep`, `Instant.elapsed` and `Atomic.waitUntil` read; `@wallClock` on
one implementing `WallClock` is what `unixNow` reads; `@bootClock` on one implementing `MonotonicClock` is what `bootNow`
reads, and a board that never suspends puts it on the same resource as its `@monotonicClock`, which says so. One resource
that is several clocks is one instance. Their fields are `Atomic`, deeply `immutable` or `UnsafePtr`, since `main` <!-- xfail: board_clock_plain_field, board_clock_no_contract, board_clock_two -->
and an interrupt handler share them, and `global::<T>()` reaches the instance from either:

```kama fragment
import { std::time::MonotonicClock, std::concurrent::Atomic };
@monotonicClock
type resource SysTickClock implements MonotonicClock {
    Atomic<uint64> ticks;                                       // one a millisecond, from SysTick
    public fn uint64 nanos() { return this.ticks.load() * 1000000ui64; }
    public fn void tick() { _ = this.ticks.fetchAdd(delta: 1ui64); }
}
@linkName("SysTick_Handler") @interrupt expose fn void onSysTick() { global::<SysTickClock>().tick(); }
```

A bare-metal program that reaches a clock with none declared is refused at compile time, at its own call, with the chain <!-- xfail: bare_metal_clock_unsupplied, bare_metal_boot_clock_unsupplied -->
(`` `main` -> `settle` -> `std::time::sleep` ``), and so is one that reaches entropy, which a board cannot supply yet <!-- xfail: bare_metal_entropy -->
(KR-347; `Rng.fromSeed` takes a seed it has). `@panicHandler` marks the plain `fn void` a panic runs on bare metal, where there
is no stderr and no process to end; without one the core traps. A hosted target refuses all three: its operating system <!-- xfail: board_clock_hosted, panic_handler_hosted -->
owns the clock and the panic. And no program defines a symbol in kama's runtime: `@linkName("kama_…")` on an `expose fn` is <!-- xfail: linkname_runtime_symbol -->
refused. `tools/check-mcu.sh` boots a board declared this way on an emulated Cortex-M3, with newlib and with no C library.

Debug builds are breakpoint-debuggable in an IDE (locals + call stack map back to `.kama`), and emit **one
`.c` per source file** (faithful stepping, readable generated code), each compiled to its own object, which the
build cache keeps and reuses while its input is unchanged: a rebuild after an edit recompiles the files whose C
changed ([targets.md](targets.md#kama-cache--rebuilds-skip-what-did-not-change)). A **`--release`** build, native or
wasm, instead folds every module into **one unity translation unit** so the C compiler can inline across module
boundaries — a `std::math` operator or a collection accessor inlines into the caller's hot loop and then
auto-vectorizes, which is what lands numeric code at C parity. The fold leaves the cache nothing to keep, so a release
build compiles the whole program each time. The
numeric-safety checks (division by zero, `TYPE_MIN / -1`, a bad shift, an out-of-range float cast, a
narrowing cast, signed overflow in debug) are the compiler's own, in the emitted C — **no `-fsanitize` flag
in either tier**; signed overflow wraps (`-fwrapv`, passed in both tiers) in release.

**One UBSan sub-check is permanently exempt: `function`.** A kama program built under
`-fsanitize=undefined` should add `-fno-sanitize=function`, as the test suite does. This is a **deliberate,
permanent exemption**, not a workaround for an unfixed defect. Contract, vtable and `fnptr` dispatch store
every slot as `Ret (*)(void* self, …)` and call the concrete `Ret C__m(C* self, …)` through it. That
type-erased `self` is ABI-identical — it is how essentially all C object dispatch works, GObject and COM
included — but the `function` sub-check enforces exact function-pointer *type identity*, so it would flag
every contract call in a correct program. Every other UBSan check (integer overflow, null, bounds,
alignment, …) and all of ASan stay on. The exemption costs no real coverage: the emitter generates both
sides of a slot from one declaration, so a genuine signature mismatch fails to compile rather than
reaching a sanitizer. Making the pointer types exact would mean emitting a cast-and-call thunk per slot,
which buys nothing and adds an indirection to every dynamic call — expressly the wrong trade for the
embedded and hot-path targets.

## Reserved keywords not yet implemented 🚧

One keyword has **reserved surface not yet implemented** — using it is a **hard error** (never a silent no-op): <!-- xfail: expose_generic, expose_bad_abi, expose_on_method -->

- **`expose`** 🚧 — the minimal free-function C-ABI symbol ships today; its **full** 2.0 surface (richer WASM
  module exports, the scripting-host interface) remains reserved, distinct from in-language `public`/`private`
  (member access) and `export` (the module public-surface manifest — `export { … };`, which ships today).

`volatile` is **not** a kama keyword: C's `volatile` is spelled `hardware` (emits C `volatile` for MMIO
registers and single-core ISR↔loop flags — see *Module-level statics* and ROADMAP_DETAIL §5). It is,
however, **reserved** — see below.

## kama's keywords

**The complete list — 90 words, nine of them contextual — and the reason it is printed here**: every one that is not published is found by
walking into it. One port found three that way — `base`, `type`, `slot` — each costing
a build cycle to a parse error that names the token (`unexpected SLOT`) without saying that the word is
reserved. `tools/check-keyword-list.sh` holds this list identical to the lexer's table, so it cannot
drift.

```
abstract addr alignof as asm assert base bitcast bool borrow break case cast cchar char clong
comptime const continue copy copyElements ctor culong debugAssert default do drop else enum export expose
extends extern false file final float32 float64 fn fnptr for foreach friend give hardware if immutable
implements import in int16 int32 int64 int8 isize match new null operator out override panic
parallel_for parallel_spawn private protected public ref return scope sizeof slot spawn static
string this true truncate try type uint16 uint32 uint64 uint8 unsafe usize virtual void when while
```

**Nine of them are CONTEXTUAL** — `copy`, `give`, `truncate`, `spawn`, `out`, `when`, `type`, `slot` and `file` may <!-- test: contextual_names, contextual_when_out -->
name any binding — a local, a parameter, a field, a member, an argument label, a `match` label or binding, a
`foreach` binding, a name in an interpolation hole — and no type, free function or enum member. <!-- xfail: contextual_word_type_name -->
Each is a keyword only at its anchor in the table below: `type`, `slot` and `file` where a declaration can begin,
`give`/`copy` directly before a name (the hand-off, `give s`), `out` directly before a name (the modifier, `out T x`
and `q: out x`), `when` before `[` (a gate, `when [T: Bound]`), `truncate` before `<T>(` (the conversion), `spawn`
before a name or `(stack:` (a spawn), and none of the five the lexer decides directly after a `.`, where the word <!-- test: contextual_borrow_member -->
names a member whatever follows it (`borrow r.copy as v`). Anywhere else the word is a name — `give + 1`,
`copy(x: 1)` through a `fnptr`, `truncate < n`, `pool.spawn(n: 2)`, `when[0]`, `out + 1` — so `give(s)` is a call of
something named `give`, and `out(x)` of something named `out`, and their diagnostics say so. <!-- xfail: give_positional_call, out_paren_call, out_call_undeclared -->
`out` and `when` became contextual in `0.9.1015`: every argument is named, so a parameter's name is a call's surface,
and a library mirroring another API keeps its names — Web Audio's `start(when:)`, libsodium's `out`. `spawn` became contextual in `0.9.980`: engines
name creating an entity `spawn` (Bevy's `commands.spawn`, Unreal's `SpawnActor`), so it is the first name a game's
author reaches for, and only a call whose first label is `stack:` cannot be a name's. Until `0.9.470` the
parser took `copy`, `give` and `truncate` only as a method's name, and none of the six as a pattern, `foreach` or
hole binding. Each was made contextual for the same reason: the word is one a program genuinely
wants as a name, and admitting it cost **no bison conflicts** at any name position. `type` is what lets an
FFI binding emit a C field literally called `type` without inventing a name
(`tests/extern_field_type_keyword.d/`); `slot` is the natural name for an index into a table
(`tests/contextual_slot.kama`); `file` leads the file gate below and is otherwise an ordinary name
(`tests/contextual_file.kama`) — `File file = …` is the spelling a user reaches for first, and measured,
the word is not an identifier anywhere in kama's own sources, so this arm exists purely for their code. The
kind words `value` / `resource` / `view` / `contract` / `intrinsic`, and `adapter`, are not keywords at all —
they lex as identifiers. **`fiber`** is a keyword only directly after `spawn` (`spawn fiber work(…)`, KR-3), and a <!-- test: contextual_fiber_name, fiber_entry_named_fiber -->
name of any kind anywhere else — a fiber's entry included — except an isolate's entry: `spawn fiber(` always starts <!-- xfail: spawn_named_fiber -->
a fiber, so `spawn fiber` is a grep that finds fibers and only fibers. **`job`** is the same word beside it: a keyword only <!-- test: contextual_job_name, job_entry_named_job -->
directly after `spawn`, a name anywhere else, and never an isolate's entry. <!-- xfail: spawn_named_job -->

**Which words are reserved — the greppability rule** (maintainer, 2026-09-22). A word is reserved everywhere
unless every KEYWORD use of it has a fixed neighbouring token that a one-line grep anchors on, so the keyword
use can always be found without also finding the word used as a name. How common the word is as a name is
not a reason by itself. The contextual words pass (`spawn`'s anchor, a name or `(stack:` after it, is above):

| word | keyword use | grep anchor |
|---|---|---|
| `type` | `type resource Foo {` | `type` + a kind word |
| `file` | `file @compileFor(X);` (line 1) | `file @` |
| `truncate` | `truncate<int8>(x)` | `truncate<T>(` — `<`, a name, `>`; a binding so named reads `truncate < n` |
| `when` | `fn … when [T: Bound]`, `implements C when [T: Bound]` | `when [` + a name + `:` — an index `when[i]` never holds a `:` |
| `give` / `copy` / `out` / `slot` | `give x`, `copy x`, `out T x` and `q: out x`, `slot T x;` | the word + a name other than `in` — a binding so named is followed by an operator or punctuation, never a name, except `in` in a `foreach` header. For `give`/`copy`/`out` this anchor IS the lexer's rule, so the grep and the compiler cannot disagree |

A name stands directly before another word in two places only, which is what keeps the last row's anchor sound: a
`foreach` binding before `in`, the exception, and a member before `as` in `borrow r.copy as v`, which the rule after a
`.` answers. Syntax that adds a third (a `case … when` guard, as C# has) must answer it too.

By the same rule `in` stays reserved (ruled 2026-11-20): its keyword use, `foreach (T x in xs)`, has a name before it <!-- xfail: in_as_name -->
and an expression after it, and no fixed token beside it. Every language that loops with `in` reserves it too, and
as a name `give in` would read as a binding named `give`. The call-site intrinsics stay reserved by the same rule. `this` and the primitive type names are keywords like any other: they cannot be redeclared. The
language's type and contract names (`Optional`, `Result`, `Owned`, `Formattable`, …) are not keywords — they
lex as identifiers — but they are reserved NAMES in every scope (§ *Shadowing*).

## C's reserved words are reserved in kama

**Every C11 and C23 keyword is a reserved word in kama and cannot be used as a name** — not for a type, a <!-- xfail: int_retired, double_retired -->
function, a field, a parameter, a local, an enum case, a variant payload, a generic parameter, a `foreach`
or `match` binding, or an `expose`d/`extern` symbol. Writing one is a **lexical error** that names the
spelling.

kama compiles to C, so a name that is a C keyword emits C that does not compile: `int32 switch;` becomes <!-- xfail: int_retired, double_retired -->
`int32_t switch;`. Since every name kama owns now reaches C prefixed (§ *C names*), a renamed `switch`
would in fact be safe — `k_switch` collides with nothing, not even a user's own `k_switch`, which
becomes `k_k_switch`. The reservation is kept anyway, and deliberately: **reserving a spelling now and
relaxing it later is source-compatible, while the reverse is not**, one lexer rule covers every position
a name can appear in, and nobody needs a local called `switch`. It is the declared-C surface —
`extern fn` names, `extern`/`expose` fields and values — that still *requires* the reservation, because
those names are not prefixed and a C keyword there would reach the C compiler verbatim.

Twenty-one of the 59 are already kama keywords, so they were never spellable. The **38** that would
otherwise lex as identifiers are:

```
alignas auto constexpr double float goto inline int long nullptr register restrict short signed
static_assert struct switch thread_local typedef typeof typeof_unqual union unsigned volatile
_Alignas _Alignof _Atomic _BitInt _Bool _Complex _Decimal128 _Decimal32 _Decimal64 _Generic
_Imaginary _Noreturn _Static_assert _Thread_local
```

Four of these are spellings a C, Go or Java reader reaches for, and their diagnostics name the replacement
rather than merely reporting that the word is reserved: `int` → `int32`/`isize`, `double` and `float` →
`float64`/`float32`. **`uint` is not a C keyword and so is not reserved** — it is rejected in type position <!-- xfail: uint_retired -->
only, with the same guidance (`uint32`/`usize`). Both halves are guarded by `tools/check-c-keywords.sh`,
which also holds the reserved table equal to the two C standards' sets.

## Known limitations (tracked → [ROADMAP_DETAIL.md](ROADMAP_DETAIL.md) §1)

Everything below **hard-errors** (never miscompiles) and has a clean workaround. Two kinds:

**By-design rules** — an rvalue can't be borrowed/reseated soundly, so these stay errors, not "unbuilt":
- **An inline `new` (or owned value) borrowed by a `ref`/`out` or contract parameter** — an inline `new` is
  consumed **by value** (the callee/caller becomes the owner). To borrow it (`ref`/`out`) or reseat a
  contract handle, bind it to a local first — an rvalue has no stable lvalue to write back to. (An inline
  *stack* ctor into a **by-value** contract param does work — `f(a: Square.make(n: 3))` — since the callee only
  borrows the caller-owned temp.)

**Open (deferred inference)** — a rare residual; bind the subject to a typed local:
- **A value-producing `match`/ternary as a `match` SUBJECT** — a bare variant constructor subject
  (`match (Optional::Some(x)) { … }`) works: the instance (`Optional<T>`) is inferred from the payload
  during the discovery pass (a function-level pre-scan supplies the param/local types) and reused at emit.
  A **call** subject works too, for every call shape and for a plain (payload-less) enum as well as a
  tagged union — `match (classify(x: 1))`, `match (g.grade(score: 70))`, `match (Grader::always())`
  (`tests/match_call_plain_enum.kama`). A *variant-producing ternary* as a subject works as well. The
  still-deferred form is a *nested* value-producing `match` directly as a subject; bind it to a typed local
  (`Optional<int32> o = …; match (o) …`).

(Target-typed inline construction works in initializers, `return`, `operator[]` place-stores,
value-producing `match` arms, class-typed lvalue stores, call arguments, variant payloads, and string-rvalue
indexing. Inline `new` heap-boxes into an owning pointer — `Owned`/`Shared`, concrete OR contract element —
in every by-value position. An owned rvalue receiver is RAII-dropped through method chains
(`b.make().use()`) and for `.chars()`/`.split()` over an owned rvalue.)

## Reserved/runtime

Generated C names are prefixed and module-qualified — `kF_<file>__Type__member` for a file-private
declaration (§ *C names* has the whole scheme, and `kama demangle` reverses it) — and the compiler's own emitted names — the members it
synthesizes (`kama_vptr`, `kama_base`, `kama_tag`, `kama_u`), its vtable slots (`kama_dtor`, `kama_size`,
`kama_align`, `kama_type`) and its temporaries (`kama_ret_0`, `kama_strtmp0`) — live in the `kama_` register
(§ *C names*). The runtime ([../include/kama_runtime.h](../include/kama_runtime.h)) provides `kama_string`
and a `kama_trace`/`kama_trace_get` hook used by tests.

A kama name is never in danger of colliding with any of these, because a name the user owns reaches C as
`k_<name>` — so `__`-prefixed spellings and the emitter's own identifiers are not reserved *against* you.
A local called `__ret_0` is legal kama and compiles: it emits as `k___ret_0`.
