#ifndef __KAMA_AST_H__
#define __KAMA_AST_H__

#include <iostream>
#include <cstdint>      // int8_t … uint64_t (not transitively available on all libcs, e.g. Windows UCRT)
#include <set>          // CompilationUnit::prunedNames
#include <type_traits>  // nodeCast
#include <typeinfo>
#include "kama.forward.h"
#include "kama.query.h"  // SrcRange — the per-segment spans of the `::`-separated name lists (M6 B3f)

enum SymbolType {
  UNDEFINED = 0,
  VARIABLE
};

class ASTNode {
public:
    int line;
    int column;
    // Source span end (one past the last column), captured at construction from the lexer's position (T3).
    // Like `line`/`column`, this is the lexer position at reduction time — approximate for multi-token
    // nodes (bison lookahead skew); precise per-node spans are refined where hover/rename need them.
    int endLine;
    int endColumn;
    // Built by the EMITTER, not the parser — a synthesized type node (`Chars`, `Split`, the `Optional<T>`
    // a fallible ctor returns) or a substituted/absolutized clone of one. Two things follow, and the
    // reference index (recordRef / recordNodeRef) relies on both:
    //   - it names no source text, so indexing its `line`/`column` would point a cursor at whatever
    //     happens to sit at the synth context's default position (line 1, column 1);
    //   - it is usually a TEMPORARY — `cType(std::make_shared<IdentifierNode>(…))` frees it at the end of
    //     the full expression — so storing its raw address outlives the node (a real use-after-free that
    //     crashed `kama check`/the language server on any file reaching such a site).
    // A parser-built node is owned by its CompilationUnit and outlives the emitter, so it is safe to index;
    // nothing the emitter invents is. Set via CEmitter::synthId(), and on every hand-made clone.
    bool synthesized = false;
    // 5b-B. An UNSUFFIXED integer literal too wide for `int32`, built at its natural width. Contextual
    // literal typing (D2a) says a literal takes its type from its destination and is `int32` only when
    // nothing constrains it — so this one is legal exactly where a destination claims it, and the flag is
    // how the emitter tells the two apart. A hand-off position governs it (CEmitter::governWideLiterals);
    // a unary minus claims it in the grammar; ungoverned, `emitExpression` reports it. Without the flag,
    // a literal's type would follow its MAGNITUDE — editing a constant could retype the expression around
    // it, which is the hazard the rule at makeUnsuffixedInt has always refused.
    bool wideUnsuffixed = false;
    // An UNSUFFIXED numeric literal of any magnitude (`5`, `0.5`, `4294967296`) — as opposed to `5i32`,
    // which is the author's explicit width. Generic inference DEFERS an unsuffixed literal: the typed
    // siblings bind `T` first and the literal is then retyped to it (the "literal is typed by its
    // destination" rule), whereas a suffixed one binds `T` eagerly. Set by the grammar at the literal.
    bool unsuffixed = false;
    explicit ASTNode(CodeGenContext& context);
    ASTNode(const ASTNode&) = default;                  // Copy constructor
    ASTNode(ASTNode&&) = default;                       // Move constructor
    ASTNode& operator=(const ASTNode&) & = default;     // Copy assignment operator
    ASTNode& operator=(ASTNode&&) & = default;          // Move assignment operator
    virtual ~ASTNode() {}                               // Destructor
    virtual SymbolType symbolType() { return SymbolType::UNDEFINED; }
};

class ExpressionNode : public virtual ASTNode {
public:
    explicit ExpressionNode(CodeGenContext& context) : ASTNode(context) { }
    virtual ~ExpressionNode() { }
};

class StatementNode : public virtual ASTNode {
public:
    explicit StatementNode(CodeGenContext& context) : ASTNode(context) { }
    virtual ~StatementNode() { }
};


class ExpressionStatementNode : public ExpressionNode, public StatementNode {
public:
    explicit ExpressionStatementNode(CodeGenContext& context) : ASTNode(context), ExpressionNode(context), StatementNode(context) { }
    virtual ~ExpressionStatementNode() { }
};

//------------------------------------------------------------------------------ 
//                              Compilation Unit 
//------------------------------------------------------------------------------

class CompilationUnit : public StatementNode {
public:
    SharedString name;
    SharedImportDeclarationList importDeclarationList;
    SharedStringList exportList;              // the module's public surface (`export { … };`)
    std::vector<SrcRange> exportListPos;      // one span per exportList entry (M6 B3f), or empty
    std::vector<SharedIdentifier> qualifiedIds;   // every `::`-qualified name outside the imports (KR-87)
    SharedStatementList codeDeclarationList;
    // Every `shared fn` this file declares (KR-395), kept here so the emitter reaches each one's `this.name` list
    // whatever became of the declaration around it.
    std::vector<std::shared_ptr<ClassMethodDeclarationNode>> sharedFns;
    // Where every `this` is written (KR-540): the query index gives each one the type of the member around it.
    std::vector<SrcRange> thisSites;
    // Names `@compileFor` dropped from codeDeclarationList — recorded HERE, on the unit, and not only on
    // the emitter that did the pruning. pruneInactiveDecls rewrites the decl list IN PLACE, so a second
    // emitter over the same unit (a cached unit reused across analyses: `kama lsp` per keystroke, `kama
    // check --each` per program) finds the decls already gone and would rebuild an EMPTY pruned set —
    // and then report a phantom "export list names `sort` but there is no such top-level declaration"
    // for a gated-but-exported decl. Pruning is idempotent under a fixed build-flag set (the cache key); this makes its
    // by-product idempotent too.
    std::set<std::string> prunedNames;
    std::set<std::string> prunedHostedNames;   // ...of them, those whose gate was `@compileFor(HOSTED)` alone (KR-341)
    // THE FILE GATE — `file @compileFor(FLAG);` on the unit's first line, or null for the usual file
    // with no gate. Read by the DRIVER (fileGateActive, kama.driver.cpp) before a unit is admitted to a
    // compilation at all, not by the emitter: a gated-out file must never reach analysis, which is the
    // whole point (its declarations may name types that do not exist on this target). The unit is still
    // PARSED — that is how the gate is read — so a syntax error in it is an error on every target.
    SharedAttributeList fileGate;
    // Every top-level declaration's attribute list that carries a `@compileFor`, as PARSED. Read by the
    // covering `kama check` (KR-54), which must see each gate the program contains — and must see it even
    // after pruneInactiveDecls ran, since that pass drops a gated-out decl from the list and REPLACES a kept
    // decl's attribute list with one that has no `@compileFor`. Holding the original list is what survives
    // both: the pass never mutates a list object, it only reassigns the pointer.
    std::vector<SharedAttributeList> declGates;
    bool declaresTests = false;                 // a `@test` function, as parsed (KR-747)
    std::vector<SharedStatement> heldTests;     // ...and the ones pruneInactiveDecls left out, for the next emitter to judge
    // ---- closure-pruning facts, harvested at PARSE time (kama.y `compilation_unit`) ----------------
    // A directory-module import loads only the files needed to satisfy its `{…}` symbol list, plus their
    // transitive intra-directory closure (closureOfModule, kama.driver.cpp). These three fields are what
    // that closure reads.
    //
    // Harvested at parse time, and NOT recomputed later, because both of the obvious later moments are
    // wrong: pruneInactiveDecls (kama.cemit.cpp) rewrites codeDeclarationList IN PLACE, and the parse
    // cache (kama.driver.cpp) hands the SAME unit back to a second analysis — `kama lsp` per keystroke,
    // `kama check --each` per program. Anything derived from the decl list after an emitter has run has
    // already lost every `@compileFor`-gated name, which would silently shrink the index and make a
    // program's unit set depend on its position in a batch. Written once, before any emitter exists.
    std::set<std::string> topLevelNames;   // every top-level DECLARED name — not just the `export` list,
                                           // so an import of a name a file kept private can say so.
    // Per-line source classification, harvested by the LEXER (kama.l MARK_LINE) and moved here at
    // reduction: bit 0 = a real token was produced on this line, bit 1 = a comment covered it. Indexed by
    // 1-based line. A line with both is CODE (the usual convention); a line with neither is blank. This is
    // what makes `kama stats` exact where a line counter guesses — a `//` inside a string never reaches
    // the comment rule, and a multi-line string's every line is marked code.
    std::vector<unsigned char> lineFlags;
    std::set<std::string> identTokens;     // every identifier-token spelling in this file, straight from
                                           // the lexer: a SUPERSET of the names it references, for asking
                                           // whether it can name one at all (`_usesSerde`, `_namesConversion`).
    bool spawnsFiber = false;              // holds a `spawn fiber` (kama.y): a program runs fibers only when one of
                                           // its units does, which is what defines KAMA_FIBERS (KR-3 step 6)
    int jobForm = 0;                       // the line of its first `parallel_for` or `spawn job` (kama.y), or 0: a program holding
                                           // one loads the job pool's file, which no `import` names (KR-3 decision 14)
    bool unprunable = false;               // holds a declaration with a program-wide effect and NO name to
                                           // reference it by, so no closure can reach it. See
                                           // harvestUnitFacts for the two kinds and why each is one.
    std::set<std::string> exposedNames;    // its top-level `expose fn`s: a reached dependency's are loaded whether or
                                           // not anything imports them, since its own C may call them (KR-437)
    CompilationUnit(CodeGenContext& context, SharedString name,
                    SharedImportDeclarationList importDeclarationList,
                    SharedStringList exportList,
                    SharedStatementList codeDeclarationList)
        : ASTNode(context)
        , StatementNode(context)
        , name(name)
        , importDeclarationList(importDeclarationList)
        , exportList(exportList)
        , codeDeclarationList(codeDeclarationList)
        { }
};


// `extern "<header.h>";` — emit a C `#include` for FFI.
class IncludeNode : public StatementNode {
public:
    SharedString header;   // the raw string, e.g. <stdlib.h> or math.h
    // `@compileFor(FLAG)` — the ONLY attribute legal here (an include has no body, so `@noheap`/
    // `@interrupt`/`@section` are meaningless on one). Read by pruneInactiveDecls, which drops the
    // whole node before emitIncludes walks the decl list, so a gated-out header emits no `#include`
    // and contributes no driver link hint.
    SharedAttributeList attributes;
    IncludeNode(CodeGenContext& context, SharedString header)
        : ASTNode(context),  StatementNode(context), header(header) { }
};

// `extern const T NAME;` — a C constant a header defines, a `static const` or a `#define` alike (KR-56). kama writes
// no value: a use emits the C name (or `@linkName`'s), and the build holds the constant to `T`'s size and kind.
class ExternConstNode : public StatementNode {
public:
    SharedIdentifier type;
    SharedIdentifier name;
    SharedAttributeList attributes;   // `@compileFor` / `@linkName`
    ExternConstNode(CodeGenContext& context, SharedIdentifier type, SharedIdentifier name)
        : ASTNode(context), StatementNode(context), type(type), name(name) { }
};

class UsingDeclarationNode : public StatementNode {
public:
    SharedIdentifier identifier;
    SharedIdentifier alias;
    UsingDeclarationNode(CodeGenContext& context, SharedIdentifier identifier)
        : ASTNode(context),  StatementNode(context), identifier(identifier) { }
    UsingDeclarationNode(CodeGenContext& context, SharedIdentifier identifier, SharedIdentifier alias)
        : ASTNode(context),  StatementNode(context), identifier(identifier), alias(alias) { }
};

// ONE ENTRY of a file's single `import { … };` block. **Every entry names a SYMBOL** — there is no
// whole-module import, so `a::b::X` is always symbol `X` of module `a::b`, with no ambiguity to resolve
// and nothing for the parser to defer:
//
//     import { std::collections::Map,       // -> bare `Map`
//              std::collections::Map as M,  // renamed
//              View };                      // a symbol of THIS file's own module: no scope to name
//
// Dropping the module form is what buys that. It cost 26 call sites and removed three things: the
// module-vs-symbol ambiguity (is `a::b::X` a module or a symbol? only a module map could say), the
// module ALIAS — `m::anything` is a qualified glob, and GOALS.md rejects globs for the unqualified case
// already — and the bare load, whose only real job was pulling in a module so its `extern "header.h"`
// seam registered. Importing any symbol of a module loads it, so that job survives with a name attached.
//
// `modulePath` = the `::`-segments before the name; `symbols` = the name, with an optional local alias
// (reusing UsingDeclarationNode's identifier+alias). An EMPTY `modulePath` is the same-module form: no
// scope, because a file's own module is the only candidate. `moduleAlias` is dead and stays null.
class ImportDeclarationNode : public StatementNode {
public:
    SharedStringList          modulePath;
    std::vector<SrcRange>     modulePathPos;   // one span per modulePath segment (M6 B3f), or empty
    SharedUsingDeclarationList symbols;
    SharedString              moduleAlias;     // always null now; kept while consumers are unwound
    ImportDeclarationNode(CodeGenContext& context, SharedStringList modulePath,
                          SharedUsingDeclarationList symbols, SharedString moduleAlias)
        : ASTNode(context), StatementNode(context)
        , modulePath(modulePath), symbols(symbols), moduleAlias(moduleAlias) { }
};

// Build one entry from `path [as alias]`: the last segment is the NAME and everything before it is the
// module. A single-segment path therefore yields an empty `modulePath`, which is the same-module form.
inline std::shared_ptr<ImportDeclarationNode>
makeImportEntry(CodeGenContext& context, SharedStringList path, SharedString alias)
{
    auto mod  = std::make_shared<StringList>();
    for (size_t i = 0; path && i + 1 < path->size(); ++i) mod->push_back((*path)[i]);
    auto syms = std::make_shared<UsingDeclarationList>();
    if (path && !path->empty()) {
        auto id = std::make_shared<IdentifierNode>(context, path->back());
        syms->push_back(alias ? std::make_shared<UsingDeclarationNode>(context, id,
                                    std::make_shared<IdentifierNode>(context, alias))
                              : std::make_shared<UsingDeclarationNode>(context, id));
    }
    return std::make_shared<ImportDeclarationNode>(context, mod, syms, SharedString());
}

//------------------------------------------------------------------------------ 
//                              Primitive Types
//------------------------------------------------------------------------------

class Int8Node : public ExpressionNode {
public:
    int8_t value;
    Int8Node(CodeGenContext& context, int8_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class Int16Node : public ExpressionNode {
public:
    int16_t value;
    Int16Node(CodeGenContext& context, int16_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class Int32Node : public ExpressionNode {
public:
    int32_t value;
    Int32Node(CodeGenContext& context, int32_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class Int64Node : public ExpressionNode {
public:
    int64_t value;
    Int64Node(CodeGenContext& context, int64_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class UInt8Node : public ExpressionNode {
public:
    uint8_t value;
    UInt8Node(CodeGenContext& context, uint8_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class UInt16Node : public ExpressionNode {
public:
    uint16_t value;
    UInt16Node(CodeGenContext& context, uint16_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class UInt32Node : public ExpressionNode {
public:
    uint32_t value;
    UInt32Node(CodeGenContext& context, uint32_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

// A `char` literal (`'a'`, `'\n'`, `'\u{1F600}'`) — holds the Unicode scalar value (codepoint).
// `char` is a distinct primitive backed by uint32_t; the value is the codepoint, not a UTF-8 byte.
class CharNode : public ExpressionNode {
public:
    uint32_t value;   // Unicode scalar value (codepoint)
    CharNode(CodeGenContext& context, uint32_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class UInt64Node : public ExpressionNode {
public:
    uint64_t value;
    UInt64Node(CodeGenContext& context, uint64_t value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class Float32Node : public ExpressionNode {
public:
    float value;
    Float32Node(CodeGenContext& context, float value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class Float64Node : public ExpressionNode {
public:
    double value;
    // An UNSUFFIXED literal is typed by its destination and by the other operand of an operator (D2a), so it also
    // carries the value it has as a `float32` — parsed from the source text, since rounding `value` again would be
    // a double rounding. Unused for a `f64`-suffixed literal.
    float value32 = 0.0f;
    Float64Node(CodeGenContext& context, double value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class StringNode : public ExpressionNode {
public:
    SharedString value;
    StringNode(CodeGenContext& context, SharedString value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

// A string interpolation `"a ${x} b ${y} c"` — an ordered alternation of literal PARTS and hole
// EXPRESSIONS, with the invariant `parts.size() == holes.size() + 1` (chunk, hole, chunk, …, chunk).
// Both lists are explicit so a Campaign-2 tagged string (`sql"…${x}…"`) is an ADDITIVE `tag` on the SAME
// node, not a reshape — an untagged interpolation is the "default tag" (write each hole into a Formatter).
// Lowers to a Formatter build: writeStr(part) then hole.format(ref f) per segment, then finish().
class InterpolatedStringNode : public ExpressionNode {
public:
    std::vector<SharedString> parts;        // literal chunks — always holes.size()+1 of them
    std::vector<SharedExpression> holes;    // interpolated hole expressions (identifier/member/index)
    std::vector<SharedString> specs;        // per-hole format spec (`${x:.2}`), parallel to holes; null = no spec
    SharedString tag;                       // Campaign 2: the tag name, or null for a plain interpolation
    InterpolatedStringNode(CodeGenContext& context) : ASTNode(context), ExpressionNode(context) { }
};

class BooleanNode : public ExpressionNode {
public:
    bool value;
    BooleanNode(CodeGenContext& context, bool value) : ASTNode(context),  ExpressionNode(context), value(value) { }
};

class NullNode : public ExpressionNode {
public:
    NullNode(CodeGenContext& context) : ASTNode(context),  ExpressionNode(context) { }
};

//------------------------------------------------------------------------------ 
//                              Basic Identification
//------------------------------------------------------------------------------

#define IDENTIFIER_NONE_VAL 0
#define IDENTIFIER_INT8_VAL 1
#define IDENTIFIER_INT16_VAL 2
#define IDENTIFIER_INT32_VAL 3
#define IDENTIFIER_INT64_VAL 4
#define IDENTIFIER_UINT8_VAL 5
#define IDENTIFIER_UINT16_VAL 6
#define IDENTIFIER_UINT32_VAL 7
#define IDENTIFIER_UINT64_VAL 8
#define IDENTIFIER_BOOL_VAL 9
#define IDENTIFIER_FLOAT32_VAL 10
#define IDENTIFIER_FLOAT64_VAL 11
#define IDENTIFIER_STRING_VAL 12
#define IDENTIFIER_VOID_VAL 13
#define IDENTIFIER_CHAR_VAL 14
// The two PLATFORM-VARYING integral types (`ptrdiff_t`/`size_t`). APPENDED deliberately: four range
// checks in kama.cemit.cpp read this block as an ordered span (`INT8..UINT64` = "an integer",
// `INT8..CHAR` = "a scalar"), and inserting these in the middle would have silently widened all four.
// Appending keeps every span meaning what it meant; each site that should also cover a size type names
// them explicitly instead.
#define IDENTIFIER_ISIZE_VAL 15
#define IDENTIFIER_USIZE_VAL 16
// The C ABI elements (0.9.232), appended for the same reason: OUTSIDE every span above. `cchar` is opaque
// (a C `char`, legal only inside a raw pointer); `clong`/`culong` are target-width integers like the two
// size types and are named explicitly at each site that admits those.
#define IDENTIFIER_CCHAR_VAL 17
#define IDENTIFIER_CLONG_VAL 18
#define IDENTIFIER_CULONG_VAL 19


class IdentifierNode : public ExpressionNode {
public:
    int builtInVal;
    SharedString value;
    SharedStringList qualifier;
    std::vector<SrcRange> qualifierPos;  // one span per qualifier segment (M6 B3f), or empty
    SharedIdentifier genericArg;   // element type for Coll<T> (a full type); == genericArgs[0]
    SharedIdentifierList genericArgs;  // all type args for Pair<A,B> etc.; genericArg mirrors [0]
    // How many leading `genericArgs` entries came from `<…>`; the rest came from `#(…)`. The parser
    // MERGES the two lists (types first, values last) so every consumer keeps reading one vector, and
    // this is the only thing that merge would otherwise lose — which group an argument was written in.
    // ⚠️ -1 means "not written in source": a node the emitter synthesized (the `Mask` partner of a
    // `Simd`, an inferred instantiation) has no groups, and every arity check treats it as complete.
    int nTypeArgs = -1;
    SharedIdentifierList bounds;       // when this node is a type-PARAMETER (`K` in `<K: I + J>`),
                                       // its contract bounds [I, J]; empty/unset otherwise.
    bool isComptimeParam = false;         // comptime PARAMETER (`const N: int`) — a value, not a type
    // KR-395: `this` written in a `shared fn`, where it is the caller's `Shared`: this node names the hidden local
    // that holds it (KAMA_THIS_HANDLE), so every rule a `Shared` local has is the rule `this` has.
    bool thisHandle = false;
    // KR-532 (decision 7's second part): this `const<X>` came in through a type parameter, `const T` with `T` bound to
    // `X`, and keeps `X` as bound. One spelled over a type is deep (`const Shared<Pane>` is `const Shared<const Pane>`);
    // through `T` the two forms are never one type, as Javari's `readonly T` is its own. Only the emitter sets it.
    bool constViaParam = false;
    // The declared integral type of that parameter (`int32` in `const N: int32`). Carried because the
    // param is READ as a value in the body: a bare literal would be a C `int`, so `const N: uint32` or
    // `int8` would promote and compare differently from a real local of the type the author wrote.
    SharedIdentifier comptimeType;
    // `<T is This>` on a `type contract` — the parameter is PINNED to the implementing type. `is` is an
    // identity constraint, which is why it is not a `bounds` entry: a bound list holds contracts, and
    // admitting a non-contract there would need an exception plus a hand-rejection of `This + Contract`.
    // `pin` is the operand as written (only `This` is accepted today; the slot leaves room for more).
    SharedIdentifier pin;
    int  bareDefault = 0;              // `implements Copyable(bare: give|copy)` — the contract-parameter token (GIVE/COPY), 0=unset
    // `implements C when [P1: B1, P2: B2, …]` — the gate's per-condition type-param names + required
    // contracts (index-aligned). Empty = unconditional. Multiple = AND (the impl holds only when all do).
    SharedIdentifierList whenParams;
    SharedIdentifierList whenBounds;
    SharedExpression constArgValue;    // comptime ARGUMENT that is a literal (`4` in `Fixed<T,4>`)
    SharedString constReader;          // the type whose declaration this `Type::NAME` is written in (KR-93); null elsewhere
    SharedIdentifier defaultArg;       // type-PARAMETER default (`H: BuildHasher = DefaultHasher`) — the default type; null if none
    SharedString argName;              // use-site type-ARGUMENT named override (`A:` in `Map<int32, A: Arena>`); null = positional
    // `Box::<int32>::tag()` — type args riding the QUALIFIER (the owning type), not this name. Distinct
    // from `genericArgs`, which on a called name means the CALLEE's own type args (`deserialize::<T>()`).
    // `qualifier` is a StringList of bare segments and has nowhere to put them, so they live here.
    SharedIdentifierList qualifierGenericArgs;
    void setQualifier(SharedStringList qualifier){ this->qualifier = qualifier; }
    // The file this name was parsed from: its CompilationUnit's `name`, the same string. The query index files a reference
    // under the unit that holds its name, whichever unit the walk was in when it resolved it (KR-540).
    const std::string* file = nullptr;

    // A name the source spells takes its token's span, not the span of the rule that built it (CodeGenContext::tokenSpans).
    IdentifierNode(CodeGenContext& context, SharedString value, int builtInVal = IDENTIFIER_NONE_VAL)
        : ASTNode(context),  ExpressionNode(context), builtInVal(builtInVal), value(value), qualifier( std::make_shared<StringList>() ), genericArg( SharedIdentifier() ) { takeTokenSpan(context); }
    IdentifierNode(CodeGenContext& context, SharedString value, SharedStringList qualifier)
        : ASTNode(context),  ExpressionNode(context), builtInVal(IDENTIFIER_NONE_VAL), value(value), qualifier(qualifier), genericArg( SharedIdentifier() ) { takeTokenSpan(context); }
    // Coll<T>: the generic argument is a full type (IdentifierNode), so primitives
    // (List<int32>) and class element types (List<Point>) both work.
    IdentifierNode(CodeGenContext& context, SharedString value, SharedStringList qualifier, SharedIdentifier genericArg)
        : ASTNode(context),  ExpressionNode(context), builtInVal(IDENTIFIER_NONE_VAL), value(value), qualifier(qualifier), genericArg(genericArg) { takeTokenSpan(context); }
private:
    void takeTokenSpan(CodeGenContext& context);
};

// KR-532: `const X` written as a type argument (`UnsafePtr<const int32>`) is carried as STRUCTURE, the node `const<X>`,
// so every clone and substitution of a type keeps it without being told to; a flag would have to be copied at each.
// `const` is a reserved word, so no declared type can be named by that node.
inline bool isConstTypeArg(const SharedIdentifier& t) { return t && t->value && *t->value == "const" && t->genericArg; }
SharedIdentifier makeConstTypeArg(CodeGenContext& context, SharedIdentifier of);

//------------------------------------------------------------------------------ 
//                              Modifiers
//------------------------------------------------------------------------------

class ModifierNode : public ExpressionNode {
public:
    SharedString value;
    SharedIdentifierList targets;
    SharedArgumentList args;   // `virtual(maxDepth: 2)` — the extension budget; null for a bare modifier
    ModifierNode(CodeGenContext& context, SharedString value)
        : ASTNode(context),  ExpressionNode(context), value(value), targets( std::make_shared<IdentifierList>() ) { }
    ModifierNode(CodeGenContext& context, SharedString value, SharedIdentifierList targets)
        : ASTNode(context),  ExpressionNode(context), value(value), targets(targets) { }
    ModifierNode(CodeGenContext& context, SharedString value, SharedArgumentList args)
        : ASTNode(context),  ExpressionNode(context), value(value), targets( std::make_shared<IdentifierList>() ), args(args) { }
};

//------------------------------------------------------------------------------ 
//                              Functions
//------------------------------------------------------------------------------

class FunctionDeclarationNode : public StatementNode {
public:
    SharedModifier modifier; // Only extern
    SharedIdentifier returnType;
    SharedIdentifier name;
    SharedParameterList parameters;
    SharedBlock block;
    SharedStringList typeParams;   // <T, ...> — generic fn; empty for non-generic
    SharedIdentifierList typeParamIds;   // each param's DECLARING name node, parallel to typeParams (KR-134: the index)
    SharedBoundsList typeBounds;   // contract bounds parallel to typeParams (empty entry = unbounded)
    SharedIdentifierList typePins; // `<T is This>` identity pin parallel to typeParams; null entry = unpinned
    SharedStringList comptimeParams;  // names of comptime params (`const N: int`); subset of typeParams order
    SharedIdentifierList constTypes; // each const param's declared integral type, PARALLEL TO typeParams (null entry = a type param)
    bool isRef = false;            // `fn ref T …` — returns a PLACE (a T*), deref'd at the caller (mirrors the method form)
    bool isConstRef = false;       // `fn const ref T …` — the place is READ-ONLY (a `T const*`); implies isRef
    bool isComptime = false;       // `comptime fn …` — a compile-time-only function (const-eval 6b-3); never emitted as C
    bool isConstSig = false;       // `const fnptr …` — every method bound to the signature is a `const fn` (KR-534)
    bool isUnsafe = false;         // `unsafe fn …` — the BODY may touch raw memory (C#'s meaning). Calling one is free.
    SharedAttributeList attributes; // `@interrupt`/`@section(".x")` (null when none) — MCU codegen attributes
    FunctionDeclarationNode(CodeGenContext& context,  SharedModifier modifier, SharedIdentifier returnType, SharedIdentifier name,
                            SharedParameterList parameters, SharedBlock block, SharedStringList typeParams = SharedStringList() )
        : ASTNode(context),  StatementNode(context)
        , modifier(modifier)
        , returnType(returnType)
        , name(name)
        , parameters(parameters)
        , block(block)
        , typeParams(typeParams) { }
};

class FunctionParameterNode : public ExpressionNode {
public:
    SharedModifier modifier;
    SharedIdentifier type;
    SharedIdentifier identifier;
    bool isConst = false;   // `const [ref] T x` — immutable param
    bool isHardware = false; // `hardware UnsafePtr<T> x` — MMIO register pointer, emits `volatile T*`
    FunctionParameterNode(CodeGenContext& context, SharedModifier modifier, SharedIdentifier type, SharedIdentifier identifier)
        : ASTNode(context),  ExpressionNode(context), modifier(modifier), type(type), identifier(identifier) { }
};

//------------------------------------------------------------------------------ 
//                              Statements
//------------------------------------------------------------------------------

class BlockNode : public StatementNode {
public:
    SharedStatementList statements;
    BlockNode(CodeGenContext& context, SharedStatementList statements)
        : ASTNode(context),  StatementNode(context), statements(statements) { }
};

// `unsafe { ... }` — a scoped block inside which raw pointer index/store is
// permitted. The single, explicit, greppable unsafe surface of the language.
// `asm("...")` — inline assembly (MCU step 6a). Statement-only; requires an enclosing `unsafe fn`.
// Lowers to `__asm__ __volatile__(<text> : : : "memory")` — always volatile + a full compiler memory
// barrier (so `cpsid i`/`dsb`/`dmb` are correct by default). One literal operand; no interpolation.
class AsmNode : public StatementNode {
public:
    SharedString code;   // the raw asm text (a STRING_LITERAL value); C-escaped at emit
    AsmNode(CodeGenContext& context, SharedString code)
        : ASTNode(context),  StatementNode(context), code(code) { }
};

// `scope { ... }` — a structured-concurrency block (M4). It owns the isolates `spawn`ed inside it and
// JOINS them all at the closing brace, BEFORE any local destructor runs (join-before-drop). That ordering
// is the whole point: it makes a child that borrows an enclosing local sound with no lifetime inference.
// Statement-only (unlike IsolateNode); the emitter lowers it like a scoped block with a join barrier.
class ScopeNode : public StatementNode {
public:
    SharedStatement body;   // a BlockNode
    ScopeNode(CodeGenContext& context, SharedStatement body)
        : ASTNode(context),  StatementNode(context), body(body) { }
};

// One `<host> as <alias>` pair of a `borrow`. The host is an EXPRESSION, not an identifier, because
// the common stdlib shape mints from a field (`borrow this.buf as b`) — an identifier-only node (which
// is what UsingDeclarationNode is) cannot spell that. It is still restricted to a *place* at emit time;
// the grammar accepts `primary_expression` so that a non-place host is rejected with a sentence rather
// than a bison syntax error.
class BorrowBindingNode : public ASTNode {
public:
    SharedExpression host;
    SharedIdentifier alias;
    BorrowBindingNode(CodeGenContext& context, SharedExpression host, SharedIdentifier alias)
        : ASTNode(context), host(host), alias(alias) { }
};

// `borrow a as x, b as y { … }` — the lexical window a view is minted into. Purely lexical: zero
// codegen beyond the block and the alias initializers, zero runtime cost.
class BorrowNode : public StatementNode {
public:
    SharedBorrowBindingList bindings;
    SharedStatement body;   // a BlockNode — the braces are the window, so they are mandatory
    BorrowNode(CodeGenContext& context, SharedBorrowBindingList bindings, SharedStatement body)
        : ASTNode(context),  StatementNode(context), bindings(bindings), body(body) { }
};

// `isolate worker(p: give x)` — spawn a top-level fn on a fresh OS thread with a MOVED-in argument bundle.
// Both a STATEMENT (`isolate worker(...);` — fused spawn+join) and an EXPRESSION (`Isolate h = isolate
// worker(...);` — spawn now, returning an RAII handle whose drop=join): hence ExpressionStatementNode.
// `call` is the whole InvocationNode; the emitter validates the callee is a bare top-level fn (no receiver
// → no env capture → shared-nothing) and reuses the `give` move machinery so post-spawn use is an error.
class IsolateNode : public ExpressionStatementNode {
public:
    SharedExpression call;   // an InvocationNode
    SharedExpression stack;  // `spawn(stack: n) f(…)` — the isolate's stack in bytes; null = the stated default
    bool fiber = false;      // `spawn fiber f(…)` — a fiber on this isolate's scheduler, not an isolate (KR-3)
    bool job = false;        // `spawn job f(…)` — a job on the process's pool, a child of its `scope` (KR-3 step 3)
    IsolateNode(CodeGenContext& context, SharedExpression call)
        : ASTNode(context),  ExpressionStatementNode(context), call(call) { }
};

class VariableDeclarator : public StatementNode {
public:
    SharedIdentifier name;
    SharedExpression initializer;
    VariableDeclarator(CodeGenContext& context, SharedIdentifier name, SharedExpression initializer)
        : ASTNode(context),  StatementNode(context), name(name), initializer(initializer) { }
};

class ConstVariableDeclarator : public StatementNode {
public:
    SharedIdentifier name;
    SharedExpression initializer;
    ConstVariableDeclarator(CodeGenContext& context, SharedIdentifier name, SharedExpression initializer)
        : ASTNode(context),  StatementNode(context), name(name), initializer(initializer) { }
};

class LocalVariableDeclaration : public StatementNode {
public:
    SharedIdentifier type;
    SharedVariableDeclaratorList variables;
    // `slot T x;` — storage that holds NO value yet. Illegal to read, call on, or pass by value until it
    // is definitely assigned, and an unassigned slot has NO destructor emitted ("drop only if live",
    // proven statically instead of defended against with a runtime niche check).
    bool isSlot = false;
    LocalVariableDeclaration(CodeGenContext& context, SharedIdentifier type, SharedVariableDeclaratorList variables)
        : ASTNode(context),  StatementNode(context), type(type), variables(variables) { }
    virtual SymbolType symbolType() { return SymbolType::VARIABLE; }
};

// A module-level `static T name = const-expr;` (MCU campaign step 1). Per-isolate by construction —
// lowered `static KAMA_ISOLATE_LOCAL T …`. Reuses VariableDeclarator; const-init + value/UnsafePtr/InlineArray
// legality are enforced semantically in the emitter (there is no grammar-level const check).
class ModuleVariableDeclaration : public StatementNode {
public:
    SharedIdentifier type;
    SharedVariableDeclaratorList variables;
    bool isHardware = false;    // `static hardware T name` — MMIO/ISR static, emits `volatile T`
    bool isComptime = false;    // `comptime T NAME = <expr>` (6b-2) — a named compile-time constant (immutable, folded)
    SharedAttributeList attributes; // `@section(".x")` (null when none) — linker-section placement
    ModuleVariableDeclaration(CodeGenContext& context, SharedIdentifier type, SharedVariableDeclaratorList variables)
        : ASTNode(context),  StatementNode(context), type(type), variables(variables) { }
    virtual SymbolType symbolType() { return SymbolType::VARIABLE; }
};

class ConstLocalVariableDeclaration : public StatementNode {
public:
    SharedIdentifier type;
    SharedConstVariableDeclaratorList variables;
    bool isComptime = false;    // `comptime T NAME = <expr>` (6b-2) — explicit compile-time local (vs plain `const`)
    ConstLocalVariableDeclaration(CodeGenContext& context, SharedIdentifier type, SharedConstVariableDeclaratorList variables)
        : ASTNode(context),  StatementNode(context), type(type), variables(variables) { }
};

class IfNode : public StatementNode {
public:
    SharedExpression booleanExpression;
    SharedStatement ifStatement;
    SharedStatement elseStatement;
    IfNode(CodeGenContext& context,  SharedExpression booleanExpression, SharedStatement ifStatement, SharedStatement elseStatement)
        : ASTNode(context),  StatementNode(context)
        , booleanExpression(booleanExpression)
        , ifStatement(ifStatement)
        , elseStatement(elseStatement) { }
};

class WhileNode : public StatementNode {
public:
    SharedExpression booleanExpression;
    SharedStatement whileStatement;
    WhileNode(CodeGenContext& context,  SharedExpression booleanExpression, SharedStatement whileStatement)
        : ASTNode(context),  StatementNode(context)
        , booleanExpression(booleanExpression)
        , whileStatement(whileStatement) {}
};

class DoWhileNode : public StatementNode {
public:
    SharedExpression booleanExpression;
    SharedStatement doWhileStatement;
    DoWhileNode(CodeGenContext& context,  SharedExpression booleanExpression, SharedStatement doWhileStatement)
        : ASTNode(context),  StatementNode(context)
        , booleanExpression(booleanExpression)
        , doWhileStatement(doWhileStatement) {}
};

class ForNode : public StatementNode {
public:
    SharedStatementList initializerStatements;
    SharedExpression booleanExpression;
    SharedStatementList iteratorStatements;
    SharedStatement body;
    ForNode(CodeGenContext& context,  SharedStatementList initializerStatements, 
            SharedExpression booleanExpression, 
            SharedStatementList iteratorStatements,
            SharedStatement body)
    : ASTNode(context),  StatementNode(context)
    , initializerStatements(initializerStatements)
    , booleanExpression(booleanExpression)
    , iteratorStatements(iteratorStatements)
    , body(body) {}
};

class ForEachNode : public StatementNode {
public:
    SharedIdentifier type;
    SharedIdentifier name;
    SharedExpression expression;
    SharedStatement body;
    bool isRef = false;   // `foreach (ref T e in …)` — bind each element by place (mutable, in-place)
    bool isConstRef = false;   // `foreach (const ref T e in …)` — by place, READ-ONLY (isRef is set too: it is a place)
    bool isConst = false;      // `foreach (const T e in …)` — a copy, held as a `const` local holds one
    ForEachNode(CodeGenContext& context,  SharedIdentifier type,
                SharedIdentifier name,
                SharedExpression expression,
                SharedStatement body)
    : ASTNode(context),  StatementNode(context)
    , type(type)
    , name(name)
    , expression(expression)
    , body(body) {}
};

// `parallel_for (ref T e in coll) { ... }` — disjoint-slice data-parallel loop (M6.3). Splits `coll` into
// K non-overlapping sub-Views, one per worker isolate, mutating each in place, and joins them ALL at the
// closing brace (self-joining barrier). Statement-only, like ScopeNode. An element binding is always `ref` or
// `const ref` (the grammar forces it), so no isRef flag is needed; a chunk binding is a view (bindsChunk). The
// emitter hoists the body into a synthesized worker fn, threading captured outer locals in as `ref` params.
class ParallelForNode : public StatementNode {
public:
    SharedIdentifier type;         // element T
    SharedIdentifier name;         // loop binding `e`
    SharedExpression expression;   // the View<T> or a contiguous container exposing .view()
    SharedStatement  body;         // a BlockNode (its braces are the join barrier — unless deferJoin)
    // `parallel_spawn` rather than `parallel_for`. Same lowering, three differences, and they are what
    // make it a pool instead of a fork/join: K is `length()` EXACTLY (one isolate per element, never
    // `min(cores, len)` — a cap would run several per isolate sequentially, and a long-lived worker that
    // blocks would then never start), and the JOIN belongs to the enclosing `scope { }`, so the children
    // run alongside the statements after it. `parallel_for` cannot express a pool for that second reason:
    // it joins at its own brace, so nothing can run concurrently with it.
    bool deferJoin = false;
    // `parallel_for (const ref T e in c, …)` — every worker READS its slice through `view()`, never writes it.
    bool isConstRef = false;
    // `parallel_for (View<T> part in c, …)` — the body runs once per CHUNK, with `type` the chunk's view rather than an
    // element (KR-3 decision 16). Whether it writes is the view's kind, which only the emitter can resolve (parforReads).
    bool bindsChunk = false;
    // `parallel_for (ref T e in c, chunks: N)` — how many pieces to split the elements into. MANDATORY on
    // `parallel_for` and FORBIDDEN on `parallel_spawn`, whose count is the container's length. There is no
    // default: kama has no optional parameters, so a built-in must not have one either, and the old
    // implicit `min(cores, length)` is now written out as `chunks: cpuCount()`.
    SharedExpression chunks;
    SharedExpression stack;   // `, stack: n` — each worker's stack in bytes; null = the stated default
    ParallelForNode(CodeGenContext& context, SharedIdentifier type,
                    SharedIdentifier name,
                    SharedExpression expression,
                    SharedStatement body,
                    bool deferJoin = false,
                    SharedExpression chunks = nullptr)
    : ASTNode(context),  StatementNode(context)
    , type(type)
    , name(name)
    , expression(expression)
    , body(body)
    , deferJoin(deferJoin)
    , chunks(chunks) {}
};

class BreakNode : public StatementNode {
public:
    BreakNode(CodeGenContext& context) : ASTNode(context),  StatementNode(context) { }
};

class ContinueNode : public StatementNode {
public:
    ContinueNode(CodeGenContext& context) : ASTNode(context),  StatementNode(context) { }
};

class ReturnNode : public StatementNode {
public:
    SharedExpression expression;
    ReturnNode(CodeGenContext& context, SharedExpression expression) : ASTNode(context),  StatementNode(context), expression(expression) { }
};

//------------------------------------------------------------------------------ 
//                              Expressions
//------------------------------------------------------------------------------

class MemberAccessNode : public ExpressionNode {
public:
    SharedIdentifier identifier;
    SharedExpression expression;
    SharedIdentifier classType;
    // KR-395: `this.name` in a `shared fn`. A member reaches the object, as in any method, unless the handle itself
    // has a method of that name (`this.downgrade()`). Only the emitter knows std's `Shared`, so both receivers are
    // kept and CEmitter::bindSharedThis points `expression` at one of them before any body is read.
    SharedExpression objectThis, handleThis;
    bool called = false;   // the callee of an invocation: only a call can reach a method of the handle
    void splitSharedThis(CodeGenContext& context);
    MemberAccessNode(CodeGenContext& context, SharedIdentifier identifier, SharedExpression expression)
        : ASTNode(context),  ExpressionNode(context)
        , identifier(identifier)
        , expression(expression) { splitSharedThis(context); }
    MemberAccessNode(CodeGenContext& context, SharedIdentifier identifier, SharedIdentifier classType)
        : ASTNode(context),  ExpressionNode(context)
        , identifier(identifier)
        , classType(classType) { }
};

class ArgumentNode : public ExpressionNode {
public:
    SharedIdentifier name;
    SharedModifier modifier;
    SharedExpression expression;
    ArgumentNode(CodeGenContext& context, SharedIdentifier name, SharedModifier modifier, SharedExpression expression)
        : ASTNode(context),  ExpressionNode(context)
        , name(name)
        , modifier(modifier)
        , expression(expression) { }
};

// `@name` / `@name(args)` — a declaration attribute (serialization metadata + codegen trigger), attached to
// a type declaration or a field. `args` reuses ArgumentNode: a BARE entry (`@generate(Serializable)`) carries
// its identifier in `name` with a null `expression`; a NAMED entry (`@field(name: "wire")`) carries the key
// in `name` and the value in `expression`.
class AttributeNode : public ExpressionNode {
public:
    SharedString name;
    SharedArgumentList args;
    AttributeNode(CodeGenContext& context, SharedString name, SharedArgumentList args)
        : ASTNode(context),  ExpressionNode(context)
        , name(name)
        , args(args) { }
};

// `give x` (move; source consumed) / `copy x` (duplicate). The explicit hand-off
// marker that rides a NAMED value; a fresh rvalue never needs one.
class HandoffNode : public ExpressionNode {
public:
    bool             isGive;   // true = give (move), false = copy
    SharedExpression value;
    HandoffNode(CodeGenContext& context, bool isGive, SharedExpression value)
        : ASTNode(context), ExpressionNode(context), isGive(isGive), value(value) { }
};

class ElementAccessNode : public ExpressionNode {
public:
    SharedIdentifier identifier;
    SharedExpression expression;
    SharedExpressionList expressionlist;
    ElementAccessNode(CodeGenContext& context, SharedIdentifier identifier, SharedExpressionList expressionlist)
        : ASTNode(context),  ExpressionNode(context)
        , identifier(identifier)
        , expressionlist(expressionlist) { }
    ElementAccessNode(CodeGenContext& context, SharedExpression expression, SharedExpressionList expressionlist)
        : ASTNode(context),  ExpressionNode(context)
        , expression(expression)
        , expressionlist(expressionlist) { }
};

// A fixed-array value literal used to initialize a `Fixed<T,N>`: `[a, b, c]` (elements) or
// `[v; N]` (fill: value repeated N times).
class ArrayLiteralNode : public ExpressionNode {
public:
    SharedExpressionList elements;   // `[a, b, c]` — the elements; null for the fill form
    SharedExpression fillValue;      // `[v; N]` — the repeated value
    SharedExpression fillCount;      // `[v; N]` — the count N (a constant expr)
    ArrayLiteralNode(CodeGenContext& context, SharedExpressionList elements)
        : ASTNode(context), ExpressionNode(context), elements(elements) { }
    ArrayLiteralNode(CodeGenContext& context, SharedExpression fillValue, SharedExpression fillCount)
        : ASTNode(context), ExpressionNode(context), fillValue(fillValue), fillCount(fillCount) { }
};

class ThisAccessNode : public ExpressionNode {
public:
    bool given = false;   // `give this` — inside a consuming method (`give fn`) it is the receiver's VALUE, `(*self)`
    ThisAccessNode(CodeGenContext& context) : ASTNode(context),  ExpressionNode(context) { }
};

// `base` in `base.f` and `base.m()`: `this`, seen as its base type. The base part is embedded at offset 0, so this is
// an upcast of the receiver, and every rule that asks a question of `this` asks it here (KR-647): the `const`
// receiver, the drop of a field's old value, two arguments that overlap, a window's host. Only the class its members
// are looked up in differs (CEmitter::thisView). `base` is never written alone, so this is only ever an object.
class BaseThisNode : public ThisAccessNode {
public:
    BaseThisNode(CodeGenContext& context) : ASTNode(context), ThisAccessNode(context) { }
};

// KR-395: what a `shared fn`'s hidden local is built from: the handle the caller called through, rebuilt from the
// object's address. A fresh `Shared<This>` to the emitter, and never written in source.
class ThisHandleNode : public ExpressionNode {
public:
    ThisHandleNode(CodeGenContext& context) : ASTNode(context),  ExpressionNode(context) { synthesized = true; }
};

// `base[…]`, which the grammar admits so that the emitter can refuse it in a sentence. (`base.f` is a member of a
// BaseThisNode.)
class BaseAccessNode : public ExpressionNode {
public:
    SharedExpressionList expressionlist;
    BaseAccessNode(CodeGenContext& context, SharedExpressionList expressionlist) : ASTNode(context),  ExpressionNode(context), expressionlist(expressionlist) { }
};

class SimpleUnaryExpressionNode : public ExpressionNode {
public:
    int token;
    SharedExpression expression;
    SimpleUnaryExpressionNode(CodeGenContext& context, int token, SharedExpression expression) 
        : ASTNode(context),  ExpressionNode(context), token(token), expression(expression) { }
};

// `cast<T>(expr)` — a VALUE conversion, which is why a runtime value that does not fit `T` traps rather
// than truncating. The two flags are the escapes, and they share this node because all three verbs lower
// to the same C cast and differ only in the check around it:
//   isTruncate  `truncate<T>(expr)` — keep the low bits (a narrowing target only), no check
//   isTry       `try cast<T>(expr)` — `Optional<T>`: `None` instead of the trap
class CastNode : public ExpressionNode {
public:
    SharedIdentifier type;
    SharedExpression unaryExpression;
    bool isTruncate = false;
    bool isTry = false;
    CastNode(CodeGenContext& context, SharedIdentifier type, SharedExpression unaryExpression)
        : ASTNode(context),  ExpressionNode(context)
        , type(type)
        , unaryExpression(unaryExpression) { }
};

// `bitcast<T>(expr)` — a same-size *reinterpret* of a numeric scalar's bits (e.g. `bitcast<uint32>(f)`
// exposes a `float32`'s IEEE-754 bits). Unlike `cast<T>` (a value conversion) it changes no bits; source
// and target must be equal-width numeric scalars (`intN`/`uintN`/`floatN`). Lowers to a no-UB union
// type-pun (ISO C11 §6.5.2.3). Mirrors `CastNode`'s shape.
class BitcastNode : public ExpressionNode {
public:
    SharedIdentifier type;
    SharedExpression unaryExpression;
    BitcastNode(CodeGenContext& context, SharedIdentifier type, SharedExpression unaryExpression)
        : ASTNode(context),  ExpressionNode(context)
        , type(type)
        , unaryExpression(unaryExpression) { }
};

// `expr.as<T>()` — Model C runtime downcast of a boxed poly-dispatch error (an `Owned<Error>` or a borrowing
// `Error`) to a concrete implementing enum `T`. Yields `Optional<T>`: `Some(<the enum by value>)` if the
// box's vtbl is `T`'s, else `None` (a vtbl-pointer compare — no type-id table). Borrows the operand (peek +
// copy-out), so the operand stays valid on the `None` branch.
class AsDowncastNode : public ExpressionNode {
public:
    SharedExpression operand;
    SharedIdentifier type;
    AsDowncastNode(CodeGenContext& context, SharedExpression operand, SharedIdentifier type)
        : ASTNode(context),  ExpressionNode(context)
        , operand(operand)
        , type(type) { }
};

// `sizeof(T)` / `alignof(T)` — the compile-time byte size / alignment of a type, a `usize`
// (lowers to C `sizeof(cType)` / `_Alignof(cType)`).
class SizeofNode : public ExpressionNode {
public:
    SharedIdentifier type;
    bool isAlign = false;   // `alignof(T)` rather than `sizeof(T)`
    SizeofNode(CodeGenContext& context, SharedIdentifier type)
        : ASTNode(context),  ExpressionNode(context), type(type) { }
};

// COMPILER-INTERNAL zero-initialization of a type (lowers to the C compound literal `(T){0}`). It has
// NO grammar rule — the serialization deserialize codegen splices it into a synthesized `deserialize`
// (bypass-ctor construction: zero the struct, then populate fields). Never user-writable, so no one can
// hand-craft a half-initialized resource; see kama.driver.cpp `injectZeroInitForDeserialize`.
class ZeroValueNode : public ExpressionNode {
public:
    SharedIdentifier type;
    ZeroValueNode(CodeGenContext& context, SharedIdentifier type)
        : ASTNode(context),  ExpressionNode(context), type(type) { }
};

class BinaryExpressionNode : public ExpressionNode {
public:
    mutable signed char isLiteralMemo = -1;   // isLiteralExpr's answer, which a `1 + 1 + …` chain would redo per link
    mutable signed char isUnsuffixedMemo = -1;   // and isUnsuffixedLiteralExpr's
    int token;
    SharedExpression LHS;
    SharedExpression RHS;
    BinaryExpressionNode(CodeGenContext& context, int token, SharedExpression LHS, SharedExpression RHS)
        : ASTNode(context),  ExpressionNode(context), token(token), LHS(LHS), RHS(RHS) { }
};

class LogicalAndOrNode : public ExpressionNode {
public:
    int token;
    SharedExpression LHS;
    SharedExpression RHS;
    LogicalAndOrNode(CodeGenContext& context, int token, SharedExpression LHS, SharedExpression RHS)
        : ASTNode(context),  ExpressionNode(context), token(token), LHS(LHS), RHS(RHS) { }
};

class TernaryExpressionNode : public ExpressionNode {
public:
    SharedExpression condition;
    SharedExpression LHS;
    SharedExpression RHS;
    TernaryExpressionNode(CodeGenContext& context, SharedExpression condition, SharedExpression LHS, SharedExpression RHS)
        : ASTNode(context),  ExpressionNode(context), condition(condition), LHS(LHS), RHS(RHS) { }
};

//------------------------------------------------------------------------------ 
//                              Statement Expressions
//------------------------------------------------------------------------------

class AssignmentNode : public ExpressionStatementNode {
public:
    SharedExpression unaryExpression;
    int token;
    SharedExpression expression;
    AssignmentNode(CodeGenContext& context, SharedExpression unaryExpression, int token, SharedExpression expression)
        : ASTNode(context),  ExpressionStatementNode(context)
        , unaryExpression(unaryExpression)
        , token(token)
        , expression(expression) { }
    virtual ~AssignmentNode(){}
};

class ObjectCreationNode : public ExpressionStatementNode {
public:
    SharedIdentifier type;
    SharedArgumentList args;
    SharedArgumentList placement;   // null for bare `new`; carries the placement `allocator: expr` list
    SharedIdentifier ctorName;      // null for `new Type(...)`; the named ctor for `new Type.name(...)` (M4)
    bool isTry = false;             // `try new T(...)` (M-step5): non-panic construction -> Optional<Owned<T>> (None on OOM)
    // `new give v` / `new copy v` (KR-470): a value already made, boxed. The hand-off as the expression rule builds it
    // (a HandoffNode, or a consuming call); `type`, `args` and `ctorName` are then null, and the box's element is the
    // value's own type, asked where the box is built (a generic body's `v` is a different type in each instance).
    SharedExpression value;
    ObjectCreationNode(CodeGenContext& context, SharedIdentifier type, SharedArgumentList args,
                       SharedArgumentList placement = SharedArgumentList())
        : ASTNode(context),  ExpressionStatementNode(context)
        , type(type)
        , args(args)
        , placement(placement) { }
};

class InvocationNode : public ExpressionStatementNode {
public:
    SharedExpression expression;
    SharedIdentifier identifier;
    SharedArgumentList args;
    // `give w.finish()` — the parser takes `give` off a call and marks it here: the call consumes its receiver
    // (KR-261). Only a call of a `give fn` on a named receiver may carry it; anything else is refused where the
    // call is emitted, so no hand-off site needs to know.
    bool consumesReceiver = false;
    InvocationNode(CodeGenContext& context, SharedExpression expression, SharedArgumentList args)
        : ASTNode(context),  ExpressionStatementNode(context)
        , expression(expression)
        , args(args) { if (auto* ma = dynamic_cast<MemberAccessNode*>(expression.get())) ma->called = true; }
    InvocationNode(CodeGenContext& context, SharedIdentifier identifier, SharedArgumentList args)
        : ASTNode(context),  ExpressionStatementNode(context)
        , identifier(identifier)
        , args(args) { }
};

class PreIncrDecrNode : public ExpressionStatementNode {
public:
    int token;
    SharedExpression expression;
    PreIncrDecrNode(CodeGenContext& context, int token, SharedExpression expression)
        : ASTNode(context),  ExpressionStatementNode(context)
        , token(token)
        , expression(expression) { }
};

class PostIncrDecrNode : public ExpressionStatementNode {
public:
    int token;
    SharedExpression expression;
    PostIncrDecrNode(CodeGenContext& context, int token, SharedExpression expression)
        : ASTNode(context),  ExpressionStatementNode(context)
        , token(token)
        , expression(expression) { }
};

//------------------------------------------------------------------------------ 
//                              Class
//------------------------------------------------------------------------------

class ClassDeclarationNode : public StatementNode {
public:
    SharedModifierList modifiers;
    SharedIdentifier name;
    SharedClassBaseDeclaration baseTypes;
    SharedClassMemberDeclarationList members;
    // The kind word from a `type <kind> Name { … }` declaration ("value"/"resource"/"contract").
    // Drives the ownership/access model.
    SharedString typeKind;
    // `type resource Pair<T> value when [T: value]` — the KIND CLAUSE (KR-191): the word after the head (`value`) on a
    // holder carrying the condition as whenParams/whenBounds. Null when the declaration has none.
    SharedIdentifier kindClause;
    // Type parameters from `type value Box<T> { … }` — monomorphized per concrete arg;
    // empty for a non-generic type. Set by the grammar action (like typeKind).
    SharedStringList typeParams;
    SharedIdentifierList typeParamIds;   // each param's DECLARING name node, parallel to typeParams (KR-134: the index)
    SharedBoundsList typeBounds;   // contract bounds parallel to typeParams (empty entry = unbounded)
    SharedStringList comptimeParams;  // names of comptime params (`const N: int`); subset of typeParams order
    SharedIdentifierList constTypes; // each const param's declared integral type, PARALLEL TO typeParams (null entry = a type param)
    SharedIdentifierList typeDefaults; // per-param default type (`= DefaultHasher`) parallel to typeParams; null entry = no default
    SharedIdentifierList typePins; // `<T is This>` identity pin parallel to typeParams; null entry = unpinned
    SharedStringList forKinds;     // `type contract X for value, view` — the COMMA LIST of kinds that may implement it
    SharedAttributeList attributes;  // `@generate(...)` etc. (null when none); serialization metadata
    ClassDeclarationNode(CodeGenContext& context, SharedModifierList modifiers,
                        SharedIdentifier name,
                        SharedClassBaseDeclaration baseTypes,
                        SharedClassMemberDeclarationList members)
        : ASTNode(context),  StatementNode(context)
        , modifiers(modifiers)
        , name(name)
        , baseTypes(baseTypes)
        , members(members) { }
};

class ClassBaseDeclarationNode : public StatementNode {
public:
    SharedIdentifier base;
    SharedIdentifierList interfaces;
    ClassBaseDeclarationNode(CodeGenContext& context, SharedIdentifier base, SharedIdentifierList interfaces)
        : ASTNode(context),  StatementNode(context)
        , base(base)
        , interfaces(interfaces) { }
};

class ClassMemberDeclarationNode : public StatementNode {
public:
    // `@…` on ANY member — field, method, ctor, dtor, operator. It lives on the base rather than on
    // each member node because the grammar attaches it in ONE place (`attribute_list plain_class_member`),
    // which is what keeps a member attribute from needing an arm — and a duplicated action — per member
    // kind. Which attributes are actually LEGAL on which member is decided in the emitter
    // (declAttrPrefix), not here: a rejection can explain itself, where a parse error cannot.
    SharedAttributeList attributes;
    ClassMemberDeclarationNode(CodeGenContext& context) : ASTNode(context),  StatementNode(context) { }
};

// `comptime assert(cond: …, msg: "…");` — a compile-time assertion (const-generics M7). Valid at
// module, type-member and statement scope, which is why it derives from ClassMemberDeclarationNode:
// that already IS a StatementNode, so one node reaches all three positions.
//
// Inside a generic it is checked once per instantiation (with `_comptimeSubst`/`_typeSubst` bound), so a
// failure names the use site. Two lowerings under one surface: a predicate that folds is answered by
// kama; a pure layout predicate over an aggregate's `sizeof`/`alignof` — which kama deliberately
// cannot fold — becomes a C11 `_Static_assert` and clang answers it.
//
// The parser accepts ANY bare/qualified callee here: the trailing `(` is what keeps the production
// LALR(1)-clean against `comptime <type> <name>`, so the name check belongs in the emitter, where a
// real diagnostic can be written. `assert` itself is a reserved word (a call-site intrinsic), which the
// grammar admits here through `intrinsic_callee`.
class ComptimeAssertNode : public ClassMemberDeclarationNode {
public:
    SharedIdentifier   callee;      // must be the bare name `assert` — checked in the emitter
    SharedArgumentList args;        // `cond:` (a predicate) and `msg:` (a string LITERAL), both mandatory
    SharedModifierList modifiers;   // only ever non-empty at member scope; an assert has no visibility
    ComptimeAssertNode(CodeGenContext& context, SharedIdentifier callee, SharedArgumentList args)
        : ASTNode(context), ClassMemberDeclarationNode(context)
        , callee(callee), args(args) { }
};

// `friend <accessor>(member, …);` (or `friend <accessor>;` = all privates): the
// OWNING class grants the named accessor (a class / free function / Class::method) access
// to the named private members. Owner-granted, narrow, greppable.
class FriendGrantNode : public ClassMemberDeclarationNode {
public:
    SharedIdentifier     accessor;   // class / free function / Class::method to grant to
    SharedIdentifierList members;    // specific private members; empty => all privates
    FriendGrantNode(CodeGenContext& context, SharedIdentifier accessor, SharedIdentifierList members)
        : ASTNode(context), ClassMemberDeclarationNode(context)
        , accessor(accessor), members(members) { }
};

class ClassConstDeclarationNode : public ClassMemberDeclarationNode {
public:
    SharedModifierList modifiers;
    SharedIdentifier type;
    SharedConstVariableDeclaratorList declarators;
    bool isComptime = false;    // `comptime T NAME` (6b-2) — type-associated compile-time constant (`Type::NAME`), not a per-instance field
    ClassConstDeclarationNode(CodeGenContext& context, SharedModifierList modifiers,
            SharedIdentifier type,
            SharedConstVariableDeclaratorList declarators) 
    : ASTNode(context),  ClassMemberDeclarationNode(context)
    , modifiers(modifiers)
    , type(type)
    , declarators(declarators) { }
};

class ClassFieldDeclarationNode : public ClassMemberDeclarationNode {
public:
    SharedModifierList modifiers;
    SharedIdentifier type;
    SharedVariableDeclaratorList declarators;
    // `attributes` (`@field`/`@skip`/`@deprecated`) lives on ClassMemberDeclarationNode now — declaring it
    // here too would SHADOW the base's, so the grammar would fill one and the emitter read the other.
    ClassFieldDeclarationNode(CodeGenContext& context, SharedModifierList modifiers,
            SharedIdentifier type,
            SharedVariableDeclaratorList declarators)
            : ASTNode(context),  ClassMemberDeclarationNode(context)
            , modifiers(modifiers)
            , type(type)
            , declarators(declarators) { }
};

class ClassMethodDeclarationNode : public ClassMemberDeclarationNode {
public:
    SharedModifierList modifiers;
    SharedIdentifier returnType;
    SharedIdentifier name;
    SharedParameterList params;
    SharedBlock body;
    bool isConst = false;   // `const fn …` — a non-mutating method
    bool isConsuming = false; // `give fn …` — consumes its receiver (KR-261); `give const fn` sets both and is refused
    // `shared fn …` — the receiver is the `Shared` holding the object (KR-395); `give shared fn` sets both and is
    // refused. `sharedThisMembers`: every `this.name` in the body (see MemberAccessNode::handleThis).
    bool isShared = false;
    std::vector<MemberAccessNode*> sharedThisMembers;
    bool isRef = false;     // `fn ref T …` — returns a PLACE (a T*), deref'd at the caller
    bool isConstRef = false; // `fn const ref T …` — the place is READ-ONLY (a `T const*`); implies isRef
    bool isCtor = false;    // `ctor name(…)` — a named constructor (static factory returning the enclosing
                            // type / `Result<This,E>`); reuses the method pipeline. returnType null => infallible.
    bool isComptime = false; // `comptime fn …` — a type-associated compile-time-only function (6b-3); read `Type::name()`
    // `fn … when [P1: B1, …]` — the gated type-params + required contracts (index-aligned, AND). Empty = unconditional.
    SharedIdentifierList whenParams;
    SharedIdentifierList whenBounds;
    ClassMethodDeclarationNode(CodeGenContext& context, SharedModifierList modifiers,
            SharedIdentifier returnType,
            SharedIdentifier name,
            SharedParameterList params,
            SharedBlock body)
    : ASTNode(context),  ClassMemberDeclarationNode(context)
    , modifiers(modifiers)
    , returnType(returnType)
    , name(name)
    , params(params)
    , body(body) { }
};

class ClassOperatorDeclarationNode : public ClassMemberDeclarationNode {
public:
    SharedModifierList modifiers;
    SharedClassOperatorDeclarator operatorDeclarator;
    SharedBlock body;
    ClassOperatorDeclarationNode(CodeGenContext& context, SharedModifierList modifiers, SharedClassOperatorDeclarator operatorDeclarator, SharedBlock body)
            : ASTNode(context),  ClassMemberDeclarationNode(context)
            , modifiers(modifiers)
            , operatorDeclarator(operatorDeclarator)
            , body(body) { }
};

class ClassOperatorDeclaratorNode : public StatementNode {
public:
    SharedIdentifier returnType;
    int opToken;
    SharedIdentifier param1Type;
    SharedIdentifier param1Name;
    SharedIdentifier param2Type;
    SharedIdentifier param2Name;
    bool param1Const = false, param2Const = false;   // `const` on an operand, as on any parameter
    bool refReturn = false;   // `ref T operator[](…)` — returns a PLACE (a T*), not a value
    bool constRefReturn = false;   // `const ref T operator[](…)` — the place is READ-ONLY (a `T const*`); implies refReturn
    ClassOperatorDeclaratorNode(CodeGenContext& context, SharedIdentifier returnType,
            int opToken,
            SharedIdentifier param1Type,
            SharedIdentifier param1Name,
            SharedIdentifier param2Type,
            SharedIdentifier param2Name) 
        : ASTNode(context),  StatementNode(context)
        , returnType(returnType)
        , opToken(opToken)
        , param1Type(param1Type)
        , param1Name(param1Name)
        , param2Type(param2Type)
        , param2Name(param2Name) {}
};

class ClassConstructorDeclarationNode : public ClassMemberDeclarationNode {
public:
    SharedModifierList modifiers;
    SharedClassConstructorDeclarator declarator;
    SharedBlock body;
    ClassConstructorDeclarationNode(CodeGenContext& context, SharedModifierList modifiers,
            SharedClassConstructorDeclarator declarator,
            SharedBlock body)
        : ASTNode(context),  ClassMemberDeclarationNode(context)
        , modifiers(modifiers)
        , declarator(declarator)
        , body(body) {}
};

class ClassConstructorDeclaratorNode : public StatementNode {
public:
    SharedIdentifier constructorName;
    SharedParameterList params;
    SharedClassConstructorInitializer initializer;
    ClassConstructorDeclaratorNode(CodeGenContext& context, SharedIdentifier constructorName,
                SharedParameterList params,
                SharedClassConstructorInitializer initializer)
            : ASTNode(context),  StatementNode(context)
            , constructorName(constructorName)
            , params(params)
            , initializer(initializer) {}
};

class ClassConstructorInitializerNode : public StatementNode {
public:
    SharedArgumentList args;
    ClassConstructorInitializerNode(CodeGenContext& context, SharedArgumentList args) : ASTNode(context),  StatementNode(context), args(args) {}
};

class ClassDestructorDeclarationNode : public ClassMemberDeclarationNode {
public:
    SharedModifierList modifiers;
    SharedIdentifier destructorName;
    SharedBlock body;
    ClassDestructorDeclarationNode(CodeGenContext& context, SharedModifierList modifiers,
                SharedIdentifier destructorName,
                SharedBlock body) 
        : ASTNode(context),  ClassMemberDeclarationNode(context)
        , modifiers(modifiers)
        , destructorName(destructorName)
        , body(body) {}
};

//------------------------------------------------------------------------------ 
//                              Enums
//------------------------------------------------------------------------------

class EnumDeclarationNode : public StatementNode {
public:
    SharedModifierList modifiers;
    SharedIdentifier identifier;
    SharedEnumMemberDeclarationList body;
    // `enum Name : IntType { … }` — pins the underlying integer (plain enum) / tag width
    // (tagged union); null = compiler-chosen. Set by the grammar action after construction.
    SharedIdentifier underlyingType;
    // `enum Optional<T> { … }` — type parameters + contract bounds, monomorphized per
    // concrete arg (mirror of ClassDeclarationNode); empty for a non-generic enum.
    SharedStringList typeParams;
    SharedIdentifierList typeParamIds;   // each param's DECLARING name node, parallel to typeParams (KR-134: the index)
    SharedBoundsList typeBounds;
    SharedStringList comptimeParams;  // names of comptime params (`const N: int`); subset of typeParams order
    SharedIdentifierList constTypes; // each const param's declared integral type, PARALLEL TO typeParams (null entry = a type param)
    SharedIdentifierList typePins; // `<T is This>` identity pin parallel to typeParams; null entry = unpinned
    SharedIdentifierList typeDefaults; // per-param default type (`= …`) parallel to typeParams; null entry = no default
    SharedAttributeList attributes;  // `@generate(Serializable, Deserializable)` on the enum (null when un-attributed)
    // `type enum E : uint8 implements C, D { A, B; …methods… }` — the conformance clause and the members
    // that satisfy it. An enum is a full type kind, so it declares conformance inline like every other
    // kind; before this it had no `class_base_opt` at all and needed a retroactive `implements C for E`.
    // `extends` is rejected by the emitter (an enum has no base), as are fields and a destructor.
    SharedClassBaseDeclaration baseTypes;
    SharedClassMemberDeclarationList members;   // methods/consts after the `;`; null when the body has none
    EnumDeclarationNode(CodeGenContext& context, SharedModifierList modifiers, SharedIdentifier identifier, SharedEnumMemberDeclarationList body)
        : ASTNode(context),  StatementNode(context)
        , modifiers(modifiers)
        , identifier(identifier)
        , body(body) { }
};

// `type adapter <int8, Uuid, Optional> implements C { …methods… <int8> { …methods… } }` — C's conformance
// for types declared ELSEWHERE (a primitive, a std type, another package's type, one generic instance, or
// a generic's every instance), written in the module that declares C. It began as `type intrinsic`, for
// primitives only: the kind that had no kama spelling at all, so the prelude had to retro-implement onto
// it 68 times.
//
// The set form is load-bearing: one body serves every target whose implementation is genuinely identical,
// and a `<…>` SECTION overrides it for the targets where it is not. It declares no type — a primitive's
// conformance lives in a separate registry, a declared target's methods join its own ClassInfo — so this
// is not a `ClassDeclarationNode`.
class AdapterNode : public StatementNode {
public:
    SharedModifierList               modifiers;
    SharedString                     kindWord;   // the positional kind word — must be `adapter`
    SharedIdentifierList             targets;    // the set, in declaration order
    SharedClassBaseDeclaration       baseTypes;  // `implements C` — exactly one contract per block
    SharedClassMemberDeclarationList members;    // bodies shared by every target
    SharedAdapterSectionList       sections;   // per-target overrides
    SharedAttributeList              attributes; // `@compileFor(…)` — a per-platform conformance (KR-370); nothing else
    AdapterNode(CodeGenContext& context, SharedModifierList modifiers, SharedIdentifierList targets,
                      SharedClassBaseDeclaration baseTypes, SharedAdapterBody body)
        : ASTNode(context), StatementNode(context)
        , modifiers(modifiers)
        , targets(targets)
        , baseTypes(baseTypes)
        , members(body ? body->members : SharedClassMemberDeclarationList())
        , sections(body ? body->sections : SharedAdapterSectionList()) { }
};

class EnumMemberDeclarationNode : public StatementNode {
public:
    SharedIdentifier identifier;
    SharedExpression constantExpression;
    // `Circle(float64 radius)` — named payload fields of a discriminated-union variant;
    // null/empty for a plain (no-payload) variant. Reuses the ordinary parameter list.
    SharedParameterList payload;
    EnumMemberDeclarationNode(CodeGenContext& context, SharedIdentifier identifier, SharedExpression constantExpression)
        : ASTNode(context),  StatementNode(context), identifier(identifier), constantExpression(constantExpression) { }
};

//------------------------------------------------------------------------------
//                              Match
//------------------------------------------------------------------------------

// One arm: `case Variant(bind1, bind2): expr;` (or `case _: expr;` — the wildcard).
// `:= expr;` — the value a match arm's block evaluates to (the arm's result), assigned to whatever the
// whole `match` is bound to. Must be the arm block's FINAL statement (single-exit). Distinct from
// `return`, which leaves the enclosing function.
class ArmValueNode : public StatementNode {
public:
    SharedExpression value;
    ArmValueNode(CodeGenContext& context, SharedExpression value)
        : ASTNode(context), StatementNode(context), value(value) { }
};

class MatchArmNode : public StatementNode {
public:
    SharedString     variantName;   // the variant matched; "_" = wildcard
    SharedStringList bindings;      // the LOCALS a payload pattern introduces; null/empty if none
    SharedStringList labels;        // parallel to `bindings`: the FIELD each local binds, from `field: local`.
                                    // Patterns are named, never positional — see the grammar's match_bindings.
    SharedIdentifierList labelIds;  // the labels again as nodes, so a pattern label carries a span and can
                                    // resolve to the field it names (hover / go-to-definition / references).
    // LSP (M3.4): the same two names again, as nodes carrying a source span, so find-references and
    // rename can reach a `case Ok:` arm and its payload bindings. Kept ALONGSIDE the strings above —
    // every existing reader spells `*variantName` / `*bindings[i]` and is untouched.
    SharedIdentifier     variantId;
    SharedIdentifierList bindingIds;   // parallel to `bindings`, same order
    SharedExpression body;          // single-expression arm: the arm's value / side-effect expression
    SharedBlock      block;         // block arm `{ … }` (multi-statement); one of body/block is set
    explicit MatchArmNode(CodeGenContext& context)
        : ASTNode(context), StatementNode(context) { }
    bool isWildcard() const { return variantName && *variantName == "_"; }
};

// `match (subject) { arms }` — a single value-producing construct usable in statement position
// (value discarded) and expression position (lifted to a temp, strict ISO C11). Dual-nature via
// ExpressionStatementNode (both an ExpressionNode and a StatementNode).
class MatchNode : public ExpressionStatementNode {
public:
    SharedExpression   subject;
    SharedMatchArmList arms;
    MatchNode(CodeGenContext& context, SharedExpression subject, SharedMatchArmList arms)
        : ASTNode(context), ExpressionStatementNode(context), subject(subject), arms(arms) { }
};

// Fill a freshly parsed unit's `topLevelNames` / `hasAdapter` (see CompilationUnit). Called from
// the `compilation_unit` action in kama.y — the single reduction every parse goes through — so the walk
// sees the RAW decl list, before `@compileFor` pruning can rewrite it.
//
// The kind list must stay exhaustive against `CEmitter::emitModuleContent` (kama.cemit.cpp), which is the
// only walk that errors on an unhandled top-level kind and is therefore the cross-check when a new
// declaration form is added. `CEmitter::pruneInactiveDecls`'s local `nameOf` lambda answers the same
// question for a narrower purpose (it needs only the `@compileFor`-gatable kinds, and omits
// ModuleVariableDeclaration); if it grows, the two want reconciling.
//
// Missing a name here does NOT produce a wrong build: an import naming a symbol the index cannot find
// falls back to loading the whole module (closureOfModule, kama.driver.cpp). It only costs pruning.
inline void harvestUnitFacts(const SharedCompilationUnit& unit)
{
    if (!unit || !unit->codeDeclarationList) return;
    auto gate = [&](const SharedAttributeList& attrs) {                     // see CompilationUnit::declGates
        if (!attrs) return;
        for (auto& at : *attrs)
            if (at && at->name && *at->name == "compileFor") { unit->declGates.push_back(attrs); return; }
    };
    for (auto& decl : *unit->codeDeclarationList) {
        ASTNode* d = decl.get();
        // The same six gatable kinds CEmitter::pruneInactiveDecls's `attrsOf` reads.
        if      (auto* f = dynamic_cast<FunctionDeclarationNode*>(d)) {
            gate(f->attributes);
            if (f->attributes) for (auto& at : *f->attributes) if (at && at->name && *at->name == "test") unit->declaresTests = true;
        }
        else if (auto* c = dynamic_cast<ClassDeclarationNode*>(d))      gate(c->attributes);
        else if (auto* e = dynamic_cast<EnumDeclarationNode*>(d))       gate(e->attributes);
        else if (auto* m = dynamic_cast<ModuleVariableDeclaration*>(d)) gate(m->attributes);
        else if (auto* i = dynamic_cast<IncludeNode*>(d))               gate(i->attributes);
        else if (auto* x = dynamic_cast<ExternConstNode*>(d))           gate(x->attributes);
        if (auto* f = dynamic_cast<FunctionDeclarationNode*>(d)) {          // fn / extern fn / comptime fn
            if (f->name && f->name->value) unit->topLevelNames.insert(*f->name->value);
            if (f->name && f->name->value && f->modifier && f->modifier->value && *f->modifier->value == "expose")
                unit->exposedNames.insert(*f->name->value);
        } else if (auto* c = dynamic_cast<ClassDeclarationNode*>(d)) {      // type <kind> Name — the kind
            if (c->name && c->name->value) unit->topLevelNames.insert(*c->name->value);   // word is a bare
        } else if (auto* e = dynamic_cast<EnumDeclarationNode*>(d)) {       // IDENTIFIER, not a closed set
            if (e->identifier && e->identifier->value) unit->topLevelNames.insert(*e->identifier->value);
        } else if (auto* v = dynamic_cast<ModuleVariableDeclaration*>(d)) { // static / comptime T NAME = …
            if (v->variables)
                for (auto& var : *v->variables)
                    if (var && var->name && var->name->value) unit->topLevelNames.insert(*var->name->value);
        } else if (auto* x = dynamic_cast<ExternConstNode*>(d)) {           // extern const T NAME;
            if (x->name && x->name->value) unit->topLevelNames.insert(*x->name->value);
        } else if (dynamic_cast<AdapterNode*>(d)) {
            // `type adapter <int32> implements Parseable { … }` registers a conformance for a PRIMITIVE,
            // program-wide, under no name of its own. Two files in lib/ have one.
            unit->unprunable = true;
        } else if (auto* inc = dynamic_cast<IncludeNode*>(d)) {
            // A bare `extern "hdr.h";` is normally prunable — it supports that file's own functions, so if
            // nothing references them the header is not needed either. The exception is a header a
            // CONSTRUCT requires: `spawn` and `parallel_for` demand the isolate seam and `spawn fiber` the scheduler's,
            // and each rejects a program without it (CEmitter::isolatePrep, emitParallelFor, fiberPrep), while naming
            // nothing at all in the file that provides it. And the demand is program-wide — the file doing the `spawn`
            // need not be the one that imported std::concurrent — so no per-import closure can see it.
            //
            // Keeping the providers unconditionally is two extra units for programs that import
            // std::concurrent, and nothing for anyone else. The blanket alternative (keep every file with
            // any `extern`) would cost four of lib/std/collections' fourteen for no reason.
            // KEEP IN SYNC with the `externsHeader(...)` calls in kama.cemit.cpp that REQUIRE rather than
            // merely detect a header.
            if (inc->header && (*inc->header == "kama_isolate.h" || *inc->header == "kama_sched.h")) unit->unprunable = true;
        }
    }
}

// `dynamic_cast<T>(n)`, for a chain that asks a node class after class what it is. Nearly every answer is no, and a no is
// a pointer compare here. `dynamic_cast` walks the hierarchy to say it, a virtual one since ASTNode is, and compares
// names: that was 40% of `kama check` on a program of 30 generic instances. (Marking the classes `final` has clang do
// this at every cast, and more than doubled the time and memory that compiling the emitter takes.)
//
// NodeSubclass<T> is the one class derived from `T`, `T` itself where none is, and `void` for a base of many, which only
// `dynamic_cast` can ask for. A class it misses fails the ASan suite, below.
template <class T> struct NodeSubclass { using type = T; };
template <> struct NodeSubclass<ThisAccessNode> { using type = BaseThisNode; };
template <> struct NodeSubclass<ASTNode> { using type = void; };
template <> struct NodeSubclass<ExpressionNode> { using type = void; };
template <> struct NodeSubclass<StatementNode> { using type = void; };
template <> struct NodeSubclass<ExpressionStatementNode> { using type = void; };
template <> struct NodeSubclass<ClassMemberDeclarationNode> { using type = void; };
#if defined(__SANITIZE_ADDRESS__)
#define KAMA_CHECK_NODE_CAST 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define KAMA_CHECK_NODE_CAST 1
#endif
#endif
template <class T, class N> T nodeCast(N* n)
{
    using C = typename std::remove_cv<typename std::remove_pointer<T>::type>::type;
    using Sub = typename NodeSubclass<C>::type;
    static_assert(!std::is_void<Sub>::value, "a base of many classes is asked for with dynamic_cast");
    if (!n) return nullptr;
    const std::type_info* is = &typeid(*n);
    if (is == &typeid(C) || is == &typeid(Sub)) return dynamic_cast<T>(n);
#ifdef KAMA_CHECK_NODE_CAST
    if (dynamic_cast<T>(n)) { std::cerr << "nodeCast: NodeSubclass misses " << is->name() << "\n"; abort(); }
#endif
    return nullptr;
}

#endif //__KAMA_AST_H__