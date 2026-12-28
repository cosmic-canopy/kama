/**
 * tree-sitter grammar for the kama programming language.
 *
 * SOURCE OF TRUTH IS `../kama.l` AND `../kama.y`, NOT THIS FILE. This is the third grammar for kama
 * (after the compiler's own Flex/Bison front end and the TextMate grammar in
 * ../editor/vscode/syntaxes/kama.tmLanguage.json), and the only reason it is allowed to exist is that
 * `../tools/check-treesitter.sh` keeps it honest:
 *
 *   - every keyword in kama.l's table must appear here,
 *   - the committed src/ must regenerate byte-identically from this file,
 *   - the corpus tests in test/corpus/ must pass, and
 *   - every .kama file the COMPILER accepts must parse here with zero ERROR nodes, while every file the
 *     compiler rejects with a parse/lexical error must produce one.
 *
 * That last oracle is the one that matters. A grammar that merely looks right colours real code wrongly.
 *
 * ── Design notes, each earned ──────────────────────────────────────────────────────────────────────
 *
 * CONTEXTUAL KIND WORDS. `value` / `resource` / `view` / `contract` are NOT keywords in kama — they are
 * ordinary identifiers that the emitter interprets positionally (kama.y `marked_type_declaration`). Writing
 * them as literal strings here would (a) promote them to keywords via `word:` and break `int32 value = 1;`,
 * and (b) hardcode a set kama.y deliberately leaves open. They get a dedicated NODE (`type_kind`) instead,
 * so a query can colour them without depending on pattern order. This is the direct fix for the TextMate
 * dead-rule defect, where the equivalent rule was present, correct, and unreachable.
 *
 * NAMED ARGUMENTS ONLY. kama has no positional arguments anywhere (kama.y `argument`). `f(1)` is a syntax
 * error; it must be `f(x: 1)`. There is deliberately no positional alternative in `argument` below.
 *
 * NO `->`. The return type precedes the name: `fn int32 add(...)`.
 *
 * `>>` INSIDE GENERICS needs no external scanner. tree-sitter builds its lexer per LR state from that
 * state's valid symbols, so in a state where only `,` and `>` can follow a type, `>>` is not a candidate
 * and maximal munch yields `>`. kama makes this easier than C++/Rust for a reason worth keeping: its
 * `_statement_expression` is restricted (kama.y:499) so `a < b;` is NOT a legal statement, which means a
 * leading `IDENT <` at statement position can only be a declaration. Mirror that restriction — it is
 * load-bearing. test/corpus/generics.txt falsifies this.
 *
 * PRECEDENCE IS FLATTENED. kama.y expresses precedence as a 13-level cascade of nonterminals
 * (multiplicative_expression -> additive_expression -> ...) with no %left/%right declarations at all.
 * Mirroring that here would wrap every expression in 13 single-child nodes and make every query and every
 * corpus expectation unreadable. `prec.left`/`prec.right` reproduce the same associativity exactly; the
 * PREC table below names the kama.y nonterminal each level replaces so a future precedence change has an
 * obvious landing site.
 */

const PREC = {
  // each entry names the kama.y nonterminal it replaces (kama.y:614-885)
  assignment: 1, // assignment                 (right-assoc)
  handoff: 1, // expression: GIVE / COPY
  ternary: 2, // conditional_expression        (right-assoc)
  or: 3, // conditional_or_expression
  and: 4, // conditional_and_expression
  bitor: 5, // inclusive_or_expression
  bitxor: 6, // exclusive_or_expression
  bitand: 7, // and_expression
  equality: 8, // equality_expression
  relational: 9, // relational_expression
  shift: 10, // shift_expression
  additive: 11, // additive_expression
  multiplicative: 12, // multiplicative_expression
  unary: 13, // unary_expression
  postfix: 14, // postfix_expression
  call: 15, // invocation_expression
  member: 16, // member_access / element_access
};

/** kama.y `integral_type` + `floating_point_type` + BOOL / CHAR / STRING. */
const PRIMITIVE_TYPES = [
  'int8', 'int16', 'int32', 'int64',
  'uint8', 'uint16', 'uint32', 'uint64',
  'isize', 'usize',
  'cchar', 'clong', 'culong',
  'float32', 'float64',
  'bool', 'char', 'string',
];

/** kama.y `modifier` — the MEMBER modifier set. Deliberately disjoint from `expose` (free functions only)
 *  and from the dedicated `const`/`hardware` slots; collapsing them loses tests/xfail/expose_on_method. */
const MODIFIERS = [
  'abstract', 'extern', 'override', 'private', 'protected',
  'public', 'final', 'static', 'default', 'virtual', 'immutable',
  'unsafe',
];

/** kama.y `overloadable_operator`. */
const OVERLOADABLE_OPERATORS = [
  '+', '-', '!', '~', '++', '--', '*', '/', '%',
  '&', '|', '^', '<<', '>>', '==', '!=', '>', '<', '>=', '<=',
];

/** Every word kama.l refuses as a name, everywhere a name is not explicitly opened to one (KR-29): its keyword table less
 *  the contextual words below, then the C spellings `c_reserved` adds (kama lowers to C, so a name that collides
 *  with C's emits C that does not compile). `word: $.identifier` alone extracts keywords CONTEXTUALLY, so a keyword
 *  lexed as a name wherever the grammar wanted one, and `Thing else = …` parsed clean in every editor on this grammar.
 *  tools/check-treesitter.sh holds this list equal to kama.l's two tables, so it is written out rather than read from
 *  ../src/kama.l, which would break the guard's regenerate-in-a-copy oracle. */
const RESERVED_KAMA = [
  'abstract', 'addr', 'alignof', 'as', 'asm', 'assert', 'base', 'bitcast', 'bool', 'borrow', 'break', 'case', 'cast',
  'cchar', 'char', 'clong', 'comptime', 'const', 'continue', 'copyElements', 'ctor', 'culong', 'debugAssert',
  'default', 'do', 'drop', 'else', 'enum', 'export', 'expose', 'extends', 'extern', 'false', 'final', 'float32',
  'float64', 'fn', 'fnptr', 'for', 'foreach', 'friend', 'hardware', 'if', 'immutable', 'implements', 'import', 'in',
  'int16', 'int32', 'int64', 'int8', 'isize', 'match', 'new', 'null', 'operator', 'override', 'panic',
  'parallel_for', 'parallel_spawn', 'private', 'protected', 'public', 'ref', 'return', 'scope', 'sizeof',
  'static', 'string', 'this', 'true', 'try', 'uint16', 'uint32', 'uint64', 'uint8', 'unsafe', 'usize', 'virtual',
  'void', 'while',
];
const RESERVED_C = [
  '_Alignas', '_Alignof', '_Atomic', '_BitInt', '_Bool', '_Complex', '_Decimal128', '_Decimal32', '_Decimal64',
  '_Generic', '_Imaginary', '_Noreturn', '_Static_assert', '_Thread_local', 'alignas', 'auto', 'constexpr', 'double',
  'float', 'goto', 'inline', 'int', 'long', 'nullptr', 'register', 'restrict', 'short', 'signed', 'static_assert',
  'struct', 'switch', 'thread_local', 'typedef', 'typeof', 'typeof_unqual', 'union', 'unsigned', 'volatile',
];
const RESERVED = [...RESERVED_KAMA, ...RESERVED_C];
/** kama.l's contextual words: each names a binding, a member or a method, and none names a declared type, function, enum
 *  member or type parameter — the `declared` set below. */
const CONTEXTUAL = ['copy', 'give', 'truncate', 'spawn', 'out', 'when', 'type', 'slot', 'file'];

const commaSep1 = (rule) => seq(rule, repeat(seq(',', rule)));
const commaSep = (rule) => optional(commaSep1(rule));

module.exports = grammar({
  name: 'kama',

  // Keyword extraction. Without this, `newType` lexes as `new` + `Type` and the keyword/identifier tie
  // becomes order-dependent rather than longest-match.
  word: ($) => $.identifier,

  // The first set is the GLOBAL one, applied wherever a rule does not name another. The others open a name position
  // the way the compiler does: after `.`, `base` and `default` are members (`this.base`, `T.default()`), and a contract's
  // `for` list takes `enum`. `declared` adds the contextual words where the compiler refuses them too.
  reserved: {
    global: (_) => RESERVED,
    member: (_) => RESERVED.filter((w) => w !== 'base' && w !== 'default'),
    kind: (_) => RESERVED.filter((w) => w !== 'enum'),
    declared: (_) => [...RESERVED, ...CONTEXTUAL],
  },

  extras: ($) => [
    /\s/,
    $.line_comment,
    $.block_comment,
    // kama.l DROPS `^[ \t]*#.*` silently (reserved for #region/#endregion). tree-sitter regexes have no
    // line anchors, but `#` appears in no other lexer rule, so an unanchored token is equivalent in
    // practice — and being a node rather than a skipped pattern lets a query colour it like a comment,
    // which is what the compiler effectively does with it.
    $.preproc_line,
  ],

  conflicts: ($) => [
    // The declaration-vs-expression fork every C-family grammar has: at statement position `Foo` may open
    // a local declaration (`Foo x = 1;`) or an expression (`Foo.bar();`), and `Foo <` may open type
    // arguments (`Map<K,V> m;`) or be a comparison. GLR explores both and the wrong branch dies at the
    // next token — kama makes that cheap because `_statement_expression` is restricted, so a comparison
    // can never actually complete a statement. See the `>>` note in the header.
    [$.type_name, $._expression],
    [$.scoped_identifier, $.type_name],
  ],

  // `give`, `copy`, `out`, `truncate` and `spawn` are keywords only at their grep anchor, and name a binding everywhere
  // else, exactly as `kama.l` decides it (contextualWord): `give`/`copy`/`out` directly before a name (other than `in`)
  // or a literal, `truncate` before `<`, a name and `>`, `spawn` before a name or `(stack:` (KR-337; after a `.` the parse
  // wants a member's name, where the keyword is never valid). The decision needs the text AFTER the word, which a
  // grammar cannot see, so src/scanner.c makes it — the same lookahead, blanks and comments skipped. No string literal
  // for these five appears in this grammar, so everywhere else the word lexes as an identifier. (`when`, the other word
  // KR-430 made contextual, needs no scanner: its keyword use is `when [`, where no name can stand, so it is a literal
  // as `slot` is, and keyword extraction lexes it as a name wherever a name is wanted.)
  //
  // `_reserved_only` is never emitted. It leads `_reserved_tokens`, the one place the C-only spellings and these five
  // words appear as string tokens, so a reserved set can name them and no input can ever reach them.
  //
  // `_contextual_declared_name` is the scanner's answer for those five words where a FUNCTION's name is wanted (a free
  // function, an `fnptr`, an `extern fn`) and the compiler refuses them. A reserved set cannot refuse them there: the
  // name is lexed in the state just after its return type, which `int32 give = 3;` shares, so the scanner decides it by
  // the `(` or `<` a function's name is followed by and a binding's never is.
  externals: ($) => [
    $._give_keyword, $._copy_keyword, $._truncate_keyword, $._reserved_only, $._contextual_declared_name,
    $._spawn_keyword, $._out_keyword,
  ],

  rules: {
    // ── Compilation unit ────────────────────────────────────────────────────────────────────────────
    // kama.y:14 — the header order is FIXED and not interleavable. An `import` after a `fn`, a top-level
    // statement, or a top-level `const` is a syntax error, and staying faithful here is what lets the
    // whole-corpus oracle have teeth.
    source_file: ($) =>
      seq(
        optional($.file_gate),
        optional($.import_declaration),
        optional($.export_manifest),
        repeat($._top_level_declaration),
        optional($._reserved_tokens),
      ),

    // Inert: see `externals`. Its tokens exist so the reserved sets can name them.
    _reserved_tokens: ($) => seq($._reserved_only, choice(...RESERVED_C, 'give', 'copy', 'truncate', 'spawn', 'out')),
    // A function's name: any name but a reserved word, and never `copy`/`give`/`truncate`/`spawn`/`out`. The second arm is never
    // taken: it makes `_contextual_declared_name` valid here, which is how the scanner knows it is at a function's name
    // (see `externals`), and the scanner then answers with the word's keyword, which no rule takes here.
    _function_name: ($) =>
      choice(reserved('declared', $.identifier), seq($._contextual_declared_name, $._reserved_only)),

    // THE FILE GATE — `file @compileFor(!ARCH_WASM32);`, kama.y's `file_directive_opt`. A unit's FIRST
    // line, ahead of `import`, gating the whole file the way `@compileFor` gates one declaration.
    // Leading `file` rather than attribute-first because at THIS position the attribute-first spelling
    // costs the compiler's grammar two conflicts (the deciding token sits past the whole attribute list);
    // one token of lookahead is what makes it free here too.
    //
    // The payload is a plain `attribute_list`, exactly as in kama.y — restricting it to `@compileFor` is
    // the compiler's job, so a file gate carrying `@noheap` PARSES here and is rejected there. That
    // asymmetry is deliberate and matches how every other semantic rule is split.
    file_gate: ($) => seq('file', $.attribute_list, ';'),


    // ONE `import { … };` block per file, exactly as there is one `export { … };`. Every entry names a
    // SYMBOL — `a::b::X` is symbol `X` of module `a::b`, always — so there is no module-vs-symbol
    // ambiguity and the `::{` two-token lookahead that needed a declared conflict is gone with it.
    import_declaration: ($) =>
      seq(
        'import',
        '{',
        commaSep1($.import_entry),
        optional(','),
        '}',
        ';',
      ),

    import_entry: ($) =>
      seq(
        field('path', $.import_path),
        optional(seq('as', field('alias', $.identifier))),
      ),

    import_path: ($) => seq($.identifier, repeat(seq('::', $.identifier))),

    import_symbol: ($) =>
      seq(
        field('name', $.identifier),
        optional(seq('as', field('alias', $.identifier))),
      ),

    export_manifest: ($) => seq('export', '{', commaSep1($.identifier), '}', ';'),

    _top_level_declaration: ($) =>
      choice(
        $.function_declaration,
        $.extern_declaration,
        $.extern_const_declaration,
        $.fnptr_declaration,
        $.type_declaration,
        $.adapter_declaration,
        $.enum_declaration,
        $.module_variable_declaration,
        $.comptime_assert_statement,
      ),

    // ── Type declarations ───────────────────────────────────────────────────────────────────────────
    // kama.y:248. `type <modifiers> <kind> Name ...` where <kind> is an ORDINARY IDENTIFIER. See the
    // header note; `type_kind` exists so a query never has to rely on pattern ordering to colour it.
    type_declaration: ($) =>
      seq(
        optional($.attribute_list),
        'type',
        // kama.y marked_type_declaration: `type expose value V` — a C layout kama owns (KR-52). `expose` is only
        // ever directly after `type`, never in the member `modifier` set, where it stays a parse error.
        optional($.function_modifier),
        repeat($.modifier),
        field('kind', $.type_kind),
        field('name', $.type_declaration_head),
        optional($.kind_clause),
        optional($.for_kinds),
        optional($.class_base),
        field('body', $.class_body),
        optional(';'),
      ),

    // `value` / `resource` / `view` / `contract` / `adapter` — contextual, never reserved.
    type_kind: ($) => $.identifier,

    // kama.y kind_clause_opt (KR-191) — `type resource Pair<T> value when [T: value]`: the instances whose condition
    // holds are values. The word is a kind word like the one after `type`, so it is a `type_kind` node over an
    // identifier, never a terminal.
    kind_clause: ($) => seq(field('kind', $.type_kind), $.when_clause),

    // `type adapter <int8, Uuid, Optional> implements C { … <int8> { … } }` — a type's conformance to C,
    // written outside its declaration (kama.y `marked_adapter_declaration`). It diverges from
    // `type_declaration` one token after the kind word: `<` rather than a NAME. The targets are TYPES.
    adapter_declaration: ($) =>
      seq(
        optional($.attribute_list),
        'type',
        repeat($.modifier),
        field('kind', $.type_kind),
        field('targets', $.adapter_targets),
        optional($.class_base),
        field('body', $.adapter_body),
        optional(';'),
      ),

    adapter_targets: ($) => seq('<', commaSep1($._type), '>'),

    // A member is either shared by every target, or inside a `<…> { … }` SECTION overriding it for the
    // targets it names. A section can only begin with `<`, which no class member can.
    adapter_body: ($) =>
      seq('{', repeat(choice($._class_member, $.adapter_section)), '}'),

    adapter_section: ($) =>
      seq(field('targets', $.adapter_targets), '{', repeat($._class_member), '}'),

    // kama.y:735 — `for value, view` on a contract: a COMMA LIST, no `|` alternative. Kind words again,
    // contextual.
    for_kinds: ($) => seq('for', commaSep1($.kind_name)),
    kind_name: ($) => reserved('kind', $.identifier),

    // kama.y:277 — the DECLARATION-site head, whose params can carry bounds. Distinct from the USE-site
    // `type_arguments`, which cannot.
    type_declaration_head: ($) =>
      seq(
        field('name', reserved('declared', $.identifier)),
        optional($.type_parameters),
        optional($.comptime_parameters),
      ),

    type_parameters: ($) => seq('<', commaSep1($.type_parameter), '>'),

    type_parameter: ($) =>
      choice(
        // `T is This` — an IDENTITY constraint pinning the parameter to the implementing type. Kept out
        // of `bound_list` because a bound holds a CONTRACT. `is` is anonymous here rather than an
        // `$.identifier`: the compiler rejects any other word in this slot as a PARSE error, so a
        // permissive rule would make tree-sitter accept what the compiler will not. Listed first so
        // `T is …` cannot reduce as name-then-default.
        seq(
          field('name', reserved('declared', $.identifier)),
          'is',
          field('pin', $.type_name),
        ),
        seq(
          field('name', reserved('declared', $.identifier)),
          optional(seq(':', field('bounds', $.bound_list))),
          optional($._type_parameter_default),
        ),
      ),

    // kama.y `comptime_params_opt` — compile-time VALUE parameters, `comptime(int32 N)`. Their own
    // trailing list: `<…>` holds types only. On a function it comes after the runtime parameter list.
    comptime_parameters: ($) =>
      seq('comptime', '(', commaSep1($.comptime_parameter), ')'),

    comptime_parameter: ($) =>
      seq(
        field('type', $.primitive_type),
        field('name', $.identifier),
        optional(seq('=', field('default', $._expression))),
      ),

    // kama.y `comptime_args_opt` — the USE site, `#(4)`. A postfix on a type name and on a call.
    comptime_arguments: ($) => seq('#', '(', commaSep1($._expression), ')'),

    _type_parameter_default: ($) => seq('=', $._type_argument),

    bound_list: ($) => seq($.type_name, repeat(seq('+', $.type_name))),

    class_base: ($) =>
      choice(
        seq('extends', field('superclass', $.type_name)),
        seq('implements', commaSep1($.implements_entry)),
        seq(
          'extends',
          field('superclass', $.type_name),
          'implements',
          commaSep1($.implements_entry),
        ),
      ),

    // kama.y:906 — an entry may carry a contract PARAMETER, `implements Copyable(bare: give)`.
    implements_entry: ($) =>
      seq(
        $.type_name,
        optional(
          seq('(', field('name', $.identifier), ':', $.handoff_default, ')'),
        ),
        optional($.when_clause),
      ),

    // `(bare: give)` — followed by `)`, so the word is an identifier here (see `externals`); the compiler checks it
    // is one of the two.
    handoff_default: ($) => $.identifier,

    // kama.y:917 — SQUARE brackets, mandatory. `default` is a legal structural bound.
    when_clause: ($) => seq('when', '[', commaSep1($.when_condition), ']'),

    when_condition: ($) =>
      seq(
        field('parameter', $.identifier),
        ':',
        field('bound', choice($.type_name, 'default')),
      ),

    // ── Enums ───────────────────────────────────────────────────────────────────────────────────────
    // `type enum Name<T> : IntType implements C { A, B(payload…); …members… }`. An enum is a type kind
    // like any other, so it takes the `type` marker and a `class_base`. The marker is MANDATORY (GOALS #3c:
    // every declaration is `type <kind> Name`); bare `enum X` is a parse error in kama.y too.
    enum_declaration: ($) =>
      seq(
        optional($.attribute_list),
        'type',
        optional($.function_modifier),   // `type expose enum` (KR-55), directly after `type` as on a value
        repeat($.modifier),
        'enum',
        field('name', $.type_declaration_head),
        optional(seq(':', field('underlying', $.primitive_type))),
        optional(field('base', $.class_base)),
        field('body', $.enum_body),
        optional(';'),
      ),

    // A trailing comma is allowed. A `;` after the variants opens an ordinary class-member list — the
    // methods that satisfy the declared contract. The separator is MANDATORY: without it a bare `Foo`
    // variant and a `Foo bar;` field are indistinguishable at one token of lookahead (kama.y says the
    // same, which is why the four alternatives there are spelled out rather than folded into an `_opt`).
    enum_body: ($) =>
      seq(
        '{',
        optional(
          seq(
            commaSep1($.enum_member),
            optional(','),
            optional(seq(';', repeat($._class_member))),
          ),
        ),
        '}',
      ),

    enum_member: ($) =>
      seq(
        field('name', reserved('declared', $.identifier)),
        optional(
          choice(
            seq('=', field('value', $._expression)),
            // A tagged-union payload is a PARAMETER LIST — typed, named fields — not bare types.
            field('payload', $.parameter_list),
          ),
        ),
      ),

    // ── Module variables ────────────────────────────────────────────────────────────────────────────
    module_variable_declaration: ($) =>
      seq(
        optional($.attribute_list),
        choice(
          seq('static', optional($.hardware), field('type', $._type)),
          seq('comptime', field('type', $._type)),
        ),
        commaSep1($.variable_declarator),
        ';',
      ),

    hardware: ($) => 'hardware',

    // ── Functions ───────────────────────────────────────────────────────────────────────────────────
    // kama.y:329. NOTE the return type sits BETWEEN `fn` and the name — kama has no `->`.
    function_declaration: ($) =>
      seq(
        optional($.attribute_list),
        optional($.function_modifier),
        optional('unsafe'),
        optional('comptime'),
        'fn',
        field('return_type', $._function_return_type),
        field('name', $._function_name),
        optional($.type_parameters),
        field('parameters', $.parameter_list),
        // A function's compile-time values are its LAST list — after the runtime one.
        optional($.comptime_parameters),
        field('body', $.block),
      ),

    // `expose` only — free functions. NOT part of the member `modifier` set.
    function_modifier: ($) => 'expose',

    _function_return_type: ($) =>
      choice($._type, $.void_type, $.reference_return_type),

    void_type: ($) => 'void',
    // kama.y — `ref T` (a writable place) or `const ref T` (a read-only place); the const comes first,
    // matching the parameter spelling `const ref T x`.
    reference_return_type: ($) => seq(optional('const'), 'ref', $._type),

    // `extern "<stdio.h>";` and `extern fn T name(...);`
    // Both arms take an `attribute_list`, mirroring kama.y's `attribute_list plain_function_declaration`
    // hoist: `@compileFor(FLAG)` gates a backend's own C header.
    extern_declaration: ($) =>
      choice(
        seq(optional($.attribute_list), 'extern', field('header', $.string_literal), ';'),
        seq(
          optional($.attribute_list),
          'extern',
          'fn',
          field('return_type', $._function_return_type),
          field('name', $._function_name),
          field('parameters', $.parameter_list),
          ';',
        ),
      ),

    // kama.y — `extern const T NAME;`: a C constant a header defines, bound by name with no value (KR-56).
    extern_const_declaration: ($) =>
      seq(
        optional($.attribute_list),
        'extern',
        'const',
        field('type', $._type),
        field('name', reserved('declared', $.identifier)),
        ';',
      ),

    // `const fnptr`: a signature to which only a `const fn` binds, so a bindable over it may be called through a
    // `const` place.
    fnptr_declaration: ($) =>
      seq(
        optional($.attribute_list),
        optional('const'),
        'fnptr',
        field('return_type', $._function_return_type),
        field('name', $._function_name),
        field('parameters', $.parameter_list),
        ';',
      ),

    parameter_list: ($) => seq('(', commaSep($.parameter), ')'),

    // kama.y:384 — no default values, no varargs.
    parameter: ($) =>
      seq(
        optional('const'),
        optional($.hardware),
        optional(field('mode', choice('ref', alias($._out_keyword, 'out')))),
        field('type', $._type),
        field('name', $._name),
      ),

    // ── Class body ──────────────────────────────────────────────────────────────────────────────────
    class_body: ($) => seq('{', repeat($._class_member), '}'),

    _class_member: ($) =>
      choice(
        $.constant_declaration,
        $.field_declaration,
        $.method_declaration,
        $.operator_declaration,
        $.constructor_declaration,
        $.destructor_declaration,
        $.friend_declaration,
        $.comptime_assert_statement,
      ),

    constant_declaration: ($) =>
      seq(
        repeat($.modifier),
        choice('const', 'comptime'),
        field('type', $._type),
        commaSep1($.constant_declarator),
        ';',
      ),

    field_declaration: ($) =>
      seq(
        optional($.attribute_list),
        repeat($.modifier),
        field('type', $._type),
        commaSep1($.variable_declarator),
        ';',
      ),

    // Every member kind takes an `attribute_list` (kama.y: `attribute_list plain_class_member`), which
    // is what lets `@noheap` mark a real-time entry point written as a method rather than a free `fn`.
    method_declaration: ($) =>
      seq(
        optional($.attribute_list),
        repeat($.modifier),
        // The receiver's marker: `const fn` reads it, `give fn` consumes it (KR-261), `shared fn` receives the `Shared`
        // holding the object (KR-395); `give const fn` and `give shared fn` parse and the compiler refuses them with its
        // reason. `give` comes from the scanner, never a string literal (see externals). `shared` is a word only here,
        // as in kama.l, so the tar reader's `shared` field still names one.
        choice(seq('comptime', 'fn'),
               seq(optional(choice('const',
                                   seq(field('consumes', alias($._give_keyword, 'give')), optional(choice('const', 'shared'))),
                                   seq(field('shared', 'shared'), optional('const')))), 'fn')),
        field('return_type', $._function_return_type),
        field('name', $.method_name),
        field('parameters', $.parameter_list),
        optional($.when_clause),
        // A contract method has NO body — just `;`.
        field('body', choice($.block, ';')),
      ),

    // kama.y:980 — `copy`/`give` are hand-off markers only in EXPRESSION position, so they may also name a
    // member. This is what lets a `resource` opt into `Copyable` with a method literally named `copy`.
    // A named node, so a query colours it as a function rather than a keyword without pattern ordering.
    method_name: ($) => choice($.identifier, $._slot_name, $._file_name),   // `copy`/`give`/`truncate` are identifiers here

    operator_declaration: ($) =>
      seq(
        optional($.attribute_list),
        repeat($.modifier),
        choice(
          // `ref T operator[](usize i)` / `const ref T operator[](isize i)` — the place-returning
          // index operator, writable or read-only.
          seq(
            optional('const'),
            'ref',
            field('return_type', $._type),
            'operator',
            field('operator', $.index_operator),
            field('parameters', $.parameter_list),
          ),
          seq(
            field('return_type', $._type),
            'operator',
            field('operator', $.overloadable_operator),
            field('parameters', $.parameter_list),
          ),
        ),
        field('body', choice($.block, ';')),
      ),

    index_operator: ($) => seq('[', ']'),
    overloadable_operator: ($) => choice(...OVERLOADABLE_OPERATORS),

    constructor_declaration: ($) =>
      seq(
        optional($.attribute_list),
        repeat($.modifier),
        choice(
          // The classic form: `Name(params) : base(args) { }`
          seq(
            field('name', $.identifier),
            field('parameters', $.parameter_list),
            optional($.constructor_initializer),
            field('body', choice($.block, ';')),
          ),
          // The NAMED form: `ctor make(params) { }` / `ctor Result<This,E> make(params) { }`
          seq(
            'ctor',
            optional(field('return_type', $._type)),
            field('name', $.method_name),
            field('parameters', $.parameter_list),
            optional($.when_clause),
            field('body', choice($.block, ';')),
          ),
        ),
      ),

    constructor_initializer: ($) => seq(':', 'base', $.argument_list),

    destructor_declaration: ($) =>
      seq(
        optional($.attribute_list),
        repeat($.modifier),
        '~',
        field('name', $.identifier),
        '(',
        ')',
        field('body', $.block),
      ),

    // kama.y:309 — SQUARE brackets, and `[...]` means "all privates".
    friend_declaration: ($) =>
      seq(
        'friend',
        field('type', $.type_name),
        '[',
        choice(commaSep1($._friend_member_name), '...'),
        ']',
        ';',
      ),

    // A granted member is named the way it is DECLARED, so this is `method_name`'s set plus the operator
    // forms (KR-80). It took a bare identifier, which made the `copy` ctor and every operator ungrantable
    // — a parse error that even told the reader `copy` CAN name a binding.
    //
    // HIDDEN (`_`-prefixed), so a plain name still appears as `(identifier)` directly under
    // `friend_declaration` rather than gaining a wrapper node: the list is a list of names, and the tree
    // should say so. The contextual keywords are plain literals for the same reason they are in
    // `method_name`.
    _friend_member_name: ($) =>
      choice(
        $.identifier,
        $._slot_name,
        $._file_name,
        'type',
        seq('operator', $.overloadable_operator),
        seq('operator', '[', ']'),
      ),

    // `virtual(maxDepth: 2)` / `abstract(maxDepth: 1)` — the extension budget, kama.y `modifier`. It
    // reuses `argument_list` there for the same reason it does here: the spelling is kama's ordinary
    // named-argument one, and the emitter (not the grammar) checks the name and the value.
    modifier: ($) =>
      choice(
        ...MODIFIERS,
        seq(choice('virtual', 'abstract'), $.argument_list),
      ),

    // ── Attributes ──────────────────────────────────────────────────────────────────────────────────
    // kama.y:729. Attribute arguments are the ONLY near-positional argument form in the language.
    attribute_list: ($) => repeat1($.attribute),

    attribute: ($) =>
      seq(
        '@',
        field('name', $.identifier),
        optional(seq('(', commaSep1($.attribute_argument), ')')),
      ),

    attribute_argument: ($) =>
      choice(
        seq(field('name', $._name), ':', $._expression),
        // `@compileFor(!RELEASE)` — negation is spelled in the attribute, not in the grammar at large.
        seq(optional('!'), $.identifier),
        // `@field(default)` — `default` is a keyword (`default ctor`), so it needs its own arm, as in kama.y.
        'default',
        $.string_literal,
        // `@align(16)` — a bare LITERAL, matching kama.y's attr_arg. Not `_expression`: a bare identifier
        // is already the flag form above, so a general expression would make the two the same parse.
        $.integer_literal,
      ),

    // ── Types ───────────────────────────────────────────────────────────────────────────────────────
    _type: ($) => choice($.primitive_type, $.type_name),

    primitive_type: ($) => choice(...PRIMITIVE_TYPES),

    type_name: ($) =>
      seq(
        repeat(seq($.identifier, '::')),
        field('name', $.identifier),
        optional($.type_arguments),
        // `InlineArray<int32>#(4)`, and `Buf#(8)` for a type parameterised by values alone.
        optional($.comptime_arguments),
      ),

    // The USE-site argument list. This is where `>>` must split; see the header note.
    type_arguments: ($) => seq('<', commaSep1($._type_argument), '>'),

    // TYPES only. A compile-time value goes in `#(…)`, so the literal arm and the parenthesised
    // const-arithmetic arm (`InlineArray<T, (N+1)>`, whose parens only ever existed to keep `>` from
    // closing the list) are both gone — that shape is now `InlineArray<T>#(N + 1)`.
    _type_argument: ($) =>
      choice(
        $._type,
        // A NAMED override, `A: Arena`, skipping an earlier default.
        seq(field('name', $.identifier), ':', $._type),
        $.const_type,
      ),

    // kama.y — `const X` as a type argument, for what a handle points at (KR-532): `UnsafePtr<const int32>` is C's
    // `const int32_t*`, `UnsafePtr<const void>` C's `const void*` (`void` only after `const`), and `View<const T>` the
    // read-only window.
    const_type: ($) => seq('const', choice($._type, $.void_type)),

    _qualified_name: ($) => seq($.identifier, repeat(seq('::', $.identifier))),

    // ── Statements ──────────────────────────────────────────────────────────────────────────────────
    block: ($) => seq('{', repeat($._statement), '}'),

    _statement: ($) =>
      choice(
        $.local_variable_declaration,
        $.local_constant_declaration,
        $.block,
        $.empty_statement,
        $.expression_statement,
        $.if_statement,
        $.while_statement,
        $.do_statement,
        $.for_statement,
        $.foreach_statement,
        $.break_statement,
        $.continue_statement,
        $.return_statement,
        $.arm_value_statement,
        $.unsafe_statement,
        $.spawn_statement,
        $.scope_statement,
        $.borrow_statement,
        $.parallel_for_statement,
        $.parallel_spawn_statement,
        $.asm_statement,
        $.comptime_assert_statement,
      ),

    // C-style: `int32 i = 0, j;`. There is no `let`/`var`.
    // `slot T x;` — a declared HOLE (no value yet, no destructor until assigned). A leading keyword,
    // like `const`/`comptime` below.
    local_variable_declaration: ($) =>
      seq(
        optional('slot'),
        field('type', $._type),
        commaSep1($.variable_declarator),
        ';',
      ),

    local_constant_declaration: ($) =>
      seq(
        choice('const', 'comptime'),
        field('type', $._type),
        commaSep1($.constant_declarator),
        ';',
      ),

    variable_declarator: ($) =>
      seq(
        field('name', $._name),
        optional(seq('=', field('value', $._variable_initializer))),
      ),

    // `Isolate h = spawn worker(p: give x);` — the handle form. `spawn` is an initializer only here.
    _variable_initializer: ($) => choice($._expression, $.spawn_expression),

    // `Fiber<R> f = spawn fiber work(…);` — `fiber` and `job` are keywords only here and in `spawn_statement`, directly
    // after `spawn` (kama.l's lexer marks them there and nowhere else), so they reserve no name.
    spawn_expression: ($) =>
      seq(alias($._spawn_keyword, 'spawn'), optional(choice('fiber', 'job')), optional($.spawn_stack), $.call_expression),

    // kama.y `spawn_stack_opt` — `spawn(stack: n) worker(…)`, the isolate's stack in bytes. The label
    // is an ordinary identifier checked by the compiler, exactly like a parallel loop's `chunks:`.
    spawn_stack: ($) => seq('(', field('stack_label', $.identifier), ':', field('stack', $._expression), ')'),

    constant_declarator: ($) =>
      seq(
        field('name', $.identifier),
        optional(seq('=', field('value', $._expression))),
      ),

    empty_statement: ($) => ';',

    // kama.y:499 — RESTRICTED, and the restriction is load-bearing: because `a < b;` is not a legal
    // statement, a leading `IDENT <` can only ever open a generic type, which is what lets `>>` split
    // inside type arguments without an external scanner.
    expression_statement: ($) => seq($._statement_expression, ';'),

    _statement_expression: ($) =>
      choice(
        $.call_expression,
        // `give iso.join();` — a consuming call whose result is void (kama.y: `GIVE invocation_expression`). Only a
        // CALL follows the word here, so `give x;` stays the parse error the compiler makes it.
        alias($.consuming_call, $.handoff_expression),
        $.object_creation_expression,
        $.assignment_expression,
        $.update_expression,
        $.match_expression,
      ),

    // MANDATORY BRACES — every branch and loop body is a `block`, never a bare statement. kama.y raises
    // "the body of `if` must be braced" as a PARSE error, so tree-sitter must reject the same inputs:
    // test/parse-errors.txt is DERIVED from the compiler's parse-vs-semantic split, and this rule lands
    // on the parse side. The editor flagging a bare body live is the point, not a side effect.
    //
    // `else` is the one exemption, and it is not a bare body: the alternative may be a block OR another
    // `if`, which is an `else if` chain link. prec.right still binds an `else` to the nearest `if`.
    if_statement: ($) =>
      prec.right(
        seq(
          'if',
          '(',
          field('condition', $._expression),
          ')',
          field('consequence', $.block),
          optional(
            seq('else', field('alternative', choice($.block, $.if_statement))),
          ),
        ),
      ),

    while_statement: ($) =>
      seq(
        'while',
        '(',
        field('condition', $._expression),
        ')',
        field('body', $.block),
      ),

    do_statement: ($) =>
      seq(
        'do',
        field('body', $.block),
        'while',
        '(',
        field('condition', $._expression),
        ')',
        ';',
      ),

    for_statement: ($) =>
      seq(
        'for',
        '(',
        optional(
          choice($._for_initializer_declaration, $._statement_expression_list),
        ),
        ';',
        field('condition', optional($._expression)),
        ';',
        optional($._statement_expression_list),
        ')',
        field('body', $.block),
      ),

    _for_initializer_declaration: ($) =>
      seq(field('type', $._type), commaSep1($.variable_declarator)),

    _statement_expression_list: ($) => commaSep1($._statement_expression),

    foreach_statement: ($) =>
      seq(
        'foreach',
        '(',
        optional(choice('ref', 'const', seq('const', 'ref'))),   // a copy, a writable place, a `const` copy, or a read-only place
        field('type', $._type),
        field('name', $._binding_name),
        'in',
        field('collection', $._expression),
        ')',
        field('body', $.block),
      ),

    // kama.y — the binding is an element's place, `ref` (each worker writes its slice) or `const ref` (each only
    // reads it), or with neither a CHUNK, `View<T> part` or `View<const T> part`, which the compiler checks (KR-3
    // decision 16). The body must be a block, because those braces ARE the join barrier.
    parallel_for_statement: ($) =>
      seq(
        'parallel_for',
        '(',
        optional(choice('ref', seq('const', 'ref'))),
        field('type', $._type),
        field('name', $.identifier),
        'in',
        field('collection', $._expression),
        repeat($.parallel_clause),
        ')',
        field('body', $.block),
      ),

    // kama.y — `parallel_spawn` is DELIBERATELY the same tail as `parallel_for`, so the two cannot drift.
    // The difference is semantic, not syntactic: K is length() exactly, and the enclosing `scope { }`
    // owns the join, so the children run alongside the statements after it.
    parallel_spawn_statement: ($) =>
      seq(
        'parallel_spawn',
        '(',
        optional(choice('ref', seq('const', 'ref'))),
        field('type', $._type),
        field('name', $.identifier),
        'in',
        field('collection', $._expression),
        repeat($.parallel_clause),
        ')',
        field('body', $.block),
      ),

    // kama.y `parallel_clauses_opt` — `, chunks: <expr>` (MANDATORY on parallel_for, FORBIDDEN on
    // parallel_spawn) and `, stack: <expr>` (each worker's stack in bytes), each at most once, in
    // either order. Labels are ordinary identifiers the compiler checks, so `chunks` and `stack` stay
    // usable as names (a local is called `workers`, the old label, in tests/parallel_spawn_pool.kama).
    parallel_clause: ($) =>
      seq(',', field('label', $.identifier), ':', field('value', $._expression)),

    break_statement: ($) => seq('break', ';'),
    continue_statement: ($) => seq('continue', ';'),
    return_statement: ($) => seq('return', optional($._expression), ';'),

    // `:= expr;` — the value a match arm's BLOCK produces. A statement, not a jump.
    arm_value_statement: ($) => seq(':=', $._expression, ';'),

    unsafe_statement: ($) => seq('unsafe', field('body', $.block)),
    scope_statement: ($) => seq('scope', field('body', $.block)),

    // `borrow h as v, k as w { ... }` — the lexical window a view is minted into (view model). The host
    // is a general expression here for the same reason kama.y uses `primary_expression`: a non-place host
    // (`this.items[i]`, `makeVec()`) must reach the compiler and be rejected with a sentence, so the
    // grammar must PARSE it. Mirrors kama.y's borrow_statement / borrow_bindings / borrow_binding.
    borrow_statement: ($) =>
      seq(
        'borrow',
        commaSep1($.borrow_binding),
        field('body', $.block),
      ),
    borrow_binding: ($) =>
      seq(field('host', $._expression), 'as', field('alias', $.identifier)),
    spawn_statement: ($) =>
      seq(alias($._spawn_keyword, 'spawn'), optional(choice('fiber', 'job')), optional($.spawn_stack), $.call_expression, ';'),

    // Exactly ONE string-literal operand, and it is embedded assembly — never interpolated.
    asm_statement: ($) => seq('asm', '(', field('code', $.string_literal), ')', ';'),

    // kama.y `comptime_assert_statement`. `comptime assert(cond: …, msg: "…");` — a compile-time
    // assertion (M7), legal at module, type-member and statement scope. `assert` is a reserved word (a
    // call-site intrinsic), so the callee is an `intrinsic_callee`; kama.y also admits any other name here
    // so the emitter can refuse it with a sentence, and so does this.
    comptime_assert_statement: ($) =>
      seq(
        'comptime',
        field('callee', choice($.identifier, $.intrinsic_callee)),
        $.argument_list,
        ';',
      ),

    // ── match ───────────────────────────────────────────────────────────────────────────────────────
    // kama.y:561 — both a statement (value discarded, trailing `;`) and an expression. Arms use a COLON;
    // an expression arm needs a trailing `;`, a block arm yields via `:= expr;`.
    match_expression: ($) =>
      seq(
        'match',
        '(',
        field('subject', $._expression),
        ')',
        '{',
        repeat($.match_arm),
        '}',
      ),

    match_arm: ($) =>
      seq(
        'case',
        field('pattern', $.match_pattern),
        ':',
        field('body', choice(seq($._expression, ';'), $.block)),
      ),

    // No guards, no literal patterns, no alternatives, no nesting. `_` is just an identifier.
    // A payload pattern NAMES its fields — `case Rect(w: width, h: height)` — exactly as a call names
    // its parameters. There is no positional form.
    match_pattern: ($) =>
      seq(
        field('name', $.identifier),
        optional(seq('(', commaSep1($.match_binding), ')')),
      ),

    match_binding: ($) =>
      seq(field('field', $._binding_name), ':', field('name', $._binding_name)),

    // ── Expressions ─────────────────────────────────────────────────────────────────────────────────
    _expression: ($) =>
      choice(
        $._literal,
        $.identifier,
        $._slot_name,
        $._file_name,
        $.scoped_identifier,
        $.this_expression,
        $.base_expression,
        $.parenthesized_expression,
        $.field_expression,
        $.call_expression,
        $.subscript_expression,
        $.object_creation_expression,
        $.array_literal,
        $.downcast_expression,
        $.match_expression,
        $.unary_expression,
        $.update_expression,
        $.binary_expression,
        $.ternary_expression,
        $.assignment_expression,
        $.handoff_expression,
        $.cast_expression,
        $.bitcast_expression,
        $.truncate_expression,
        $.sizeof_expression,
        $.turbofish_value,
        $.turbofish_type_member,   // `Through::<int32>::twice` — a generic type's member as a value (KR-420)
      ),

    // `twice::<int32>`, `idN#(3)`, `scaleBy::<uint8>#(3)` — a generic function's INSTANCE as a value (KR-420): every
    // compile-time argument written and no argument list (kama.y `postfix_expression: turbofish_type_name`). Below
    // `turbofish_type_member`, so `Fixed::<int16>#(8).one()` keeps the dot as the on-type spelling's, never a field.
    turbofish_value: ($) =>
      prec(-1, choice(
        seq($.turbofish_name, optional($.comptime_arguments)),
        seq(field('name', $.identifier), $.comptime_arguments),
      )),

    this_expression: ($) => 'this',

    base_expression: ($) =>
      seq(
        'base',
        choice(
          seq('.', field('field', $.identifier)),
          seq('[', commaSep1($._expression), ']'),
        ),
      ),

    parenthesized_expression: ($) => seq('(', $._expression, ')'),

    // kama.y `intrinsic_name`/`intrinsic_callee`: the call-site intrinsics are reserved words, legal only
    // as a callee — bare (`addr(of: x)`) or floor-qualified (`global::assert(…)`).
    intrinsic_name: (_) => choice('addr', 'drop', 'copyElements', 'panic', 'assert', 'debugAssert'),
    intrinsic_callee: ($) =>
      choice(
        $.intrinsic_name,
        seq(field('scope', choice($.identifier, $.scoped_identifier)), '::', field('name', $.intrinsic_name)),
      ),

    scoped_identifier: ($) =>
      prec.left(
        seq(
          field('scope', choice($.identifier, $.scoped_identifier)),
          '::',
          field('name', $.identifier),
        ),
      ),

    field_expression: ($) =>
      prec.left(
        PREC.member,
        // A primitive's name is an object too, as kama.y's `primitive_type DOT IDENTIFIER`: `int32.parse(text: t)` parses,
        // and the compiler refuses it naming the bound to write (a primitive has no constructors of its own).
        seq(field('object', choice($._expression, $.primitive_type)), '.', field('field', reserved('member', $._name))),
      ),

    subscript_expression: ($) =>
      prec.left(
        PREC.member,
        seq(field('object', $._expression), '[', commaSep1($._expression), ']'),
      ),

    // Callees are restricted the way kama.y restricts them: a name, a member, an element, a call's result or a
    // parenthesized expression (KR-107), never an arbitrary operator expression.
    _callable: ($) =>
      choice(
        $.identifier,
        $._slot_name,          // a `fnptr` binding may be named with a contextual word
        $._file_name,
        $.intrinsic_callee,
        $.scoped_identifier,
        $.field_expression,
        $.subscript_expression,
        // `base.kind()` — the non-virtual base call. kama.y puts `base_access` in
        // `primary_expression_no_parenthesis`, which `invocation_expression` calls; leaving it out here
        // is what the whole-corpus oracle caught on its first run (tests/vtable_depth3.kama).
        $.base_expression,
        $.turbofish_name,
        $.turbofish_type_member,
        $.turbofish_member,
        $.primitive_type, // `string.fromInt(...)` — kama.y `class_type DOT IDENTIFIER`
        // `pick()(x: 1)`, `(ready ? onOk : onErr)(x: 1)` — any expression of `fnptr` type is callable (KR-107):
        // kama.y's `invocation_expression` takes a call and a parenthesized expression as the callee.
        $.call_expression,
        $.parenthesized_expression,
      ),

    call_expression: ($) =>
      prec.left(
        PREC.call,
        seq(
          field('function', $._callable),
          field('arguments', $.argument_list),
          // `shifted(x: 2)#(3)` — a generic function's compile-time values come after its runtime
          // arguments, so they hang off the CALL, not off the callee name. (A generic TYPE's values
          // hang off the name instead; see `turbofish_type_member` and `type_name`.)
          optional($.comptime_arguments),
        ),
      ),

    // `f::<int32>()` and `Map::<K,V>.empty()` share this prefix (kama.y `generic_turbofish_name`). It stays
    // PURE — the trailing `.member` belongs to the call/creation site, not here, or the two spellings both
    // try to consume the dot.
    turbofish_name: ($) =>
      seq(field('name', $.identifier), '::', $.type_arguments),

    // `Map::<K,V>.empty()` — the on-type turbofish, the canonical generic-constructor spelling.
    // `::` is the STATIC form of the same thing (`Box::<int32>::tag()`, kama.y:1200) — leaving it out is
    // what the whole-corpus oracle caught on tests/generic_static.kama and tests/idioms_kama_way.kama.
    // `Fixed::<int16>#(8).one()` unmixes what used to be one list; `Fx#(16).of(…)` is the same shape for
    // a type parameterised by VALUES alone, which has no `<…>` to hang a turbofish on (kama.y
    // `turbofish_type_name`, whose two arms these two `choice` members mirror).
    turbofish_type_member: ($) =>
      seq(
        choice(
          seq($.turbofish_name, optional($.comptime_arguments)),
          seq(field('name', $.identifier), $.comptime_arguments),
        ),
        choice('.', '::'),
        // `Box::<int32>.default()`: the election, which `default` (a keyword) names here as after a plain type (kama.y).
        field('member', reserved('member', $.identifier)),
      ),

    // `r.deserialize::<T>()` — a receiver turbofish. The `::` is what disambiguates from `<` as less-than.
    turbofish_member: ($) =>
      prec.left(
        PREC.member,
        seq(
          field('object', $._expression),
          '.',
          // ⚠️ the state after `.` is shared with field_expression, so both carry `member` or neither does
          field('name', reserved('member', $.identifier)),
          '::',
          $.type_arguments,
        ),
      ),

    argument_list: ($) => seq('(', commaSep($.argument), ')'),

    // THE defining shape of a kama call: every argument is named. There is deliberately NO positional
    // alternative here — `f(1)` must be an ERROR.
    argument: ($) =>
      seq(
        field('name', $.identifier),
        ':',
        optional(choice('ref', alias($._out_keyword, 'out'))),
        field('value', $._expression),
      ),

    object_creation_expression: ($) =>
      prec.right(
        seq(
          optional('try'),
          'new',
          // `new(allocator: a) T(...)` — placement.
          optional(field('placement', $.argument_list)),
          choice(
            seq(
              field('type', choice($._type, $.turbofish_name)),
              optional(seq('.', field('constructor', $.identifier))),
              field('arguments', $.argument_list),
            ),
            // `new give v` / `new copy v` — a value already made, boxed.
            field('value', $.handoff_expression),
          ),
        ),
      ),

    // `[a, b, c]` (elements) or `[v; N]` (fill).
    array_literal: ($) =>
      seq(
        '[',
        choice(
          commaSep1($._expression),
          seq($._expression, ';', field('count', $._expression)),
        ),
        ']',
      ),

    // `expr.as<T>()` — the runtime downcast, yielding Optional<T>.
    downcast_expression: ($) =>
      prec.left(
        PREC.member,
        seq(
          field('object', $._expression),
          '.',
          'as',
          '<',
          field('type', $._type),
          '>',
          '(',
          ')',
        ),
      ),

    // `cast` traps on a value that does not fit; `try cast` yields Optional<T> instead, and `truncate`
    // keeps the low bits. Three spellings of one conversion, so one rule with an optional prefix.
    cast_expression: ($) =>
      seq(optional('try'), 'cast', '<', field('type', $._type), '>', '(', field('value', $._expression), ')'),

    bitcast_expression: ($) =>
      seq('bitcast', '<', field('type', $._type), '>', '(', field('value', $._expression), ')'),

    truncate_expression: ($) =>
      seq(alias($._truncate_keyword, 'truncate'), '<', field('type', $._type), '>', '(', field('value', $._expression), ')'),

    // These take a TYPE, not an expression — or, as `sizeof(ptr: p)`, the object a pointer really points at
    // (a derived behind a base pointer), a runtime value. The label is a name, like any argument; the compiler
    // refuses one that is not `ptr`.
    sizeof_expression: ($) =>
      choice(
        seq(choice('sizeof', 'alignof'), '(', field('type', $._type), ')'),
        seq(choice('sizeof', 'alignof'), '(', field('name', $.identifier), ':', field('value', $._expression), ')'),
      ),

    unary_expression: ($) =>
      prec.right(
        PREC.unary,
        seq(
          field('operator', choice('!', '~', '-', '+')),
          field('operand', $._expression),
        ),
      ),

    update_expression: ($) =>
      choice(
        prec.right(
          PREC.unary,
          seq(
            field('operator', choice('++', '--')),
            field('operand', $._expression),
          ),
        ),
        prec.left(
          PREC.postfix,
          seq(
            field('operand', $._expression),
            field('operator', choice('++', '--')),
          ),
        ),
      ),

    // The flattened cascade. Each line is one kama.y nonterminal; see PREC above.
    binary_expression: ($) => {
      const table = [
        [PREC.multiplicative, choice('*', '/', '%')],
        [PREC.additive, choice('+', '-')],
        [PREC.shift, choice('<<', '>>')],
        [PREC.relational, choice('<', '>', '<=', '>=')],
        [PREC.equality, choice('==', '!=')],
        [PREC.bitand, '&'],
        [PREC.bitxor, '^'],
        [PREC.bitor, '|'],
        [PREC.and, '&&'],
        [PREC.or, '||'],
      ];
      return choice(
        ...table.map(([precedence, operator]) =>
          prec.left(
            precedence,
            seq(
              field('left', $._expression),
              field('operator', operator),
              field('right', $._expression),
            ),
          ),
        ),
      );
    },

    ternary_expression: ($) =>
      prec.right(
        PREC.ternary,
        seq(
          field('condition', $._expression),
          '?',
          field('consequence', $._expression),
          ':',
          field('alternative', $._expression),
        ),
      ),

    // kama.y:620 is `assignment : unary_expression assignment_operator expression` — the LHS is a UNARY
    // expression, NOT a full one. That is not a detail: if the LHS were `_expression`, then a statement
    // could begin with a binary expression, `a < b` would be reachable at statement position, and the
    // whole `>>`-splitting argument in the header note would collapse into an unresolvable conflict
    // between `type_name` and `_expression`. Keep this tight.
    assignment_expression: ($) =>
      prec.right(
        PREC.assignment,
        seq(
          field('left', $._expression),
          field(
            'operator',
            choice('=', '+=', '-=', '*=', '/=', '%=', '^=', '&=', '|=', '>>=', '<<='),
          ),
          field('right', $._expression),
        ),
      ),

    // A statement's `give <call>` — the same node a `give` in an expression is (aliased above), so one query colours both.
    consuming_call: ($) =>
      seq(field('operator', alias($._give_keyword, 'give')), field('value', $.call_expression)),

    // `give x` / `copy x` — move and duplicate markers, at the loosest precedence.
    handoff_expression: ($) =>
      prec.right(
        PREC.handoff,
        seq(
          field('operator', choice(alias($._give_keyword, 'give'), alias($._copy_keyword, 'copy'))),
          field('value', $._expression),
        ),
      ),

    // ── Literals ────────────────────────────────────────────────────────────────────────────────────
    _literal: ($) =>
      choice(
        $.boolean_literal,
        $.null_literal,
        $.integer_literal,
        $.float_literal,
        $.char_literal,
        $.string_literal,
        $.verbatim_string_literal,
        $.tagged_string_literal,
      ),

    boolean_literal: ($) => choice('true', 'false'),
    null_literal: ($) => 'null',

    // Transcribed literally from kama.l's literal macros. The unsigned suffix is `ui`, NOT `u` — there is no
    // `42u32`. A based literal REQUIRES its `_<base>` tail, so bare `0b1010` is `0` followed by the
    // identifier `b1010` and the enclosing statement fails to parse. A digit separator is an underscore
    // BETWEEN two digits of a run (`1_000`, `0xFF_FF`, `0b1010_1010_2` — the base tail follows the LAST run);
    // `1__0`, `10_` and `0x_F` are not literals and fail to parse (test/parse-errors.txt). A decimal run may
    // not lead with `0` unless it IS `0`, so `0644` fails to parse too — kama.l refuses it rather than
    // reading it as decimal (octal is `0o644`).
    //
    // Float is listed FIRST in `_literal` order-independently, but the token conflict matters: `1.5` must
    // not lex as `1` `.` `5`. tree-sitter resolves by longest match, and float_literal is longer.
    integer_literal: ($) =>
      token(
        seq(
          choice(
            /0[xX][0-9A-Fa-f]+(_[0-9A-Fa-f]+)*/,
            /0[oO][0-7]+(_[0-7]+)*/,
            /0[bB][0-9A-Za-z]+(_[0-9A-Za-z]+)*_([1-2][0-9]|[3][0-2]|[2-9])/,
            /0|[1-9][0-9]*(_[0-9]+)*/,
          ),
          optional(/u?i(8|16|32|64)/),
        ),
      ),

    // kama.l:91-94. A dot needs digits on BOTH sides (`1.` and `.5` are rejected); a dotless form needs an
    // exponent (`1e10` is accepted). Suffixes are only `f32`/`f64`.
    float_literal: ($) =>
      token(
        seq(
          choice(/[0-9]+(_[0-9]+)*\.[0-9]+(_[0-9]+)*([eE][+-]?[0-9]+)?/, /[0-9]+(_[0-9]+)*[eE][+-]?[0-9]+/),
          optional(/f(32|64)/),
        ),
      ),

    // kama.l:96-107. tree-sitter regexes match CODE POINTS, not bytes, so `[^\\']` covers both the plain
    // single-byte form and the multibyte one (`'e'`, emoji) — and rejects `'abc'` and `''` for free.
    char_literal: ($) =>
      token(
        seq(
          "'",
          choice(/[^\\']/, /\\['"\\0abfnrtv$]/, /\\u\{[0-9A-Fa-f]{1,6}\}/),
          "'",
        ),
      ),

    // A regular string. Every piece is `token.immediate` so tree-sitter does not skip `extras` (i.e. eat
    // the whitespace) inside the literal.
    string_literal: ($) =>
      seq(
        '"',
        repeat(
          choice(
            $.string_content,
            $.escape_sequence,
            $.interpolation,
            $._lone_dollar,
          ),
        ),
        token.immediate('"'),
      ),

    // kama.l `single_string_char` is `[^\\"]`, which INCLUDES newline — a plain "..." may legally span
    // lines — and includes `$`. `$` is excluded here only so that `${` can win by longest match below,
    // exactly as it does in flex; a lone `$` comes back via `_lone_dollar`.
    string_content: ($) => token.immediate(prec(1, /[^"\\$]+/)),

    // The escape set is EXACTLY kama.l's. Anything else (`\e`, `\x41`, `\q`) is a lexical error in the
    // compiler, so it must fail to parse here too — that is what makes tests/syntax/bad.kama meaningful.
    escape_sequence: ($) =>
      token.immediate(choice(/\\['"\\0abfnrtv$]/, /\\u\{[0-9A-Fa-f]{1,6}\}/)),

    _lone_dollar: ($) => token.immediate('$'),

    // tree-sitter regexes are DFAs with no lookahead, so "a `$` not followed by `{`" is unwritable. It does
    // not need to be: both `$` and `${` are valid here and maximal munch picks `${`.
    interpolation: ($) =>
      seq(
        token.immediate('${'),
        $.interpolation_expression,
        optional(seq(':', $.format_spec)),
        '}',
      ),

    // RESTRICTED to an identifier — or `this` (KR-81) — with `.field` / `[index]` accessors. No operators,
    // no calls: kama.l errors on anything else, and tests/xfail/interp_hole_operator.kama is one of the
    // files the whole-corpus oracle requires to fail. Whitespace inside the hole IS ignored (kama.l:341).
    // `this` is the ONE keyword admitted as a head — the lexer already returns THIS from the hole state,
    // and src/kama.y's `interp_hole` takes it; see tests/interp_this.kama.
    interpolation_expression: ($) =>
      seq(
        choice($._binding_name, $.this_expression),
        repeat(
          choice(
            seq('.', $._binding_name),
            seq('[', choice($._binding_name, $.integer_literal), ']'),
          ),
        ),
      ),

    format_spec: ($) => token.immediate(/[-+.0-9A-Za-z]+/),

    // `@"..."` — spans newlines, `""` is the ONLY escape, no interpolation and no backslash escapes.
    // Both `""` and `"` are valid at the closing position; longest match takes `""`, exactly as flex does.
    // This is the tie the TextMate grammar got wrong (its defect #2).
    verbatim_string_literal: ($) =>
      seq(
        '@"',
        repeat(choice($.verbatim_content, $.quote_escape)),
        token.immediate('"'),
      ),

    verbatim_content: ($) => token.immediate(prec(1, /[^"]+/)),
    quote_escape: ($) => token.immediate('""'),

    // `html"..."` / `sql"..."` — an identifier IMMEDIATELY adjacent to the opening quote. `foo "x"` with a
    // space is NOT a tag, which is why the quote is `token.immediate`.
    tagged_string_literal: ($) =>
      seq(
        field('tag', $.string_tag),
        field('body', choice($._immediate_string, $._immediate_verbatim)),
      ),

    string_tag: ($) => $.identifier,

    _immediate_string: ($) =>
      seq(
        token.immediate('"'),
        repeat(
          choice(
            $.string_content,
            $.escape_sequence,
            $.interpolation,
            $._lone_dollar,
          ),
        ),
        token.immediate('"'),
      ),

    _immediate_verbatim: ($) =>
      seq(
        token.immediate('@"'),
        repeat(choice($.verbatim_content, $.quote_escape)),
        token.immediate('"'),
      ),

    // ── Lexical ─────────────────────────────────────────────────────────────────────────────────────
    // kama.l:119-121 — ASCII only, no `$`, no Unicode identifiers. A bare `_` is a valid identifier, which
    // is how the match wildcard `case _:` parses.
    identifier: ($) => /[A-Za-z_][A-Za-z0-9_]*/,

    // `slot` is a CONTEXTUAL keyword in the compiler (kama.y): it names any binding — a field, a local, a
    // parameter, an argument label, a member — and leads a declaration only where a declaration can begin.
    // `word: $.identifier` promotes every literal string to a keyword token, so without this the word could
    // only ever be the keyword and `isize slot = 1;` was an ERROR node here while the compiler accepted it.
    // ALIASED to `identifier` on purpose: every node type, query and highlight stays exactly as it was, so
    // this is invisible to anything downstream. (`copy`/`give`/`truncate` need no alias: the grammar holds no
    // literal for them, so they lex as identifiers wherever src/scanner.c does not claim the keyword.)
    _slot_name: ($) => alias('slot', $.identifier),
    // `file` is contextual for the same reason and by the same mechanism — it leads the file gate above
    // and names an ordinary binding everywhere else. `File file = fs::open(…)` is the spelling it is
    // here for: the word appears nowhere as an identifier in this repo's own sources, so this arm is
    // entirely for user code.
    _file_name: ($) => alias('file', $.identifier),
    _name: ($) => choice($.identifier, $._slot_name, $._file_name),
    // A `match` label, a `match` binding and a `foreach` binding take every contextual word, as a declarator does
    // — `copy`/`give`/`truncate` arrive as identifiers already (see `externals`).
    _binding_name: ($) => choice($._name, alias('type', $.identifier)),

    line_comment: ($) => token(seq('//', /[^\n]*/)),

    // Block comments do NOT nest: kama.l's IN_COMMENT is an exclusive state whose only rules are `.`,
    // newline and `*/`, so an inner `/*` is just two ordinary characters.
    block_comment: ($) => token(seq('/*', /[^*]*\*+([^/*][^*]*\*+)*/, '/')),

    // ⚠️ Folding markers ONLY, and narrower than it looks like it should be. `#` also opens a
    // compile-time argument list (`buf#(4)`), and a tree-sitter regex has no `^` — this token is not
    // anchored to the line start the way kama.l's is, so a permissive `#.*` would eat every `#(…)`
    // anywhere in the file. Same narrowing, same reason, as `reserved_preprocessor` in kama.l.
    preproc_line: ($) => token(seq('#', /(region|endregion)/, /[^\n]*/)),
  },
});
