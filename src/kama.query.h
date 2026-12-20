#ifndef __KAMA_QUERY_H__
#define __KAMA_QUERY_H__

#include <string>
#include <vector>
#include "kama.forward.h"
#include "kama.json.h"   // a constant's resolved value (KR-598) is a JSON value from the start

// LSP / front-end-as-library query surface (M0 T4/T5). Framework-free, LSP-shaped value types that the
// driver (and later the `kama lsp` server) map to protocol JSON — no editor/framework types leak in here,
// so the same query index drives VS Code, Neovim, Emacs (eglot), and any other LSP client unchanged.
// Positions are 1-based LINE and 0-based COLUMN, matching ASTNode's span fields and Diagnostic.
// The two halves differ deliberately, so do not assume: LSP wants both 0-based, and `lspRange`
// (kama.lsp.cpp) converts the LINE while passing the COLUMN straight through. `kama query` speaks
// these coordinates raw, on input and output alike. The fixture that settles an argument: `Point`
// on line 6 of tests/query/shapes.kama starts at 1-based column 12, and `--symbols` prints `6:11`.

// A source span [ (line,column) .. (endLine,endColumn) ). end==0 means "unknown" -> treated as a point
// at (line,column). Spans are APPROXIMATE at decl granularity (Bison lookahead skew); the NAME-identifier
// span (selectionRange below) is the tighter, click-target range.
struct SrcRange {
    int line = 0, column = 0, endLine = 0, endColumn = 0;
    bool contains(int l, int c) const;   // is (l,c) within this span? (point spans match their own line:col)
    long span() const;                   // width heuristic for "smallest span wins" (points sort largest)
};

// A declaration's kind is what it IS, generic or not (KR-482): a generic `value` is a `value` with type parameters, as
// rustdoc, Swift's symbol graph and .NET reflection report one. There was a `generic-type` and a `generic-fn`, which
// replaced the kind they hid and marked two of the five kinds that can be generic.
enum class SymKind { Class, Value, Resource, View, Contract, Enum, EnumMember, Adapter,
                     Function, Method, Ctor, Field,
                     Local, Param,     // M3.4: function-scoped bindings — indexed, but kept OUT of outlines
                     Constant,         // KR-56: `extern const T NAME;`; KR-97: every `comptime` constant
                     Static,           // KR-97: a module `static` (mutable, so never a `constant`)
                     ComptimeFn,       // KR-97: a `comptime fn`, module or type scope — it runs only at compile time
                     TypeParam,        // KR-134: a generic's `T`, scoped to its generic — kept OUT of outlines
                     ComptimeParam };  // KR-134: a `comptime(int32 N)` parameter, the same way
const char* symKindName(SymKind k);      // stable lowercase tag ("class", "method", …) for text/JSON output

// One parameter of a signature: label "a", detail "Point" (its type), its passing mode, "ref" or "out", or "" for one
// taken by value, and the qualifiers the grammar writes apart from it (`const hardware ref T x`). Without the mode
// `hit(written: Shot, read: Shot, copied: Shot)` showed three parameters alike, though one is written through, one read
// in place and one a copy (up to 0.9.860). Up to 0.9.1100 the mode was "const ref" for a `const ref` parameter and
// nothing said `const` for one taken by value, though a contract taken by value borrows the caller's object (KR-486).
// `path` is the type as the declaration it resolved to (`std::time::Duration`), for a tool that must know WHICH `Duration`
// without repeating module resolution (KR-360); a primitive and a type parameter keep their spelling.
struct SignatureParam { std::string label, detail, mode, path; bool isConst = false, isHardware = false; };
// The words a parameter is written with before its type, in the grammar's order: `const hardware ref`, `const`, `out`,
// or "" for a plain one. Every text answer (a label, a signature) spells a parameter with these.
std::string paramWords(const SignatureParam& p);
std::string paramWords(const FunctionParameterNode* p);   // ...and a declaration's, which a parameter's hover spells (KR-521)

// KR-482 — a generic's parameters, and the contracts a type satisfies, for a tool that must check a type against a
// contract without re-implementing kama's conformance rules. Every type is spelled as SignatureParam::path is: the
// declaration it resolved to, type arguments inline, a primitive and a type parameter as written.
struct TypeParamInfo { std::string name; std::vector<std::string> bounds; std::string defaultType; bool pinned = false; };
struct ComptimeParamInfo { std::string name, type; };
// `type` must satisfy every one of `bounds`: one condition of a conditional conformance.
struct ConformanceCond { std::string type; std::vector<std::string> bounds; };
// One contract a type satisfies, and when: `when` is empty for a conformance every instance has.
struct Conformance { std::string path; std::vector<ConformanceCond> when; };
// KR-520 — how a `@generate`d serialization addresses a field, read from the derive's own table (derivedChainFields), so
// a tool gets what a backend writes with the defaults applied: the name the property's unless `@field(name:)`, the id
// the declaration index counting `@skip`ped and `@deprecated` fields, along a leaf's chain. Absent (`present` false) on
// a field no serialization derive reads; a `@skip`ped one carries `skip` alone.
struct FieldWire { bool present = false, skip = false, isDefault = false, deprecated = false; std::string name; unsigned id = 0; };

// A declaration's location + identity. Keyed in `_defSites` by its RESOLVED mangled name (exactly what
// resolveUserName / resolveFunc return), so a cursor on a reference resolves to it in one map lookup.
struct DefSite {
    std::string             key;                 // resolved mangled name (the map key)
    SymKind                 kind = SymKind::Class;
    SrcRange                range;               // full decl node span (approximate)
    SrcRange                selectionRange;      // the NAME identifier span — the go-to-definition target
    const CompilationUnit*  unit = nullptr;      // owning USER unit; nullptr => prelude/std (excluded from outlines)
    // The declaring FILE, which a compiler-owned declaration has and `unit` cannot express. `Optional`,
    // `Result`, `Ordering` and the smart-pointer triad are ordinary kama declarations in real files that
    // lost their path on the way into the binary (they are embedded, and carry a synthetic `<prelude>`
    // name); this is that path, supplied by the driver, which is the layer that knows where the compiler
    // was installed.
    //
    // ⚠️ It does NOT make them user code. `unit` keeps its exact meaning — "a unit this analysis was
    // handed, i.e. renameable and in the outline" — so every `!unit` test still refuses to rename the
    // prelude or list it in a file's symbols. Go-to-definition is the one reader: not owning a
    // declaration is a reason to refuse to REWRITE it, never a reason to refuse to OPEN it.
    std::string             file;

    ASTNode*                node = nullptr;      // decl node (null for a node-less table entry)
    std::string             display;             // human name ("Point", "Point.area")
    std::string             container;           // enclosing type for methods/fields ("Point"), else ""
    // A declaration's head as written — `fn void hit(ref Shot written, const ref Shot read, Shot copied)`,
    // `fn int32 sizeOf<T: Sized>(T x)`, `type resource Cell<T> implements Copyable<This>(bare: give) when [T: …]` — for
    // `--type` and `--symbols --json`. A callable's parameters and return type also come apart; empty for anything else.
    std::string             signature;
    std::vector<SignatureParam> params;
    std::string             returns;
    std::string             returnsPath;         // `returns` resolved, as SignatureParam::path (KR-360)
    bool                    exported = false;    // exported from its module: a top-level name its `export` list names, or
                                                 // a public member of one (KR-360)
    std::vector<TypeParamInfo>     typeParams;      // KR-482: a generic's; empty for anything else
    std::vector<ComptimeParamInfo> comptimeParams;
    std::vector<Conformance>       implements;      // KR-482: a type's, an enum's or an adapter block's
    // KR-520 — a field's type, as a parameter's: `type` as written, `path` the declaration it resolved to. Its
    // `signature` is `Ref head`. Empty for anything but a field.
    std::string                    type, path;
    FieldWire                      wire;
    // KR-598 — a constant's value, as the build bakes it. `hasValue` is false for an `extern const`, whose value is the
    // header's, for a constant whose initializer failed, and for a generic's constant that reads its parameters.
    bool                           hasValue = false;
    Json                           value;
};

// One indexed source position: a declaration NAME, a signature TYPE reference, or (M3) a BODY use-site.
// `declKey` is filled for EVERY entry by the resolve-fill sweep at the tail of buildPositions() — decl
// names carry their own key, signature refs are resolved there, body refs were resolved by the real
// resolver as analysis ran (see recordRef). An empty declKey means the name resolved to nothing.
struct PosEntry {
    SrcRange        range;
    IdentifierNode* id = nullptr;
    bool            isDeclName = false;   // true => this identifier IS a def-site name (its own DefSite)
    std::string     declKey;              // the DefSite key this identifier declares or references
    // A `this` (KR-540): what it is, as hover shows it (`this: const P`). Its declKey names the type around it, so
    // go-to-definition and find-references answer for that type; rename, the type's own references and semantic
    // colouring leave it alone, since `this` is a keyword and not a spelling of the type's name.
    std::string     receiver;
};

// One classified source position for `textDocument/semanticTokens` — a TextMate grammar colours by regex,
// this layer colours by what the RESOLVER concluded, which is the only thing that can tell a type from a
// value or a local from a field. Deliberately NOT protocol-shaped: no legend indices, no delta encoding,
// and kama-native coordinates (line 1-based, column 0-based), so kamaPos/lspRange in kama.lsp.cpp remain
// the only two places a coordinate convention is converted. A LENGTH rather than an end, because the
// protocol forbids a token from spanning lines.
struct SemanticToken {
    int     line = 0, column = 0, length = 0;
    SymKind kind = SymKind::Class;
    bool    isDecl = false;      // this position IS the declaration's own name, not a use of it
};

// Query results (LSP-shaped, framework-free).
struct Location   { std::string uri; SrcRange range; };
// `uri` is the declaring unit's path. It is redundant for documentSymbols (every symbol is in the file you
// asked about) but load-bearing for workspaceSymbols, whose results span the project.
struct SymbolInfo { std::string name; SymKind kind; SrcRange range, selectionRange; std::string container;
                    std::string uri;
                    std::string signature; std::vector<SignatureParam> params; std::string returns;
                    std::string returnsPath; bool exported = false;
                    std::vector<TypeParamInfo> typeParams; std::vector<ComptimeParamInfo> comptimeParams;
                    std::vector<Conformance> implements;
                    std::string type, path; FieldWire wire;
                    bool hasValue = false; Json value; };   // as DefSite's

// ---- completion + signature help (M4) --------------------------------------------------------------------
//
// What the cursor sits after, decided by a purely LEXICAL scan of the buffer — never by looking the position
// up in the index. That is not a shortcut, it is the only thing that can work: kama.y has NO error
// productions, so a buffer being completed into (`p.`, `f(a: 1, `) does not parse at all, and the AST in the
// server's last-good index therefore PREDATES the receiver the user just typed. Asking the index "what node
// is at this cursor" would be asking it to find something provably absent.

enum class CompletionTrigger {
    Bare,           // a bare identifier position — names in scope, types, keywords
    Dot,            // after `recv.`   — instance members (or a type's ctors)
    Scope,          // after `recv::`  — enum members, statics, namespace symbols
    ArgLabel,       // inside a call's argument list, in a slot with no `label:` yet — kama args are ALL named
    ImportPath,     // inside `import a::b|` — a module path segment
    ImportSymbol,   // inside `import a::b::{X, |}` — a symbol exported by that module
};
const char* completionTriggerName(CompletionTrigger t);   // stable lowercase tag, mirrors symKindName

// The lexical facts recovered at the cursor. `receiver` and `callee` are CANONICALIZED paths: whitespace
// squeezed out, and any call/index group reduced to a bare `()` / `[]` suffix, so `foo(a: 1).bar` arrives as
// `foo().bar`. Separators (`.` vs `::`) are preserved — they mean different things to the resolver.
struct CompletionContext {
    CompletionTrigger        trigger = CompletionTrigger::Bare;
    std::string              receiver;    // path left of a Dot/Scope trigger, or the module path of an Import
    std::string              callee;      // path left of the innermost UNCLOSED `(` — "" if not inside a call
    std::string              prefix;      // identifier characters already typed at the cursor
    std::vector<std::string> filled;      // argument labels / import symbols already supplied (filter them out)
    int                      activeParam = -1;      // 0-based argument slot within `callee`, -1 if not in a call
    int                      line = 0, column = 0;  // kama coords: line 1-based, column 0-based
};

// Recover the lexical context at (line, col) in raw buffer text. Skips string literals, char literals and
// comments — but DESCENDS into `${…}` interpolation holes, which are ordinary code. Deliberately does not
// balance `<` `>` (ambiguous with less-than). Total: an unrecognizable position yields Bare with an empty
// prefix, and a cursor inside a literal or comment yields Bare with everything empty.
//
// Lives here rather than in the LSP server so `kama query --complete` and `textDocument/completion` share one
// scan and can never drift — the same single-source-of-truth reasoning that put kamaIsKeyword in the lexer.
CompletionContext completionContextAt(const std::string& text, int line, int col);

// Every identifier-shaped token in a buffer, in source order, with the keywords filtered out (asking the
// lexer's own table, so the two can never disagree). Shares completionContextAt's literal/comment scan.
//
// This is the reference index's COVERAGE ORACLE (M6 B3). The index knows what it indexed; nothing knew what
// it SHOULD have — so a gap could only be found by someone thinking of the spelling, which is exactly how a
// method's call sites went unindexed for the whole campaign. The source's own identifiers are the missing
// ground truth: whatever the parser could have named, it spelled here first.
struct SourceIdent { int line = 0, column = 0; std::string name; };   // line 1-based, column 0-based
std::vector<SourceIdent> sourceIdentifiers(const std::string& text);

enum class CompletionKind { Field, Method, Ctor, Variant, EnumMember, Type, Contract,
                            Function, Local, Param, Label, Keyword, Module, Constant,
                            Static, ComptimeFn };   // KR-97: the SymKinds of the same names
const char* completionKindName(CompletionKind k);   // stable lowercase tag, mirrors symKindName

struct CompletionItem {
    std::string    label;                              // shown AND inserted (no snippets in M4)
    CompletionKind kind = CompletionKind::Local;
    std::string    detail;                             // "int32", "fn Point midpoint(a: Point, b: Point)"
    std::string    container;                          // declaring type / namespace ("" for a local)
};

struct SignatureHelp  { std::string label;             // "midpoint(a: Point, b: Point) -> Point"
                        std::vector<SignatureParam> params;
                        int activeParam = -1; };       // an empty label means nothing callable is here

#endif // __KAMA_QUERY_H__
