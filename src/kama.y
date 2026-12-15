%{
#define YYERROR_VERBOSE
#define YYDEBUG 1

/* Parse-stack depth (LSP M5.3). YYSTYPE below is a plain struct of shared_ptrs, NOT a %union, so Bison
 * never defines YYSTYPE_IS_TRIVIAL, so its stack-relocation path is compiled out entirely and the stack
 * CANNOT GROW: depth was hard-capped at Bison's YYINITDEPTH default of 200 and YYMAXDEPTH was moot.
 * 40 nested `if` blocks hit it and reported "memory exhausted", which is both a real limit for generated
 * code and decision tables and a diagnostic that tells the user nothing true.
 *
 * Raising the constant is the ONLY correct fix here. Do NOT "fix" it by defining YYSTYPE_IS_TRIVIAL or
 * by providing yyoverflow: both enable the relocation path, whose YYCOPY is __builtin_memcpy under
 * Clang/GCC — over a stack of shared_ptrs. Memcpying those is a use-after-free waiting to happen.
 *
 * The cost is paid per yyparse() call, which in `kama lsp` means per keystroke: 1200 x sizeof(YYSTYPE)
 * (~648 B) of C++ stack, default-constructed and destructed. Measured with KAMA_TIMING on a 363-line
 * buffer, buffer-parse moved 11.6 -> 12.1 ms — real, not noise, and worth 0.5 ms out of an 85 ms
 * analysis to stop lying to anyone with deeply nested code. Raise it deliberately, not to a huge
 * number: 1200 clears 200 nested ifs with room to spare (verified), which is far past hand-written
 * code and into generated-code territory. Past it, yyerror says what happened in place of Bison's
 * "memory exhausted". */
#define YYINITDEPTH 1200
#include <memory>
#include <string>
#include <cstdlib>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <cctype>
#include "kama.parser.hpp"
#include "kama.ast.h"
#include "kama.context.h"


struct LexerInstanceData*  yyget_extra ( yyscan_t scanner );
extern int yylex(YYSTYPE * yylval_param, YYLTYPE * yylloc_param, yyscan_t scanner);

int yyerror(YYLTYPE* llocp, yyscan_t scanner, const char *msg);
static SharedExpression makeUnsuffixedInt(CodeGenContext& ctx, const std::string& digits, int base,
                                          YYLTYPE* loc, yyscan_t scanner);
static SharedExpression negateWideLit(CodeGenContext& ctx, SharedExpression e, YYLTYPE* loc, yyscan_t scanner);
/* A float literal: `bits` is 32 or 64 for a suffixed one, 0 for unsuffixed (a `Float64Node` that also carries its
   `float32` value, for a destination that makes it one). A value past the type's range is an error. */
static SharedExpression makeFloatLiteral(CodeGenContext& ctx, const std::string& spelling, int bits,
                                         YYLTYPE* loc, yyscan_t scanner);
/* Digit separators (0.9.227): the lexer admits `_` between two digits of a run; every numeric parse below
   strips them first, so strtoull/strtod see the plain digits. The token keeps the source spelling. */
static std::string stripDigitSeps(const std::string& s);
/* The SOURCE spelling of an overloadable operator token, for a `friend F[operator+]` grant (KR-80). The
   parser needs the text and not the mangle: `op_neg` vs `op_sub` depends on arity, which only the owner's
   method table knows, so resolveFriends does the mangling and this stays a pure token->text map with no
   second copy of the C-name rules. */
static const char* friendOperatorSpelling(int tok);
SharedExpression createIntegerLiteralNode(CodeGenContext& context, int base, const std::string& str,
                                          const std::string& spelling, YYLTYPE* loc, yyscan_t scanner);
SharedStatement makeTypeDeclaration(CodeGenContext& context, SharedAttributeList attributes,
    SharedModifierList modifiers, SharedString typeKind, SharedIdentifier head, SharedIdentifier kindClause,
    SharedStringList forKinds, SharedClassBaseDeclaration base, SharedClassMemberDeclarationList body);
SharedStatement makeEnumDeclaration(CodeGenContext& context, SharedAttributeList attributes,
    SharedModifierList modifiers, SharedIdentifier head, SharedIdentifier underlying,
    SharedClassBaseDeclaration base, SharedEnumBody body);

/* MANDATORY BRACES — every branch and loop body must be a block.
 *
 * A bare body is where `goto fail;`-shaped bugs live: a later edit adds a second statement, it indents
 * like it belongs to the branch, and it does not. kama has no whitespace rule to fall back on, so the
 * brace is the only thing that can carry that meaning. Requiring it makes the bug unrepresentable.
 *
 * Checked HERE, at parse time, and not in the analysis walk: analysis never visits an uninstantiated
 * generic or a closure-pruned unit, so a bare body would survive in exactly the code nobody compiles
 * today. A parse check is total. It is a hand-raised yyerror inside the action rather than a grammar
 * restriction (`IF LPAREN … RPAREN block`) because bison's generic "expecting LEFT_BRACE" cannot say
 * WHICH body or why — the punctuation tokens carry no string aliases. Same shape as the `is` check in
 * type_parameter below.
 *
 * A body is braced iff it is a BlockNode, which is sound because the parser NEVER synthesizes one — a
 * bare body is stored raw on the parent, and the braces appear only at emission (emitBody in
 * kama.cemit.cpp). A NULL body is `if (x);`: empty_statement has an empty action, so $$ stays
 * default-constructed. That is the purest form of the bug, so it is rejected, not skipped.
 *
 * `else if (…) { … }` is no exception: an `else` followed by `if` is the next arm of a ladder (if_ladder), never an
 * `else` body, so forcing `else { if (…) { … } }` never arises. */
static void requireBraced(const SharedStatement& body, YYLTYPE* loc, yyscan_t scanner,
                          const char* what, const char* shape)
{
    if (std::dynamic_pointer_cast<BlockNode>(body)) return;
    yyerror(loc, scanner, (std::string("the body of `") + what + "` must be braced -- write `"
                           + shape + "`").c_str());
}

/* `case 1:` — a VALUE as a `match` pattern. `match` branches on an enum's variants, and integers, strings and bools
 * branch with `if`/`else if`: one construct per concept, and there is no `switch` (SPEC *Control flow*). Bison could
 * only say "unexpected DEC_LITERAL_NO_SUFFIX, expecting IDENTIFIER", naming the grammar rather than the rule, so a
 * value pattern is parsed here to be refused by name (KR-164). The emitter says the same for `case _:` over an
 * integer subject, which parses. */
static const char* kMatchOnValue =
    "`match` branches on an enum's variants — an integer, a string or a bool branches with `if`/`else if`, "
    "and kama has no `switch`";

/* A FUNCTION's type parameter takes no `= Default`. The grammar shares `type_param` with types and
 * enums, where a trailing default is a real feature (`Map<string, int32>` filling in a hasher and an
 * allocator), so `fn f<T = int32>()` parsed — and the three `fn` arms then dropped the default on the
 * floor, because FunctionDeclarationNode has no `typeDefaults` to put it in. The call failed afterwards
 * with `cannot infer type parameter 'T'`, which names the symptom of the silently discarded default.
 *
 * Rejected rather than implemented: a default fills in a type argument the use site OMITTED, and a
 * function's type arguments are not written at the use site to begin with — inference reads them off the
 * arguments, or a turbofish spells them. There is nothing for a default to fill in. Zero uses anywhere in
 * the tree. Same shape as `requireBraced` above and the `is` check in type_param: a hand-raised yyerror,
 * because bison's generic "unexpected =" cannot say which parameter or why.
 *
 * The same holds for a `comptime(int32 N = 4)` parameter, and for the same reason — hence the noun
 * branches rather than the rule being duplicated. */
static void rejectFnTypeParamDefault(const SharedIdentifierList& params, YYLTYPE* loc, yyscan_t scanner)
{
    if (!params) return;
    for (auto& p : *params)
        if (p && p->defaultArg)
            yyerror(loc, scanner, (std::string(p->isComptimeParam ? "compile-time parameter `" : "type parameter `")
                                   + (p->value ? *p->value : "?")
                                   + "` of a function may not have a default -- a default fills in an "
                                     "argument the use site omitted, and a function's arguments come "
                                     "from inference, a turbofish or `#(...)`. Defaults belong on a `type`.").c_str());
}

/* Park a use-site `#(...)` group on a callee name written WITHOUT a turbofish (`shifted(x: 2)#(3)`).
 * The values go where a turbofish's type args would, so both spellings hand the emitter one merged
 * vector; `nTypeArgs = 0` is what then says "no type argument was written" -- the type parameters, if
 * any, are still to be inferred from the runtime arguments. Deliberately does NOT touch `genericArg`:
 * that scalar mirrors the first TYPE argument, and consumers read it as one. */
static void attachComptimeArgs(const SharedIdentifier& name, const SharedIdentifierList& args)
{
    if (!name || !args || args->empty()) return;
    if (!name->genericArgs) name->genericArgs = std::make_shared<IdentifierList>();
    if (name->nTypeArgs < 0) name->nTypeArgs = (int)name->genericArgs->size();
    for (auto& a : *args) name->genericArgs->push_back(a);
}

/* A parallel loop's labelled clause (`chunks:` / `stack:`), or null when the loop does not say it. The
 * clause rule has already refused an unknown label and a repeated one. */
static SharedExpression parallelClause(const SharedArgumentList& clauses, const char* label)
{
    if (clauses)
        for (auto& c : *clauses)
            if (c && c->name && c->name->value && *c->name->value == label) return c->expression;
    return nullptr;
}

/* `<T, K: I + J>` and `comptime(int32 N)` -> the parallel arrays every consumer downstream reads.
 * TYPES FIRST, values appended: that ordering IS the invariant `constTypes` encodes (entry i non-null
 * <=> slot i is a value), and it is what lets the use site merge `<...>` ++ `#(...)` positionally. */
static void splitFnParams(const std::shared_ptr<FunctionDeclarationNode>& fn,
                          const SharedIdentifierList& types, const SharedIdentifierList& comptimes)
{
    bool any = (types && !types->empty()) || (comptimes && !comptimes->empty());
    if (!any) return;
    fn->typeParams = std::make_shared<StringList>();
    fn->typeParamIds = std::make_shared<IdentifierList>();
    fn->typeBounds = std::make_shared<BoundsList>();
    fn->typePins  = std::make_shared<IdentifierList>();
    fn->comptimeParams = std::make_shared<StringList>();
    fn->constTypes  = std::make_shared<IdentifierList>();
    for (const SharedIdentifierList* list : { &types, &comptimes })
        if (*list) for (auto& p : **list) if (p && p->value) {
            fn->typeParams->push_back(p->value);
            fn->typeParamIds->push_back(p);   // the declaring name, for the query index (KR-134)
            fn->typeBounds->push_back(p->bounds ? p->bounds : std::make_shared<IdentifierList>());
            fn->typePins->push_back(p->pin);   // `<T is This>` — only a contract has an implementer
            fn->constTypes->push_back(p->isComptimeParam ? p->comptimeType : SharedIdentifier());
            if (p->isComptimeParam) fn->comptimeParams->push_back(p->value);
        }
}

#define SCANNER_CODEGENCONTEXT *(yyget_extra(scanner)->codeGenContext)

/* KR-395 — `this`. In a `shared fn` it is the caller's `Shared`, and the grammar builds the name of the hidden local
   that holds it, so the emitter judges it by the rules every `Shared` local already has. Everywhere else it is the
   object. A member read (`this.kids`) turns it back into the object: MemberAccessNode::splitSharedThis. */
static SharedExpression thisNode(yyscan_t scanner)
{
    CodeGenContext& ctx = SCANNER_CODEGENCONTEXT;
    if (!ctx.sharedFn) return std::make_shared<ThisAccessNode>(ctx);
    auto id = std::make_shared<IdentifierNode>(ctx, std::make_shared<std::string>(KAMA_THIS_HANDLE));
    id->thisHandle = true;
    return id;
}
/* A method's receiver marker, and what a `shared fn` adds to its body: the hidden local, declared first, as
   `Shared<This> <hidden> = <the caller's handle>;`. A declaration and not a parameter, so the method's signature in C
   is the one every method has. */
static void finishMethod(yyscan_t scanner, const std::shared_ptr<ClassMethodDeclarationNode>& m, const SharedString& marker)
{
    const std::string k = marker ? *marker : std::string();
    m->isConst     = k.find("const")  != std::string::npos;
    m->isConsuming = k.find("give")   != std::string::npos;
    m->isShared    = k.find("shared") != std::string::npos;
    CodeGenContext& ctx = SCANNER_CODEGENCONTEXT;
    ctx.sharedFn = false;
    if (!m->isShared) return;
    m->sharedThisMembers = std::move(ctx.sharedThisMembers);
    ctx.sharedThisMembers.clear();
    ctx.sharedFns.push_back(m);
    if (!m->body || !m->body->statements) return;
    auto name = [&](const char* n) { auto i = std::make_shared<IdentifierNode>(ctx, std::make_shared<std::string>(n)); i->synthesized = true; return i; };
    auto self = name("This");
    auto qual = std::make_shared<StringList>();
    qual->push_back(std::make_shared<std::string>("std"));
    qual->push_back(std::make_shared<std::string>("memory"));
    auto type = std::make_shared<IdentifierNode>(ctx, std::make_shared<std::string>("Shared"), qual, self);
    type->synthesized = true;
    type->genericArgs = std::make_shared<IdentifierList>();
    type->genericArgs->push_back(self);
    /* In a `shared const fn` the handle is a `const` local, so SPEC's copy rule keeps what it reaches read-only. */
    SharedStatement decl;
    if (m->isConst) {
        auto vars = std::make_shared<ConstVariableDeclaratorList>();
        vars->push_back(std::make_shared<ConstVariableDeclarator>(ctx, name(KAMA_THIS_HANDLE), std::make_shared<ThisHandleNode>(ctx)));
        decl = std::make_shared<ConstLocalVariableDeclaration>(ctx, type, vars);
    } else {
        auto vars = std::make_shared<VariableDeclaratorList>();
        vars->push_back(std::make_shared<VariableDeclarator>(ctx, name(KAMA_THIS_HANDLE), std::make_shared<ThisHandleNode>(ctx)));
        decl = std::make_shared<LocalVariableDeclaration>(ctx, type, vars);
    }
    decl->synthesized = true;
    decl->line = m->body->line; decl->column = m->body->column;
    m->body->statements->insert(m->body->statements->begin(), decl);
}

/* LSP source spans (M0). With %locations the lexer stamps each token's true [start,end) into yylloc, so
 * Bison computes an accurate span (@$) for every rule from its RHS symbols' positions — free of the
 * one-token lookahead skew that plagued the old "read the lexer counter at reduce time" scheme. This
 * override does the standard span computation AND stashes @$ into the CodeGenContext, so the existing
 * ASTNode(context) ctor (its 90-odd construction sites) picks up the accurate rule position with no
 * per-site edits. A node built mid-action from a raw IDENTIFIER token (a decl name) still gets its
 * container's start line here; the few such name sites are stamped precisely via STAMP_LOC below. */
#define YYLLOC_DEFAULT(Cur, Rhs, N)                                          \
  do {                                                                       \
    if (N) {                                                                 \
      (Cur).first_line   = YYRHSLOC(Rhs, 1).first_line;                      \
      (Cur).first_column = YYRHSLOC(Rhs, 1).first_column;                    \
      (Cur).last_line    = YYRHSLOC(Rhs, N).last_line;                       \
      (Cur).last_column  = YYRHSLOC(Rhs, N).last_column;                     \
    } else {                                                                 \
      (Cur).first_line = (Cur).last_line = YYRHSLOC(Rhs, 0).last_line;       \
      (Cur).first_column = (Cur).last_column = YYRHSLOC(Rhs, 0).last_column; \
    }                                                                        \
    (Cur).chain = 0;                                                         \
    for (int _i = 1; _i <= (N); ++_i)                                        \
      if (YYRHSLOC(Rhs, _i).chain > (Cur).chain) (Cur).chain = YYRHSLOC(Rhs, _i).chain; \
    CodeGenContext* _ctx = yyget_extra(scanner)->codeGenContext.get();       \
    _ctx->line = (Cur).first_line;  _ctx->col = (Cur).first_column;          \
    _ctx->endLine = (Cur).last_line; _ctx->endCol = (Cur).last_column;       \
  } while (0)

/* The limit on a chain (KR-304). A rule that recurses on its LEFT grows the tree while the parser's stack stays
 * flat: `a + b + c`, `x.f().g()`, `a[i][j]`. Nothing else bounds those, and every later walk recurses over them,
 * so this is where the language says how far they go, and the answer cannot depend on the machine. A location
 * is the one thing every rule passes up, so YYLLOC_DEFAULT carries the deepest chain through parentheses, calls,
 * blocks and lists with no edit to them; only a link counts itself. The rules that need CHAIN_LINK are exactly
 * the left-recursive cycles that build a nested node. Every other left-recursive rule appends to a list. */
#define KAMA_MAX_CHAIN 10000
#define CHAIN_LINK(loc)                                                                                      \
  do {                                                                                                       \
    if (++(loc).chain > KAMA_MAX_CHAIN) {                                                                    \
      yyerror(&(loc), scanner, "this chains more than 10,000 operators, calls, member accesses, indexes or " \
                               "`else if` arms, kama's limit; split it across statements");                  \
      YYABORT;                                                                                               \
    }                                                                                                        \
  } while (0)

/* Stamp an already-built identifier node with a token's precise @N span (for decl names constructed inside
 * a container action from a raw IDENTIFIER token, where @$ would span the whole container). */
#define STAMP_LOC(idExpr, Loc)  do { auto _sid = (idExpr); if (_sid) {        \
    _sid->line = (Loc).first_line;   _sid->column = (Loc).first_column;       \
    _sid->endLine = (Loc).last_line; _sid->endColumn = (Loc).last_column; } } while (0)

/* Move only where a node BEGINS, keeping the end of its span. A rule that starts with a NULLABLE
 * nonterminal gets the wrong start for free: on the empty derivation YYLLOC_DEFAULT's `N == 0` branch above
 * gives that symbol `YYRHSLOC(Rhs, 0)` — the end of whatever sat below it on the parse stack — and @$ takes
 * its start from RHS 1. For a top-level `fn` that is not a token's worth of skew, it is a whole DECLARATION:
 * functions really on lines 4, 7, 8 reported 1, 4, 7. STAMP_LOC is the wrong tool here because it replaces
 * the END too, which would shrink a declaration's span to its keyword. */
#define STAMP_START(nodeExpr, Loc)  do { auto _snd = (nodeExpr); if (_snd) {  \
    _snd->line = (Loc).first_line;   _snd->column = (Loc).first_column; } } while (0)

/* A `::`-separated name list (a qualifier, an import path, an export manifest) is a list of plain STRINGS,
 * so a segment has no node to carry its position. STAMP_SEG records the token's span beside the list, in
 * CodeGenContext::listSegPos (see there for why it is keyed by the list object); TAKE_SEGS moves the whole
 * vector onto the owning node at the CONSUMING reduction. M6 B3f. */
/* NB the parentheses: SCANNER_CODEGENCONTEXT expands to a `*deref`, and `.` binds tighter than unary `*`. */
#define STAMP_SEG(listExpr, Loc)  do { auto _sl = (listExpr);                              \
    (SCANNER_CODEGENCONTEXT).stampSeg(_sl.get(), (Loc).first_line, (Loc).first_column,     \
                                      (Loc).last_line, (Loc).last_column); } while (0)
#define TAKE_SEGS(dst, listExpr)  do { auto _sl = (listExpr);                              \
    (dst) = (SCANNER_CODEGENCONTEXT).takeSegs(_sl.get()); } while (0)

/* Split an import entry's spans: all but the last onto `modulePathPos` (which must stay the same length as
 * `modulePath`), and the last onto the synthesized IdentifierNode of the symbol it names. */
#define IMPORT_SPANS(nodeExpr, listExpr)  do {                                             \
    auto _n = (nodeExpr); TAKE_SEGS(_n->modulePathPos, listExpr);                          \
    if (!_n->modulePathPos.empty()) {                                                      \
        SrcRange _last = _n->modulePathPos.back(); _n->modulePathPos.pop_back();            \
        if (_n->symbols && !_n->symbols->empty() && (*_n->symbols)[0]                       \
            && (*_n->symbols)[0]->identifier) {                                            \
            auto _id = (*_n->symbols)[0]->identifier;                                      \
            _id->line = _last.line; _id->column = _last.column;                            \
            _id->endLine = _last.endLine; _id->endColumn = _last.endColumn;                \
        }                                                                                  \
    } } while (0)

%}

%code requires {

/* Bison's default location, plus how many chain links this rule's text holds on its deepest path (KR-304, see
 * CHAIN_LINK). TRIVIAL is what the default location declares about itself, and it keeps Bison starting yylloc at
 * 1:1; it does not enable stack relocation, which also needs a trivial YYSTYPE (see the YYINITDEPTH note). */
struct KamaLoc {
    int first_line, first_column, last_line, last_column;
    int chain;
};
#define YYLTYPE_IS_TRIVIAL 1

#ifndef YY_TYPEDEF_YY_SCANNER_T
#define YY_TYPEDEF_YY_SCANNER_T
typedef void* yyscan_t;
#endif

#include "kama.ast.h"
#include "kama.context.h"
#include <unordered_set>

#ifndef KAMA_LEXER_INSTANCE_DATA
#define KAMA_LEXER_INSTANCE_DATA

//#define KAMA_LEXERINSTANCE_DEFAULT_LINE_ONE 1
//#define KAMA_LEXERINSTANCE_DEFAULT_COLUMN_ONE 0

struct LexerInstanceData {
   int next_line_number;
   int next_column_number;
   SharedString workString;

   SharedCodeGenContext codeGenContext;
   SharedCompilationUnit compilationUnit;

   /* Nesting depth of open generic `<…>` (type contexts only). The grammar bumps it on each
      generic `<` and drops it on the matching `>`; while >0 the lexer splits a `>>` into two `>`
      (so `DynamicArray<Shared<Circle>>` needs no space). 0 in expression context, so `a >> b` stays a shift. */
   /* Per-line source classification, for `kama stats` (KR-60): bit 0 = a real TOKEN was produced on this
      line, bit 1 = a comment covered it. Indexed by 1-based line, so [0] is unused. A VECTOR and not a
      set because this is the per-token path the language server walks on every keystroke: one byte per
      line, O(1) per mark, no allocation per token. Blank lines are the ones with neither bit, so they
      need no marking at all — which is what makes "code, comment, blank" exact rather than a guess about
      a `//` inside a string (the lexer is already inside the string state there and marks CODE). */
   std::vector<unsigned char> lineFlags;

   int genericDepth = 0;

   /* Set true when a `${` interpolation hole is seen inside the current string literal, so its closing
      `"` emits a tail `ISTR_CHUNK` (interpolated) rather than a plain `STRING_LITERAL`. Strings don't
      nest (holes carry only identifier/member/index tokens), so a single flag suffices. */
   bool strInterp = false;

   /* Every identifier-token spelling seen in this file, recorded by the lexer (RECORD_IDENT in kama.l)
      and moved onto the CompilationUnit at reduction. It is the reference side of closure pruning: a
      same-namespace sibling is reachable with NO import at all (`priority_queue.kama` declares
      `DynamicArray<T, A> data;` and imports nothing), so an import-edge closure under-computes.
      Unordered on purpose — this is one insert per identifier token on a ~14 ms parse. */
   std::unordered_set<std::string> identTokens;

   /* This file holds a `spawn fiber`, moved onto the CompilationUnit at reduction: a program runs fibers only
      when one of its files spawns one (KR-3 step 6), and that, not whether `std::concurrent` was imported, is
      what makes the emitter define KAMA_FIBERS. */
   bool spawnsFiber = false;

   /* The line of this file's first `parallel_for` or `spawn job`, moved onto the CompilationUnit as `spawnsFiber` is: the
      loader adds the job pool's file to a program that holds one (KR-3 decision 14). */
   int jobForm = 0;

   /* Reserved-word spellings already reported in this file (RESERVED_CHECK in kama.l). kama reserves
      every C keyword, and the check has to sit on the identifier RULES — which fire on every occurrence,
      not just the declaration — so without this a local named `switch` used four times reports four
      times. One error per spelling per file is what a reader needs; the position of the first is enough
      to find the name. */
   std::set<std::string> reservedReported;

   /* The last `copy`/`give`/`truncate` the lexer read as a NAME directly before `(` — `give(s)` — and its line.
      A reader who meant the keyword gets a parse error about the call's labels; the reporter adds the hint. */
   std::string parenWord;
   int parenWordLine = 0;

   /* `fiber` and `job` directly after `spawn` are the FIBER and JOB tokens (KR-3), and anywhere else names: the lexer,
      reading `spawn`, looks past it and keeps where the word starts in the one flex buffer, and the identifier rule returns
      the token at exactly that byte. `taskWord` and `taskLine` are for the hint when the spawn does not parse. */
   const char* taskAt = nullptr;
   std::string taskWord;
   int taskLine = 0;
   /* Where the last `.` ended, in the same buffer: a `spawn` with only blanks between is a member's name (KR-337). */
   const char* dotEnd = nullptr;
   /* The line of the last `->`, which the lexer hands on as `-` then `>`, for the hint when it does not parse. */
   int arrowLine = 0;
   /* The line of the last `@compileFor`, for the refusal of a `||` or `&&` inside its gate (KR-281 decision 2). */
   int gateLine = 0;
};

struct kamayystype {
  SharedExpression expression;
  SharedStatement statement;
  SharedIdentifier identifier;
  SharedModifier modifier;
  SharedUsingDeclaration usingdeclaration;
  SharedBorrowBinding borrowbinding;
  SharedParameter parameter;
  SharedBlock block;
  SharedVariableDeclarator variabledeclarator;
  SharedConstVariableDeclarator constvariabledeclarator;
  SharedExpressionStatement expressionstatement;
  SharedMatchArm matcharm;
  SharedArgument argument;
  SharedAttribute attribute;
  SharedEnumMemberDeclaration enummemberdecl;
  SharedFunctionDeclaration functiondecl;
  SharedClassBaseDeclaration classbasedecl;
  SharedClassMemberDeclaration classmemberdecl;
  SharedClassOperatorDeclarator operatordeclarator;
  SharedClassConstructorDeclarator constructordeclarator;
  SharedClassConstructorInitializer constructorinitializer;

  SharedStringList strings;
  SharedUsingDeclarationList usingdeclarationlist;
  SharedBorrowBindingList borrowbindinglist;
  SharedImportDeclaration importdeclaration;
  SharedImportDeclarationList importdeclarationlist;
  SharedStatementList statementlist;
  SharedIdentifierList identifierlist;
  SharedModifierList modifierlist;
  SharedParameterList parameterlist;
  SharedVariableDeclaratorList variabledeclaratorlist;
  SharedConstVariableDeclaratorList constvariabledeclaratorlist;
  SharedMatchArmList matcharmlist;
  SharedArgumentList argumentlist;
  SharedAttributeList attributelist;
  SharedExpressionList expressionlist;
  SharedEnumMemberDeclarationList enummemberdecllist;
  SharedEnumBody enumbody;   // an enum body's two lists (variants + post-`;` class members)
  SharedAdapterBody adapterbody;   // a `type adapter` body (shared members + per-target sections)
  SharedIdentifierList adaptertargets;   // the target types in `<int8, Uuid, Optional>`
  SharedFunctionDeclarationList functiondecllist;
  SharedClassMemberDeclarationList classmemberdecllist;
  
  SharedString string;
  SharedInterpolatedString interpstring;
  int token;
};
#define YYSTYPE kamayystype

#endif

}

/* Options */
%expect 1
%defines
%locations
%define api.location.type {struct KamaLoc}
%define api.pure full
/* Better syntax errors: "syntax error, unexpected X, expecting Y" (using the token string-aliases below,
   e.g. "when" / "[" / ":="). Zero runtime cost (the parser isn't in the runtime); the message is built
   only on an error. LAC makes the expected-set exact — its per-token parse cost is negligible next to
   codegen + the C compiler invocation, so it's on. */
/* `custom`, not `detailed`, and the difference is a bug fix. `detailed` hands yyerror a formatted
   string, and the reserved-word note below has to gate on the parser having WANTED an identifier —
   which, read off a string, means looking for `IDENTIFIER` inside `expecting …`. bison's formatter
   prints that clause only when at most FOUR tokens are expected and DROPS IT ENTIRELY past that
   (yy_syntax_error_arguments gives up when yypcontext_expected_tokens overflows its 5-slot array).
   So the note fired after a builtin type name, where three tokens are expected, and not after a
   user-defined one, where many are — `isize out = 1;` explained itself and `Thing out = …` did not,
   which is most declarations anyone writes. `custom` hands over the expected SET instead, uncapped,
   so the gate asks the parser rather than parsing its prose. The message text is unchanged: the
   four-token display limit is reproduced deliberately in yyreport_syntax_error. */
%define parse.error custom
%define parse.lac full
%lex-param   { yyscan_t scanner }
%parse-param { yyscan_t scanner }



/* Tokens */
%token <string> IDENTIFIER 
%token <string> FLOAT_LITERAL_NO_SUFFIX FLOAT_LITERAL_32 FLOAT_LITERAL_64 CHARACTER_LITERAL STRING_LITERAL
%token <string> ISTR_CHUNK   /* a literal chunk of an interpolated string: head, mid, or tail (between holes) */
%token <string> ISTR_SPEC    /* the raw format-spec text of a hole `${expr:SPEC}` (e.g. `.2`, `0x`); parsed at codegen */
%token <string> STRING_TAG   /* a tag name immediately preceding a string literal: `sql"…"`, `html"…"` (Campaign 2) */
%token <string> DEC_LITERAL_NO_SUFFIX HEX_LITERAL_NO_SUFFIX OCT_LITERAL_NO_SUFFIX BASED_LITERAL_NO_SUFFIX 
%token <string> DEC_LITERAL HEX_LITERAL OCT_LITERAL BASED_LITERAL

/* KEYWORDS */ 
%token <string> ABSTRACT BASE BOOL BORROW BREAK
%token <string> CASE CAST BITCAST TRUNCATE COMPTIME CONST CONTINUE CTOR DEFAULT
%token <string> AS CHAR DO ELSE ENUM EXPORT EXPOSE EXTERN EXTENDS IMPLEMENTS IMPORT
%token <string> FALSE FINAL FLOAT32 FLOAT64
/* `file` — the file gate's leading word. ⚠️ NOT spelled FILE: bison writes every token name into an
   enum, and <cstdio> already defines FILE as a type. Contextual (see the arms mirroring SLOT).
   The string alias is load-bearing twice over: without it a diagnostic reads `unexpected FILE_KW`,
   which names an implementation detail, and reservedWordNote — which matches yysymbol_name against the
   lexer's keyword table, case-folded — would never recognise the word and would drop its note. */
%token <string> FILE_KW "file"
%token <string> FIBER "fiber"
%token <string> JOB "job"
%token <string> SHARED "shared"
/* `copy`, `give`, `truncate` and `spawn` used as a NAME: the lexer's own decision (contextualWord in kama.l), so the
   keyword tokens COPY/GIVE/TRUNCATE/SPAWN mean only the hand-off, the conversion and the spawn, and never begin a name.
   Admitted exactly where SLOT is. Aliased for FILE_KW's reason: a diagnostic names the word, and reservedWordNote
   recognises it. */
%token <string> COPY_NAME "copy"
%token <string> GIVE_NAME "give"
%token <string> TRUNCATE_NAME "truncate"
%token <string> SPAWN_NAME "spawn"
%token <string> OUT_NAME "out"
%token <string> FN FNPTR FOR FOREACH HARDWARE IF IMMUTABLE IN
%token <string> INT8 INT16 INT32 INT64 SPAWN SCOPE PARALLEL_FOR PARALLEL_SPAWN
%token <string> MATCH
%token <string> NEW NULL_LITERAL OPERATOR OUT SIZEOF ALIGNOF TRY ASM
/* The intrinsics the compiler lowers at the CALL SITE — `addr(of:)`, `drop(ptr:)`, `copyElements(ptr:, from:,
   count:)`, `panic(msg:)`, `assert(cond:, msg:)`, `debugAssert(cond:, msg:)`. Reserved words, like
   `sizeof`/`bitcast`: they were floor NAMES, so a local or a parameter could take one and a `fn assert`
   could be declared beside the intrinsic and silently never called. Each is legal only in call position
   (`intrinsic_callee`). `debugAssert` and `copyElements` carry their spelling as an alias for the same reason
   FILE_KW does: reservedWordNote matches the token's name against the lexer table, and DEBUG_ASSERT folds
   to `debug_assert`. */
%token <string> ADDR DROP PANIC ASSERT
%token <string> DEBUG_ASSERT "debugAssert"
%token <string> COPY_ELEMENTS "copyElements"
%token <string> OVERRIDE PRIVATE PROTECTED PUBLIC FRIEND
%token <string> REF RETURN SLOT STATIC STRING
%token <string> THIS TRUE TYPE
%token <string> UINT8 UINT16 UINT32 UINT64
/* The two PLATFORM-VARYING integral types (`ptrdiff_t`/`size_t`). Reserved words like every other
   primitive, so a type position (a `type adapter <…>` target list among them) reads them as primitives.
   They were plain IDENTIFIERs until 0.9.136, and every `switch` over a builtin type missed them. */
%token <string> ISIZE USIZE
/* The C ABI elements (0.9.232): `cchar` is C's `char`, an OPAQUE element legal only inside a raw pointer
   (`primitive_type`, never `integral_type`); `clong`/`culong` are C's `long`/`unsigned long`, value types of
   target width (4 on Windows, 8 elsewhere) — the `isize`/`usize` shape, in `integral_type` below. Token
   names equal the spellings uppercased: the parser's reserved-word note case-folds them against the table. */
%token <string> CCHAR CLONG CULONG
%token <string> UNSAFE VIRTUAL VOID
%token <string> WHILE

/* PUNCTUATION AND SINGLE CHARACTER OPERATORS */
%token <token> COMMA ","
%token <token> AT "@"
%token <token> HASH "#"
%token <token> LEFT_BRACKET "["
%token <token> RIGHT_BRACKET "]"

%token <token> LEFT_BRACE "{"
%token <token> RIGHT_BRACE "}"
%token <token> EXCLAMATION "!"
%token <token> PERCENT "%"
%token <token> AMP "&"
%token <token> LPAREN "("
%token <token> RPAREN ")"
%token <token> STAR "*"
%token <token> PLUS "+"
%token <token> MINUS "-"
%token <token> DOT "."
%token <token> ELLIPSIS "..."
%token <string> GIVE COPY
%token <token> WHEN "when"
%token <token> SLASH "/"
%token <token> COLONCOLON "::"
%token <token> WALRUS ":="
%token <token> COLON ":"
%token <token> SEMICOLON ";"
%token <token> LT "<"
%token <token> EQ "="
%token <token> GT ">"
%token <token> QUESTION "?"
%token <token> BAR "|"
%token <token> TILDE "~"
%token <token> CARET "^"

/* MULTI-CHARACTER OPERATORS */
%token <token> PLUSEQ MINUSEQ STAREQ DIVEQ MODEQ
%token <token> XOREQ  ANDEQ OREQ LTLT GTGT GTGTEQ LTLTEQ EQEQ NOTEQ
%token <token> LEQ GEQ ANDAND OROR PLUSPLUS MINUSMINUS

/* non-terminals */
%type <token> assignment_operator overloadable_operator handoff_default
%type <strings> qualifier
%type <string> intrinsic_name
%type <identifier> intrinsic_callee
%type <expression> expression expression_opt literal boolean_literal variable_initializer spawn_stack
%type <expression> parenthesized_expression constant_expression boolean_expression for_condition_opt
%type <expression> for_condition unary_expression variable_reference primary_expression_no_parenthesis array_literal
%type <expression> postfix_expression cast_expression bitcast_expression sizeof_expression member_access element_access this_access
%type <expression> as_downcast_expression interp_expr interp_hole
%type <interpstring> interp_body
%type <expressionlist> interp_index
%type <expression> base_access primary_expression multiplicative_expression additive_expression
%type <expression> shift_expression relational_expression equality_expression and_expression
%type <expression> exclusive_or_expression inclusive_or_expression conditional_and_expression
%type <expression> conditional_expression conditional_or_expression
%type <expressionlist> expression_list
%type <statement> compilation_unit code_declaration type_declaration function_declaration statement
%type <statement> plain_function_declaration
%type <statement> declaration_statement local_variable_declaration embedded_statement embedded_statement_no_if local_constant_declaration
%type <statement> empty_statement selection_statement iteration_statement jump_statement if_statement
%type <statement> while_statement do_statement for_statement foreach_statement
%type <statement> break_statement continue_statement return_statement enum_declaration
%type <statement> marked_type_declaration spawn_statement scope_statement parallel_for_statement parallel_spawn_statement arm_value_statement asm_statement
%type <statement> borrow_statement
%type <borrowbindinglist> borrow_bindings
%type <borrowbinding> borrow_binding
%type <statement> module_variable_declaration
%type <statementlist> code_opt code_declarations statement_list statement_list_opt if_ladder
%type <statementlist> for_initializer_opt for_initializer for_iterator_opt for_iterator statement_expression_list
%type <importdeclaration> import_entry
%type <importdeclarationlist> import_directives_opt import_entries
%type <strings> import_path export_manifest_opt export_name_list for_kinds_opt kind_name_list
%type <identifier> basic_identifier qualified_identifier type_name type non_array_type simple_type function_return_type type_arg generic_turbofish_name
%type <identifier> primitive_type numeric_type integral_type floating_point_type class_type qualified_identifier_no_generic
%type <identifier> type_param type_param_default_opt type_decl_head kind_clause_opt enum_underlying_opt implements_entry method_when_opt when_clause when_cond_list
%type <identifier> comptime_param comptime_param_type comptime_param_default_opt comptime_arg turbofish_type_name
%type <identifierlist> friend_member_list interface_type_list type_arg_list type_param_list bound_list type_params_opt
%type <identifierlist> comptime_params_opt comptime_param_list comptime_args_opt comptime_arg_list
%type <modifier> modifier function_modifier_opt parameter_modifier_opt
%type <modifierlist> modifiers modifiers_opt
%type <parameter> parameter
%type <parameterlist> parameter_list parameter_list_opt
%type <block> block method_body operator_body constructor_body
%type <variabledeclarator> variable_declarator
%type <variabledeclaratorlist> variable_declarators
%type <constvariabledeclarator> constant_declarator
%type <constvariabledeclaratorlist> constant_declarators
%type <expressionstatement> expression_statement statement_expression assignment invocation_expression match_expression
%type <matcharm> match_arm match_pattern
%type <matcharmlist> match_arms
%type <argumentlist> match_bindings
%type <argument> match_binding
%type <expressionstatement> object_creation_expression new_expression new_tail new_value post_increment_expression post_decrement_expression
%type <expressionstatement> pre_increment_expression pre_decrement_expression
   /* %type <unaryexpression> unary_expression */
   /*%type <binaryexpression>*/
%type <argument> argument attr_arg
%type <argumentlist> argument_list_opt argument_list attr_arg_list parallel_clauses_opt
%type <attribute> attribute
%type <attributelist> attribute_list file_directive_opt
%type <enummemberdecl> enum_member_declaration
%type <enummemberdecllist> enum_member_declarations_opt enum_member_declarations
%type <enumbody> enum_class_body
%type <adapterbody> adapter_body adapter_members
%type <adaptertargets> adapter_target_list adapter_targets
%type <statement> marked_adapter_declaration
%type <classbasedecl> class_base_opt class_base
%type <classmemberdecl> class_member_declaration plain_class_member constant_declaration field_declaration method_declaration friend_declaration comptime_assert_statement
%type <classmemberdecl> operator_declaration constructor_declaration destructor_declaration
%type <classmemberdecllist> class_body class_member_declarations_opt class_member_declarations
%type <operatordeclarator> operator_declarator overloadable_operator_declarator
%type <constructordeclarator> constructor_declarator
%type <constructorinitializer> constructor_initializer_opt constructor_initializer
%type <string> const_opt method_marker_opt hardware_opt unsafe_opt method_name kind_name friend_member_name name_word binding_word

%start compilation_unit

%%

/*------------------------------------------------------------------------------ 
                              Useful Debug Printing

{ fprintf(stdout,"line: %d column: %d (%s)\n", yyget_extra(scanner)->line_number, yyget_extra(scanner)->column_number, ($1)->c_str()); }
------------------------------------------------------------------------------*/

/*------------------------------------------------------------------------------ 
                              Compilation Unit 
------------------------------------------------------------------------------*/

compilation_unit
  : file_directive_opt import_directives_opt export_manifest_opt code_opt  { yyget_extra(scanner)->compilationUnit = CreateCompilationUnit( SCANNER_CODEGENCONTEXT, yyget_extra(scanner)->codeGenContext->getModuleName(), $2, $3, $4); TAKE_SEGS(yyget_extra(scanner)->compilationUnit->exportListPos, $3); yyget_extra(scanner)->compilationUnit->qualifiedIds = std::move((SCANNER_CODEGENCONTEXT).qualifiedIds);
      yyget_extra(scanner)->compilationUnit->fileGate = $1;
      /* Closure-pruning facts, harvested HERE because this is the one reduction every parse goes through,
         and because it is before any emitter exists to rewrite the decl list (see CompilationUnit). */
      harvestUnitFacts(yyget_extra(scanner)->compilationUnit);
      /* A suffixed boundary magnitude (`128i8`) still parked was never claimed by a unary minus, so it
         really does not fit the width its own suffix states. Wide UNSUFFIXED literals do not come here —
         a destination may still claim one, so their report is the emitter's (see makeUnsuffixedInt). */
      (SCANNER_CODEGENCONTEXT).reportPendingWideLits();
      yyget_extra(scanner)->compilationUnit->identTokens.insert(yyget_extra(scanner)->identTokens.begin(),
                                                                yyget_extra(scanner)->identTokens.end());
      yyget_extra(scanner)->compilationUnit->lineFlags = std::move(yyget_extra(scanner)->lineFlags);
      yyget_extra(scanner)->compilationUnit->spawnsFiber = yyget_extra(scanner)->spawnsFiber;
      yyget_extra(scanner)->compilationUnit->sharedFns = std::move((SCANNER_CODEGENCONTEXT).sharedFns);
      yyget_extra(scanner)->compilationUnit->jobForm = yyget_extra(scanner)->jobForm; }
  ;

/* THE FILE GATE — `file @compileFor(!ARCH_WASM32);`, a unit's FIRST line, before `import { … };`.
   It gates the WHOLE unit the way `@compileFor` gates one declaration: a build the flags exclude never
   admits the file at all, so a native-only source costs a wasm build nothing.

   ⚠️ Leading `file`, not attribute-first, and the ordering was MEASURED rather than argued. At this
   position `@compileFor(X) file;` costs TWO conflicts against `%expect 1`: on seeing `@` at unit start
   the parser must choose immediately between the gate and an ordinary declaration's attribute list, and
   the token that distinguishes them sits arbitrarily far past the whole list. `file` decides in one
   token and costs nothing. (At top-level DECLARATION position all three candidates measured clean —
   which is why the rule is: measure a grammar question at the position it will occupy.)

   The payload is an ordinary `attribute_list`, reused verbatim so no new attribute machinery is owed —
   `@compileFor(FLAG)`, `(!FLAG)` and `(A, B)` already parse. Restricting it to `@compileFor` is the
   DRIVER's job (fileGateActive), not the grammar's, for the reason the bodyless `extern` forms give:
   a shape rejection carries a sentence, a parse error carries a token name. */
file_directive_opt
  : /* Nothing */   { $$ = SharedAttributeList(); }
  | FILE_KW attribute_list SEMICOLON   { $$ = $2; }
  ;

/* The module's PUBLIC SURFACE, declared once at the top: `export { A, B, C };`. A name here must be a
   top-level declaration IN THIS FILE; everything unlisted is module-private. Declarations themselves carry
   no visibility modifier (so `type`/`fn` syntax stays uniform). Mirrors `import a::b::{A, B}`. */
export_manifest_opt
  : /* Nothing */   { $$ = std::make_shared<StringList>(); }
  | EXPORT LEFT_BRACE export_name_list trailing_comma_opt RIGHT_BRACE SEMICOLON   { $$ = $3; }
  ;
export_name_list
  : IDENTIFIER   { $$ = std::make_shared<StringList>(); $$->push_back($1); STAMP_SEG($$, @1); }
  | export_name_list COMMA IDENTIFIER   { $1->push_back($3); $$ = $1; STAMP_SEG($$, @3); }
  ;

/* Module imports (`::`-path resolved to a source file by the driver). Four forms:
     import a::b;                 -- load; qualified-only access (a::b::X)
     import a::b as m;            -- load + module alias (m::X)
     import a::b::{X, Y as Z};    -- load + per-symbol, unqualified (Y bound as Z)                       */
/* ONE import block per file, exactly as there is one export block. The block is the section: every name
   the file brings in is written in one place, so a reader finds them all without scanning. */
import_directives_opt
  : /* Nothing */   { $$ = std::make_shared<ImportDeclarationList>(); }
  | IMPORT LEFT_BRACE import_entries trailing_comma_opt RIGHT_BRACE SEMICOLON   { $$ = $3; }
  ;
/* A trailing comma is allowed in both blocks. They are the two multi-line lists in the language, and a
   list you append to line-by-line should not make the previous line part of the diff. */
trailing_comma_opt
  : /* Nothing */
  | COMMA
  ;
import_entries
  : import_entry   { $$ = std::make_shared<ImportDeclarationList>(); $$->push_back($1); }
  | import_entries COMMA import_entry   { $1->push_back($3); $$ = $1; }
  ;
/* ⚠️ The spans need SPLITTING, because the path does. `modulePath` is every segment but the last, so
   `modulePathPos` must be too — buildPositions bails when the two disagree, which silently un-indexes every
   module segment (hover and prepareRename on `std::` stop answering). The LAST span belongs to the symbol,
   whose IdentifierNode is synthesized by makeImportEntry and would otherwise carry no source position at
   all, breaking go-to-definition and rename on an imported NAME. */
import_entry
  : import_path   { $$ = makeImportEntry(SCANNER_CODEGENCONTEXT, $1, SharedString()); IMPORT_SPANS($$, $1); }
  | import_path AS IDENTIFIER   { $$ = makeImportEntry(SCANNER_CODEGENCONTEXT, $1, $3); IMPORT_SPANS($$, $1); }
  ;
import_path
  : IDENTIFIER   { $$ = std::make_shared<StringList>(); $$->push_back($1); STAMP_SEG($$, @1); }
  | import_path COLONCOLON IDENTIFIER   { $1->push_back($3); $$ = $1; STAMP_SEG($$, @3); }
  ;
code_opt
  : /* Nothing */   { $$ = std::make_shared<StatementList>(); }
  | code_declarations
  ;
code_declarations
  : code_declaration   { $$ = std::make_shared<StatementList>(); $$->push_back($1); }
  | code_declarations code_declaration   { $1->push_back($2); }
  /* Error recovery, LAST RESORT (LSP M5.3). Only reached when the statement- and member-level arms
   * above could not resync — an unbalanced brace, typically. Unlike those, this one loses a whole
   * `type` or `fn`, which makes every reference to it read as undeclared: that is the one recovery
   * outcome that carpets a file with false semantic errors. Hence the counter — the LSP publishes
   * semantic diagnostics from a partial parse EXCEPT when this arm fired (see lspAnalyze).
   *
   * Note this cannot recover garbage as the very first token of the file: with `parse.lac full` the
   * header nonterminals have not reduced yet at the initial state, so nothing on the stack carries an
   * `error` action. A file whose first character is garbage has nothing worth recovering anyway. */
  | error   { $$ = std::make_shared<StatementList>(); yyget_extra(scanner)->codeGenContext->droppedTopLevelDecl++; }
  | code_declarations error   { $$ = $1; yyget_extra(scanner)->codeGenContext->droppedTopLevelDecl++; }
  ;
code_declaration
  : function_declaration
  | type_declaration
  | module_variable_declaration
  | comptime_assert_statement   { $$ = $1; }   /* `comptime assert(…)` as a top-level declaration (M7) */
  ;

/* Module-level mutable static (MCU campaign step 1). `STATIC` is a unique prefix at top level
   (fn/type don't start with it), so no conflict. Reuses `variable_declarators`;
   const-init + value/UnsafePtr/InlineArray legality are enforced semantically in the emitter. */
module_variable_declaration
  : STATIC hardware_opt type variable_declarators SEMICOLON   { auto mv = std::make_shared<ModuleVariableDeclaration>(SCANNER_CODEGENCONTEXT, $3, $4); mv->isHardware = ($2 != nullptr); $$ = mv; }
  | attribute_list STATIC hardware_opt type variable_declarators SEMICOLON   { auto mv = std::make_shared<ModuleVariableDeclaration>(SCANNER_CODEGENCONTEXT, $4, $5); mv->isHardware = ($3 != nullptr); mv->attributes = $1; $$ = mv; }   /* `@section(".x") static …` */
  | COMPTIME type variable_declarators SEMICOLON   { auto mv = std::make_shared<ModuleVariableDeclaration>(SCANNER_CODEGENCONTEXT, $2, $3); mv->isComptime = true; $$ = mv; }   /* `comptime NAME = <expr>` — a named compile-time constant (6b-2) */
  | attribute_list COMPTIME type variable_declarators SEMICOLON   { auto mv = std::make_shared<ModuleVariableDeclaration>(SCANNER_CODEGENCONTEXT, $3, $4); mv->isComptime = true; mv->attributes = $1; $$ = mv; }   /* `@section(".flash") comptime …` */
  ;

/*------------------------------------------------------------------------------ 
                              Literals 
------------------------------------------------------------------------------*/

literal
  : boolean_literal
  /* An unsuffixed integer literal is `int32`, and one that does not FIT int32 is an ERROR — see
     makeUnsuffixedInt. That subsumes the portability bug this block used to carry: `strtol` returns a
     `long`, which is 64-bit on Unix and 32-BIT ON WINDOWS (LLP64), so a literal past 2147483647
     SATURATED to LONG_MAX there and the same source meant a different number depending on who built it.
     `att.depthSlice = 4294967295` — WebGPU's DEPTH_SLICE_UNDEFINED — compiled to 2147483647, wgpu
     rejected the render pass with "Depth slice was provided but the color attachment's view is not 3D",
     and the native examples/webgpu triangle drew nothing on Windows while being correct on macOS.
     Rejecting the literal outright cannot regress that way: strtoull is 64-bit on every platform AND the
     value never reaches a narrowing step. The host-dependent wrap and the silent wrap are one bug. */
  | DEC_LITERAL_NO_SUFFIX   { $$ = makeUnsuffixedInt(SCANNER_CODEGENCONTEXT, *$1, 10, &@1, scanner); }
  | HEX_LITERAL_NO_SUFFIX   { $$ = makeUnsuffixedInt(SCANNER_CODEGENCONTEXT, *$1, 16, &@1, scanner); }
  | OCT_LITERAL_NO_SUFFIX   { $$ = makeUnsuffixedInt(SCANNER_CODEGENCONTEXT, $1->substr(2), 8, &@1, scanner); }
  | BASED_LITERAL_NO_SUFFIX   { std::string::size_type underscoreIndex = $1->rfind('_');   /* the base tail follows the LAST run: `0b1010_1010_2` */
    int base = (int)strtoll($1->substr(underscoreIndex + 1).c_str(), NULL, 10);
    /* The digit run is [2, underscoreIndex): `underscoreIndex - 2` characters. This said `- 3` and dropped the
       LAST digit of every based literal (`0b101010_2` was 21) — found by the digit-separator fixture (0.9.227). */
    $$ = makeUnsuffixedInt(SCANNER_CODEGENCONTEXT, $1->substr(2, underscoreIndex - 2), base, &@1, scanner);
  }
  | DEC_LITERAL   { $$ = createIntegerLiteralNode(SCANNER_CODEGENCONTEXT,  10, *$1, *$1, &@1, scanner ); }
  | HEX_LITERAL   { $$ = createIntegerLiteralNode(SCANNER_CODEGENCONTEXT,  16, $1->substr(2), *$1, &@1, scanner ); }
  | OCT_LITERAL   { $$ = createIntegerLiteralNode(SCANNER_CODEGENCONTEXT,  8, $1->substr(2), *$1, &@1, scanner ); }
  | BASED_LITERAL   { $$ = createIntegerLiteralNode(SCANNER_CODEGENCONTEXT,  0, $1->substr(2), *$1, &@1, scanner ); }

  /* strtof/strtod (not std::stof/stod): a float literal at/above the type max (e.g. FLT_MAX) makes the
     std:: versions THROW std::out_of_range, which was uncaught and terminated the compiler. strtof/strtod
     saturate to ±inf on overflow (C-idiomatic) instead — no crash on a boundary literal. */
  | FLOAT_LITERAL_NO_SUFFIX   { $$ = makeFloatLiteral(SCANNER_CODEGENCONTEXT, *$1, 0,  &@1, scanner); }
  | FLOAT_LITERAL_32   { $$ = makeFloatLiteral(SCANNER_CODEGENCONTEXT, *$1, 32, &@1, scanner); }
  | FLOAT_LITERAL_64   { $$ = makeFloatLiteral(SCANNER_CODEGENCONTEXT, *$1, 64, &@1, scanner); }
  | CHARACTER_LITERAL   { $$ = std::make_shared<CharNode>(SCANNER_CODEGENCONTEXT, (uint32_t)strtoul($1->c_str(), NULL, 10)); }
  | STRING_LITERAL   { $$ = std::make_shared<StringNode>(SCANNER_CODEGENCONTEXT, $1); }
  | interp_expr
  | STRING_TAG STRING_LITERAL   { auto n = std::make_shared<InterpolatedStringNode>(SCANNER_CODEGENCONTEXT); n->parts.push_back($2); n->tag = $1; $$ = n; }   /* a tagged plain string: one part, no holes */
  | STRING_TAG interp_expr   { std::static_pointer_cast<InterpolatedStringNode>($2)->tag = $1; $$ = $2; }   /* a tagged interpolation */
  | NULL_LITERAL   { $$ = std::make_shared<NullNode>(SCANNER_CODEGENCONTEXT); }
  ;

/* String interpolation `"a ${x} b ${y} c"`. The lexer emits: a literal chunk (ISTR_CHUNK) before each hole
   and a final tail chunk, with the hole's identifier/member/index tokens in between. `interp_body` gathers
   CHUNK hole (CHUNK hole)* (parts.size()==holes.size()); `interp_expr` appends the trailing tail chunk so
   parts.size()==holes.size()+1. Holes are restricted to an identifier — or `this` — with `.field`/`[index]`
   accessors. `this` is the one keyword admitted as a head: inside a method a hole naming `this.id` is the
   natural spelling, and refusing it forced a local that says nothing (KR-81). */
interp_expr
  : interp_body ISTR_CHUNK   { $1->parts.push_back($2); $$ = $1; }
  ;
interp_body
  : ISTR_CHUNK interp_hole
      { $$ = std::make_shared<InterpolatedStringNode>(SCANNER_CODEGENCONTEXT); $$->parts.push_back($1); $$->holes.push_back($2); $$->specs.push_back(nullptr); }
  | ISTR_CHUNK interp_hole ISTR_SPEC
      { $$ = std::make_shared<InterpolatedStringNode>(SCANNER_CODEGENCONTEXT); $$->parts.push_back($1); $$->holes.push_back($2); $$->specs.push_back($3); }
  | interp_body ISTR_CHUNK interp_hole
      { $1->parts.push_back($2); $1->holes.push_back($3); $1->specs.push_back(nullptr); $$ = $1; }
  | interp_body ISTR_CHUNK interp_hole ISTR_SPEC
      { $1->parts.push_back($2); $1->holes.push_back($3); $1->specs.push_back($4); $$ = $1; }
  ;
interp_hole
  : IDENTIFIER   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | THIS         { $$ = thisNode(scanner); }
  | interp_hole DOT IDENTIFIER   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | interp_hole LEFT_BRACKET interp_index RIGHT_BRACKET   { CHAIN_LINK(@$); $$ = std::make_shared<ElementAccessNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
  ;
interp_index
  : IDENTIFIER              { $$ = std::make_shared<ExpressionList>(); $$->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1)); }
  | DEC_LITERAL_NO_SUFFIX   { $$ = std::make_shared<ExpressionList>(); $$->push_back(makeUnsuffixedInt(SCANNER_CODEGENCONTEXT, *$1, 10, &@1, scanner)); }
  ;
/* The three hand-off/conversion words used as a name, and every word a BINDING may be spelled with. A `match`
   payload's label is its field's name and a pattern or `foreach` binding is a local, so each takes every contextual
   word, as a declarator does; they used to take a bare IDENTIFIER, so `case V(slot: n)` could not destructure a
   payload declared `V(int32 slot)`.
   `out` and `when` joined in `0.9.1015` (KR-430). The lexer decides `out` as it decides `give` (OUT_NAME unless a
   name follows). `when` is decided HERE: the lexer always says WHEN, and since a `when [` clause follows a method's
   header, an implements entry or a kind word, where no name can stand, admitting WHEN as a name costs no conflict. */
name_word
  : COPY_NAME       { $$ = $1; }
  | GIVE_NAME       { $$ = $1; }
  | TRUNCATE_NAME   { $$ = $1; }
  | SPAWN_NAME      { $$ = $1; }
  | OUT_NAME        { $$ = $1; }
  | WHEN            { $$ = std::make_shared<std::string>("when"); }
  ;
binding_word
  : IDENTIFIER   { $$ = $1; }
  | TYPE         { $$ = $1; }
  | SLOT         { $$ = $1; }
  | FILE_KW      { $$ = $1; }
  | name_word    { $$ = $1; }
  ;
boolean_literal
  : TRUE   { $$ = std::make_shared<BooleanNode>(SCANNER_CODEGENCONTEXT, true); }
  | FALSE   { $$ = std::make_shared<BooleanNode>(SCANNER_CODEGENCONTEXT, false); }
  ;

/*------------------------------------------------------------------------------ 
                              Basic Identification 
------------------------------------------------------------------------------*/

qualified_identifier
  : basic_identifier
  | qualifier basic_identifier   { $$ = $2; $$->setQualifier($1); TAKE_SEGS($$->qualifierPos, $1); (SCANNER_CODEGENCONTEXT).qualifiedIds.push_back($$); }
  ;
intrinsic_name
  : ADDR { $$ = $1; } | DROP { $$ = $1; } | COPY_ELEMENTS { $$ = $1; } | PANIC { $$ = $1; } | ASSERT { $$ = $1; } | DEBUG_ASSERT { $$ = $1; }
  ;
intrinsic_callee
  : intrinsic_name  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); STAMP_LOC($$, @1); }
  | qualifier intrinsic_name  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $2, $1); STAMP_LOC($$, @2); TAKE_SEGS($$->qualifierPos, $1); (SCANNER_CODEGENCONTEXT).qualifiedIds.push_back($$); }
  ;
qualifier
  : IDENTIFIER COLONCOLON { $$ = std::make_shared<StringList>(); $$->push_back($1); STAMP_SEG($$, @1); }
  | qualifier IDENTIFIER COLONCOLON { $1->push_back($2); STAMP_SEG($1, @2); }
  ;
basic_identifier
  : IDENTIFIER comptime_args_opt   {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1);
        if ($2 && !$2->empty()) {   /* `Buf#(4)` — a type whose only parameters are compile-time values */
            id->genericArgs = $2;
            id->genericArg  = (*$2)[0];
            id->nTypeArgs   = 0;
        }
        $$ = id;
    }
  | IDENTIFIER LT { yyget_extra(scanner)->genericDepth++; } type_arg_list GT { yyget_extra(scanner)->genericDepth--; } comptime_args_opt   {
        /* The first mid-rule bumped genericDepth on the opening `<` so the lexer splits a nested `>>`
           close (see kama.l); the second drops it back on the `>` — BEFORE `#(…)`, so a `>>` inside a
           compile-time argument (`InlineArray<int32>#(N >> 1)`) still lexes as a shift. */
        /* `Name<A, B, …>` — the type args are a LIST. `genericArg` mirrors [0] so every
           single-arg consumer (UnsafePtr/collections/guards) is untouched; multi-arg sites read genericArgs. */
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, std::make_shared<StringList>(), (*$4)[0]);
        id->genericArgs = $4;
        id->nTypeArgs   = (int)$4->size();
        /* `InlineArray<int32>#(4)` — values are APPENDED, so the merged vector is positionally the
           same one the declaration's typeParams/constTypes describe. */
        if ($7) for (auto& a : *$7) id->genericArgs->push_back(a);
        STAMP_LOC(id, @1);   /* the NAME only — rename must not swallow `<A, B, …>` */
        $$ = id;
    }
  ;
/* Comma-separated type arguments: `int32`, `int32, string`, `int32, DynamicArray<int>` — mirrors
   interface_type_list. Always length ≥ 1 (the `<…>` syntax requires at least one). */
type_arg_list
  : type_arg   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | type_arg_list COMMA type_arg   { $1->push_back($3); $$ = $1; }
  ;
/* A generic argument is a TYPE — nothing else. It carried an integer value too until compile-time
   values moved to `#(…)`; `InlineArray<float32, 4>` is now `InlineArray<float32>#(4)`, and the
   parenthesised form `InlineArray<T, (N+1)>` that the old spelling needed (to keep `>` from closing
   the list) is spelled `InlineArray<T>#(N + 1)` with no parenthesis owed. */
type_arg
  : type
  | IDENTIFIER COLON type   { $3->argName = $1; $$ = $3; }   /* NAMED override: `A: Arena` skips an earlier default */
  ;

qualified_identifier_no_generic
  : IDENTIFIER  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); }
    /* Reading a `type`-named binding. This is the production that makes the contextual rule WHOLE: without
       it you could declare such a name and never read it, which is worse than not allowing it. */
  | TYPE  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | SLOT  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); }   /* ...and `slot`, contextual for the same reason */
  | FILE_KW  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); }   /* ...and `file` — `File file = …` is the spelling a user reaches for first */
  | name_word  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); }   /* ...and `copy`/`give`/`truncate` */
    /* The name only, NOT `Ns::Name` — this is the production an `Enum::Member` read or a `mod::fn` call
       reduces through, and rename REPLACES the range: a whole-production span would eat the qualifier. */
  | qualifier IDENTIFIER  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $2, $1); STAMP_LOC($$, @2); TAKE_SEGS($$->qualifierPos, $1); (SCANNER_CODEGENCONTEXT).qualifiedIds.push_back($$); }
  ;

type_name
  : qualified_identifier
  ;

/*------------------------------------------------------------------------------ 
                              Types 
------------------------------------------------------------------------------*/

type
  : non_array_type
  ;
non_array_type
  : simple_type
  | type_name
  ;
simple_type
  : primitive_type
  | class_type
  ;
primitive_type
  : numeric_type
  | BOOL   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_BOOL_VAL); }
  | CHAR   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_CHAR_VAL); }
  /* `cchar` is a primitive but NOT an integral type: an integral type gets the four value conformances and
     admits a value, and a C `char` element has neither — it exists to be pointed at. The emitter refuses
     every bare use (rejectBareCChar). */
  | CCHAR  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_CCHAR_VAL); }
  ;
numeric_type
  : integral_type
  | floating_point_type
  ;
integral_type
  : UINT8   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_UINT8_VAL); }
  | UINT16   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_UINT16_VAL); }
  | UINT32   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_UINT32_VAL); }
  | UINT64   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_UINT64_VAL); }
  | INT8   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_INT8_VAL); }
  | INT16   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_INT16_VAL); }
  | INT32   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_INT32_VAL); }
  | INT64   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_INT64_VAL); }
  /* Platform-varying, so deliberately absent from every FIXED-width rule the emitter keys off this list:
     `scalarByteSize` and the integral-range fold both refuse them by an explicit case, not by falling
     through a `default:`. Being integral types here is what gives them the four value conformances. */
  | ISIZE   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_ISIZE_VAL); }
  | USIZE   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_USIZE_VAL); }
  /* ...and C's `long`/`unsigned long` (0.9.232), whose width is the TARGET's — 4 bytes on Windows, 8
     elsewhere — so they take the same explicit refusals as the size types at every fixed-width rule. */
  | CLONG   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_CLONG_VAL); }
  | CULONG  { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_CULONG_VAL); }
  ;
floating_point_type
  : FLOAT32   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_FLOAT32_VAL); }
  | FLOAT64   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_FLOAT64_VAL); }
  ;
class_type
  : STRING   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_STRING_VAL); }
  ;

type_declaration
  : enum_declaration
  | marked_type_declaration
  | marked_adapter_declaration
  ;

/* `type <kind> Name { … }` — the ownership-model declaration. The kind word
   (`value`/`resource`/`contract`) is an ordinary IDENTIFIER checked by the emitter, so it
   is never reserved. `type` marks every type declaration (greppable, like `fn`). All three
   kinds share the class body; the emitter routes `contract` to the fat-pointer vtable path. */
marked_type_declaration
  : TYPE modifiers_opt IDENTIFIER type_decl_head kind_clause_opt for_kinds_opt class_base_opt class_body semicolon_opt
    {      $$ = makeTypeDeclaration(SCANNER_CODEGENCONTEXT, SharedAttributeList(), $2, $3, $4, $5, $6, $7, $8); }
  | attribute_list TYPE modifiers_opt IDENTIFIER type_decl_head kind_clause_opt for_kinds_opt class_base_opt class_body semicolon_opt
    {      $$ = makeTypeDeclaration(SCANNER_CODEGENCONTEXT, $1, $3, $4, $5, $6, $7, $8, $9); }   /* `@generate(...) type …` */
  /* `type expose value V` — a C layout kama OWNS and the generated host header publishes (KR-52), the
     pair of `type extern value`. `expose` is spelled only HERE, directly after `type`, rather than joining the
     member `modifier` set: that set is shared with fields and methods, where `expose` is a parse error
     (tests/xfail/expose_on_method), and one position keeps a type's spelling to one. */
  | TYPE EXPOSE modifiers_opt IDENTIFIER type_decl_head kind_clause_opt for_kinds_opt class_base_opt class_body semicolon_opt
    {      $3->insert($3->begin(), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $2));
           $$ = makeTypeDeclaration(SCANNER_CODEGENCONTEXT, SharedAttributeList(), $3, $4, $5, $6, $7, $8, $9); }
  | attribute_list TYPE EXPOSE modifiers_opt IDENTIFIER type_decl_head kind_clause_opt for_kinds_opt class_base_opt class_body semicolon_opt
    {      $4->insert($4->begin(), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3));
           $$ = makeTypeDeclaration(SCANNER_CODEGENCONTEXT, $1, $4, $5, $6, $7, $8, $9, $10); }
  ;

/* `type adapter <int8, Uuid, …> implements C { …methods… <int8> { …methods… } }` — a type's conformance to C,
   written OUTSIDE the type's declaration, in C's own module (the emitter enforces where). The kind word
   stays a positional bare IDENTIFIER (the emitter checks it is `adapter`), so it is never reserved and
   `int32 adapter = 1;` keeps working.

   NO CONFLICT with `marked_type_declaration`, even though both begin `TYPE modifiers_opt IDENTIFIER`: its
   `type_decl_head` continues with the NAME, an IDENTIFIER, while this one continues with `<`. One token of
   lookahead separates them. Inside the body a section also begins with `<`, which no class member can. */
marked_adapter_declaration
  : TYPE modifiers_opt IDENTIFIER adapter_targets class_base_opt adapter_body semicolon_opt
    { auto n = std::make_shared<AdapterNode>(SCANNER_CODEGENCONTEXT, $2, $4, $5, $6);
      n->kindWord = $3;
      $$ = n; }
  /* `@compileFor(OS_WINDOWS) type adapter <…> implements C { … }` — a per-platform conformance, gated like any
     top-level declaration (KR-370). The same one-token split from `marked_type_declaration` as the bare form. */
  | attribute_list TYPE modifiers_opt IDENTIFIER adapter_targets class_base_opt adapter_body semicolon_opt
    { auto n = std::make_shared<AdapterNode>(SCANNER_CODEGENCONTEXT, $3, $5, $6, $7);
      n->kindWord = $4;
      n->attributes = $1;
      $$ = n; }
  ;
/* `<int32, Uuid, DynamicArray<uint8>, Optional>` — the targets are TYPES. One nonterminal owns the
   `genericDepth` mid-rules for both places a target list appears (the head and a section), so a nested
   close `>>` lexes as two `>`; spelling the mid-rules twice would make two empty nonterminals that
   reduce/reduce-conflict (see the note on parameter_modifier_opt). */
adapter_targets
  : LT { yyget_extra(scanner)->genericDepth++; } adapter_target_list GT { yyget_extra(scanner)->genericDepth--; }
    { $$ = $3; }
  ;
adapter_target_list
  : type   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | adapter_target_list COMMA type   { $1->push_back($3); $$ = $1; }
  ;
/* A member is either shared by every target, or inside a `<…> { … }` SECTION that overrides it for the
   targets it names. A section can only begin with `<`, which no class member can, so the two are
   distinguishable with no lookahead trickery. */
adapter_body
  : LEFT_BRACE RIGHT_BRACE   { $$ = std::make_shared<AdapterBody>();
                               $$->members  = std::make_shared<ClassMemberDeclarationList>();
                               $$->sections = std::make_shared<AdapterSectionList>(); }
  | LEFT_BRACE adapter_members RIGHT_BRACE   { $$ = $2; }
  ;
adapter_members
  : class_member_declaration
    { $$ = std::make_shared<AdapterBody>();
      $$->members  = std::make_shared<ClassMemberDeclarationList>();
      $$->sections = std::make_shared<AdapterSectionList>();
      $$->members->push_back($1); }
  | adapter_targets LEFT_BRACE class_member_declarations_opt RIGHT_BRACE
    { $$ = std::make_shared<AdapterBody>();
      $$->members  = std::make_shared<ClassMemberDeclarationList>();
      $$->sections = std::make_shared<AdapterSectionList>();
      auto sec = std::make_shared<AdapterSection>(); sec->targets = $1; sec->members = $3;
      $$->sections->push_back(sec); }
  | adapter_members class_member_declaration   { $1->members->push_back($2); $$ = $1; }
  | adapter_members adapter_targets LEFT_BRACE class_member_declarations_opt RIGHT_BRACE
    { auto sec = std::make_shared<AdapterSection>(); sec->targets = $2; sec->members = $4;
      $1->sections->push_back(sec); $$ = $1; }
  ;

/* Kind gate on a `type contract`: `for value, view` — a COMMA LIST of kind words meaning "any of these"
   may implement it. There is no `|` alternative here and never was, whatever older comments spelled.
   MANDATORY on a contract (enforced by the emitter), forbidden on value/resource. Kind words are
   contextual identifiers, so the list is IDENTIFIERs and the emitter decides which are legal. */
for_kinds_opt
  : /* Nothing */   { $$ = std::make_shared<StringList>(); }
  | FOR kind_name_list   { $$ = $2; }
  ;
/* `type resource Pair<T> value when [T: value]` — a KIND CLAUSE: the declaration is a `resource`, and each instance
   whose condition holds is a `value` instead (KR-191). The kind word is an IDENTIFIER like the one after `type`, so
   nothing is reserved; which word and which bounds are legal is the emitter's call. No conflict: after the head
   only this clause begins with an IDENTIFIER (`for`, `extends`, `implements` and the body's opening brace are
   keywords or punctuation). */
kind_clause_opt
  : /* Nothing */   { $$ = SharedIdentifier(); }
  | IDENTIFIER when_clause
      { auto k = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1);
        STAMP_LOC(k, @1);
        k->whenParams = $2->whenParams; k->whenBounds = $2->whenBounds; $$ = k; }
  ;
kind_name_list
  : kind_name   { $$ = std::make_shared<StringList>(); $$->push_back($1); }
  | kind_name_list COMMA kind_name   { $1->push_back($3); $$ = $1; }
  ;
/* A kind word. `value`/`resource`/`view`/`intrinsic` are contextual IDENTIFIERs, but `enum` is a
   reserved KEYWORD — it predates the `type` marker (GOALS §3c) — so it can never arrive as one, and
   `for value, enum` was a PARSE error, not an emitter rejection. This arm is the whole cost of that
   asymmetry: ENUM already carries its own text (`%token <string>`, and SAVE_TOKEN runs before the
   keyword lookup), so it needs no synthesized string, and it costs zero conflicts — nothing else can
   follow `for` here. Which words are LEGAL stays the emitter's call, as with every other kind word. */
kind_name
  : IDENTIFIER   { $$ = $1; }
  | ENUM         { $$ = $1; }
  ;
/* The NAME + parameter lists in a type DECLARATION — decoupled from the type-USE production
   (`basic_identifier`, whose `type_arg_list` can't carry bounds). `Foo`, `Foo<K: I + J, V>`, or
   either of those followed by `comptime(int32 N)`. Serves `type` AND `enum`, so both get the
   compile-time value list from this one place. The comptime params are APPENDED to `genericArgs`
   (types first), which is the ordering the declaration splitters and `constTypes` depend on. */
type_decl_head
  : IDENTIFIER comptime_params_opt   {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1);
        if ($2 && !$2->empty()) id->genericArgs = $2;
        STAMP_LOC(id, @1);
        $$ = id;
    }
    /* ⚠️ The `genericDepth--` is its OWN mid-rule action, not the end action, so it fires on the `>`
       and not after `comptime(…)`. Left to the end it would keep the lexer in generic mode across a
       value default, splitting the `>>` in `comptime(int32 N = 1 >> 2)` into two `>`. */
  | IDENTIFIER LT { yyget_extra(scanner)->genericDepth++; } type_param_list GT { yyget_extra(scanner)->genericDepth--; } comptime_params_opt   {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1);
        id->genericArgs = $4;   /* each element is a type_param node carrying its name + bounds */
        if ($7) for (auto& p : *$7) id->genericArgs->push_back(p);   /* values LAST, always */
        STAMP_LOC(id, @1);      /* the NAME only — without this a rename REPLACES `Box<T>`, eating `<T>` */
        $$ = id;
    }
  ;

/*------------------------------------------------------------------------------ 
                              Modifiers 
------------------------------------------------------------------------------*/

modifiers_opt
  : /* Nothing */   { $$ = std::make_shared<ModifierList>(); }
  | modifiers
  ;
modifiers
  : modifier   { $$ = std::make_shared<ModifierList>(); $$->push_back($1); }
  | modifiers modifier  { $1->push_back($2); }
  ;
modifier
  : ABSTRACT   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | EXTERN   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | OVERRIDE   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | PRIVATE   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | PROTECTED   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | PUBLIC   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | FINAL   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | STATIC   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | UNSAFE   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
    /* `unsafe` on a MEMBER is a general modifier, not a dedicated slot like `const_opt` below — and the
       difference is forced, not stylistic. `const`/`hardware` need a slot because they also begin other
       declaration forms (a const field, a `hardware` static), so an `unsafe_opt` sitting in front of
       `const_opt` would make the parser REDUCE the empty `unsafe_opt` on lookahead CONST while
       `constant_declaration` wants to SHIFT it — a shift/reduce conflict. `unsafe` begins no other member
       form, so the list has room for it. It is also what C# does (`public unsafe` and `unsafe public` both
       parse there); the emitter, not the grammar, is what rejects it where no body exists to be unsafe. */
  | DEFAULT   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }   /* `default ctor` — the canonical zero-arg ctor */
  | VIRTUAL   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
    /* `virtual(maxDepth: 2)` / `abstract(maxDepth: 1)` — how many levels may still be added BELOW this
       type. Reuses `argument_list` so the spelling is kama's ordinary named-argument one; the emitter
       checks the name and the value, per the usual permissive-grammar/diagnosing-emitter split. The
       modifier list is shared with methods, so `virtual(maxDepth: 1) fn` parses too and is rejected
       there — the same way a class-named ctor still parses so it can be answered with a sentence. */
  | VIRTUAL LPAREN argument_list RPAREN   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
  | ABSTRACT LPAREN argument_list RPAREN   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
  | IMMUTABLE   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }   /* `immutable value T` — deeply-immutable, shareable across isolates (M6.2) */
  ;

/* A grant's path is a module RELATION, like an import entry, not a use — so it is the one place besides
   `import` a module path may be written (KR-87), and it leaves the list checkModulePaths judges. That is
   what keeps a grant to a module absent from this program inert rather than an unresolvable import. */
friend_declaration
  : FRIEND qualified_identifier LEFT_BRACKET friend_member_list RIGHT_BRACKET SEMICOLON
      { $$ = std::make_shared<FriendGrantNode>(SCANNER_CODEGENCONTEXT, $2, $4); (SCANNER_CODEGENCONTEXT).unjudgeQualified($2.get()); }
  | FRIEND qualified_identifier LEFT_BRACKET ELLIPSIS RIGHT_BRACKET SEMICOLON
      { $$ = std::make_shared<FriendGrantNode>(SCANNER_CODEGENCONTEXT, $2, nullptr); (SCANNER_CODEGENCONTEXT).unjudgeQualified($2.get()); }   // [...] => all privates
  ;
friend_member_list
  : friend_member_name   { $$ = std::make_shared<IdentifierList>(); $$->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1)); }
  | friend_member_list COMMA friend_member_name   { $1->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3)); STAMP_LOC($1->back(), @3); $$ = $1; }
  ;
/* A granted member is named the way it is DECLARED, so the list takes everything a member name can be —
   not the bare IDENTIFIER it used to, which made the `copy` ctor and every operator ungrantable and said
   so with a parse error that even told the reader `copy` CAN name a binding (KR-80).

   The contextual keywords are `method_name`'s, for `method_name`'s reason. The operator forms keep their
   SOURCE spelling here (`operator+`, `operator[]`) and are mangled in resolveFriends, because the mangle
   depends on ARITY — `operator-` is `op_neg` or `op_sub` — which only the owner's method table knows, and
   because the C-name mangle has exactly one authority (the emitter) and the parser must not become a
   second. A grant on `operator*` covers every overload of `*` on that type: the operand-type suffix
   (`op_mul__Vec4`) is something the grant's spelling cannot say. */
friend_member_name
  : IDENTIFIER   { $$ = $1; }
  | name_word    { $$ = $1; }   /* `copy` — the `Copyable` ctor, grantable like any member — `give`, `truncate` */
  | TYPE         { $$ = $1; }
  | SLOT         { $$ = $1; }
  | FILE_KW      { $$ = $1; }
  | OPERATOR overloadable_operator                  { $$ = std::make_shared<std::string>(std::string("operator") + friendOperatorSpelling($2)); }
  | OPERATOR LEFT_BRACKET RIGHT_BRACKET             { $$ = std::make_shared<std::string>("operator[]"); }
  ;

function_modifier_opt
  : /* Nothing */   { $$ = SharedModifier(); }
  | EXPOSE   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }   /* kama→host C-ABI boundary: bare exported symbol */
  ;

/*------------------------------------------------------------------------------ 
                              Functions 
------------------------------------------------------------------------------*/

/* An attribute prefix is factored into ONE arm rather than duplicated per form. It used to be a twin of
   the `fn … block` arm alone — 24 lines of copied action — which is why `extern "h";`, `extern fn`,
   `fnptr` and the place-returning `fn ref T` could not be gated with `@compileFor` at all: nothing was
   wrong with those forms, they simply had no attributed twin and nobody was going to write four more.
   Hoisting it here gives every form attributes at once and DELETES the copy. Which attributes are legal
   on which form is the emitter's call (an include has no body, so `@noheap` is meaningless on one) —
   a rejection can name the reason, where a parse error cannot. */
function_declaration
  : plain_function_declaration   { $$ = $1; }
  | attribute_list plain_function_declaration   {
      if (auto fn = std::dynamic_pointer_cast<FunctionDeclarationNode>($2)) fn->attributes = $1;
      else if (auto inc = std::dynamic_pointer_cast<IncludeNode>($2)) inc->attributes = $1;
      else if (auto xc = std::dynamic_pointer_cast<ExternConstNode>($2)) xc->attributes = $1;
      $$ = $2;
   }
  ;

plain_function_declaration
  : EXTERN STRING_LITERAL SEMICOLON   {
      $$ = std::make_shared<IncludeNode>(SCANNER_CODEGENCONTEXT, $2);   /* extern "<header.h>"; (FFI #include) */
   }
  | EXTERN CONST type IDENTIFIER SEMICOLON   {
      /* `extern const T NAME;` — a C constant a header defines (KR-56): a name and a type, never a value. */
      auto xc = std::make_shared<ExternConstNode>(SCANNER_CODEGENCONTEXT, $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4));
      STAMP_LOC(xc->name, @4);
      $$ = xc;
   }
  | EXTERN FN function_return_type IDENTIFIER LPAREN parameter_list_opt RPAREN SEMICOLON   {
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1), $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, SharedBlock() );
      STAMP_LOC(fn->name, @4);
      $$ = fn;
   }
  | COMPTIME FN function_return_type IDENTIFIER LPAREN parameter_list_opt RPAREN block   {
      /* `comptime fn T name(…)` — a compile-time-only free function (const-eval 6b-3). Monomorphic in v1
         (no type/const params, no `expose` — it is never emitted as a C symbol). */
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  SharedModifier(), $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, $8 );
      STAMP_LOC(fn->name, @4);
      fn->isComptime = true;
      $$ = fn;
  }
  | function_modifier_opt unsafe_opt FN function_return_type IDENTIFIER type_params_opt LPAREN parameter_list_opt RPAREN comptime_params_opt block   {
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $8, $11 );
      STAMP_LOC(fn->name, @5);   /* precise name span */
      /* ...and the DECLARATION's own start, which without this is the end of the previous declaration —
         see STAMP_START. `expose` (RHS 1) is the only non-nullable modifier, so @$ is already right when it
         is present; otherwise the first real token is `unsafe` if written, else `fn`. This is what
         ~10 diagnostics and, through `line(fn->line)`, the `#line` directive of every function body read. */
      if (!$1) STAMP_START(fn, $2 ? @2 : @3);
      fn->isUnsafe = ($2 != nullptr);
      /* Split `<T, K: I + J>` + `comptime(int32 N)` into the parallel typeParams/typeBounds/constTypes. */
      rejectFnTypeParamDefault($6, &@6, scanner);
      rejectFnTypeParamDefault($10, &@10, scanner);
      splitFnParams(fn, $6, $10);
      $$ = fn;
  }
  | function_modifier_opt unsafe_opt FN REF type IDENTIFIER type_params_opt LPAREN parameter_list_opt RPAREN comptime_params_opt block   {
      /* `fn ref T f(ref …)` — a place-returning FREE function (mirrors the `fn ref T` method form).
         The returned place must borrow a `ref`/`out` param (a free fn has no `this`); the escape
         check at the ReturnNode place path enforces it. */
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $5, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $6), $9, $12 );
      STAMP_LOC(fn->name, @6);
      if (!$1) STAMP_START(fn, $2 ? @2 : @3);   /* same nullable-modifier skew as the arm above */
      fn->isRef = true;
      fn->isUnsafe = ($2 != nullptr);
      rejectFnTypeParamDefault($7, &@7, scanner);
      rejectFnTypeParamDefault($11, &@11, scanner);
      splitFnParams(fn, $7, $11);
      $$ = fn;
  }
  | function_modifier_opt unsafe_opt FN CONST REF type IDENTIFIER type_params_opt LPAREN parameter_list_opt RPAREN comptime_params_opt block   {
      /* `fn const ref T f(const ref …)` — a READ-ONLY place-returning free function: the caller may read
         through the place but not assign, `give`, pass it `ref`/`out` or call a non-const method on it.
         Same escape rule as `fn ref T`; the parameter order (`const ref T x`) is the return spelling. */
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $6, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $7), $10, $13 );
      STAMP_LOC(fn->name, @7);
      if (!$1) STAMP_START(fn, $2 ? @2 : @3);
      fn->isRef = true;
      fn->isConstRef = true;
      fn->isUnsafe = ($2 != nullptr);
      rejectFnTypeParamDefault($8, &@8, scanner);
      rejectFnTypeParamDefault($12, &@12, scanner);
      splitFnParams(fn, $8, $12);
      $$ = fn;
  }
  | FNPTR function_return_type IDENTIFIER LPAREN parameter_list_opt RPAREN SEMICOLON   {
      /* `fnptr ret Name(params);` — an explicit function-pointer TYPE.
         A null body marks it as a signature type (collectSignatures -> _sigs). */
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  SharedModifier(), $2, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $5, SharedBlock() );
      STAMP_LOC(fn->name, @3);
      $$ = fn;
  }
  | CONST FNPTR function_return_type IDENTIFIER LPAREN parameter_list_opt RPAREN SEMICOLON   {
      /* `const fnptr ret Name(params);` — a signature whose bound methods are all `const fn`, so a
         `BindableFunctionPtr` over it may be called through a `const` place (KR-534). */
      auto fn = std::make_shared<FunctionDeclarationNode>(SCANNER_CODEGENCONTEXT,  SharedModifier(), $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, SharedBlock() );
      STAMP_LOC(fn->name, @4);
      STAMP_START(fn, @1);
      fn->isConstSig = true;
      $$ = fn;
  }
  ;
/* Generic type parameters on a fn declaration: `fn max<T, U>(...)` / `fn sort<T: Comparable>(...)`
   with contract bounds. Yields a list of type-param IdentifierNodes (each carrying its `bounds`);
   the fn/type decl action splits it into names (typeParams) + contract lists (typeBounds). */
type_params_opt
  : /* Nothing */   { $$ = SharedIdentifierList(); }
  | LT { yyget_extra(scanner)->genericDepth++; } type_param_list GT   { yyget_extra(scanner)->genericDepth--; $$ = $3; }
  ;
type_param_list
  : type_param   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | type_param_list COMMA type_param   { $1->push_back($3); $$ = $1; }
  ;
type_param
  : IDENTIFIER type_param_default_opt   { auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); id->defaultArg = $2; STAMP_LOC(id, @1); $$ = id; }
    /* `<T is This>` — an IDENTITY constraint, pinning the parameter to the implementing type. Deliberately
       NOT a `bound_list` entry: a bound holds a CONTRACT (a non-contract there is already a hard error),
       so admitting `This` would cost an exception plus a hand-rejection of `T: This + Contract`. Its own
       slot keeps that rule intact and makes `T is This + Contract` ungrammatical rather than diagnosed.
       `is` is a CONTEXTUAL identifier, like the `for value, resource` kind words — it reserves nothing.
       Two IDENTIFIERs in a row are unambiguous here: every other arm takes `:`, `=`, `,` or `>` next. */
  | IDENTIFIER IDENTIFIER type_name
      { if (*$2 != "is") yyerror(&@2, scanner, "expected `is` or `:` after a type parameter name");
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); id->pin = $3;
        STAMP_LOC(id, @1); $$ = id; }
  | IDENTIFIER COLON bound_list type_param_default_opt   { auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); id->bounds = $3; id->defaultArg = $4; STAMP_LOC(id, @1); $$ = id; }
    /* There is no `comptime N: int32` arm here any more. A compile-time VALUE parameter is declared in
       its own trailing list — `comptime_params_opt`, below — so this list holds types only. */
  ;
/* Optional `= DefaultType` on a trailing type parameter. Its value-side peer is
   `comptime_param_default_opt`, which takes an expression. */
type_param_default_opt
  : /* Nothing */   { $$ = SharedIdentifier(); }
  | EQ type_arg   { $$ = $2; }
  ;
/* Contract bounds on a type parameter: `IHashable` or `IHashable + IComparable` (`+` = AND).
   Each bound is a `type_name`, so a generic contract bound (`IFoo<int>`) parses + gets genericDepth. */
bound_list
  : type_name   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | bound_list PLUS type_name   { $1->push_back($3); $$ = $1; }
  ;
/* Compile-time VALUE parameters — `comptime(int32 N)`. ALWAYS the last list on a declaration: after
   `<…>` on a type, after the runtime `(…)` on a function. Types and values stopped sharing one pair
   of angle brackets, so `<…>` holds types only and a value is passed at a use site with `#(…)`.
   ⚠️ The keyword precedes the paren deliberately — LALR(1) cannot decide `Foo<T>(comptime 4)` at `(`.
   The node built here is the SAME shape the retired `<…, comptime N: int32>` arm built, and the four
   declaration splitters append these AFTER the type params. That is what keeps `constTypes` parallel
   to `typeParams` (a non-null entry ⇔ a value slot) so nothing downstream of the parser changed. */
comptime_params_opt
  : /* Nothing */   { $$ = SharedIdentifierList(); }
  | COMPTIME LPAREN comptime_param_list RPAREN   { $$ = $3; }
  ;
comptime_param_list
  : comptime_param   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | comptime_param_list COMMA comptime_param   { $1->push_back($3); $$ = $1; }
  ;
comptime_param
  : comptime_param_type IDENTIFIER comptime_param_default_opt   {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $2);
        id->isComptimeParam = true;
        id->comptimeType = $1;      /* the param is READ as a value in the body, so it owns a width */
        id->defaultArg = $3;
        STAMP_LOC(id, @2);          /* the NAME — a rename must not swallow the type */
        $$ = id;
    }
  ;
/* The admissible value types: the eight integers plus `bool` and `char` — Rust's set. Trivial to
   mangle and no identity rules owed. Widening it later is PURELY ADDITIVE (every program that
   compiles still compiles), which is why floats, strings and structural values stay unbuilt: a float
   parameter owes an identity rule Rust refused to write (is `#(0.0)` the type `#(-0.0)` is?). */
comptime_param_type
  : integral_type
  | BOOL   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_BOOL_VAL); }
  | CHAR   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_CHAR_VAL); }
  ;
/* `comptime(int32 N = 4)`. A VALUE default, so it wraps an expression exactly as a use-site argument
   does — `type_param_default_opt` next door is its type-side peer and takes a TYPE. */
comptime_param_default_opt
  : /* Nothing */   { $$ = SharedIdentifier(); }
  | EQ expression   { auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, SharedString()); id->constArgValue = $2; STAMP_LOC(id, @2); $$ = id; }
  ;
/* Compile-time ARGUMENTS — `#(4)`, `#(N + 1)`, `#(sizeof(int32))`. A postfix on a type name and on a
   call, so it composes with chaining (`f(x: 2)#(3).m()`) and nests inside a type argument list
   (`Map<string, InlineArray<int32>#(4)>`). No `genericDepth` bookkeeping is needed or wanted: `)`
   closes the list unambiguously, which is also what retires the parenthesis that the old
   `InlineArray<T, (N+1)>` spelling needed to keep `>` from closing the generic. */
comptime_args_opt
  : /* Nothing */   { $$ = SharedIdentifierList(); }
  | HASH LPAREN comptime_arg_list RPAREN   { $$ = $3; }
  ;
comptime_arg_list
  : comptime_arg   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | comptime_arg_list COMMA comptime_arg   { $1->push_back($3); $$ = $1; }
  ;
/* A nameless IdentifierNode carrying the expression — the shape `constArgN`/`constValue` already
   fold, so a literal, a local `const`, a module `comptime` and arithmetic over them resolve for free.
   ⚠️ A BARE NAME is passed through as itself instead of being wrapped. `#(N)` in a parameter type
   (`InlineArray<int32>#(N) a`) has to stay a node whose `value` is `N`: that is the handle the
   argument-side inference binds against (kama.cemit.cpp, `inferGenericInst`), and it is exactly what
   the retired `InlineArray<int32, N>` spelling produced, where `N` parsed as a type name. Wrapping it
   loses the name and the size stops being inferable. */
comptime_arg
  : expression   {
        if (auto named = std::dynamic_pointer_cast<IdentifierNode>($1)) { $$ = named; }
        else {
            auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, SharedString());
            id->constArgValue = $1;
            STAMP_LOC(id, @1);
            $$ = id;
        }
    }
  ;
function_return_type
  : type
  | VOID   { $$ = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, IDENTIFIER_VOID_VAL); }
  ;
parameter_list_opt
  : /* Nothing */   { $$ = std::make_shared<ParameterList>(); }
  | parameter_list
  ;
parameter_list
  : parameter   { $$ = std::make_shared<ParameterList>(); $$->push_back($1); }
  | parameter_list COMMA parameter   { $1->push_back($3); }
  ;
parameter
  : const_opt hardware_opt parameter_modifier_opt type TYPE   { auto p = std::make_shared<FunctionParameterNode>(SCANNER_CODEGENCONTEXT, $3, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5)); p->isConst = ($1 != nullptr); p->isHardware = ($2 != nullptr); STAMP_LOC(p->identifier, @5); $$ = p; }   /* contextual `type` */
  /* contextual `slot` — a parameter may be named `slot` */
  | const_opt hardware_opt parameter_modifier_opt type SLOT   { auto p = std::make_shared<FunctionParameterNode>(SCANNER_CODEGENCONTEXT, $3, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5)); p->isConst = ($1 != nullptr); p->isHardware = ($2 != nullptr); STAMP_LOC(p->identifier, @5); $$ = p; }   /* contextual `type` */
  | const_opt hardware_opt parameter_modifier_opt type name_word   { auto p = std::make_shared<FunctionParameterNode>(SCANNER_CODEGENCONTEXT, $3, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5)); p->isConst = ($1 != nullptr); p->isHardware = ($2 != nullptr); STAMP_LOC(p->identifier, @5); $$ = p; }   /* ...and `copy`/`give`/`truncate` */
  /* contextual `file` — a parameter may be named `file` */
  | const_opt hardware_opt parameter_modifier_opt type FILE_KW   { auto p = std::make_shared<FunctionParameterNode>(SCANNER_CODEGENCONTEXT, $3, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5)); p->isConst = ($1 != nullptr); p->isHardware = ($2 != nullptr); STAMP_LOC(p->identifier, @5); $$ = p; }
  | const_opt hardware_opt parameter_modifier_opt type IDENTIFIER   { auto p = std::make_shared<FunctionParameterNode>(SCANNER_CODEGENCONTEXT, $3, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5)); p->isConst = ($1 != nullptr); p->isHardware = ($2 != nullptr); STAMP_LOC(p->identifier, @5); $$ = p; }
  ;
parameter_modifier_opt
  : /* Nothing */ { $$ = SharedModifier(); }
  | REF   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  | OUT   { $$ = std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $1); }
  ;

/*------------------------------------------------------------------------------ 
                              Statements 
------------------------------------------------------------------------------*/

statement
  : declaration_statement
  | embedded_statement
  ;
declaration_statement
  : local_variable_declaration SEMICOLON   { $$ = $1; }
  | local_constant_declaration SEMICOLON   { $$ = $1; }
  ;
local_variable_declaration
  : type variable_declarators   { $$ = std::make_shared<LocalVariableDeclaration>(SCANNER_CODEGENCONTEXT, $1, $2); }
    /* `slot T x;` — a declared HOLE: storage with no value yet, illegal to read until definitely
       assigned, and with no destructor emitted while it stays unassigned. A leading keyword, exactly like
       `const`/`comptime` above, so it adds no conflict (the decision is made on the first token). */
  | SLOT type variable_declarators   { auto d = std::make_shared<LocalVariableDeclaration>(SCANNER_CODEGENCONTEXT, $2, $3); d->isSlot = true; $$ = d; }
  ;
variable_declarators
  : variable_declarator   { $$ = std::make_shared<VariableDeclaratorList>(); $$->push_back($1); }
  | variable_declarators COMMA variable_declarator   { $1->push_back($3); }
  ;
variable_declarator
    /* `type` is CONTEXTUAL — see the note on `DOT TYPE` in member_access for why the FFI needs it. In the
       NAME slot it is unambiguous: a declarator is always preceded by a parsed type, and `type` can only
       ever LEAD a declaration, so one token of lookahead separates them. Field, local and module `static`
       all reach this rule, so the word behaves identically in every one. Measured: 0 conflicts. */
  : TYPE   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); }
  /* contextual `slot` — a local/field may be named `slot` (an index into a table is the natural use) */
  | SLOT   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); }
  | name_word   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); }
  /* contextual `file` — `File file = fs::open(…)` is the spelling this exists for */
  | FILE_KW   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); }
  | TYPE EQ variable_initializer   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3); STAMP_LOC($$->name, @1); }
  | SLOT EQ variable_initializer   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3); STAMP_LOC($$->name, @1); }
  | name_word EQ variable_initializer   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3); STAMP_LOC($$->name, @1); }
  | FILE_KW EQ variable_initializer   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3); STAMP_LOC($$->name, @1); }
  | IDENTIFIER   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); }
  | IDENTIFIER EQ variable_initializer   { $$ = std::make_shared<VariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3); STAMP_LOC($$->name, @1); }
  ;
variable_initializer
  : expression
    /* `Isolate h = spawn worker(p: give x);` — the handle form: spawn now, returning an RAII `Isolate`
       whose drop = join. Only valid as a declaration initializer (after `=`), where `spawn` is
       unambiguous (a keyword, never an expression start), so this adds no conflict. */
  | SPAWN invocation_expression   { $$ = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $2); }
  | SPAWN spawn_stack invocation_expression   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $3); n->stack = $2; $$ = n; }
  | SPAWN FIBER invocation_expression   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $3); n->fiber = true; yyget_extra(scanner)->spawnsFiber = true; $$ = n; }
  | SPAWN FIBER spawn_stack invocation_expression   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $4); n->stack = $3; n->fiber = true; yyget_extra(scanner)->spawnsFiber = true; $$ = n; }
  | SPAWN JOB invocation_expression   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $3); n->job = true; if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }
  | SPAWN JOB spawn_stack invocation_expression   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $4); n->stack = $3; n->job = true; if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }
  ;
local_constant_declaration
  : CONST type constant_declarators   { $$ = std::make_shared<ConstLocalVariableDeclaration>(SCANNER_CODEGENCONTEXT, $2, $3); }
  | COMPTIME type constant_declarators   { auto d = std::make_shared<ConstLocalVariableDeclaration>(SCANNER_CODEGENCONTEXT, $2, $3); d->isComptime = true; $$ = d; }   /* `comptime T NAME = <expr>` — explicit compile-time local (6b-2) */
  ;
constant_declarators
  : constant_declarator   { $$ = std::make_shared<ConstVariableDeclaratorList>(); $$->push_back($1); }
  | constant_declarators COMMA constant_declarator   { $1->push_back($3); }
  ;
constant_declarator
  : IDENTIFIER EQ constant_expression   { $$ = std::make_shared<ConstVariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3); STAMP_LOC($$->name, @1); }
  | IDENTIFIER                          { $$ = std::make_shared<ConstVariableDeclarator>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression()); }
  ;
block
  : LEFT_BRACE statement_list_opt RIGHT_BRACE   { $$ = std::make_shared<BlockNode>(SCANNER_CODEGENCONTEXT, $2); }
  ;
statement_list_opt
  : /* Nothing */   { $$ = std::make_shared<StatementList>(); }
  | statement_list
  ;
statement_list
  : statement   { $$ = std::make_shared<StatementList>(); $$->push_back($1); }
  | statement_list statement   { $1->push_back($2); }
  /* Error recovery, innermost grain (LSP M5.3). This is the load-bearing arm: Bison pops to the
   * NEAREST state with an `error` action, so a broken statement discards one statement and leaves the
   * enclosing function — its signature, its other locals, its remaining statements — intact. That is
   * what makes the partial AST worth having: `P p; p.<cursor>` keeps `p` in the index, which
   * declaration-level recovery alone would throw away along with the whole function.
   *
   * Both a leading and a trailing arm are needed. With only the trailing one, a block whose FIRST
   * statement is broken has no statement_list on the stack, so no state carries an `error` action and
   * the parse aborts — and "the first thing I typed isn't finished yet" is the commonest editing state
   * there is.
   *
   * The arms contribute NO node, deliberately. Downstream passes dereference every element
   * unconditionally, so a half-built node with a null body is a shape the emitter has never been asked
   * to survive, whereas a SHORTER well-formed list is one it already handles on every build — that is
   * exactly what pruneInactiveDecls produces for `@compileFor`.
   *
   * No %destructor is needed and none should be added: YYSTYPE is a plain struct rather than a %union,
   * so the value stack is a real array of default-constructed YYSTYPEs and a discarded subtree simply
   * stays alive until yyparse returns. `yyerrok` is deliberately absent too — Bison's 3-token
   * suppression window is what stops one broken statement from reporting an error per discarded token. */
  | error   { $$ = std::make_shared<StatementList>(); }
  | statement_list error   { $$ = $1; }
  ;
embedded_statement
  : embedded_statement_no_if   { $$ = $1; }
  | selection_statement
  ;
  /* Every body but an `if`: what may follow the last `else` of a ladder. An `else` followed by `if` is always the
     ladder's next arm (if_ladder below), so this keeps that choice to one token. */
embedded_statement_no_if
  : block   { $$ = $1; }
  | empty_statement
  | expression_statement   { $$ = $1; }
  | iteration_statement
  | jump_statement
  | arm_value_statement
  | spawn_statement
  | scope_statement
  | parallel_for_statement
  | parallel_spawn_statement
  | borrow_statement
  | asm_statement
  | comptime_assert_statement   { $$ = $1; }   /* a ClassMemberDeclarationNode IS a StatementNode */
  ;
  /* `comptime assert(cond: …, msg: "…");` — a compile-time assertion (const-generics M7). Valid here,
     at module scope (`code_declaration`) and at type-member scope (`constant_declaration`).

     The callee is spelled out as `name ( args )` rather than reusing `invocation_expression` because
     the trailing LPAREN is what keeps this LALR(1)-clean: after `COMPTIME IDENTIFIER` the parser must
     choose between reducing to `qualified_identifier` (the `comptime <type> <name>` declaration) and
     `qualified_identifier_no_generic` (a call). Spelling the `(` inline decides it with one token —
     `invocation_expression` here costs 9 shift/reduce conflicts. `assert` deliberately stays an
     IDENTIFIER rather than becoming a keyword (that would break the runtime `assert` builtin, the
     tmLanguage keyword list, and check-syntax-drift); the emitter checks the name. */
comptime_assert_statement
  : COMPTIME qualified_identifier_no_generic LPAREN argument_list_opt RPAREN SEMICOLON   { $$ = std::make_shared<ComptimeAssertNode>(SCANNER_CODEGENCONTEXT, $2, $4); }
  | COMPTIME intrinsic_callee LPAREN argument_list_opt RPAREN SEMICOLON   { $$ = std::make_shared<ComptimeAssertNode>(SCANNER_CODEGENCONTEXT, $2, $4); }   /* `assert` is a reserved word */
  ;
arm_value_statement
    /* `:= expr;` — the value a match arm's block produces (assigned out to whatever the match is bound
       to). A distinct statement (not a jump); the emitter requires it be the arm block's last statement. */
  : WALRUS expression SEMICOLON   { $$ = std::make_shared<ArmValueNode>(SCANNER_CODEGENCONTEXT, $2); }
  ;
  /* `asm("wfi");` — inline assembly (MCU step 6a). One string-literal operand; lowers to
     `__asm__ __volatile__("<text>" : : : "memory")`. The emitter requires an enclosing `unsafe { }`
     (the single greppable raw-operation seam) and always emits the volatile + memory-clobber form. */
asm_statement
  : ASM LPAREN STRING_LITERAL RPAREN SEMICOLON   { $$ = std::make_shared<AsmNode>(SCANNER_CODEGENCONTEXT, $3); }
  ;
  /* `spawn worker(p: give x);` — spawn a top-level fn on a fresh OS thread with a MOVED-in arg
     bundle, then join (fused). Reuses `invocation_expression` for named-arg / `give` parsing; the
     emitter validates the callee is a bare top-level fn (no receiver) → shared-nothing. */
spawn_statement
  : SPAWN invocation_expression SEMICOLON   { $$ = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $2); }
  | SPAWN spawn_stack invocation_expression SEMICOLON   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $3); n->stack = $2; $$ = n; }
  /* `spawn fiber handle(conn: give c);` — a fiber child of the enclosing `scope` (KR-3, fibers.md decision 9). */
  | SPAWN FIBER invocation_expression SEMICOLON   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $3); n->fiber = true; yyget_extra(scanner)->spawnsFiber = true; $$ = n; }
  | SPAWN FIBER spawn_stack invocation_expression SEMICOLON   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $4); n->stack = $3; n->fiber = true; yyget_extra(scanner)->spawnsFiber = true; $$ = n; }
  /* `spawn job step(a: ref w.ai);` — a job child of the enclosing `scope`, on the job pool (KR-3, ROADMAP_DETAIL s6-pools). */
  | SPAWN JOB invocation_expression SEMICOLON   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $3); n->job = true; if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }
  | SPAWN JOB spawn_stack invocation_expression SEMICOLON   { auto n = std::make_shared<IsolateNode>(SCANNER_CODEGENCONTEXT, $4); n->stack = $3; n->job = true; if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }
  ;
  /* `spawn(stack: n) worker(…)`: the isolate's stack in bytes, where the default (stated in
     kama_isolate.h and the SPEC) is not enough. Written at the spawn, the one place the depth that needs it
     is known. A SEPARATE alternative rather than an optional prefix: a call CAN begin with `(` — a turbofish
     method on a parenthesized receiver, `(x).f::<T>()` — so an empty `spawn_stack_opt` would make bison choose
     before it has seen `( IDENTIFIER :`, which only this clause starts with. The label is checked here, like
     `chunks:`, so `stack` stays an ordinary identifier. */
spawn_stack
  : LPAREN IDENTIFIER COLON expression RPAREN
      { if (*$2 != "stack") yyerror(&@2, scanner, "expected `stack:` — the only clause a `spawn` takes");
        $$ = $4; }
  ;
  /* `scope { ... }` — a structured-concurrency block (M4): bare `spawn`s inside it are deferred-join
     children joined at the closing brace, before any local dtor. Block-bodied keyword, exactly like
     `unsafe`. */
scope_statement
  : SCOPE block   { $$ = std::make_shared<ScopeNode>(SCANNER_CODEGENCONTEXT, $2); }
  ;
  /* `borrow xs[i] as e, m.getRefMut(key: k) as v { ... }` — names a PLACE for a block (KR-123: an element, a field
     path, or a call returning `ref`/`const ref`), or opens the lexical window a view is minted into (`borrow
     d.view() as v`). The host is `primary_expression`, not a narrower place nonterminal, so that `borrow
     makeVec() as v` reaches the emitter and is refused with a sentence; a tighter nonterminal would make it a
     bison syntax error instead. The body is a `block` because those braces ARE the window (like `scope { }` /
     `parallel_for`). */
borrow_statement
  : BORROW borrow_bindings block   { $$ = std::make_shared<BorrowNode>(SCANNER_CODEGENCONTEXT, $2, $3); }
  ;
borrow_bindings
  : borrow_binding   { $$ = std::make_shared<BorrowBindingList>(); $$->push_back($1); }
  | borrow_bindings COMMA borrow_binding   { $1->push_back($3); $$ = $1; }
  ;
  /* Two alternatives, for the same reason `as_downcast_expression` below needs two: a BARE name is a
     `qualified_identifier_no_generic`, which `primary_expression` does not cover — that covers
     `member_access` (`this.buf`), `element_access`, calls and the rest. The bare name is parsed so that the
     emitter can refuse it with a sentence: a local already names its place, so `borrow a as v` would only
     rename it. */
borrow_binding
  : primary_expression AS IDENTIFIER   { auto a = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3); STAMP_LOC(a, @3); $$ = std::make_shared<BorrowBindingNode>(SCANNER_CODEGENCONTEXT, $1, a); }
  | qualified_identifier_no_generic AS IDENTIFIER   { auto a = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3); STAMP_LOC(a, @3); $$ = std::make_shared<BorrowBindingNode>(SCANNER_CODEGENCONTEXT, std::static_pointer_cast<ExpressionNode>($1), a); }
  ;
  /* `parallel_for (ref T e in coll) { ... }` — disjoint-slice data-parallel loop (M6.3): splits `coll`
     into K non-overlapping sub-Views, one per worker, mutates each in place, and joins them ALL at its
     own closing brace (self-joining barrier). `ref` is mandatory (disjoint mutable is the whole point);
     the body is a `block` because those braces ARE the barrier (like `scope { }`). */
  /* `, chunks: <expr>` — how many pieces to split the elements into. MANDATORY on `parallel_for`; the emitter
     rejects it on `parallel_spawn`, whose count is the container's length. Grammar-optional so both
     mistakes get a SENTENCE from the emitter rather than a bison syntax error, which is the same trade
     `borrow`'s `primary_expression` host makes.
     The label is validated here rather than lexed as a keyword: `chunks` must stay usable as an ordinary
     identifier (the pools brief's own example walks `w.chunks`). Same hand-raised yyerror as the `is` check in
     type_param. Until 0.9.884 the clause was `workers:`, which a pool sized to the machine makes a lie (it runs
     however many threads it has), so that spelling gets a sentence naming the new one. */
  /* `, stack: <expr>` is the second clause — each worker's stack in bytes, as `spawn(stack:)` sets one isolate's — so
     the tail is a list of labelled clauses, each at most once and in either order. */
parallel_clauses_opt
  : /* empty */                                { $$ = std::make_shared<ArgumentList>(); }
  | parallel_clauses_opt COMMA IDENTIFIER COLON expression
      { if (*$3 == "workers")
            yyerror(&@3, scanner, "`workers:` is now `chunks:` — the clause says how many pieces the elements are split into");
        else if (*$3 != "chunks" && *$3 != "stack")
            yyerror(&@3, scanner, "expected `chunks:` or `stack:` — the clauses a parallel loop takes");
        for (auto& c : *$1)
            if (c && c->name && c->name->value && *c->name->value == *$3)
                yyerror(&@3, scanner, "this clause is already given — each of `chunks:` and `stack:` is said once");
        $1->push_back(std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), nullptr, $5));
        $$ = $1; }
  ;
parallel_for_statement
  : PARALLEL_FOR LPAREN REF type IDENTIFIER IN expression parallel_clauses_opt RPAREN block   { auto n = std::make_shared<ParallelForNode>(SCANNER_CODEGENCONTEXT, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $7, $10, /*deferJoin=*/false, parallelClause($8, "chunks")); n->stack = parallelClause($8, "stack"); STAMP_LOC(n->name, @5); if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }
  | PARALLEL_FOR LPAREN CONST REF type IDENTIFIER IN expression parallel_clauses_opt RPAREN block   { auto n = std::make_shared<ParallelForNode>(SCANNER_CODEGENCONTEXT, $5, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $6), $8, $11, /*deferJoin=*/false, parallelClause($9, "chunks")); n->stack = parallelClause($9, "stack"); n->isConstRef = true; STAMP_LOC(n->name, @6); if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }   /* every worker READS its slice (KR-175) */
  | PARALLEL_FOR LPAREN type IDENTIFIER IN expression parallel_clauses_opt RPAREN block   { auto n = std::make_shared<ParallelForNode>(SCANNER_CODEGENCONTEXT, $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, $9, /*deferJoin=*/false, parallelClause($7, "chunks")); n->stack = parallelClause($7, "stack"); n->bindsChunk = true; STAMP_LOC(n->name, @4); if (!yyget_extra(scanner)->jobForm) yyget_extra(scanner)->jobForm = n->line; $$ = n; }   /* each CHUNK, as a `View<T>` or a `ConstView<T>` (KR-3 decision 16) */
  ;
  /* `parallel_spawn (ref T w in workers) { ... }` — one LONG-LIVED isolate per element, joined by the
     enclosing `scope { }` rather than at its own brace, so the children run ALONGSIDE the statements
     after it. That is the whole difference from `parallel_for`, and it is what makes a worker pool
     expressible: `parallel_for` spawns and joins in one statement, so nothing can run concurrently with
     it. Deliberately the SAME shape as `parallel_for` — one grammar tail, so the two cannot drift. */
parallel_spawn_statement
  : PARALLEL_SPAWN LPAREN REF type IDENTIFIER IN expression parallel_clauses_opt RPAREN block   { auto n = std::make_shared<ParallelForNode>(SCANNER_CODEGENCONTEXT, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $7, $10, /*deferJoin=*/true, parallelClause($8, "chunks")); n->stack = parallelClause($8, "stack"); STAMP_LOC(n->name, @5); $$ = n; }
  | PARALLEL_SPAWN LPAREN CONST REF type IDENTIFIER IN expression parallel_clauses_opt RPAREN block   { auto n = std::make_shared<ParallelForNode>(SCANNER_CODEGENCONTEXT, $5, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $6), $8, $11, /*deferJoin=*/true, parallelClause($9, "chunks")); n->stack = parallelClause($9, "stack"); n->isConstRef = true; STAMP_LOC(n->name, @6); $$ = n; }
  | PARALLEL_SPAWN LPAREN type IDENTIFIER IN expression parallel_clauses_opt RPAREN block   { auto n = std::make_shared<ParallelForNode>(SCANNER_CODEGENCONTEXT, $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, $9, /*deferJoin=*/true, parallelClause($7, "chunks")); n->stack = parallelClause($7, "stack"); n->bindsChunk = true; STAMP_LOC(n->name, @4); $$ = n; }   /* refused by the emitter in a sentence: a worker holds one element */
  ;
empty_statement
  : SEMICOLON   {  }
  ;
expression_statement
  : statement_expression SEMICOLON  { $$ = $1; }
  ;
statement_expression
  : invocation_expression
  | GIVE invocation_expression   {   /* `give iso.join();` — a consuming call whose result is void (KR-261) */
        if (auto inv = std::dynamic_pointer_cast<InvocationNode>($2)) inv->consumesReceiver = true;
        $$ = $2;
    }
  | object_creation_expression
  | assignment
  | post_increment_expression
  | post_decrement_expression
  | pre_increment_expression
  | pre_decrement_expression
  | match_expression   /* `match (…) { … };` as a statement (trailing `;`, value discarded) */
  ;
/* MANDATORY BRACES. Every branch and loop body below — if / else / while / do / for / foreach — must be a
   `block`. The body is spelled `embedded_statement` here on purpose: the restriction is enforced in the
   semantic action (requireBraced, in src/kama.y's prologue) rather than in the CFG, so the diagnostic can name the
   construct and point at the offending body instead of degrading to bison's "expecting LEFT_BRACE". A body
   that is not a `block` is a PARSE error; so is an empty `;` body. An `else` followed by `if` is not a body at
   all: it is the ladder's next arm. Rule + rationale: docs/SPEC.md "Control flow"; rejections guarded by
   tests/xfail/brace_*.kama.

   THE LADDER IS A CHAIN (KR-307). `else if` used to be an `if` statement nested as the `else` body, which is
   right-recursive: every arm held six symbols on the parser's stack until the last one was read, so a ladder
   stopped at about 195 arms. if_ladder recurses on its LEFT, so the stack stays flat and each `else if` is a
   chain link, held to the same 10,000 as an operator or a call. The tree is the one the nested rule built: each
   arm an IfNode whose `else` is the next arm, positioned at its own `if` and ending where the statement ends. */
selection_statement
  : if_statement
  ;
if_statement
  : if_ladder
      { for (auto& arm : *$1) { arm->endLine = @$.last_line; arm->endColumn = @$.last_column; }
        $$ = $1->front(); }
  | if_ladder ELSE embedded_statement_no_if
      { requireBraced($3, &@3, scanner, "else", "else { ... }");
        std::static_pointer_cast<IfNode>($1->back())->elseStatement = $3;
        for (auto& arm : *$1) { arm->endLine = @$.last_line; arm->endColumn = @$.last_column; }
        $$ = $1->front(); }
  ;
  /* The arms in source order: each new arm becomes the `else` of the one before it. */
if_ladder
  : IF LPAREN boolean_expression RPAREN embedded_statement
      { requireBraced($5, &@5, scanner, "if", "if (...) { ... }");
        $$ = std::make_shared<StatementList>();
        $$->push_back(std::make_shared<IfNode>(SCANNER_CODEGENCONTEXT, $3, $5, SharedStatement())); }
  | if_ladder ELSE IF LPAREN boolean_expression RPAREN embedded_statement
      { CHAIN_LINK(@$);
        requireBraced($7, &@7, scanner, "if", "if (...) { ... }");
        auto arm = std::make_shared<IfNode>(SCANNER_CODEGENCONTEXT, $5, $7, SharedStatement());
        arm->line = @3.first_line; arm->column = @3.first_column;
        std::static_pointer_cast<IfNode>($1->back())->elseStatement = arm;
        $1->push_back(arm);
        $$ = $1; }
  ;
iteration_statement
  : while_statement
  | do_statement
  | for_statement
  | foreach_statement
  ;
while_statement
  : WHILE LPAREN boolean_expression RPAREN embedded_statement
      { requireBraced($5, &@5, scanner, "while", "while (...) { ... }");
        $$ = std::make_shared<WhileNode>(SCANNER_CODEGENCONTEXT,  $3, $5 ); }
  ;
do_statement
  : DO embedded_statement WHILE LPAREN boolean_expression RPAREN SEMICOLON
      { requireBraced($2, &@2, scanner, "do", "do { ... } while (...);");
        $$ = std::make_shared<DoWhileNode>(SCANNER_CODEGENCONTEXT,  $5, $2 ); }
  ;
for_statement
  : FOR LPAREN for_initializer_opt SEMICOLON for_condition_opt SEMICOLON for_iterator_opt RPAREN embedded_statement   {
      requireBraced($9, &@9, scanner, "for", "for (...; ...; ...) { ... }");
      $$ = std::make_shared<ForNode>(SCANNER_CODEGENCONTEXT, $3, $5, $7, $9); }
  ;
for_initializer_opt
  : /* Nothing */   { $$ = std::make_shared<StatementList>(); }
  | for_initializer
  ;
for_condition_opt
  : /* Nothing */   { $$ = SharedExpression(); }
  | for_condition
  ;
for_iterator_opt
  : /* Nothing */   { $$ = std::make_shared<StatementList>(); }
  | for_iterator
  ;
for_initializer
  : local_variable_declaration   { $$ = std::make_shared<StatementList>(); $$->push_back($1); }
  | statement_expression_list   { $$ = $1; }
  ;
for_condition
  : boolean_expression
  ;
for_iterator
  : statement_expression_list   { $$ = $1; }
  ;
statement_expression_list
  : statement_expression   { $$ = std::make_shared<StatementList>(); $$->push_back($1); }
  | statement_expression_list COMMA statement_expression   { $1->push_back($3); }
  ;
/* `match (subject) { case Variant(bindings): expr; … case _: expr; }` — a single
   value-producing construct. Wired into both statement_expression (value discarded) and
   primary_expression_no_parenthesis (lifted to a temp). Each arm's body is one expression. */
match_expression
  : MATCH LPAREN expression RPAREN LEFT_BRACE match_arms RIGHT_BRACE
    { $$ = std::make_shared<MatchNode>(SCANNER_CODEGENCONTEXT, $3, $6); }
  ;
match_arms
  : match_arm   { $$ = std::make_shared<MatchArmList>(); $$->push_back($1); }
  | match_arms match_arm   { $1->push_back($2); $$ = $1; }
  ;
match_arm
  : CASE match_pattern COLON expression SEMICOLON   { $2->body = $4; $$ = $2; }
  | CASE match_pattern COLON block   { $2->block = $4; $$ = $2; }   /* block arm (multi-statement) */
  ;
match_pattern
  : IDENTIFIER
    { auto a = std::make_shared<MatchArmNode>(SCANNER_CODEGENCONTEXT); a->variantName = $1;
      a->variantId = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); STAMP_LOC(a->variantId, @1); $$ = a; }
  /* A value is not a pattern (KR-164): refused by name, and recovered as a wildcard so the refusal is the only error. */
  | literal
    { yyerror(&@1, scanner, kMatchOnValue);
      auto a = std::make_shared<MatchArmNode>(SCANNER_CODEGENCONTEXT); a->variantName = std::make_shared<std::string>("_"); $$ = a; }
  | MINUS literal
    { yyerror(&@1, scanner, kMatchOnValue);
      auto a = std::make_shared<MatchArmNode>(SCANNER_CODEGENCONTEXT); a->variantName = std::make_shared<std::string>("_"); $$ = a; }
  | IDENTIFIER LPAREN match_bindings RPAREN
    { auto a = std::make_shared<MatchArmNode>(SCANNER_CODEGENCONTEXT); a->variantName = $1;
      a->variantId = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1); STAMP_LOC(a->variantId, @1);
      /* The bindings arrive as nodes (for the LSP index); mirror their names into the string list every
         existing reader uses, so nothing downstream changes. */
      a->bindings   = std::make_shared<StringList>();
      a->labels     = std::make_shared<StringList>();
      a->bindingIds = std::make_shared<IdentifierList>();
      a->labelIds   = std::make_shared<IdentifierList>();
      for (auto& arg : *$3) {
          a->labels->push_back(arg->name->value);
          a->labelIds->push_back(arg->name);
          auto bid = std::static_pointer_cast<IdentifierNode>(arg->expression);
          a->bindings->push_back(bid->value);
          a->bindingIds->push_back(bid);
      }
      $$ = a; }
  ;
/* A payload pattern NAMES its fields, exactly as a call names its parameters:
   `case Rect(w: width, h: height)`. There is no positional form. Binding by position is how a
   two-field swap compiles clean and silently returns the wrong values — the bug class named arguments
   exist to remove, and kama does not exempt arity-1 from a label at a call site either. The label is
   the FIELD; the identifier after it is the local it binds. Reuses ArgumentNode because a pattern
   binding is the same shape as an argument: a name, a colon, a thing. */
match_bindings
  : match_binding   { $$ = std::make_shared<ArgumentList>(); $$->push_back($1); }
  | match_bindings COMMA match_binding   { $1->push_back($3); $$ = $1; }
  ;
match_binding
  : binding_word COLON binding_word
    { auto b = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3); STAMP_LOC(b, @3);
      $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT,
               std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), b);
      STAMP_LOC($$->name, @1); }
  ;
foreach_statement
  : FOREACH LPAREN type binding_word IN expression RPAREN embedded_statement   { requireBraced($8, &@8, scanner, "foreach", "foreach (T e in ...) { ... }"); auto n = std::make_shared<ForEachNode>(SCANNER_CODEGENCONTEXT,  $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, $8); STAMP_LOC(n->name, @4); $$ = n; }
  | FOREACH LPAREN REF type binding_word IN expression RPAREN embedded_statement   { requireBraced($9, &@9, scanner, "foreach", "foreach (ref T e in ...) { ... }"); auto n = std::make_shared<ForEachNode>(SCANNER_CODEGENCONTEXT,  $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $7, $9); n->isRef = true; STAMP_LOC(n->name, @5); $$ = n; }   /* `foreach (ref T e in …)` — mutate elements in place */
  | FOREACH LPAREN CONST REF type binding_word IN expression RPAREN embedded_statement   { requireBraced($10, &@10, scanner, "foreach", "foreach (const ref T e in ...) { ... }"); auto n = std::make_shared<ForEachNode>(SCANNER_CODEGENCONTEXT,  $5, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $6), $8, $10); n->isRef = true; n->isConstRef = true; STAMP_LOC(n->name, @6); $$ = n; }   /* `foreach (const ref T e in …)` — read each element in place, never write it (KR-175) */
  ;
jump_statement
  : break_statement
  | continue_statement
  | return_statement
  ;
break_statement
  : BREAK SEMICOLON   { $$ = std::make_shared<BreakNode>(SCANNER_CODEGENCONTEXT); }
  ;
continue_statement
  : CONTINUE SEMICOLON   { $$ = std::make_shared<ContinueNode>(SCANNER_CODEGENCONTEXT); }
  ;
return_statement
  : RETURN expression_opt SEMICOLON   { $$ = std::make_shared<ReturnNode>(SCANNER_CODEGENCONTEXT, $2); }
  ;
expression_opt
  : /* Nothing */   { $$ = SharedExpression(); }
  | expression
  ;
semicolon_opt
  : /* Nothing */   {  }
  | SEMICOLON
  ;

/*------------------------------------------------------------------------------ 
                              Expressions
------------------------------------------------------------------------------*/

expression
  : conditional_expression
  | assignment   { $$ = $1; }
  | GIVE variable_reference   {   // move. Before a CALL it is the call's: `give w.finish()` consumes `w` (KR-261)
        if (auto inv = std::dynamic_pointer_cast<InvocationNode>($2)) { inv->consumesReceiver = true; $$ = inv; }
        else {
            if (auto th = std::dynamic_pointer_cast<ThisAccessNode>($2)) th->given = true;
            $$ = std::make_shared<HandoffNode>(SCANNER_CODEGENCONTEXT, true,  $2);
        }
    }
  | COPY variable_reference   { $$ = std::make_shared<HandoffNode>(SCANNER_CODEGENCONTEXT, false, $2); }   // duplicate
    /* `new give v` / `new copy v` (KR-470): a value already made, boxed — at the hand-off's own level, since the value
       runs to the end of the expression as `give v`'s does (at a postfix level `new give a.b` would read as
       `(new give a).b`). The marker is what tells a value from a type (`new(allocator: m) p.inner` reads as
       `new(allocator: m) P.make(…)` until the `(`), and it says what happens to the source, as at every hand-off. */
  | NEW new_value                                         { $$ = $2; }
  | NEW LPAREN argument_list RPAREN new_value             { std::static_pointer_cast<ObjectCreationNode>($5)->placement = $3; $$ = $5; }
  | TRY NEW new_value                                     { std::static_pointer_cast<ObjectCreationNode>($3)->isTry = true; $$ = $3; }
  | TRY NEW LPAREN argument_list RPAREN new_value         { auto n = std::static_pointer_cast<ObjectCreationNode>($6);
                                                            n->placement = $4; n->isTry = true; $$ = n; }
  ;
assignment
  : unary_expression assignment_operator expression   { $$ = std::make_shared<AssignmentNode>(SCANNER_CODEGENCONTEXT, $1, $2, $3); }
  ;
assignment_operator
  : EQ
  | PLUSEQ
  | MINUSEQ
  | STAREQ
  | DIVEQ
  | MODEQ
  | XOREQ
  | ANDEQ
  | OREQ
  | GTGTEQ
  | LTLTEQ
  ;
primary_expression
  : parenthesized_expression
  | primary_expression_no_parenthesis
  ;
primary_expression_no_parenthesis
  : literal
  | member_access
  | invocation_expression   { $$ = $1; }
  | element_access
  | this_access
  | base_access
  | new_expression   { $$ = $1; }
  | match_expression   { $$ = $1; }   /* value-producing `match` in expression position */
  | array_literal
  | as_downcast_expression   { $$ = $1; }
  ;

/* Model C: `expr.as<T>()` — runtime downcast of a boxed poly-dispatch error to its concrete type `T`, yielding
   `Optional<T>`. Mirrors cast_expression's genericDepth mid-rules so the `<…>` parses without spaces and a
   trailing `>>` stays a shift. `.as` (DOT AS) is distinct from `.member` (DOT IDENTIFIER) — no conflict. */
as_downcast_expression
  : primary_expression DOT AS LT { yyget_extra(scanner)->genericDepth++; } type GT { yyget_extra(scanner)->genericDepth--; } LPAREN RPAREN
    { CHAIN_LINK(@$); $$ = std::make_shared<AsDowncastNode>(SCANNER_CODEGENCONTEXT, $1, $6); }
  | qualified_identifier_no_generic DOT AS LT { yyget_extra(scanner)->genericDepth++; } type GT { yyget_extra(scanner)->genericDepth--; } LPAREN RPAREN
    { $$ = std::make_shared<AsDowncastNode>(SCANNER_CODEGENCONTEXT, std::static_pointer_cast<ExpressionNode>($1), $6); }
  ;

/* fixed-array value literal initializing a `InlineArray<T,N>`: `[a, b, c]` (elements) or `[v; N]` (fill).
   A leading `[` is a primary here; a `[` after a primary is postfix indexing — unambiguous. */
array_literal
  : LEFT_BRACKET expression_list RIGHT_BRACKET
    { $$ = std::make_shared<ArrayLiteralNode>(SCANNER_CODEGENCONTEXT, $2); }
  | LEFT_BRACKET expression SEMICOLON constant_expression RIGHT_BRACKET
    { $$ = std::make_shared<ArrayLiteralNode>(SCANNER_CODEGENCONTEXT, $2, $4); }
  ;
parenthesized_expression
  : LPAREN expression RPAREN   { $$ = $2; }
  ;
member_access
  : primary_expression DOT IDENTIFIER   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | qualified_identifier_no_generic DOT IDENTIFIER   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | class_type DOT IDENTIFIER   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | primitive_type DOT IDENTIFIER   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
    /* `T.default()` — call the ctor the type ELECTED with `default ctor …()` (M8b), without having to
       know the name it chose (`empty`/`zero`/…). `default` is a keyword, so it cannot arrive as the
       IDENTIFIER the rules above expect; this is the only extra production it needs. It matters most in
       GENERIC code: `fn f<A: default>()` states the bound and, until now, had no way to use it — the
       election was reachable only by the compiler's own field-fill loop. */
  | qualified_identifier_no_generic DOT DEFAULT   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
    /* `this.base = Base.<ctor>(…)` — a derived constructor installs its base part by building it with the
       base's OWN constructor. `base` is a keyword for the same reason `default` is, so it needs the same
       two extra productions. The SECOND one is not decoration: it makes `d.base` reduce, so the emitter
       can answer a bad receiver with a sentence instead of `syntax error, unexpected BASE`.
       Note the receiver is `primary_expression`, NOT `this_access` — the parser must reduce
       `this_access -> primary_expression` on lookahead DOT before it can ever see BASE. */
    /* `b.type` — `type` is CONTEXTUAL, for the FFI. A C struct field may legitimately be called `type`
       (`WGPUBufferBindingLayout`, `WGPUSamplerBindingLayout`, `WGPUQuerySetDescriptor`,
       `WGPUCompilationMessage`), and an extern struct's fields are assigned BY NAME — unlike a function
       it cannot be wrapped or renamed, because "an `extern` struct emits the literal C name". Omitting
       the field is not a lesser evil: it leaves 0, which IS `WGPUBufferBindingType_BindingNotUsed`, so
       the entry is INERT rather than under-specified.
       Same two productions `default` and `base` needed, for the same reason. Measured: 0 conflicts. */
  | primary_expression DOT TYPE   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  /* reading a `slot`-named member */
  | primary_expression DOT SLOT   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  /* reading a `file`-named member */
  | primary_expression DOT FILE_KW   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | qualified_identifier_no_generic DOT TYPE   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | qualified_identifier_no_generic DOT SLOT   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | qualified_identifier_no_generic DOT FILE_KW   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | primary_expression DOT BASE   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  | qualified_identifier_no_generic DOT BASE   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
    /* `s.truncate(maxBytes: 2)` — `truncate` became a keyword for the wrapping conversion, and it ALREADY
       named a `string` intrinsic (SPEC § Strings) documented as the total byte-budget cut. So it is
       contextual, exactly like `as`/`default`/`base` above and `copy`/`give` in `method_name`: a keyword
       only where a conversion can start, an ordinary member name after a DOT. */
  | primary_expression DOT name_word   { CHAIN_LINK(@$); auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $1); STAMP_LOC(ma->identifier, @3); $$ = ma; }   /* `s.truncate(…)`, `p.give()` */
  | qualified_identifier_no_generic DOT name_word   { auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), std::static_pointer_cast<ExpressionNode>($1)); STAMP_LOC(ma->identifier, @3); $$ = ma; }
  ;
invocation_expression
  : primary_expression_no_parenthesis LPAREN argument_list_opt RPAREN   { CHAIN_LINK(@$); $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
    /* `(ready ? onOk : onErr)(x: 1)` — any expression of `fnptr` type is callable (KR-107), and a parenthesized one
       is how an operator's result becomes a callee. Nothing else follows `( expr )` with `(`: kama has no C cast. */
  | parenthesized_expression LPAREN argument_list_opt RPAREN   { $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
    /* A call-site intrinsic (`addr(of: x)`, `assert(…)`). The node is the one a plain call builds —
       an IdentifierNode carrying the spelling — so every pass that recognises an intrinsic by name is
       untouched; the grammar only stops the word from being anything else. */
  | intrinsic_callee LPAREN argument_list_opt RPAREN   { $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
    /* `shifted(x: 2)#(3)` — a generic fn called WITHOUT a turbofish still takes its compile-time
       values, and they are the last list. `attachComptimeArgs` puts them on the callee name, where a
       turbofish's type args would be, so both spellings hand the emitter the same merged vector. */
  | qualified_identifier_no_generic LPAREN argument_list_opt RPAREN comptime_args_opt   {
        attachComptimeArgs($1, $5);
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, $1, $3);
    }
    /* Turbofish: explicit type arguments on a generic function call — `make::<int32>()`. The `::`
       before `<` is unambiguous (a qualifier is always followed by an identifier, never `<`), so no
       comparison-operator clash. The `IDENTIFIER::<…>` prefix is factored into `generic_turbofish_name`
       (shared with the on-type ctor form below) so the genericDepth mid-rule actions aren't duplicated —
       duplicated mid-rule actions become distinct empty nonterminals and reduce/reduce-conflict. */
  | generic_turbofish_name LPAREN argument_list_opt RPAREN comptime_args_opt {
        /* `f::<T>(x: 2)#(3)` — a generic fn's compile-time VALUES are its last list, after the
           runtime one. They merge onto the callee name behind its type args, so the emitter reads
           one positional vector against the fn's typeParams. */
        if ($5) for (auto& a : *$5) $1->genericArgs->push_back(a);
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, $1, $3);
    }
    /* Receiver turbofish: `r.deserialize::<T>()` — explicit type args on a member call (only `deserialize`
       is generic today). The `::` before `<` disambiguates from `<` as less-than (unlike `.as<T>()`, which
       rides the `as` keyword — `deserialize` is a plain IDENTIFIER). The type args ride the method
       IdentifierNode's `genericArgs`, mirroring the free-fn turbofish above; two receiver forms mirror the
       `.as<T>()`/member_access pair (a bare ident reduces via qualified_identifier_no_generic). */
  | primary_expression DOT IDENTIFIER COLONCOLON LT { yyget_extra(scanner)->genericDepth++; } type_arg_list GT { yyget_extra(scanner)->genericDepth--; } LPAREN argument_list_opt RPAREN comptime_args_opt {
        CHAIN_LINK(@$);
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3, std::make_shared<StringList>(), (*$7)[0]);
        id->genericArgs = $7;
        id->nTypeArgs   = (int)$7->size();
        if ($13) for (auto& a : *$13) id->genericArgs->push_back(a);   /* values LAST */
        STAMP_LOC(id, @3);      /* the method NAME only — not the turbofish */
        auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, id, $1);
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, ma, $11);
    }
  | qualified_identifier_no_generic DOT IDENTIFIER COLONCOLON LT { yyget_extra(scanner)->genericDepth++; } type_arg_list GT { yyget_extra(scanner)->genericDepth--; } LPAREN argument_list_opt RPAREN comptime_args_opt {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3, std::make_shared<StringList>(), (*$7)[0]);
        id->genericArgs = $7;
        id->nTypeArgs   = (int)$7->size();
        if ($13) for (auto& a : *$13) id->genericArgs->push_back(a);   /* values LAST */
        auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, id, std::static_pointer_cast<ExpressionNode>($1));
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, ma, $11);
    }
    /* On-type turbofish `Map::<int32,int32>.empty()` — the CANONICAL generic-constructor spelling: the
       enclosing type's args ride the RECEIVER (`::<…>` on the type), not the ctor. Reuses the shared
       `generic_turbofish_name` prefix; differs from the free-fn form only in the trailing `DOT IDENTIFIER`.
       The ctor's own turbofish slot (`.make::<…>` above) stays free for a ctor with its OWN generics. */
  | turbofish_type_name DOT IDENTIFIER LPAREN argument_list_opt RPAREN {
        auto method = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3);
        STAMP_LOC(method, @3);
        auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, method, std::static_pointer_cast<ExpressionNode>($1));
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, ma, $5);
    }
    /* `Box::<int32>.default()` — the election, on a generic type named with its arguments: `default` is a keyword, so
       it needs its own arm here as after a plain type name (`T.default()`). Until 0.9.1009 a generic bag's default was
       spelled `Box::<int32>.zero()`; with `@generate(default)` this is the spelling, and `Map::<K, V>.default()` too. */
  | turbofish_type_name DOT DEFAULT LPAREN argument_list_opt RPAREN {
        auto method = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3);
        STAMP_LOC(method, @3);
        auto ma = std::make_shared<MemberAccessNode>(SCANNER_CODEGENCONTEXT, method, std::static_pointer_cast<ExpressionNode>($1));
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, ma, $5);
    }
    /* On-type turbofish through `::` — `Box::<int32>::tag()`, a STATIC on a generic type. The sibling of
       the ctor form above, and the one that makes the spelling rule uniform: after a type, `.` is
       construction and `::` is scope resolution, generic or not. The turbofish is MANDATORY here (unlike
       for a ctor, which can infer from its arguments): a static has no receiver and its parameters need
       not mention `T`, so there is nothing to infer the monomorph from. Builds the SAME shape the plain
       `Type::name(...)` resolver already consumes — a qualified IdentifierNode with a null `expression` —
       with the type args parked in `qualifierGenericArgs`, since `qualifier` is a bare StringList. */
  | turbofish_type_name COLONCOLON IDENTIFIER LPAREN argument_list_opt RPAREN {
        auto q = std::make_shared<StringList>();
        q->push_back($1->value);
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3, q);
        id->qualifierGenericArgs = $1->genericArgs;
        STAMP_LOC(id, @3);      /* the method NAME only — not the turbofish */
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, id, $5);
    }
  ;
/* Shared `IDENTIFIER::<type_args>` prefix — a type name (or generic free-fn name) carrying explicit type
   args in turbofish form. Factored out so the genericDepth mid-rule actions live in exactly one place. */
generic_turbofish_name
  : IDENTIFIER COLONCOLON LT { yyget_extra(scanner)->genericDepth++; } type_arg_list GT { yyget_extra(scanner)->genericDepth--; } {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, std::make_shared<StringList>(), (*$5)[0]);
        id->genericArgs = $5;
        id->nTypeArgs   = (int)$5->size();
        STAMP_LOC(id, @1);      /* the NAME only — shared by every turbofish call form */
        $$ = id;
    }
  ;
/* `#(…)` riding a turbofish NAME — `Fixed::<int16>#(8).one()`. Deliberately NOT folded into
   `generic_turbofish_name` above, which every call form shares: there the values would also attach to a
   generic FUNCTION call (`f::<T>#(3)(x: 2)`), and a function's compile-time values come after its
   runtime arguments (`f::<T>(x: 2)#(3)`) — one spelling per thing, so the two positions stay apart. */
turbofish_type_name
  : generic_turbofish_name comptime_args_opt   {
        if ($2 && !$2->empty()) {
            for (auto& a : *$2) $1->genericArgs->push_back(a);   /* values LAST — the merged order */
        }
        $$ = $1;
    }
    /* `Fx#(16).of(…)` — the same on-type spelling for a type whose ONLY parameters are compile-time
       values. There is no `<…>` to hang a turbofish on, so the name carries the group directly. */
  | IDENTIFIER HASH LPAREN comptime_arg_list RPAREN   {
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1, std::make_shared<StringList>(), (*$4)[0]);
        id->genericArgs = $4;
        id->nTypeArgs   = 0;
        STAMP_LOC(id, @1);
        $$ = id;
    }
  ;
argument_list_opt
  : /* Nothing */   { $$ = std::make_shared<ArgumentList>(); }
  | argument_list
  ;
argument_list
  : argument   { $$ = std::make_shared<ArgumentList>(); $$->push_back($1); }
  | argument_list COMMA argument   { $1->push_back($3); }
  ;
argument
    /* `f(type: x)` — a parameter named `type` must be nameable at the call site too. */
  : TYPE COLON expression   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), $3); STAMP_LOC($$->name, @1); }
  /* a `slot:` argument label */
  | SLOT COLON expression   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), $3); STAMP_LOC($$->name, @1); }
  | name_word COLON expression   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), $3); STAMP_LOC($$->name, @1); }
  /* a `file:` argument label */
  | FILE_KW COLON expression   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), $3); STAMP_LOC($$->name, @1); }
  | TYPE COLON REF variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | SLOT COLON REF variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | name_word COLON REF variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | FILE_KW COLON REF variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | TYPE COLON OUT variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | SLOT COLON OUT variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | name_word COLON OUT variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | FILE_KW COLON OUT variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | IDENTIFIER COLON expression   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), $3); STAMP_LOC($$->name, @1); }
  | IDENTIFIER COLON REF variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  | IDENTIFIER COLON OUT variable_reference   { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3), $4); STAMP_LOC($$->name, @1); }
  ;
/* `@name` / `@name(args)` — declaration attributes (serialization metadata + codegen trigger). A BARE arg
   (`@generate(Serializable)`) is an identifier with no value (name set, expression null); a NAMED arg
   (`@field(name: "x")`) is `key: expr`; a bare STRING is `@section(".isr_vector")` and a bare NUMBER is
   `@align(16)`. The number alternative is deliberately a LITERAL and not `expression`: an identifier is
   already the bare-flag form (`@compileFor(!RELEASE)`), so admitting a general expression here would make
   `@align(N)` and a flag named `N` the same parse. A NON-EMPTY attribute_list is a distinct alternative on the type/
   field decl (never an empty prefix), keeping it free of shift/reduce conflicts with the plain
   modifiers_opt forms. */
attribute_list
  : attribute                  { $$ = std::make_shared<AttributeList>(); $$->push_back($1); }
  | attribute_list attribute   { $1->push_back($2); $$ = $1; }
  ;
attribute
  : AT IDENTIFIER                              { $$ = std::make_shared<AttributeNode>(SCANNER_CODEGENCONTEXT, $2, std::make_shared<ArgumentList>()); }
  | AT IDENTIFIER LPAREN attr_arg_list RPAREN  { $$ = std::make_shared<AttributeNode>(SCANNER_CODEGENCONTEXT, $2, $4); }
  ;
attr_arg_list
  : attr_arg                       { $$ = std::make_shared<ArgumentList>(); $$->push_back($1); }
  | attr_arg_list COMMA attr_arg   { $1->push_back($3); $$ = $1; }
  ;
attr_arg
  : IDENTIFIER                     { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), SharedExpression()); }
    /* `@field(default)` — a field that may be absent from serialized data keeps its declared initializer. `default`
       is a keyword (`default ctor`, `T.default()`), so it needs its own arm; it means the same thing here, "the
       value this has when nothing says otherwise", and every attribute that does not know the flag refuses it. */
  | DEFAULT                        { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), SharedExpression()); STAMP_LOC($$->name, @1); }
  | EXCLAMATION IDENTIFIER         { auto flag = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $2); STAMP_LOC(flag, @2); $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, SharedIdentifier(), SharedModifier(), std::make_shared<SimpleUnaryExpressionNode>(SCANNER_CODEGENCONTEXT, $1, flag)); }   /* negated flag, e.g. @compileFor(!RELEASE) */
  | IDENTIFIER COLON expression    { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedModifier(), $3); STAMP_LOC($$->name, @1); }
  | STRING_LITERAL                 { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, SharedIdentifier(), SharedModifier(), std::make_shared<StringNode>(SCANNER_CODEGENCONTEXT, $1)); }   /* bare string, e.g. @section(".isr_vector") */
  | DEC_LITERAL_NO_SUFFIX          { $$ = std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, SharedIdentifier(), SharedModifier(), makeUnsuffixedInt(SCANNER_CODEGENCONTEXT, *$1, 10, &@1, scanner)); }   /* bare number, e.g. @align(16) */
  ;
variable_reference
  : expression
  ;
element_access
  : primary_expression LEFT_BRACKET expression_list RIGHT_BRACKET   { CHAIN_LINK(@$); $$ = std::make_shared<ElementAccessNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
  | qualified_identifier_no_generic LEFT_BRACKET expression_list RIGHT_BRACKET   { $$ = std::make_shared<ElementAccessNode>(SCANNER_CODEGENCONTEXT, $1, $3); }
  ;
this_access
  : THIS   { $$ = thisNode(scanner); }
  ;
base_access
  : BASE DOT IDENTIFIER   { auto ba = std::make_shared<BaseAccessNode>(SCANNER_CODEGENCONTEXT,  std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3) ); STAMP_LOC(ba->identifier, @3); $$ = ba; }
  | BASE LEFT_BRACKET expression_list RIGHT_BRACKET   { $$ = std::make_shared<BaseAccessNode>(SCANNER_CODEGENCONTEXT, $3); }
  ;
new_expression
  : object_creation_expression
  ;
   /* `new …` and `try new …` share ONE tail, so the fallible verb accepts exactly what the infallible one
      accepts and the two cannot drift again. They had drifted: `try` carried only the bare and named forms,
      so `try new(allocator: a) T.make(…)` and `try new T::<A>.make(…)` were SYNTAX ERRORS while their `new`
      spellings shipped — and the emitter's placement guard for `try new` was therefore dead code, sitting
      behind a node the parser could not build. `try new` (M-step5) is the ONE non-panic construction entry:
      it yields `Optional<Owned<T>>`, `None` where `new` would trap. */
object_creation_expression
  : NEW new_tail       { $$ = $2; }
    /* Every `new_tail` production builds an ObjectCreationNode, so the downcast is total — the parse
       stack carries the ExpressionStatement base (adding a YYSTYPE field would cost stack on every
       keystroke the LSP parses, for one flag). */
  | TRY NEW new_tail   { auto n = std::static_pointer_cast<ObjectCreationNode>($3); n->isTry = true; $$ = n; }
  ;
   /* The named form is the norm under the M8 construction model (a named-ctor type rejects the bare `new`).
      The turbofish spelling `T::<A>.make(…)` is the uniform one — explicit type args always ride the type —
      and reuses `generic_turbofish_name`, mirroring the plain-call on-type turbofish in
      invocation_expression. A leading `( … )` is the PLACEMENT list (`new(allocator: a) T(…)`); no `type`
      begins with `(`, so it costs no conflict. */
new_tail
  : type LPAREN argument_list_opt RPAREN   { $$ = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT,  $1, $3 ); }
  | type DOT IDENTIFIER LPAREN argument_list_opt RPAREN   { auto n = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT, $1, $5); n->ctorName = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3); STAMP_LOC(n->ctorName, @3); $$ = n; }
  | LPAREN argument_list RPAREN type LPAREN argument_list_opt RPAREN   { $$ = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT,  $4, $6, $2 ); }
  | LPAREN argument_list RPAREN type DOT IDENTIFIER LPAREN argument_list_opt RPAREN   { auto n = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT, $4, $8, $2); n->ctorName = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $6); STAMP_LOC(n->ctorName, @6); $$ = n; }
  | generic_turbofish_name DOT IDENTIFIER LPAREN argument_list_opt RPAREN {
        auto n = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT, $1, $5);
        n->ctorName = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3);
        STAMP_LOC(n->ctorName, @3);
        $$ = n;
    }
  ;
new_value
  : GIVE variable_reference   {
        auto n = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT, SharedIdentifier(), SharedArgumentList());
        if (auto inv = std::dynamic_pointer_cast<InvocationNode>($2)) { inv->consumesReceiver = true; n->value = inv; }
        else n->value = std::make_shared<HandoffNode>(SCANNER_CODEGENCONTEXT, true, $2);
        $$ = n;
    }
  | COPY variable_reference   {
        auto n = std::make_shared<ObjectCreationNode>(SCANNER_CODEGENCONTEXT, SharedIdentifier(), SharedArgumentList());
        n->value = std::make_shared<HandoffNode>(SCANNER_CODEGENCONTEXT, false, $2);
        $$ = n;
    }
  ;
unary_expression
  : postfix_expression
  | EXCLAMATION unary_expression   { $$ = std::make_shared<SimpleUnaryExpressionNode>(SCANNER_CODEGENCONTEXT, $1, $2); }
  | TILDE unary_expression   { $$ = std::make_shared<SimpleUnaryExpressionNode>(SCANNER_CODEGENCONTEXT, $1, $2); }
  | cast_expression
  | bitcast_expression
  | sizeof_expression
  | PLUS unary_expression   { $$ = std::make_shared<SimpleUnaryExpressionNode>(SCANNER_CODEGENCONTEXT, $1, $2); }
  /* A minus over a WIDE unsuffixed literal folds into the literal — see negateWideLit. `-2147483648` is
     INT32_MIN and the only way to write it, and folding is also what keeps the emitter from wrapping an
     already-negative node in another minus and writing `--2147483648`, which C reads as a pre-decrement.
     The suffixed boundary (`-128i8`) is a different mechanism, parked in pendingWideLits by
     createIntegerLiteralNode, because there the author stated the width and no destination may change it. */
  | MINUS unary_expression   { SharedExpression w = negateWideLit(SCANNER_CODEGENCONTEXT, $2, &@2, scanner);
                               if (w) { $$ = w; }
                               else if ((SCANNER_CODEGENCONTEXT).takeWideLit($2.get())) { $$ = $2; }
                               else { $$ = std::make_shared<SimpleUnaryExpressionNode>(SCANNER_CODEGENCONTEXT, $1, $2); } }
  | pre_increment_expression   { $$ = $1; }
  | pre_decrement_expression   { $$ = $1; }
  ;
postfix_expression
  : primary_expression
  | qualified_identifier_no_generic   { $$ = $1; }
    /* A generic function's INSTANCE as a value — `twice::<int32>`, `idN#(3)`, `f::<T>#(3)` (KR-420): every
       compile-time argument written, so it names one function, which a destination of `fnptr` type binds. The
       spelling is the call's with no argument list: a value has no run-time list for the values to follow, so
       they ride the name as they do on a type (`Fixed::<int16>#(8)`). */
  | turbofish_type_name   { $$ = $1; }
    /* ...and a generic type's member as a value — `Through::<int32>::twice`, `Box::<int32>::get` (KR-420): the node
       the static call `Box::<int32>::tag()` builds (invocation_expression), with no argument list. */
  | turbofish_type_name COLONCOLON IDENTIFIER   {
        auto q = std::make_shared<StringList>();
        q->push_back($1->value);
        auto id = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3, q);
        id->qualifierGenericArgs = $1->genericArgs;
        STAMP_LOC(id, @3);
        $$ = id;
    }
  | post_increment_expression   { $$ = $1; }
  | post_decrement_expression   { $$ = $1; }
  ;
pre_increment_expression
  : PLUSPLUS unary_expression   { $$ = std::make_shared<PreIncrDecrNode>(SCANNER_CODEGENCONTEXT, $1, $2); }
  ;
pre_decrement_expression
  : MINUSMINUS unary_expression   { $$ = std::make_shared<PreIncrDecrNode>(SCANNER_CODEGENCONTEXT, $1, $2); }
  ;
post_increment_expression
  : postfix_expression PLUSPLUS   { CHAIN_LINK(@$); $$ = std::make_shared<PostIncrDecrNode>(SCANNER_CODEGENCONTEXT, $2, $1); }
  ;
post_decrement_expression
  : postfix_expression MINUSMINUS   { CHAIN_LINK(@$); $$ = std::make_shared<PostIncrDecrNode>(SCANNER_CODEGENCONTEXT, $2, $1); }
  ;
cast_expression
    /* The mid-rules track genericDepth across the cast's `<…>` so `cast<DynamicArray<int>>(x)` needs no space;
       the `--` fires before `( expression )` so a `>>` shift inside the cast body stays a shift. The
       operand is a full `expression` (like a parenthesized primary) so `cast<T>(a + b)` needs no inner
       parens — the surrounding `( … )` already delimits it. */
  : CAST LT { yyget_extra(scanner)->genericDepth++; } type GT { yyget_extra(scanner)->genericDepth--; } LPAREN expression RPAREN   { $$ = std::make_shared<CastNode>(SCANNER_CODEGENCONTEXT,  $4, $8 ); }
    /* `try cast<T>(x)` — the FALLIBLE conversion: `Optional<T>`, `None` where the plain `cast` traps.
       Sits beside `try new` (the language's other `try`) and follows its rule: a typed destination is
       required, because that is where the `Some` payload type is read from. `try` stays a contextual
       keyword — it introduces `new` and `cast` and nothing else. */
  | TRY CAST LT { yyget_extra(scanner)->genericDepth++; } type GT { yyget_extra(scanner)->genericDepth--; } LPAREN expression RPAREN   { auto c = std::make_shared<CastNode>(SCANNER_CODEGENCONTEXT,  $5, $9 ); c->isTry = true; $$ = c; }
    /* `truncate<T>(x)` — the WRAPPING conversion: keep the low bits, target narrower or equal. Required,
       not a convenience: with `cast` trapping, `cast<int8>(x & 0xFF)` cannot express it (0..255 is itself
       outside `int8`, so it would trap in turn), and every language that traps ships a named truncating
       form (Swift `truncatingIfNeeded:`, Zig `@truncate`, C# `unchecked`). Same node as `cast`, one flag —
       the three verbs lower to the same C cast and differ only in the check around it. */
  | TRUNCATE LT { yyget_extra(scanner)->genericDepth++; } type GT { yyget_extra(scanner)->genericDepth--; } LPAREN expression RPAREN   { auto c = std::make_shared<CastNode>(SCANNER_CODEGENCONTEXT,  $4, $8 ); c->isTruncate = true; $$ = c; }
  ;
bitcast_expression
    /* `bitcast<T>(expr)` — a same-width bit reinterpret, parsed exactly like `cast<T>(...)` (the mid-rules
       track genericDepth across the `<…>`); the equal-width + numeric-scalar checks are enforced at emit. */
  : BITCAST LT { yyget_extra(scanner)->genericDepth++; } type GT { yyget_extra(scanner)->genericDepth--; } LPAREN expression RPAREN   { $$ = std::make_shared<BitcastNode>(SCANNER_CODEGENCONTEXT,  $4, $8 ); }
  ;
sizeof_expression
  /* `sizeof(T)` / `alignof(T)` — the compile-time byte size / alignment of a type as a `usize`
     (`type` self-manages its own `<…>` genericDepth, so `sizeof(InlineArray<int32,4>)` parses too). */
  : SIZEOF LPAREN type RPAREN   { $$ = std::make_shared<SizeofNode>(SCANNER_CODEGENCONTEXT, $3); }
  | ALIGNOF LPAREN type RPAREN   { auto s = std::make_shared<SizeofNode>(SCANNER_CODEGENCONTEXT, $3); s->isAlign = true; $$ = s; }
  /* `sizeof(ptr: p)` / `alignof(ptr: p)` — the layout of the object `p` really points at (a derived behind a
     base pointer): a RUNTIME value, so an intrinsic call like `drop(ptr: p)`, not a SizeofNode, and every pass
     that walks a call's arguments sees `p`. The emitter lowers it (and refuses any label but `ptr`). */
  | SIZEOF LPAREN IDENTIFIER COLON expression RPAREN   {
        auto args = std::make_shared<ArgumentList>();
        args->push_back(std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), SharedModifier(), $5));
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, std::make_shared<std::string>("sizeof")), args);
    }
  | ALIGNOF LPAREN IDENTIFIER COLON expression RPAREN   {
        auto args = std::make_shared<ArgumentList>();
        args->push_back(std::make_shared<ArgumentNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), SharedModifier(), $5));
        $$ = std::make_shared<InvocationNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, std::make_shared<std::string>("alignof")), args);
    }
  ;
constant_expression
  : expression
  ;
boolean_expression
  : expression
  ;
expression_list
  : expression   { $$ = std::make_shared<ExpressionList>(); $$->push_back($1); }
  | expression_list COMMA expression   { $1->push_back($3); }
  ;

   /* TODO: simplify these with operator precedence rules? */

multiplicative_expression
  : unary_expression
  | multiplicative_expression STAR unary_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | multiplicative_expression SLASH unary_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | multiplicative_expression PERCENT unary_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
additive_expression
  : multiplicative_expression
  | additive_expression PLUS multiplicative_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | additive_expression MINUS multiplicative_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
shift_expression
  : additive_expression 
  | shift_expression LTLT additive_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | shift_expression GTGT additive_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
relational_expression
  : shift_expression
  | relational_expression LT shift_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | relational_expression GT shift_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | relational_expression LEQ shift_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | relational_expression GEQ shift_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
equality_expression
  : relational_expression
  | equality_expression EQEQ relational_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  | equality_expression NOTEQ relational_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
and_expression
  : equality_expression
  | and_expression AMP equality_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
exclusive_or_expression
  : and_expression
  | exclusive_or_expression CARET and_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
inclusive_or_expression
  : exclusive_or_expression
  | inclusive_or_expression BAR exclusive_or_expression   { CHAIN_LINK(@$); $$ = std::make_shared<BinaryExpressionNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
conditional_and_expression
  : inclusive_or_expression
  | conditional_and_expression ANDAND inclusive_or_expression   { CHAIN_LINK(@$); $$ = std::make_shared<LogicalAndOrNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
conditional_or_expression
  : conditional_and_expression
  | conditional_or_expression OROR conditional_and_expression   { CHAIN_LINK(@$); $$ = std::make_shared<LogicalAndOrNode>(SCANNER_CODEGENCONTEXT, $2, $1, $3); }
  ;
conditional_expression
  : conditional_or_expression
  | conditional_or_expression QUESTION expression COLON expression   { $$ = std::make_shared<TernaryExpressionNode>(SCANNER_CODEGENCONTEXT, $1, $3, $5); }
  ;

/*------------------------------------------------------------------------------ 
                              Class 
------------------------------------------------------------------------------*/

class_base_opt
  : /* Nothing */   { $$ = SharedClassBaseDeclaration(); }
  | class_base
  ;
class_base
  : EXTENDS type_name   { $$ = std::make_shared<ClassBaseDeclarationNode>(SCANNER_CODEGENCONTEXT, $2, std::make_shared<IdentifierList>()); }
  | IMPLEMENTS interface_type_list   { $$ = std::make_shared<ClassBaseDeclarationNode>(SCANNER_CODEGENCONTEXT, SharedIdentifier(), $2); }
  | EXTENDS type_name IMPLEMENTS interface_type_list   { $$ = std::make_shared<ClassBaseDeclarationNode>(SCANNER_CODEGENCONTEXT, $2, $4); }
  ;
/* The `implements <contract>[, …]` list. A `Copyable` entry carries a mandatory contract parameter
   `(bare: give|copy)` — the bare-hand-off default (the first instance of contract parameters/metadata). */
interface_type_list
  : implements_entry   { $$ = std::make_shared<IdentifierList>(); $$->push_back($1); }
  | interface_type_list COMMA implements_entry   { $1->push_back($3); }
  ;
implements_entry
  : type_name   { $$ = $1; }
  | type_name LPAREN IDENTIFIER COLON handoff_default RPAREN   { $1->bareDefault = $5; $$ = $1; }
  | type_name when_clause
      { $1->whenParams = $2->whenParams; $1->whenBounds = $2->whenBounds; $$ = $1; }
  | type_name LPAREN IDENTIFIER COLON handoff_default RPAREN when_clause
      { $1->bareDefault = $5; $1->whenParams = $7->whenParams; $1->whenBounds = $7->whenBounds; $$ = $1; }
  ;
/* `when [P1: B1, P2: B2, …]` — a conditional gate (on a method or an implements entry). Square brackets
   are mandatory (one condition or many); the AND of all conditions must hold for the impl/method to exist.
   Carried on a synthetic holder identifier as parallel whenParams/whenBounds lists. */
when_clause
  : WHEN LEFT_BRACKET when_cond_list RIGHT_BRACKET   { $$ = $3; }
  ;
when_cond_list
  : IDENTIFIER COLON type_name
      { auto h = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, SharedString());
        h->whenParams = std::make_shared<IdentifierList>();
        h->whenBounds = std::make_shared<IdentifierList>();
        h->whenParams->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1));
        STAMP_LOC(h->whenParams->back(), @1);   /* the bound is an already-built type_name; it needs none */
        h->whenBounds->push_back($3); $$ = h; }
    /* `when [A: default]` — a STRUCTURAL bound: the arg bound to A must have a `default` ctor
       (checked via isDefaultFillable). `default` is a keyword, so it can't reduce as a type_name. */
  | IDENTIFIER COLON DEFAULT
      { auto h = std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, SharedString());
        h->whenParams = std::make_shared<IdentifierList>();
        h->whenBounds = std::make_shared<IdentifierList>();
        h->whenParams->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1));
        STAMP_LOC(h->whenParams->back(), @1);
        h->whenBounds->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3));
        STAMP_LOC(h->whenBounds->back(), @3); $$ = h; }
  | when_cond_list COMMA IDENTIFIER COLON type_name
      { $1->whenParams->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3));
        STAMP_LOC($1->whenParams->back(), @3);
        $1->whenBounds->push_back($5); $$ = $1; }
  | when_cond_list COMMA IDENTIFIER COLON DEFAULT
      { $1->whenParams->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3));
        STAMP_LOC($1->whenParams->back(), @3);
        $1->whenBounds->push_back(std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5));
        STAMP_LOC($1->whenBounds->back(), @5); $$ = $1; }
  ;
handoff_default
  : GIVE_NAME   { $$ = GIVE; }   /* `(bare: give)` — the word is followed by `)`, so it lexes as the name */
  | COPY_NAME   { $$ = COPY; }
  ;
class_body
  : LEFT_BRACE class_member_declarations_opt RIGHT_BRACE   { $$ = $2; }
  ;
class_member_declarations_opt
  : /* Nothing */   { $$ = std::make_shared<ClassMemberDeclarationList>(); }
  | class_member_declarations
  ;
class_member_declarations
  : class_member_declaration   { $$ = std::make_shared<ClassMemberDeclarationList>(); $$->push_back($1); }
  | class_member_declarations class_member_declaration   { $1->push_back($2); }
  /* Error recovery, member grain (LSP M5.3) — one bad member must not hide its siblings, and the TYPE
   * stays declared either way, which is what keeps a half-typed member from cascading "undeclared type"
   * over every use of it. Same shape and same reasoning as the statement_list arms above. */
  | error   { $$ = std::make_shared<ClassMemberDeclarationList>(); }
  | class_member_declarations error   { $$ = $1; }
  ;
/* Same hoist as `function_declaration` above, and for the same reason: an attribute prefix as ONE arm
   over the whole member set, rather than a duplicated twin per member kind. `field_declaration` used to
   own the only attributed arm, which is why `@noheap` could not mark a method, ctor, dtor or operator —
   a real-time entry point had to be a free `fn`, against the grain of the type model where the natural
   spelling is `synth.fill(…)`. Nine twins would each have needed a copy of their arm's action AND would
   have reintroduced the `CONST`/`COMPTIME` shift/reduce conflicts the comments below describe; one arm
   over `plain_class_member` leaves the decision structure inside it exactly as it was. */
class_member_declaration
  : plain_class_member   { $$ = $1; }
  | attribute_list plain_class_member   { if ($2) $2->attributes = $1; $$ = $2; }
  ;

plain_class_member
  : constant_declaration   { $$ = $1; }
    /* `comptime assert(…)` as a type member (M7). The `modifiers_opt` prefix is NOT decoration: every
       other member arm starts with it, so without it the parser must choose between reducing an empty
       modifiers_opt and shifting COMPTIME — 9 shift/reduce conflicts. An assert has no visibility, so a
       non-empty list is rejected by the emitter rather than parsed away. */
  | modifiers_opt comptime_assert_statement   { auto a = std::static_pointer_cast<ComptimeAssertNode>($2); a->modifiers = $1; $$ = a; }
  | field_declaration   { $$ = $1; }
  | method_declaration   { $$ = $1; }
  | operator_declaration   { $$ = $1; }
  | constructor_declaration   { $$ = $1; }
  | destructor_declaration   { $$ = $1; }
  | friend_declaration   { $$ = $1; }
  ;
/* EVERY class member below begins with the nullable `modifiers_opt`, which is the same skew STAMP_START
   was written for at top level (see the `fn` rules): on the empty derivation @$ starts at the END OF THE
   PREVIOUS CONSTRUCT, so a member written without `public`/`static`/… reported the line of whatever
   preceded it. Measured on 0.9.179: `fn int64 area()` on line 5, after a ctor on line 4, was reported at
   4 — and as the FIRST member of a class, at the class header's own line. Blank lines between them change
   nothing, which is what identifies it as the previous construct's end rather than an off-by-one. A
   modifier is the exception rather than the rule on a member (a `value`'s fields are public anyway), so
   this was the common case, not the corner one. `const_opt` on the method arms is nullable too, hence
   `$2 ? @2 : @3` there.
   ⚠️ THE TEST IS `$1->empty()`, NOT `!$1`. `modifiers_opt` reduces to an empty ModifierList, never to
   null — unlike the top-level `fn` arms' `function_modifier_opt`, where `!$1` is right. Writing it the
   other way compiles, runs, changes nothing, and reads exactly like a fix. It was written that way here
   first, and the probes were still reporting the old line afterwards. */
constant_declaration
  : modifiers_opt CONST type constant_declarators SEMICOLON   { $$ = std::make_shared<ClassConstDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, $3, $4); if (!$1 || $1->empty()) STAMP_START($$, @2); }
  | modifiers_opt COMPTIME type constant_declarators SEMICOLON   { auto k = std::make_shared<ClassConstDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, $3, $4); k->isComptime = true; if (!$1 || $1->empty()) STAMP_START(k, @2); $$ = k; }   /* `comptime T NAME` — a type-associated compile-time constant, read `Type::NAME` (6b-2) */
  ;
/* `@field … type name;` no longer needs an arm here — `class_member_declaration` attaches the attribute
   list for every member kind, this one included. */
field_declaration
  : modifiers_opt type variable_declarators SEMICOLON   { $$ = std::make_shared<ClassFieldDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, $2, $3); if (!$1 || $1->empty()) STAMP_START($$, @2); }
  ;
method_declaration
  : modifiers_opt COMPTIME FN type method_name LPAREN parameter_list_opt RPAREN block   { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $7, $9); STAMP_LOC(m->name, @5); m->isComptime = true; if (!$1 || $1->empty()) STAMP_START(m, @2); $$ = m; }   /* `comptime fn T name(…)` — a type-associated compile-time-only function (6b-3), read `Type::name()` */
  | modifiers_opt method_marker_opt FN type method_name LPAREN parameter_list_opt RPAREN method_when_opt method_body   { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $4, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $7, $10); STAMP_LOC(m->name, @5); finishMethod(scanner, m, $2); if ($9) { m->whenParams = $9->whenParams; m->whenBounds = $9->whenBounds; } if (!$1 || $1->empty()) STAMP_START(m, $2 ? @2 : @3); $$ = m; }
  | modifiers_opt method_marker_opt FN VOID method_name LPAREN parameter_list_opt RPAREN method_when_opt method_body   { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4, IDENTIFIER_VOID_VAL), std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $5), $7, $10); STAMP_LOC(m->name, @5); finishMethod(scanner, m, $2); if ($9) { m->whenParams = $9->whenParams; m->whenBounds = $9->whenBounds; } if (!$1 || $1->empty()) STAMP_START(m, $2 ? @2 : @3); $$ = m; }
  | modifiers_opt method_marker_opt FN REF type method_name LPAREN parameter_list_opt RPAREN method_when_opt method_body   { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $5, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $6), $8, $11); STAMP_LOC(m->name, @6); finishMethod(scanner, m, $2); m->isRef = true; if ($10) { m->whenParams = $10->whenParams; m->whenBounds = $10->whenBounds; } if (!$1 || $1->empty()) STAMP_START(m, $2 ? @2 : @3); $$ = m; }   /* `fn ref T at(…)` — a place-returning method */
  | modifiers_opt method_marker_opt FN CONST REF type method_name LPAREN parameter_list_opt RPAREN method_when_opt method_body   { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT,  $1, $6, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $7), $9, $12); STAMP_LOC(m->name, @7); finishMethod(scanner, m, $2); m->isRef = true; m->isConstRef = true; if ($11) { m->whenParams = $11->whenParams; m->whenBounds = $11->whenBounds; } if (!$1 || $1->empty()) STAMP_START(m, $2 ? @2 : @3); $$ = m; }   /* `const fn const ref T at(…)` — a READ-ONLY place-returning method (the form a `const fn` may return) */
  ;
/* `fn … when [T: Bound, …]` — a method present only when every gated type-param satisfies its bound (the
   value `iterator()` needs a Copyable element; `Map.copy()` needs both K AND V Copyable). The holder
   carries the parallel whenParams/whenBounds lists. */
method_when_opt
  : /* Nothing */   { $$ = SharedIdentifier(); }
  | when_clause     { $$ = $1; }
  ;
/* A method name is an identifier — but `copy`/`give` are hand-off markers only in expression
   position, so we let them name a member too (contextual keywords). This is what lets a `resource`
   opt into the `Copyable` contract with a method literally named `copy`. */
method_name
  : IDENTIFIER   { $$ = $1; }
  | name_word    { $$ = $1; }   /* `ctor copy(…)`, and a `truncate` or `give` member */
  | TYPE         { $$ = $1; }   /* contextual for the FFI; here so the word reads the same in EVERY name position */
  | SLOT        { $$ = $1; }   /* the uninitialized-storage keyword; contextual, so `slot` may name a member */
  | FILE_KW     { $$ = $1; }   /* the file-gate word; contextual, so a type may declare a `file()` member */
  ;

/* `const fn …` — an optional const qualifier on a method. A dedicated slot
   (not a general modifier) so it can't collide with the const-field / const-local
   declaration forms that also begin with CONST. */
const_opt
  : /* Nothing */   { $$ = SharedString(); }
  | CONST           { $$ = $1; }
  ;
/* The receiver's marker on a METHOD: `const fn` reads it, `give fn` consumes it (KR-261). One slot holds either word;
   `give const fn` parses so the checker can refuse it with its reason (a method that consumes cannot also promise
   not to change), rather than as a syntax error. `const_opt` stays the parameters' own. */
method_marker_opt
  : /* Nothing */   { $$ = SharedString(); }
  | CONST           { $$ = $1; }
  | GIVE            { $$ = $1; }
  | GIVE CONST      { $$ = std::make_shared<std::string>("give const"); }
  /* `shared fn` (KR-395): the receiver is the `Shared` holding the object. From here to the end of the method `this`
     is that handle (thisNode). `give shared fn` parses for the same reason `give const fn` does. */
  | SHARED          { $$ = $1; (SCANNER_CODEGENCONTEXT).sharedFn = true; }
  | SHARED CONST    { $$ = std::make_shared<std::string>("shared const"); (SCANNER_CODEGENCONTEXT).sharedFn = true; }
  | GIVE SHARED     { $$ = std::make_shared<std::string>("give shared"); (SCANNER_CODEGENCONTEXT).sharedFn = true; }
  ;
/* `unsafe fn …` — the raw-memory qualifier on a FREE function. C#'s meaning, not Rust's: it marks the
   BODY as doing dangerous things, so CALLING an `unsafe fn` is unrestricted and its visibility is
   ordinary (`public unsafe fn` is the common case in the stdlib). A free function has no modifier LIST
   to join — `function_modifier_opt` holds `expose` alone — hence a slot here and a `modifier` there.
   `unsafe` begins no other module-level form, so the empty reduction is unambiguous. */
unsafe_opt
  : /* Nothing */   { $$ = SharedString(); }
  | UNSAFE          { $$ = $1; }
  ;
/* `hardware T` — the MCU/MMIO qualifier (emits C `volatile`). A dedicated slot (not a general
   modifier) so it appears only where it is meaningful: a module `static` and an `UnsafePtr<T>` parameter. */
hardware_opt
  : /* Nothing */   { $$ = SharedString(); }
  | HARDWARE        { $$ = $1; }
  ;
method_body
  : block
  | SEMICOLON   { $$ = SharedBlock(); }
  ;

operator_declaration
  : modifiers_opt operator_declarator operator_body   { $$ = std::make_shared<ClassOperatorDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, $2, $3); }
  ;
operator_declarator
  : overloadable_operator_declarator
  ;
operator_body
  : block
  | SEMICOLON   { $$ = SharedBlock(); }
  ;
overloadable_operator_declarator
  : REF type OPERATOR LEFT_BRACKET RIGHT_BRACKET LPAREN type IDENTIFIER RPAREN   { auto d = std::make_shared<ClassOperatorDeclaratorNode>(SCANNER_CODEGENCONTEXT, $2, LEFT_BRACKET, $7, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $8), SharedIdentifier(), SharedIdentifier()); d->refReturn = true; STAMP_LOC(d->param1Name, @8); $$ = d; }   /* `ref T operator[](usize i)` — a place-returning index operator */
  | CONST REF type OPERATOR LEFT_BRACKET RIGHT_BRACKET LPAREN type IDENTIFIER RPAREN   { auto d = std::make_shared<ClassOperatorDeclaratorNode>(SCANNER_CODEGENCONTEXT, $3, LEFT_BRACKET, $8, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $9), SharedIdentifier(), SharedIdentifier()); d->refReturn = true; d->constRefReturn = true; STAMP_LOC(d->param1Name, @9); $$ = d; }   /* `const ref T operator[](isize i)` — a READ-ONLY place-returning index operator */
  | type OPERATOR overloadable_operator LPAREN RPAREN   { $$ = std::make_shared<ClassOperatorDeclaratorNode>(SCANNER_CODEGENCONTEXT, $1, $3, SharedIdentifier(), SharedIdentifier(), SharedIdentifier(), SharedIdentifier()); }   /* 0-param unary: `Vec2 operator-()` = `-this` */
  | type OPERATOR overloadable_operator LPAREN const_opt type IDENTIFIER RPAREN   { $$ = std::make_shared<ClassOperatorDeclaratorNode>(SCANNER_CODEGENCONTEXT, $1, $3, $6, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $7), SharedIdentifier(), SharedIdentifier()); $$->param1Const = ($5 != nullptr); STAMP_LOC($$->param1Name, @7); }   /* `const` on an operand: a contract operand that is only read (KR-534) */
  | type OPERATOR overloadable_operator LPAREN const_opt type IDENTIFIER COMMA const_opt type IDENTIFIER RPAREN   { $$ = std::make_shared<ClassOperatorDeclaratorNode>(SCANNER_CODEGENCONTEXT, $1, $3, $6, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $7), $10, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $11) ); $$->param1Const = ($5 != nullptr); $$->param2Const = ($9 != nullptr); STAMP_LOC($$->param1Name, @7); STAMP_LOC($$->param2Name, @11); }
  ;
overloadable_operator
  : PLUS
  | MINUS
  | EXCLAMATION
  | TILDE
  | PLUSPLUS
  | MINUSMINUS
  /* `true`/`false` conversion operators are not overloadable (they aliased token codes 0/1) */
  | STAR
  | SLASH
  | PERCENT
  | AMP
  | BAR
  | CARET
  | LTLT
  | GTGT
  | EQEQ
  | NOTEQ
  | GT
  | LT
  | GEQ
  | LEQ
  ;
constructor_declaration
  : modifiers_opt constructor_declarator constructor_body   { $$ = std::make_shared<ClassConstructorDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, $2, $3); if (!$1 || $1->empty()) STAMP_START($$, @2); }
    /* Construction-model: a NAMED constructor — sugar for a static factory returning the enclosing type
       (infallible, no return type written) or `Result<This,E>` (fallible, leading type like `fn`). Lowered
       through the static-method pipeline; the emitter fills the infallible return type = the enclosing type. */
  | modifiers_opt CTOR method_name LPAREN parameter_list_opt RPAREN method_when_opt method_body
    { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, SharedIdentifier(), std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $5, $8); STAMP_LOC(m->name, @3); m->isCtor = true; if ($7) { m->whenParams = $7->whenParams; m->whenBounds = $7->whenBounds; } if (!$1 || $1->empty()) STAMP_START(m, @2); $$ = m; }
  | modifiers_opt CTOR type method_name LPAREN parameter_list_opt RPAREN method_when_opt method_body
    { auto m = std::make_shared<ClassMethodDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, $3, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $4), $6, $9); STAMP_LOC(m->name, @4); m->isCtor = true; if ($8) { m->whenParams = $8->whenParams; m->whenBounds = $8->whenBounds; } if (!$1 || $1->empty()) STAMP_START(m, @2); $$ = m; }
  ;
constructor_declarator
  : IDENTIFIER LPAREN parameter_list_opt RPAREN constructor_initializer_opt   { $$ = std::make_shared<ClassConstructorDeclaratorNode>(SCANNER_CODEGENCONTEXT, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3, $5); STAMP_LOC($$->constructorName, @1); }
  ;
constructor_initializer_opt
  : /* Nothing */   { $$ = SharedClassConstructorInitializer(); }
  | constructor_initializer
  ;
constructor_initializer
  : COLON BASE LPAREN argument_list_opt RPAREN   { $$ = std::make_shared<ClassConstructorInitializerNode>(SCANNER_CODEGENCONTEXT, $4); }
  ;
constructor_body
  : block
  | SEMICOLON   { $$ = SharedBlock(); }
  ;
destructor_declaration
    /* `$$` is the BASE handle here (%type <classmember>), so the name is unreachable through it — hence a
       named local. Worst span on the checklist: @$ runs from the modifiers through the entire body. */
  : modifiers_opt TILDE IDENTIFIER LPAREN RPAREN block   { auto d = std::make_shared<ClassDestructorDeclarationNode>(SCANNER_CODEGENCONTEXT, $1, std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $3), $6); STAMP_LOC(d->destructorName, @3); $$ = d; }
  ;

/*------------------------------------------------------------------------------ 
                              Enum 
------------------------------------------------------------------------------*/

/* `type enum Name<T> : IntType implements C { A, B(payload…); …methods… }`. The head reuses
   `type_decl_head` (so generic enums parse exactly like generic types); an optional `: IntType` pins the
   underlying integer / tag width; members may carry a named payload (below) making the enum a tagged
   union. Like every other kind an enum takes `class_base_opt`, so it declares its conformance inline —
   and the methods satisfying that contract follow the variants after a `;`.

   The `type` marker is MANDATORY — GOALS #3c says every declaration is `type <kind> Name`, and an enum
   is a kind like any other. `enum` is a RESERVED token (unlike the contextual kind words
   `value`/`resource`/`view`/`contract`), so `TYPE ENUM …` is its own production rather than another arm
   of `marked_type_declaration`; that is also what keeps the two apart with no conflict. */
enum_declaration
  : TYPE modifiers_opt ENUM type_decl_head enum_underlying_opt class_base_opt enum_class_body semicolon_opt
    {      $$ = makeEnumDeclaration(SCANNER_CODEGENCONTEXT, SharedAttributeList(), $2, $4, $5, $6, $7); }
  | attribute_list TYPE modifiers_opt ENUM type_decl_head enum_underlying_opt class_base_opt enum_class_body semicolon_opt
    {      $$ = makeEnumDeclaration(SCANNER_CODEGENCONTEXT, $1, $3, $5, $6, $7, $8); }   /* `@generate(...) type enum …` */
  /* `type expose enum E : int32` — values kama OWNS and the generated host header publishes (KR-55), the pair of
     `type extern enum`. Spelled directly after `type`, exactly as `type expose value` is (see that rule). */
  | TYPE EXPOSE modifiers_opt ENUM type_decl_head enum_underlying_opt class_base_opt enum_class_body semicolon_opt
    {      $3->insert($3->begin(), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $2));
           $$ = makeEnumDeclaration(SCANNER_CODEGENCONTEXT, SharedAttributeList(), $3, $5, $6, $7, $8); }
  | attribute_list TYPE EXPOSE modifiers_opt ENUM type_decl_head enum_underlying_opt class_base_opt enum_class_body semicolon_opt
    {      $4->insert($4->begin(), std::make_shared<ModifierNode>(SCANNER_CODEGENCONTEXT, $3));
           $$ = makeEnumDeclaration(SCANNER_CODEGENCONTEXT, $1, $4, $6, $7, $8, $9); }
  ;
enum_underlying_opt
  : /* Nothing */        { $$ = SharedIdentifier(); }
  | COLON integral_type  { $$ = $2; }
  ;
/* Four explicit alternatives rather than an `_opt` tail, for two reasons, both LALR(1):
   - the `;` separator is MANDATORY before class members. Without it `{ Foo bar; }` is ambiguous at one
     token of lookahead — `Foo` reduces as a variant, or begins a `Foo bar;` field. With it, class
     members are reachable only after SEMICOLON and no state admits both.
   - spelling the trailing comma out (rather than a `comma_opt` nonterminal) keeps the "is this comma a
     list separator or the body terminator?" decision inside one production, exactly as the original
     `enum_body` did. */
enum_class_body
  : LEFT_BRACE enum_member_declarations_opt RIGHT_BRACE
    { $$ = std::make_shared<EnumBody>(); $$->variants = $2; }
  | LEFT_BRACE enum_member_declarations COMMA RIGHT_BRACE
    { $$ = std::make_shared<EnumBody>(); $$->variants = $2; }
  | LEFT_BRACE enum_member_declarations SEMICOLON class_member_declarations_opt RIGHT_BRACE
    { $$ = std::make_shared<EnumBody>(); $$->variants = $2; $$->members = $4; }
  | LEFT_BRACE enum_member_declarations COMMA SEMICOLON class_member_declarations_opt RIGHT_BRACE
    { $$ = std::make_shared<EnumBody>(); $$->variants = $2; $$->members = $5; }
  ;
enum_member_declarations_opt
  : /* Nothing */   { $$ = std::make_shared<EnumMemberDeclarationList>(); }
  | enum_member_declarations
  ;
enum_member_declarations
  : enum_member_declaration   { $$ = std::make_shared<EnumMemberDeclarationList>(); $$->push_back($1); }
  | enum_member_declarations COMMA enum_member_declaration   { $1->push_back($3); }
  ;
enum_member_declaration
  : IDENTIFIER   { $$ = std::make_shared<EnumMemberDeclarationNode>(SCANNER_CODEGENCONTEXT,  std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); }
  | IDENTIFIER EQ constant_expression   { $$ = std::make_shared<EnumMemberDeclarationNode>(SCANNER_CODEGENCONTEXT,  std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), $3 ); STAMP_LOC($$->identifier, @1); }
  | IDENTIFIER LPAREN parameter_list RPAREN   { auto m = std::make_shared<EnumMemberDeclarationNode>(SCANNER_CODEGENCONTEXT,  std::make_shared<IdentifierNode>(SCANNER_CODEGENCONTEXT, $1), SharedExpression() ); m->payload = $3; STAMP_LOC(m->identifier, @1); $$ = m; }   /* tagged-union variant with a named payload */
  ;

/*------------------------------------------------------------------------------ 
                              Interface 
------------------------------------------------------------------------------*/

%%

// Build a `ClassDeclarationNode` from the shared parts of a `type` declaration (with or without a leading
// `@…` attribute list). Captures generic params/bounds off the head and strips them so the class NAME stays
// bare (`Pair`/`Map`). Factored out so the attributed and un-attributed alternatives share one action.
SharedStatement makeTypeDeclaration(CodeGenContext& context, SharedAttributeList attributes,
    SharedModifierList modifiers, SharedString typeKind, SharedIdentifier head, SharedIdentifier kindClause,
    SharedStringList forKinds, SharedClassBaseDeclaration base, SharedClassMemberDeclarationList body)
{
    auto n = std::make_shared<ClassDeclarationNode>(context, modifiers, head, base, body);
    n->typeKind   = typeKind;
    n->kindClause = kindClause; // `value when [T: value]` — null when the declaration has none (KR-191)
    n->forKinds   = forKinds;   // `for value, resource` — mandatory on a `type contract`, else empty
    n->attributes = attributes; // `@generate(...)` etc. (null when the un-attributed alternative was used)
    if (head->genericArgs && !head->genericArgs->empty()) {
        n->typeParams   = std::make_shared<StringList>();
        n->typeParamIds = std::make_shared<IdentifierList>();
        n->typeBounds   = std::make_shared<BoundsList>();
        n->comptimeParams  = std::make_shared<StringList>();
        n->constTypes   = std::make_shared<IdentifierList>();
        n->typeDefaults = std::make_shared<IdentifierList>();
        n->typePins     = std::make_shared<IdentifierList>();
        for (auto& a : *head->genericArgs) if (a && a->value) {
            n->typeParams->push_back(a->value);
            n->typeParamIds->push_back(a);   // the declaring name, for the query index (KR-134)
            n->typeBounds->push_back(a->bounds ? a->bounds : std::make_shared<IdentifierList>());
            n->typeDefaults->push_back(a->defaultArg);   // null when this param has no `= Default`
            n->typePins->push_back(a->pin);              // null when this param has no `is <T>`
            n->constTypes->push_back(a->isComptimeParam ? a->comptimeType : SharedIdentifier());
            if (a->isComptimeParam) n->comptimeParams->push_back(a->value);
        }
        head->genericArgs = SharedIdentifierList();
        head->genericArg  = SharedIdentifier();
    }
    return n;
}

// Build an `EnumDeclarationNode` from the shared parts of every enum spelling (attributed or not,
// `type`-marked or not). Captures generic params/bounds off the head and strips them so the enum NAME
// stays bare (`Optional`/`Result`) — the same contract `makeTypeDeclaration` honors, and previously
// copy-pasted into each enum alternative.
SharedStatement makeEnumDeclaration(CodeGenContext& context, SharedAttributeList attributes,
    SharedModifierList modifiers, SharedIdentifier head, SharedIdentifier underlying,
    SharedClassBaseDeclaration base, SharedEnumBody body)
{
    auto n = std::make_shared<EnumDeclarationNode>(context, modifiers, head,
                 body ? body->variants : SharedEnumMemberDeclarationList());
    n->underlyingType = underlying;
    n->attributes     = attributes;
    n->baseTypes      = base;
    n->members        = body ? body->members : SharedClassMemberDeclarationList();
    if (head->genericArgs && !head->genericArgs->empty()) {
        n->typeParams   = std::make_shared<StringList>();
        n->typeParamIds = std::make_shared<IdentifierList>();
        n->typeBounds   = std::make_shared<BoundsList>();
        n->comptimeParams  = std::make_shared<StringList>();
        n->constTypes   = std::make_shared<IdentifierList>();
        n->typeDefaults = std::make_shared<IdentifierList>();
        n->typePins     = std::make_shared<IdentifierList>();
        for (auto& a : *head->genericArgs) if (a && a->value) {
            n->typeParams->push_back(a->value);
            n->typeParamIds->push_back(a);   // the declaring name, for the query index (KR-134)
            n->typeBounds->push_back(a->bounds ? a->bounds : std::make_shared<IdentifierList>());
            n->typeDefaults->push_back(a->defaultArg);
            n->typePins->push_back(a->pin);   // `<T is This>` — only a contract has an implementer
            n->constTypes->push_back(a->isComptimeParam ? a->comptimeType : SharedIdentifier());
            if (a->isComptimeParam) n->comptimeParams->push_back(a->value);
        }
        head->genericArgs = SharedIdentifierList();
        head->genericArg  = SharedIdentifier();
    }
    return n;
}

/* An unsuffixed integer literal is `int32` — the language's default width, as in Rust — and a value that
 * does not fit int32 was, until 5b-B, a PARSE ERROR. It had to be: the parser is the wrong place to answer
 * the question, because the answer is the destination's, and the parser has not met it yet.
 *
 * Contextual literal typing (D2a) settles it. A literal takes its type from its destination and is `int32`
 * only when nothing constrains it, so a wide one is built at its NATURAL width and marked
 * `wideUnsuffixed`. A destination then claims it (CEmitter::governWideLiterals, whose fits-check answers
 * `int64 a = 4294967295;` yes and `int32 a = 4294967295;` no, naming the destination — a better message
 * than this function could ever give). A unary minus claims it below. Ungoverned, `emitExpression`
 * reports it, which is what keeps the old rule intact: a literal's type must not follow its MAGNITUDE,
 * or editing a constant could silently retype the expression around it.
 *
 * Applies to every unsuffixed base (decimal, hex, octal, based): a mask is a value like any other. */
static std::string stripDigitSeps(const std::string& s)
{
    std::string r; r.reserve(s.size());
    for (char c : s) if (c != '_') r += c;
    return r;
}

/* Token -> source spelling, for `friend F[operator*]`. Covers exactly `overloadable_operator`; anything
   else cannot reach here, and answers "" so an unknown member is reported by name rather than crashing. */
static const char* friendOperatorSpelling(int tok)
{
    switch (tok) {
        case PLUS:        return "+";
        case MINUS:       return "-";
        case STAR:        return "*";
        case SLASH:       return "/";
        case PERCENT:     return "%";
        case AMP:         return "&";
        case BAR:         return "|";
        case CARET:       return "^";
        case LTLT:        return "<<";
        case GTGT:        return ">>";
        case EXCLAMATION: return "!";
        case TILDE:       return "~";
        case PLUSPLUS:    return "++";
        case MINUSMINUS:  return "--";
        case EQEQ:        return "==";
        case NOTEQ:       return "!=";
        case LT:          return "<";
        case GT:          return ">";
        case LEQ:         return "<=";
        case GEQ:         return ">=";
        default:          return "";
    }
}

static SharedExpression makeUnsuffixedInt(CodeGenContext& ctx, const std::string& rawDigits, int base,
                                          YYLTYPE* loc, yyscan_t scanner)
{
    const std::string digits = stripDigitSeps(rawDigits);
    errno = 0;
    unsigned long long v = strtoull(digits.c_str(), NULL, base);
    if(errno == ERANGE)
    {
        /* Past 2^64-1 there is no kama type at all, so no destination could rescue it. The one case
           still worth answering here. */
        yyerror(loc, scanner, ("integer literal `" + digits + "` is too large for any integer type "
                               "(the widest is `uint64`, 0 to 18446744073709551615)").c_str());
        return std::make_shared<Int32Node>(ctx, 0);
    }
    if(v <= 2147483647ULL) {
        SharedExpression s = std::make_shared<Int32Node>(ctx, (int32_t)v);
        s->unsuffixed = true;   /* deferrable in generic inference — see ASTNode::unsuffixed */
        return s;
    }

    SharedExpression n = (v <= 9223372036854775807ULL)
        ? std::static_pointer_cast<ExpressionNode>(std::make_shared<Int64Node>(ctx, (int64_t)v))
        : std::static_pointer_cast<ExpressionNode>(std::make_shared<UInt64Node>(ctx, v));
    n->wideUnsuffixed = true;
    n->unsuffixed = true;
    return n;
}

/* The unary minus over a wide unsuffixed literal, folded into the literal. Returns null if `e` is not one,
 * which is the overwhelmingly common case.
 *
 * The negation is why this cannot be left to a `SimpleUnaryExpressionNode`: for the magnitude exactly one
 * past INT32_MAX the answer is INT32_MIN, an ORDINARY int32 that no destination needs to claim — and
 * `-2147483648` is the only way to write it, which tests/int_literal_min.kama pins. Wrapping the literal
 * in a minus instead would emit `--2147483648`, which C reads as a pre-decrement. */
static SharedExpression negateWideLit(CodeGenContext& ctx, SharedExpression e, YYLTYPE* loc, yyscan_t scanner)
{
    if(!e || !e->wideUnsuffixed) return nullptr;
    unsigned long long m;
    if(auto* s = dynamic_cast<Int64Node*>(e.get()))       m = (unsigned long long)s->value;
    else if(auto* u = dynamic_cast<UInt64Node*>(e.get())) m = (unsigned long long)u->value;
    else return nullptr;

    if(m == 2147483648ULL)
    {
        auto n = std::make_shared<Int32Node>(ctx, (int32_t)-2147483648LL);
        n->unsuffixed = true;
        return n;
    }
    if(m <= 9223372036854775807ULL)
    {
        auto n = std::make_shared<Int64Node>(ctx, -(int64_t)m);
        n->wideUnsuffixed = true;      /* still needs int64, so a destination must still admit it */
        n->unsuffixed = true;
        return n;
    }
    if(m == 9223372036854775808ULL)
    {
        auto n = std::make_shared<Int64Node>(ctx, (int64_t)m);   /* wraps to INT64_MIN, which is the answer */
        n->wideUnsuffixed = true;
        n->unsuffixed = true;
        return n;
    }
    yyerror(loc, scanner, ("integer literal `-" + std::to_string(m) + "` does not fit `int64` "
                           "(-9223372036854775808 to 9223372036854775807), and no signed type is wider")
                          .c_str());
    return std::make_shared<Int32Node>(ctx, 0);
}

/* `str` is the token with any base prefix already stripped (the grammar hands `0x1FFi8` in as `1FFi8`);
   `spelling` is what the author actually typed, and is used only for the diagnostic. */
/* strtof/strtod rather than std::stof/stod: at or above the type's max the std:: versions THROW, which killed the
   compiler on a boundary literal. They saturate to ±inf instead, and that inf is what is refused here: it has no C
   spelling (`inf`/`inff` reached the C compiler as undeclared names), and converting an out-of-range value to a
   float type is undefined in C. The UNSUFFIXED literal's float32 value is parsed from the TEXT, never by rounding
   the double: decimal -> double -> float is a double rounding, and can land one ulp away from decimal -> float. */
static SharedExpression makeFloatLiteral(CodeGenContext& ctx, const std::string& spelling, int bits,
                                         YYLTYPE* loc, yyscan_t scanner)
{
    const std::string text = stripDigitSeps(bits ? spelling.substr(0, spelling.length() - 3) : spelling);
    SharedExpression rtn;
    bool overflow;
    if (bits == 32) {
        const float f = strtof(text.c_str(), nullptr);
        overflow = std::isinf(f);
        rtn = std::make_shared<Float32Node>(ctx, f);
    } else {
        const double d = strtod(text.c_str(), nullptr);
        overflow = std::isinf(d);
        auto n = std::make_shared<Float64Node>(ctx, d);
        if (!bits) { n->unsuffixed = true; n->value32 = strtof(text.c_str(), nullptr); }
        rtn = n;
    }
    if (overflow)
        yyerror(loc, scanner, (bits == 32
            ? "float literal `" + spelling + "` does not fit `float32` (largest magnitude 3.40282347e38) -- the suffix "
              "states the width, so write a value in range or a wider suffix"
            : "float literal `" + spelling + "` does not fit `float64` (largest magnitude 1.7976931348623157e308), "
              "the widest float type").c_str());
    return rtn;
}

SharedExpression createIntegerLiteralNode(CodeGenContext& context, int base, const std::string& str,
                                          const std::string& spelling, YYLTYPE* loc, yyscan_t scanner)
{
  bool signedVal = true;
  int bits = 32;

  int index = str.length()-1;
  if(str[index] == '8')
  {
    bits = 8;
    if(str[index - 2] == 'u')
    {
      signedVal = false;
    }
  }
  else
  {
    // The width's FIRST digit is at index-1 ('6' of "…64", '1' of "…16", '3' of "…32"); index-2 is the
    // type char ('i'/'u'), so reading it here left every `i16`/`i64` literal parsed as 32-bit — truncating
    // any value that didn't fit int32 (`2654435761i64` → -1640531535). Unsigned masked it (values fit uint32).
    char firstDigit = str[index-1];
    if(firstDigit == '1')
    {
      bits = 16;
    }
    else if(firstDigit == '6')
    {
      bits = 64;
    }

    if(str[index - 3] == 'u')
    {
      signedVal = false;
    }
  }

  int suffixSize = (bits == 8) ? 2 : 3;
  suffixSize = (!signedVal) ? suffixSize + 1 : suffixSize;
  
  // Extract the numeric digit substring and its radix (base==0 => an `N_xxx` based literal). An unsigned
  // literal is parsed with strtoull so the full 64-bit range (values above INT64_MAX like `…615ui64`) is
  // preserved; a signed literal keeps strtoll. Using strtoll for BOTH previously saturated any unsigned
  // literal past LLONG_MAX to 9223372036854775807 — a silent truncation.
  std::string digits;
  int realBase = base;
  if(base == 0)
  {
    // based type — the base tail follows the LAST digit run (`0b1010_1010_2ui8`), so split at rfind
    std::string::size_type underscoreIndex = str.rfind('_');
    std::string::size_type subStrLength = str.length() - underscoreIndex - suffixSize;
    realBase = strtol(str.substr(underscoreIndex + 1, subStrLength).c_str(), NULL, 10);
    digits = stripDigitSeps(str.substr(0, underscoreIndex));   /* [0, underscoreIndex) — `- 1` here dropped the last digit too */
  }
  else
  {
    digits = stripDigitSeps(str.substr(0, str.length() - suffixSize));
  }

  /* The token carries no sign — a leading `-` is a separate unary node — so the digits are always a
     MAGNITUDE, and strtoull is the honest parse for both signednesses. Signed used to go through strtoll,
     which SATURATES at LLONG_MAX, so `9223372036854775808i64` silently became INT64_MAX instead of being
     caught below. The narrowing casts in the switch then take the low bits, which is exactly right for
     the one magnitude that IS in range under a minus. */
  errno = 0;
  unsigned long long uval = strtoull(digits.c_str(), NULL, realBase);
  const bool pastU64 = (errno == ERANGE);
  const long long val = (long long)uval;
  SharedExpression rtn;

  if(signedVal)
  {
    switch(bits)
    {
      case 8:
        rtn = std::make_shared<Int8Node>(context, (int8_t)val);
      break;
      case 16:
        rtn = std::make_shared<Int16Node>(context, (int16_t)val);
      break;
      case 64:
        rtn = std::make_shared<Int64Node>(context, (int64_t)val);
      break;
      case 32:
      default:
        rtn = std::make_shared<Int32Node>(context, (int32_t)val);
      break;
    }
  }
  else
  {
    switch(bits)
    {
      case 8:
        rtn = std::make_shared<UInt8Node>(context, (uint8_t)uval);
      break;
      case 16:
        rtn = std::make_shared<UInt16Node>(context, (uint16_t)uval);
      break;
      case 64:
        rtn = std::make_shared<UInt64Node>(context, (uint64_t)uval);
      break;
      case 32:
      default:
        rtn = std::make_shared<UInt32Node>(context, (uint32_t)uval);
      break;
    }
  }

  /* 5b-C: the suffix STATES the width, so the magnitude is checked against that width. This is the half
     the unsuffixed path always had and the suffixed one never did — the wrong way round, since here the
     author said what they wanted: `300i8` narrowed with the C cast above and became 44, and
     `2147483648i32` became INT32_MIN, both in silence, through `kama check` and `kama build` both.

     One magnitude is exempt, and it is the reason this cannot simply reject: EXACTLY one past the maximum
     is the type's MINIMUM under a unary minus. `-128i8` is INT8_MIN written down. It parks in
     pendingWideLits the way an unsuffixed 2^31 does, `MINUS` claims it, and the node already holds the
     wrapped value — which is why the switch above narrows before this check rather than after. Unclaimed
     at end of parse, it reports. Before this, `-128i8` did not merely mis-evaluate: the emitter wrote
     `(--128)`, which C reads as a pre-decrement, so INT8_MIN/INT16_MIN/INT32_MIN had NO suffixed spelling
     at all and the failure surfaced as a clang error against generated code. */
  const unsigned long long umax =
      signedVal ? ((bits == 64) ? 9223372036854775807ULL : ((1ULL << (bits - 1)) - 1ULL))
                : ((bits == 64) ? 18446744073709551615ULL : ((1ULL << bits) - 1ULL));
  if(pastU64 || uval > umax)
  {
    const std::string typeName = (signedVal ? "int" : "uint") + std::to_string(bits);
    const std::string range = signedVal ? ("-" + std::to_string(umax + 1ULL) + " to " + std::to_string(umax))
                                        : ("0 to " + std::to_string(umax));
    const std::string msg = "integer literal `" + spelling + "` does not fit `" + typeName + "` (" + range
                          + ") -- the suffix states the width, so write a value in range or a wider suffix";
    if(signedVal && !pastU64 && uval == umax + 1ULL)
      context.pendingWideLits[rtn.get()] = CodeGenContext::WideLit{ msg,
          loc ? loc->first_line : context.line, loc ? loc->first_column : context.col };
    else
      yyerror(loc, scanner, msg.c_str());
  }

  return rtn;
}

/* bison's message names the TOKEN and never says what the token IS: `unexpected SLOT, expecting
 * IDENTIFIER or TYPE` reads like a parser fault rather than "you used a reserved word as a name". The
 * message was hit three times — `base`, `type`, `slot` — and each was reported as a possible
 * compiler bug, because nothing in the message suggests the word is spoken for. Two of the three are
 * contextual keywords now; this is the answer for the other 75.
 *
 * Gated on the parser having WANTED an identifier, which is what makes the note true. `unexpected ELSE`
 * in a malformed `if` is not a naming mistake, and telling someone `else` is reserved there would be
 * noise. ⚠️ That gate is why this takes the expected-token SET and not bison's message: read off the
 * string it missed `Thing out = …`, the commonest declaration shape of all, because bison stops
 * printing `expecting …` past four candidates (see the `parse.error custom` note above). Measured:
 * relaxing it instead — firing whenever a reserved word appears with no `expecting` clause — misfires
 * on `1 + else`, `return break` and `for (else;;)`, none of which is a naming mistake.
 *
 * The keyword table is read through kamaKeywordCount/At — the lexer owns it, so this cannot drift
 * (the same reason the LSP's rename validation asks there). The comparison folds case because a token
 * may carry a string alias (`%token <token> WHEN "when"`), so its bison name is not always its
 * spelling uppercased.
 *
 * `null` is the one keyword whose token name is not its spelling (NULL_LITERAL), so it is named by its
 * token, exactly — an alias would rename it in every bison message, and a looser match would cost trust
 * in all of them. */
static std::string reservedWordNote(yysymbol_kind_t tok, bool wantedIdentifier)
{
    if (!wantedIdentifier) return "";
    const char* name = tok == YYSYMBOL_NULL_LITERAL ? "null" : yysymbol_name(tok);
    if (!name) return "";
    std::string upper;
    for (const char* p = name; *p; ++p) upper += (char)std::toupper((unsigned char)*p);
    for (size_t i = 0, n = kamaKeywordCount(); i < n; ++i) {
        const char* w = kamaKeywordAt(i);
        std::string up;
        for (const char* p = w; *p; ++p) up += (char)std::toupper((unsigned char)*p);
        if (up == upper)
            return std::string(" — `") + w + "` is a reserved word, so it cannot be used as a name here"
                   " (docs/SPEC.md lists all of them under *kama's keywords*; `copy`, `give`, `truncate`,"
                   " `spawn`, `out`, `when`, `type`, `slot` and `file` are the ones that CAN name a binding)";
    }
    return "";
}

int yyerror(YYLTYPE* llocp, yyscan_t scanner, const char *msg)
{
    LexerInstanceData* data = yyget_extra(scanner);
    // The 10-error budget in CodeGenContext existed from the beginning and was DEAD CODE — nothing
    // could ever reach it, because without recovery the parse stopped at error one. M5.3's recovery
    // arms make it reachable, and reachable it must be: a buffer mid-refactor can otherwise emit an
    // error per line, per keystroke, straight into publishDiagnostics. Past the budget the errors are
    // still COUNTED (so every caller's `errorCount() > 0` gate still fails the parse) but no longer
    // reported — the first 10 are the ones a human reads anyway.
    if (data->codeGenContext->isErrorLimitReached()) {
        data->codeGenContext->countErrorOnly();
        return 1;
    }
    // %locations gives the error's precise start (the offending token), better than the lexer counter.
    int line = llocp ? llocp->first_line : data->codeGenContext->line;
    int col  = llocp ? llocp->first_column : data->codeGenContext->col;
    // The one way Bison runs out of memory here is its stack reaching YYINITDEPTH (see the note at the top), and
    // its word for that tells the reader nothing about their program.
    if (msg && !strcmp(msg, "memory exhausted"))
        msg = "this nests deeper than kama's parser holds, which is 1,200 grammar symbols: about 290 nested calls or "
              "1,180 nested blocks; split it up, or move the inner part into a function";
    return data->codeGenContext->handleError(line, col, "Parse", msg ? msg : "");
}

/* bison calls this instead of formatting a message itself (`%define parse.error custom`). Two jobs:
 * reproduce the wording `detailed` produced, byte for byte, and answer the reserved-word note's gate
 * from the expected-token SET rather than from the printed prose.
 *
 * ⚠️ The four-token display limit is deliberate, not inherited. `detailed` puts the unexpected token in
 * slot 0 of a five-slot array and asks for the rest, so it lists at most four candidates and prints no
 * `expecting …` clause at all beyond that. Reproducing exactly that keeps every existing diagnostic —
 * and the fixtures asserting them — unchanged, while the GATE reads the full set. Display cap and gate
 * are different questions, and conflating them is what the bug was. */
static int yyreport_syntax_error(const yypcontext_t* ctx, yyscan_t scanner)
{
    const yysymbol_kind_t tok = yypcontext_token(ctx);
    /* YYNTOKENS is the hard ceiling on the expected set ("guaranteed to be less than YYNTOKENS"), so
       this never truncates — and so it never returns the 0 that means "more than you asked for". */
    yysymbol_kind_t expected[YYNTOKENS];
    int n = yypcontext_expected_tokens(ctx, expected, YYNTOKENS);
    if (n < 0) n = 0;                       /* YYENOMEM — report what we can */

    /* Did the parser want a NAME here? "IDENTIFIER is expected" alone does not answer it: an identifier
       also starts an expression, so `1 + else` and `return break` expect one too, and neither is a naming
       mistake. What separates the two is measured, not guessed — at a binding site the set is
       `IDENTIFIER FILE_KW SLOT TYPE` plus operators, and at an expression site it is IDENTIFIER plus EVERY
       literal form. So the discriminator is: a position that admits a name but not a NUMBER is a naming
       position. (`Thing out` also admits `=`, `.`, `::` and friends, because a leading identifier could
       still turn out to be an expression statement — which is why the operators cannot be the test and
       the literal can.) */
    std::string msg = "syntax error";
    bool wantedIdentifier = false, wantsLiteral = false;
    for (int i = 0; i < n; ++i) {
        if (expected[i] == YYSYMBOL_IDENTIFIER)              wantedIdentifier = true;
        if (expected[i] == YYSYMBOL_DEC_LITERAL_NO_SUFFIX)   wantsLiteral = true;
    }
    wantedIdentifier = wantedIdentifier && !wantsLiteral;

    if (tok != YYSYMBOL_YYEMPTY) {
        msg += ", unexpected ";
        msg += yysymbol_name(tok);
        /* Where a NAME is expected, the contextual words are names too, so they are shown as the name they are:
           `expecting IDENTIFIER`, and the reserved-word note below says which words also qualify. Listed one by one
           they were seven candidates at every binding site — past the display limit, which deleted the
           `expecting` clause from every such message. Display only: the gate above reads the full set. */
        auto contextualName = [](yysymbol_kind_t k) {
            return k == YYSYMBOL_FILE_KW || k == YYSYMBOL_SLOT || k == YYSYMBOL_TYPE
                || k == YYSYMBOL_COPY_NAME || k == YYSYMBOL_GIVE_NAME || k == YYSYMBOL_TRUNCATE_NAME
                || k == YYSYMBOL_SPAWN_NAME || k == YYSYMBOL_OUT_NAME || k == YYSYMBOL_WHEN;
        };
        bool nameExpected = false;
        for (int i = 0; i < n; ++i) if (expected[i] == YYSYMBOL_IDENTIFIER) nameExpected = true;
        std::vector<yysymbol_kind_t> shown;
        for (int i = 0; i < n; ++i)
            if (!(nameExpected && contextualName(expected[i]))) shown.push_back(expected[i]);
        if (!shown.empty() && shown.size() <= 4) {   /* the display limit `detailed` had — see above */
            msg += ", expecting ";
            for (size_t i = 0; i < shown.size(); ++i) {
                if (i) msg += " or ";
                msg += yysymbol_name(shown[i]);
            }
        }
        /* A `ref`/`out` where a declaration's TYPE was wanted: a reference LOCAL (`const ref int32 first = xs[0];`,
           `ref T x = …;`). A place is second-class in kama — passed and returned, never stored — so there is no
           such declaration (its host would have to stay frozen until the local's last use, a region nobody
           wrote); `borrow xs[0] as first { … }` names a place for the block it writes (KR-123). The reserved-word
           note that `const ref` used to get ("cannot be used as a name here") sent the reader off to rename
           something. `int32` stands for every type start: the set holds it exactly where a declaration may begin,
           and never in an argument or after a name. */
        bool typeWanted = false, closeWanted = false, semiWanted = false;
        for (int i = 0; i < n; ++i) {
            if (expected[i] == YYSYMBOL_INT32)     typeWanted = true;
            if (expected[i] == YYSYMBOL_RPAREN)    closeWanted = true;
            if (expected[i] == YYSYMBOL_SEMICOLON) semiWanted = true;
        }
        /* A `;` was wanted and the next token can only close a block or begin a statement, so the `;` is
           what is missing. The case it was written for: a `match` used as a statement needs one after its
           `}` (`match (x) { … };`), and leaving it off said only "unexpected }" at the enclosing function's
           end — a line away from the mistake, naming nothing. */
        const bool startsStatement = tok == YYSYMBOL_RIGHT_BRACE || tok == YYSYMBOL_RETURN || tok == YYSYMBOL_IF
            || tok == YYSYMBOL_WHILE || tok == YYSYMBOL_DO || tok == YYSYMBOL_FOR || tok == YYSYMBOL_FOREACH
            || tok == YYSYMBOL_MATCH || tok == YYSYMBOL_BREAK || tok == YYSYMBOL_CONTINUE || tok == YYSYMBOL_SCOPE
            || tok == YYSYMBOL_BORROW || tok == YYSYMBOL_SPAWN || tok == YYSYMBOL_PARALLEL_FOR
            || tok == YYSYMBOL_PARALLEL_SPAWN;
        if (semiWanted && startsStatement)
            msg += " — a `;` is missing before it: every statement ends with one, and so does a `match` used "
                   "as a statement (`match (x) { … };`)";
        else if ((tok == YYSYMBOL_REF || tok == YYSYMBOL_OUT) && typeWanted)
            msg += tok == YYSYMBOL_REF
                ? " — a local cannot be a `ref`: a place is passed (`ref`/`const ref` parameters) and returned "
                  "(`fn ref T`), never stored. To name one for a block, `borrow` it (`borrow xs[0] as first { … }`); "
                  "or read it where it is (`xs[0]`), or copy it out (`int32 first = xs[0];`)"
                : " — `out` marks a parameter a callee fills; a local filled later is a `slot` "
                  "(`slot int32 q;` then `f(q: out q)`)";
        /* An argument list wants a LABEL first (`take(v: ref x)`), so a marker where the label goes is the label
           left out, not a name taken. */
        else if ((tok == YYSYMBOL_REF || tok == YYSYMBOL_OUT) && wantedIdentifier && closeWanted)
            msg += std::string(" — every argument is named, and `") + (tok == YYSYMBOL_REF ? "ref" : "out")
                   + "` follows the name: `v: " + (tok == YYSYMBOL_REF ? "ref" : "out") + " x`";
        /* ...and in a type's body, `ref T` can only begin a place-returning `operator[]`, so a would-be `ref`
           FIELD (`ref int32 f;`) reaches the name with only `operator` wanted. */
        else if (tok == YYSYMBOL_IDENTIFIER && n == 1 && expected[0] == YYSYMBOL_OPERATOR)
            msg += " — a `ref T` member is a place-returning `ref T operator[](…)`; a field is never a `ref` (a place "
                   "is passed and returned, never stored), so declare the field by value";
        /* C's dereference. A literal is wanted only where an expression begins, so this `*` cannot be a multiplication. */
        else if (tok == YYSYMBOL_STAR && wantsLiteral)
            msg += " — kama has no `*` dereference: a raw pointer's pointee is its element zero, `p[0]`, as in "
                   "`p[0].get()` and `p[0] = x`";
        /* A gate is one conjunction, by ruling (KR-281 decision 2): `||` and `&&` are refused where the gate is written,
           naming what answers each need, since "unexpected OROR" named none of them. */
        else if ((tok == YYSYMBOL_OROR || tok == YYSYMBOL_ANDAND) && yyget_extra(scanner) && yypcontext_location(ctx)
                 && yypcontext_location(ctx)->first_line == yyget_extra(scanner)->gateLine)
            msg += std::string(" — a `@compileFor` gate is one conjunction: `,` is its AND, `!` negates a flag, and "
                   "there is no `") + (tok == YYSYMBOL_OROR ? "||" : "&&") + "`. For a family write its flag (`DARWIN` "
                   "is macOS and iOS), for every target but one write `!` (`@compileFor(!OS_WINDOWS)`), and for any "
                   "other set declare a flag in kama.json that the targets needing it set";
        /* `import`/`export` appear nowhere but a file's header, so an unexpected one is always out of order. */
        else if (tok == YYSYMBOL_IMPORT || tok == YYSYMBOL_EXPORT)
            msg += std::string(" — `") + (tok == YYSYMBOL_IMPORT ? "import" : "export") + " { … };` belongs to the "
                   "file's header, which comes first and in this order: `file @compileFor(…);` if any, ONE `import "
                   "{ … };`, ONE `export { … };`, then the declarations (`extern \"h.h\";` is a declaration)";
        else
            msg += reservedWordNote(tok, wantedIdentifier);
        /* `give(s)` meant as the hand-off, `truncate(n)` as the conversion: each is a CALL of a name now, and the
           error is about its labels. Say which reading the parser took. */
        const LexerInstanceData* data = yyget_extra(scanner);
        const YYLTYPE* at = yypcontext_location(ctx);
        if (tok == YYSYMBOL_GT && data && at && at->first_line == data->arrowLine)
            msg += " (kama has no `->`: a raw pointer's pointee is its element zero, `p[0]`, so `p->x` is `p[0].x`)";
        else if (data && data->taskLine && at && at->first_line == data->taskLine)
            msg += data->taskWord == "fiber"
                ? " (after `spawn`, `fiber` starts a fiber — `spawn fiber handle(conn: give c);` — so a function "
                  "named `fiber` is never spawned as an isolate)"
                : " (after `spawn`, `job` starts a job on the pool — `spawn job step(a: ref w.ai);` — so a function "
                  "named `job` is never spawned as an isolate)";
        else if (data && !data->parenWord.empty() && at && at->first_line == data->parenWordLine)
            msg += data->parenWord == "truncate"
                ? " (`truncate(` calls something named `truncate` — the conversion is written `truncate<uint8>(n)`)"
                : data->parenWord == "out"
                ? " (`out(` calls something named `out` — the modifier is written `q: out x`, the keyword before a name)"
                : " (`" + data->parenWord + "(` calls something named `" + data->parenWord + "` — the hand-off is "
                  "written `" + data->parenWord + " s`, the keyword before a name)";
    }
    return yyerror(yypcontext_location(ctx), scanner, msg.c_str());
}

