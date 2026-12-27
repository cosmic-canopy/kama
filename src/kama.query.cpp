// LSP / front-end-as-library query index (M0 T4/T5).
//
// Everything here runs STRICTLY AFTER analyze()'s analysis walk, over the now-stable symbol tables. It is
// READ-ONLY: it never resolves-and-registers, never emits, never mutates the tables (the one nuance is the
// resolve-fill sweep in buildPositions(), which save/restores _nsCtx). Emission is completely untouched,
// so `kama build` stays byte-identical. The query facade itself is const and does no resolution at all —
// every indexed position carries its resolved DefSite key.
//
// Scope: DECLARATION-SITE, SIGNATURE/TYPE-REFERENCE, and (M3) BODY use-site positions — types, contracts,
// enums, free/generic functions, methods, ctors, and (M3.4) LOCALS, PARAMS, FIELDS and enum MEMBERS. Body
// coverage does NOT come from a walker here: the real resolver records each use as analysis resolves it
// (CEmitter::recordRef), so references and go-to-definition agree by construction. Function-scoped
// bindings have no table entry to key on, so their DECLARATIONS are recorded the same way, during the
// walk that knows the enclosing scope (CEmitter::registerBinding) — see the "M3.4 keys" note below.

#include "kama.cemit.h"
#include "kama.ast.h"
#include "kama.parser.hpp"   // bison token constants: COPY, for a conformance's `(bare: copy)`

#include <cctype>
#include <functional>   // std::function — the recursive type-spelling lambda (libc++ pulls it
                       // in transitively on macOS; the container toolchain does not)
#include <set>

// ---- SrcRange / SymKind helpers -------------------------------------------------------------------------

bool SrcRange::contains(int l, int c) const
{
    // A point span (end==0) matches only its own line:col. Otherwise [start, end) with line-major order.
    int el = endLine ? endLine : line;
    int ec = endLine ? endColumn : column;
    if (l < line || l > el) return false;
    if (l == line && c < column) return false;
    if (l == el && c > ec) return false;
    return true;
}

long SrcRange::span() const
{
    // Coarse width for "smallest span wins". Multi-line spans are wider than any single-line one; a point
    // span (end==0) is treated as maximally wide so a real enclosing range is preferred when both match.
    if (!endLine) return 1L << 30;
    if (endLine != line) return (long)(endLine - line) * 100000 + endColumn;
    return endColumn - column;
}

const char* symKindName(SymKind k)
{
    switch (k) {
        case SymKind::Class:       return "class";
        case SymKind::Value:       return "value";
        case SymKind::Resource:    return "resource";
        case SymKind::View:        return "view";
        case SymKind::Contract:    return "contract";
        case SymKind::Enum:        return "enum";
        case SymKind::EnumMember:  return "enum-member";
        case SymKind::Adapter:     return "adapter";
        case SymKind::Function:    return "function";
        case SymKind::Method:      return "method";
        case SymKind::Ctor:        return "ctor";
        case SymKind::Field:       return "field";
        case SymKind::Local:       return "local";
        case SymKind::Param:       return "param";
        case SymKind::Constant:    return "constant";
        case SymKind::Static:      return "static";
        case SymKind::ComptimeFn:  return "comptime-fn";
        case SymKind::TypeParam:   return "type-param";
        case SymKind::ComptimeParam: return "comptime-param";
    }
    return "symbol";
}

// ---- M4: the lexical layer ------------------------------------------------------------------------------
//
// A completion request arrives while the buffer is mid-edit and therefore usually does NOT parse — kama.y has
// no error productions, so there is no partial AST to interrogate, in this index or any other. Everything the
// cursor's CONTEXT depends on (what is left of the dot, which argument slot we are in, what has been typed so
// far) is recovered here, from raw text, and handed to the semantic layer as data. See kama.query.h.

const char* completionTriggerName(CompletionTrigger t)
{
    switch (t) {
        case CompletionTrigger::Bare:         return "bare";
        case CompletionTrigger::Dot:          return "dot";
        case CompletionTrigger::Scope:        return "scope";
        case CompletionTrigger::ArgLabel:     return "arg-label";
        case CompletionTrigger::ImportPath:   return "import-path";
        case CompletionTrigger::ImportSymbol: return "import-symbol";
    }
    return "bare";
}

const char* completionKindName(CompletionKind k)
{
    switch (k) {
        case CompletionKind::Field:      return "field";
        case CompletionKind::Method:     return "method";
        case CompletionKind::Ctor:       return "ctor";
        case CompletionKind::Variant:    return "variant";
        case CompletionKind::EnumMember: return "enum-member";
        case CompletionKind::Type:       return "type";
        case CompletionKind::Contract:   return "contract";
        case CompletionKind::Function:   return "function";
        case CompletionKind::Local:      return "local";
        case CompletionKind::Param:      return "param";
        case CompletionKind::Label:      return "label";
        case CompletionKind::Keyword:    return "keyword";
        case CompletionKind::Module:     return "module";
        case CompletionKind::Constant:   return "constant";
        case CompletionKind::Static:     return "static";
        case CompletionKind::ComptimeFn: return "comptime-fn";
    }
    return "symbol";
}

namespace {

const size_t kNpos = std::string::npos;

inline bool identStart(char c) { return isalpha((unsigned char)c) || c == '_'; }
inline bool identChar(char c)  { return isalnum((unsigned char)c) || c == '_'; }
inline bool spaceChar(char c)  { return isspace((unsigned char)c) != 0; }

// Blank every byte that is not CODE: string and char literal bodies (delimiters included) and comments become
// spaces, newlines are preserved, so every offset in `out` still names the same source position. `${…}`
// interpolation holes stay CODE — they hold ordinary expressions, and completing inside one is as useful as
// anywhere else. Walks only as far as the cursor; returns false if the cursor itself landed in a literal or a
// comment, where there is nothing to complete.
//
// Block comments do NOT nest (the lexer's IN_COMMENT state has no re-entry rule for `/*`), so a flat state
// machine is faithful, not an approximation.
bool sanitizePrefix(const std::string& text, size_t upto, std::string& out)
{
    enum class S { Code, Line, Block, RegStr, VerbStr, ChrLit };
    S st = S::Code;
    std::vector<int> holes;          // brace depth inside each open `${…}`; non-empty => we are in a hole
    out.assign(upto, ' ');
    for (size_t i = 0; i < upto; ) {
        char c = text[i];
        char d = (i + 1 < text.size()) ? text[i + 1] : '\0';
        if (c == '\n') { out[i] = '\n'; if (st == S::Line) st = S::Code; ++i; continue; }
        switch (st) {
            case S::Code:
                if (c == '/' && d == '/') { st = S::Line;  i += 2; continue; }
                if (c == '/' && d == '*') { st = S::Block; i += 2; continue; }
                if (c == '@' && d == '"') { st = S::VerbStr; i += 2; continue; }
                if (c == '"')             { st = S::RegStr;  ++i;   continue; }
                if (c == '\'')            { st = S::ChrLit;  ++i;   continue; }
                if (!holes.empty()) {
                    if (c == '{') ++holes.back();
                    else if (c == '}') {
                        if (holes.back() == 0) { holes.pop_back(); st = S::RegStr; ++i; continue; }
                        --holes.back();
                    }
                }
                out[i] = c; ++i; continue;
            case S::Line:  ++i; continue;
            case S::Block: if (c == '*' && d == '/') { st = S::Code; i += 2; continue; } ++i; continue;
            case S::RegStr:
                if (c == '\\')            { i += 2; continue; }
                if (c == '$' && d == '{') { holes.push_back(0); st = S::Code; i += 2; continue; }
                if (c == '"')             { st = S::Code; ++i; continue; }
                ++i; continue;
            case S::VerbStr:
                if (c == '"' && d == '"') { i += 2; continue; }   // `""` is an escaped quote, not the end
                if (c == '"')             { st = S::Code; ++i; continue; }
                ++i; continue;
            case S::ChrLit:
                if (c == '\\')  { i += 2; continue; }
                if (c == '\'')  { st = S::Code; ++i; continue; }
                ++i; continue;
        }
    }
    return st == S::Code;
}

size_t skipWsBack(const std::string& s, size_t i) { while (i > 0 && spaceChar(s[i - 1])) --i; return i; }

// Index OF the opener matching the closer at s[i-1]. kNpos if unbalanced.
size_t matchOpenBack(const std::string& s, size_t i)
{
    char close = s[i - 1];
    char open  = (close == ')') ? '(' : (close == ']') ? '[' : '{';
    int depth = 0;
    for (size_t j = i; j > 0; --j) {
        char c = s[j - 1];
        if (c == close) ++depth;
        else if (c == open && --depth == 0) return j - 1;
    }
    return kNpos;
}

// Scan a CANONICALIZED path backwards from `end`: whitespace squeezed out, every call/index group reduced to a
// bare `()` / `[]` suffix, `.` and `::` separators preserved (they mean different things to the resolver). So
// `  foo(a: 1) . bar ` arrives as `foo().bar`. Returns false when what precedes is not a path at all — a
// numeric literal (`1.5`), a turbofish (we deliberately do not balance `<>`), or nothing.
bool scanPathBack(const std::string& s, size_t end, std::string& path)
{
    std::vector<std::string> parts;   // segments and separators, collected right-to-left
    size_t pos = end;
    for (;;) {
        pos = skipWsBack(s, pos);
        std::string suffix;
        while (pos > 0 && (s[pos - 1] == ')' || s[pos - 1] == ']')) {
            char close = s[pos - 1];
            size_t open = matchOpenBack(s, pos);
            if (open == kNpos) return false;
            suffix = (close == ')' ? "()" : "[]") + suffix;
            pos = skipWsBack(s, open);
        }
        size_t e = pos;
        while (pos > 0 && identChar(s[pos - 1])) --pos;
        if (pos == e || !identStart(s[pos])) return false;
        parts.push_back(s.substr(pos, e - pos) + suffix);
        size_t p = skipWsBack(s, pos);
        if (p >= 2 && s[p - 1] == ':' && s[p - 2] == ':') { parts.push_back("::"); pos = p - 2; continue; }
        if (p >= 1 && s[p - 1] == '.')                    { parts.push_back(".");  pos = p - 1; continue; }
        break;
    }
    path.clear();
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) path += *it;
    return true;
}

// The innermost UNCLOSED opener before `from`, with its kind. kNpos if the cursor is at top level.
size_t innermostOpen(const std::string& s, size_t from, char& kind)
{
    int depth = 0;
    for (size_t i = from; i > 0; --i) {
        char c = s[i - 1];
        if (c == ')' || c == ']' || c == '}') { ++depth; continue; }
        if (c == '(' || c == '[' || c == '{') {
            if (depth == 0) { kind = c; return i - 1; }
            --depth;
        }
    }
    return kNpos;
}

// Walk an argument list forwards from its opener, counting TOP-LEVEL commas (the active slot) and collecting
// the `label:` spellings already supplied, so they can be filtered out of the suggestions.
void scanArgList(const std::string& s, size_t open, size_t cursor,
                 int& active, std::vector<std::string>& filled, bool& slotHasColon)
{
    int depth = 0;
    active = 0;
    slotHasColon = false;
    size_t slotStart = open + 1;
    for (size_t i = open + 1; i < cursor; ++i) {
        char c = s[i];
        if (c == '(' || c == '[' || c == '{') { ++depth; continue; }
        if (c == ')' || c == ']' || c == '}') { --depth; continue; }
        if (depth != 0) continue;
        if (c == ',') { ++active; slotStart = i + 1; slotHasColon = false; continue; }
        if (c != ':') continue;
        if (s[i + 1] == ':') { ++i; continue; }                  // `::` is a qualifier, not a label
        if (slotHasColon) continue;                              // a later `:` is a ternary arm, not the label
        slotHasColon = true;
        size_t e = i;      while (e > slotStart && spaceChar(s[e - 1])) --e;
        size_t b = e;      while (b > slotStart && identChar(s[b - 1])) --b;
        if (b < e && identStart(s[b])) filled.push_back(s.substr(b, e - b));
    }
}

size_t lineStartOf(const std::string& s, size_t pos)
{
    if (pos == 0) return 0;
    size_t nl = s.rfind('\n', pos - 1);
    return nl == kNpos ? 0 : nl + 1;
}

bool lineOpensImport(const std::string& s, size_t lineStart)
{
    size_t i = lineStart;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (s.compare(i, 6, "import") != 0) return false;
    return i + 6 >= s.size() || !identChar(s[i + 6]);
}

}  // namespace

CompletionContext completionContextAt(const std::string& text, int line, int col)
{
    CompletionContext ctx;
    ctx.line = line;
    ctx.column = col;

    // (1) cursor byte offset. Line is 1-based, column 0-based (the convention kamaPos and lspRange establish);
    // both are clamped, since an editor can ask about a position the buffer no longer has.
    size_t off = 0;
    for (int cur = 1; cur < line; ++cur) {
        size_t nl = text.find('\n', off);
        if (nl == kNpos) { off = text.size(); break; }
        off = nl + 1;
    }
    size_t eol = text.find('\n', off);
    if (eol == kNpos) eol = text.size();
    size_t cursor = off + (size_t)(col > 0 ? col : 0);
    if (cursor > eol) cursor = eol;

    // (2) blank out literals and comments — nothing to complete inside one.
    std::string code;
    if (!sanitizePrefix(text, cursor, code)) return ctx;

    // (3) the identifier characters already typed. A run starting with a digit is a numeric literal, not a
    // partially-typed name, so there is nothing to complete.
    size_t pstart = cursor;
    while (pstart > 0 && identChar(code[pstart - 1])) --pstart;
    if (pstart < cursor && !identStart(code[pstart])) return ctx;
    ctx.prefix = code.substr(pstart, cursor - pstart);

    // (4) enclosing bracket. A call gives the callee and the active slot for signature help, regardless of
    // which trigger we end up reporting; a brace may be an import's symbol list.
    char openKind = '\0';
    size_t open = innermostOpen(code, pstart, openKind);
    bool slotHasColon = false;
    // A `(` with no path in front of it is a GROUPING paren, not a call — do not report an argument slot for
    // it, or `(a == b)` would look like a one-argument call to signature help.
    if (open != kNpos && openKind == '(' && scanPathBack(code, open, ctx.callee))
        scanArgList(code, open, cursor, ctx.activeParam, ctx.filled, slotHasColon);

    // (5) imports first: `import { std::coll` would otherwise read as a Scope trigger on a type named `std`.
    //
    // ⚠️ The receiver is scanned back from THE CURSOR'S OWN TOKEN, not from the `{`. It used to come from
    // the brace because the scope sat outside it (`import a::b::{X}`), so one import named one module.
    // The scope is inside now, so every entry carries its own path and the brace says nothing about which
    // module the cursor is in. Scanning from the brace made `receiver` empty for every position in the
    // block, and both M4.7 assertions went dark at once.
    //
    // One consequence, and it is an improvement rather than a workaround: after `std::` the user may want
    // a deeper MODULE (`collections`) or a SYMBOL of `std`, and nothing in the text says which. The
    // completer offers both — see handleCompletion.
    if (open != kNpos && openKind == '{' && lineOpensImport(code, lineStartOf(code, open))) {
        ctx.trigger = CompletionTrigger::ImportSymbol;
        size_t q = skipWsBack(code, pstart);
        if (q >= 2 && code[q - 1] == ':' && code[q - 2] == ':') scanPathBack(code, q - 2, ctx.receiver);
        ctx.filled.clear();
        for (size_t i = open + 1, b = i; i <= cursor; ++i) {         // the symbols already listed
            if (i < cursor && identChar(code[i])) continue;
            if (b < i && identStart(code[b]) && !(i == cursor && b == pstart)) ctx.filled.push_back(code.substr(b, i - b));
            b = i + 1;
        }
        return ctx;
    }
    if (lineOpensImport(code, lineStartOf(code, cursor))) {
        ctx.trigger = CompletionTrigger::ImportPath;
        size_t q = skipWsBack(code, pstart);
        if (q >= 2 && code[q - 1] == ':' && code[q - 2] == ':') scanPathBack(code, q - 2, ctx.receiver);
        return ctx;
    }

    // (6) member access. Whitespace between the operator and the cursor is legal kama and is tolerated here.
    size_t k = skipWsBack(code, pstart);
    if (k >= 2 && code[k - 1] == ':' && code[k - 2] == ':') {
        if (scanPathBack(code, k - 2, ctx.receiver)) { ctx.trigger = CompletionTrigger::Scope; return ctx; }
    } else if (k >= 1 && code[k - 1] == '.') {
        if (scanPathBack(code, k - 1, ctx.receiver)) { ctx.trigger = CompletionTrigger::Dot; return ctx; }
    }

    // (7) an argument slot with no label yet. Every argument in kama is named, so this is the only thing that
    // can go here — ranking it above the bare-name fallback is what makes `f(` useful.
    if (open != kNpos && openKind == '(' && !slotHasColon && !ctx.callee.empty())
        ctx.trigger = CompletionTrigger::ArgLabel;

    return ctx;
}

// Every identifier token in the buffer, keywords filtered out — the reference index's coverage oracle. See
// the header for why this exists at all. Reuses sanitizePrefix over the WHOLE text (its return value only
// reports the state at the end, which is not a question here), so a name in a comment or a string body can
// never be mistaken for code, and the rule matches the one completion already scans by.
std::vector<SourceIdent> sourceIdentifiers(const std::string& text)
{
    std::vector<SourceIdent> out;
    std::string code;
    sanitizePrefix(text, text.size(), code);

    int line = 1, col = 0;
    for (size_t i = 0; i < code.size(); ) {
        if (code[i] == '\n') { ++line; col = 0; ++i; continue; }
        if (!identStart(code[i])) { ++col; ++i; continue; }
        size_t b = i;
        while (i < code.size() && identChar(code[i])) ++i;
        std::string name = code.substr(b, i - b);
        // Ask the lexer's own table rather than carrying a keyword list here (kamaIsKeyword, kama.l).
        if (!kamaIsKeyword(name.c_str())) out.push_back(SourceIdent{ line, col, name });
        col += (int)(i - b);
    }
    return out;
}

// What the index knows at a position, as one stable token. Deliberately distinguishes the two ways a
// position can answer nothing, because only one of them is a bug:
//   `-`           nothing is indexed here at all — the spelling never reached the index (a GAP)
//   `unresolved`  indexed, but the key names no def-site (a builtin like `int32`, a type parameter)
// A pure read of _positions/_defSites: no resolution, and never cType (a query path must not diagnose).
std::string CEmitter::coverageAt(const std::string& uri, int line, int col) const
{
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return "-";
    const PosEntry* e = posAt(unit, line, col);
    if (!e) return "-";
    auto it = _defSites.find(e->declKey);
    if (it == _defSites.end()) return "unresolved";
    return std::string(e->isDeclName ? "decl:" : "ref:") + symKindName(it->second.kind);
}

// ---- span extraction ------------------------------------------------------------------------------------

static SrcRange rangeOfNode(const ASTNode* n)
{
    if (!n) return SrcRange{};
    return SrcRange{ n->line, n->column, n->endLine, n->endColumn };
}
static SrcRange rangeOfId(const SharedIdentifier& id)
{
    return id ? rangeOfNode(id.get()) : SrcRange{};
}

// ---- def-site table (T4a) -------------------------------------------------------------------------------

const CompilationUnit* CEmitter::unitOfDecl(const ASTNode* topLevelDecl) const
{
    auto it = _declUnit.find(topLevelDecl);
    return it == _declUnit.end() ? nullptr : it->second;   // not a user top-level decl => prelude/std
}

std::string CEmitter::builtinFileOfDecl(const ASTNode* topLevelDecl) const
{
    auto it = _declBuiltinFile.find(topLevelDecl);
    return it == _declBuiltinFile.end() ? std::string() : it->second;
}

// A parameter's passing mode: "ref", "out", or "" for one taken by value. Its qualifiers are apart (paramWords).
static std::string paramMode(bool byRef, bool isOut)
{
    if (isOut) return "out";
    return byRef ? "ref" : "";
}
static std::string paramMode(const FunctionParameterNode* p)
{
    const std::string* m = (p && p->modifier && p->modifier->value) ? p->modifier->value.get() : nullptr;
    return paramMode(m && (*m == "ref" || *m == "out"), m && *m == "out");
}
static std::string paramMode(const ParamSig& p) { return paramMode(p.byRef, p.isOut); }
// The words before a parameter's type, in the grammar's order (`const_opt hardware_opt parameter_modifier_opt`).
static std::string paramWords(bool isConst, bool isHardware, const std::string& mode)
{
    std::string s = isConst ? "const" : "";
    if (isHardware) s += s.empty() ? "hardware" : " hardware";
    if (!mode.empty()) s += (s.empty() ? "" : " ") + mode;
    return s;
}
std::string paramWords(const SignatureParam& p) { return paramWords(p.isConst, p.isHardware, p.mode); }
std::string paramWords(const FunctionParameterNode* p)
{
    return paramWords(p && p->isConst, p && p->isHardware, paramMode(p));
}
static std::string paramWords(const ParamSig& p) { return paramWords(p.isConst, p.isHardware, paramMode(p)); }
// `a: ref Point` — a parameter in a call's label, where the argument is written `a: ref p`.
static std::string labelled(const std::string& name, const std::string& words, const std::string& type)
{
    return name + ": " + (words.empty() ? type : words + " " + type);
}

// A callable declaration's signature as written (DefSite::signature): `fn void hit(ref Shot written, const ref Shot read,
// Shot copied)`, `const fn int32 unit(int32 who)`, `ctor make(int32 x)`. A tool that reads a function's access off its
// signature — a scheduler ordering what writes before what reads — asks the compiler for it rather than parsing kama.
// A type as the declaration it resolved to, in its declaring file's scope (`_nsCtx`), for a tool that must know which
// `Duration` a parameter means without repeating kama's module resolution (KR-360): `std::time::Duration`,
// `std::collections::DynamicArray<eng::frame::Time>`. Spelled as `kamaTypeText` spells it otherwise; a primitive, a
// type parameter and a name that resolves to no type keep their spelling, and a size (`#(N)`) is kept as written.
std::string CEmitter::typePathText(const SharedIdentifier& t, const std::map<std::string, std::string>* subst)
{
    if (!t || !t->value) return "";
    if (isConstTypeArg(t)) return "const " + typePathText(t->genericArg, subst);   // KR-532: `UnsafePtr<const X>`
    const bool bare = (!t->qualifier || t->qualifier->empty()) && !t->genericArg
                   && (!t->genericArgs || t->genericArgs->empty());
    if (subst && bare) { auto s = subst->find(*t->value); if (s != subst->end()) return s->second; }
    std::string out = *t->value;
    if (!t->builtInVal) {
        const std::string key = resolveUserName(*t->value, t->qualifier);   // no `site`: records nothing
        if (_classes.count(key) || _genericTypes.count(key) || _interfaces.count(key) || _genericContracts.count(key)
            || _enumDeclNodes.count(key))
            out = demangleForDisplay(key);
    }
    if (t->genericArgs && !t->genericArgs->empty()) {
        std::string types, values;
        for (auto& a : *t->genericArgs) {
            if (a && a->constArgValue) values += (values.empty() ? "" : ", ") + unparseExpr(a->constArgValue);
            else                       types  += (types.empty()  ? "" : ", ") + typePathText(a, subst);
        }
        out += (types.empty() ? "" : "<" + types + ">") + (values.empty() ? "" : "#(" + values + ")");
    } else if (t->genericArg) {
        out += "<" + typePathText(t->genericArg, subst) + ">";
    }
    return out;
}

void CEmitter::fillDeclSignature(ASTNode* node, DefSite& d)
{
    // Paths resolve where the declaration was written; a compiler-owned one (no user unit) keeps the scope it has.
    NsCtx savedNs = _nsCtx;
    if (d.unit) { auto uc = _unitCtx.find(d.unit); if (uc != _unitCtx.end()) _nsCtx = uc->second; }
    struct Restore { NsCtx& ns; NsCtx saved; ~Restore() { ns = saved; } } restore{ _nsCtx, savedNs };
    // KR-482 — a generic's parameters, written into the head (`<T: Shape, H = DefaultHasher>`, ` comptime(int32 N)`) and
    // kept apart, resolved, for `typeParams`/`comptimeParams`. The AST holds both kinds in one list; `constTypes` marks
    // a comptime one.
    std::string angle, comptime;
    auto generics = [&](const SharedStringList& names, const SharedBoundsList& bounds, const SharedIdentifierList& constTypes,
                        const SharedIdentifierList& defaults, const SharedIdentifierList& pins) {
        if (!names) return;
        auto at = [](const SharedIdentifierList& l, size_t i) { return l && i < l->size() ? (*l)[i] : SharedIdentifier(); };
        for (size_t i = 0; i < names->size(); ++i) {
            if (!(*names)[i]) continue;
            const std::string& n = *(*names)[i];
            if (SharedIdentifier ct = at(constTypes, i)) {
                d.comptimeParams.push_back(ComptimeParamInfo{ n, kamaTypeText(ct) });
                comptime += (comptime.empty() ? "" : ", ") + kamaTypeText(ct) + " " + n;
                continue;
            }
            TypeParamInfo tp{ n, {}, "", at(pins, i) != nullptr };
            std::string text = n + (tp.pinned ? " is " + kamaTypeText(at(pins, i)) : std::string());
            std::string b;
            if (bounds && i < bounds->size() && (*bounds)[i])
                for (auto& bn : *(*bounds)[i]) if (bn) { tp.bounds.push_back(typePathText(bn)); b += (b.empty() ? "" : " + ") + kamaTypeText(bn); }
            if (!b.empty()) text += ": " + b;
            if (SharedIdentifier df = at(defaults, i)) { tp.defaultType = typePathText(df); text += " = " + kamaTypeText(df); }
            d.typeParams.push_back(tp);
            angle += (angle.empty() ? "" : ", ") + text;
        }
        if (!angle.empty()) angle = "<" + angle + ">";
        if (!comptime.empty()) comptime = " comptime(" + comptime + ")";
    };
    auto whenText = [&](const SharedIdentifierList& ps, const SharedIdentifierList& bs) -> std::string {
        if (!ps || ps->empty()) return "";
        std::string s;
        for (size_t i = 0; i < ps->size(); ++i)
            s += (i ? ", " : "") + kamaTypeText((*ps)[i]) + ": " + (bs && i < bs->size() ? kamaTypeText((*bs)[i]) : "");
        return " when [" + s + "]";
    };
    // An `implements` clause as written: `Copyable<This>(bare: give) when [T: Copyable<T>]`.
    auto implementsText = [&](const SharedClassBaseDeclaration& bt) -> std::string {
        if (!bt || !bt->interfaces || bt->interfaces->empty()) return "";
        std::string s;
        for (auto& itf : *bt->interfaces) {
            if (!itf) continue;
            s += (s.empty() ? "" : ", ") + kamaTypeText(itf)
               + (itf->bareDefault ? std::string("(bare: ") + (itf->bareDefault == COPY ? "copy" : "give") + ")" : "")
               + whenText(itf->whenParams, itf->whenBounds);
        }
        return " implements " + s;
    };
    if (auto* cd = dynamic_cast<ClassDeclarationNode*>(node)) {   // a value, resource, view or contract
        if (!cd->name || !cd->name->value) return;
        generics(cd->typeParams, cd->typeBounds, cd->constTypes, cd->typeDefaults, cd->typePins);
        std::string forKinds;
        if (cd->forKinds) for (auto& k : *cd->forKinds) if (k) forKinds += (forKinds.empty() ? " for " : ", ") + *k;
        d.signature = std::string("type ") + (modHas(cd->modifiers, "extern") ? "extern " : "")
                    + (cd->typeKind ? *cd->typeKind : std::string("value")) + " " + *cd->name->value + angle + comptime
                    + (cd->kindClause && cd->kindClause->value
                           ? " " + *cd->kindClause->value + whenText(cd->kindClause->whenParams, cd->kindClause->whenBounds)
                           : std::string())
                    + forKinds + implementsText(cd->baseTypes);
        return;
    }
    if (auto* en = dynamic_cast<EnumDeclarationNode*>(node)) {
        if (!en->identifier || !en->identifier->value) return;
        generics(en->typeParams, en->typeBounds, en->constTypes, en->typeDefaults, en->typePins);
        d.signature = "type enum " + *en->identifier->value + angle + comptime
                    + (en->underlyingType ? " : " + kamaTypeText(en->underlyingType) : std::string())
                    + implementsText(en->baseTypes);
        return;
    }
    if (auto* ad = dynamic_cast<AdapterNode*>(node)) {
        std::string targets;
        if (ad->targets) for (auto& t : *ad->targets) if (t) targets += (targets.empty() ? "" : ", ") + kamaTypeText(t);
        d.signature = "type adapter <" + targets + ">" + implementsText(ad->baseTypes);
        return;
    }
    SharedParameterList params;
    std::string head, name, tail;
    if (auto* fn = dynamic_cast<FunctionDeclarationNode*>(node)) {
        if (!fn->name || !fn->name->value) return;
        d.returns = (fn->isConstRef ? "const ref " : fn->isRef ? "ref " : "")
                  + (fn->returnType ? kamaTypeText(fn->returnType) : std::string("void"));
        d.returnsPath = fn->returnType ? typePathText(fn->returnType) : std::string("void");
        head = std::string(fn->isUnsafe ? "unsafe " : "") + (fn->isComptime ? "comptime " : "") + "fn " + d.returns + " ";
        generics(fn->typeParams, fn->typeBounds, fn->constTypes, SharedIdentifierList(), fn->typePins);
        name = *fn->name->value + angle;
        tail = comptime;
        params = fn->parameters;
    } else if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(node)) {
        if (!md->name || !md->name->value) return;
        name = *md->name->value;
        params = md->params;
        const std::string mods = std::string(modHas(md->modifiers, "static") ? "static " : "")
                               + (modHas(md->modifiers, "unsafe") ? "unsafe " : "");
        if (md->isCtor) {
            d.returns = md->returnType ? kamaTypeText(md->returnType) : d.container;
            d.returnsPath = md->returnType ? typePathText(md->returnType) : std::string();
            // The type's election, as the source marks it: a tool learns which ctor `T.default()` runs (KR-360).
            head = mods + (modHas(md->modifiers, "default") ? "default " : "") + "ctor ";
        } else {
            d.returns = (md->isConstRef ? "const ref " : md->isRef ? "ref " : "")
                      + (md->returnType ? kamaTypeText(md->returnType) : std::string("void"));
            d.returnsPath = md->returnType ? typePathText(md->returnType) : std::string("void");
            head = mods + (md->isConsuming ? "give " : "") + (md->isShared ? "shared " : "") + (md->isConst ? "const " : "")
                 + "fn " + d.returns + " ";
        }
        tail = whenText(md->whenParams, md->whenBounds);   // a gated member: `fn T get() when [T: Copyable<T>]`
    } else if (auto* cd = dynamic_cast<ClassConstructorDeclarationNode*>(node)) {
        if (!cd->declarator || !cd->declarator->constructorName || !cd->declarator->constructorName->value) return;
        name = *cd->declarator->constructorName->value;
        params = cd->declarator->params;
        d.returns = d.container;
        head = std::string(modHas(cd->modifiers, "default") ? "default " : "") + "ctor ";
    } else return;
    std::string list;
    if (params) for (auto& p : *params) {
        if (!p || !p->identifier || !p->identifier->value) continue;
        const std::string words = paramWords(p.get()), type = p->type ? kamaTypeText(p->type) : std::string();
        d.params.push_back(SignatureParam{ *p->identifier->value, type, paramMode(p.get()),
                                           p->type ? typePathText(p->type) : std::string(), p->isConst, p->isHardware });
        list += (list.empty() ? "" : ", ") + (words.empty() ? "" : words + " ") + type + " " + *p->identifier->value;
    }
    d.signature = head + name + "(" + list + ")" + tail;
}

// KR-520 — a field's type, as a parameter's: `type` as written, `path` resolved where the field was declared, and the
// signature `Ref head`, so `--type` and the hover read `field head: Ref head`. Until 0.9.1136 a field answered its
// place and name alone, and a tool asking what a type's fields hold re-parsed the source.
// KR-521 — a parameter and a local answer the same way, with the words written before the type: `ref Looker into`,
// `const int32 seed`, `const ref Ref r`.
void CEmitter::fillFieldSignature(DefSite& d, const SharedIdentifier& type, const std::string& name,
                                  const std::string& words)
{
    if (!type) return;
    NsCtx savedNs = _nsCtx;
    if (d.unit) { auto uc = _unitCtx.find(d.unit); if (uc != _unitCtx.end()) _nsCtx = uc->second; }
    struct Restore { NsCtx& ns; NsCtx saved; ~Restore() { ns = saved; } } restore{ _nsCtx, savedNs };
    d.type      = kamaTypeText(type);
    d.path      = typePathText(type);
    d.signature = (words.empty() ? "" : words + " ") + d.type + " " + name;
}

// KR-598 — a constant answers its type as a field does, and its value as its build bakes it: the interpreter's value
// when the build ran it, else its initializer evaluated now, quietly, where it was declared (a type's as the type).
// `--type` then reads `constant COUNT: comptime int32 COUNT = 2`; an aggregate's signature stops at its name, and its
// contents are in `value`. Until 0.9.1230 a constant answered its place and name alone.
void CEmitter::fillConstant(DefSite& d, const SharedIdentifier& type, const std::string& name, SharedExpression init,
                            const std::string& owner, const std::string& words)
{
    fillFieldSignature(d, type, name, words);
    if (words != "comptime" || !type) return;   // a `static` changes and an `extern const` is its header's: no value
    CTValue v;
    const std::string key = owner.empty() ? d.key : owner + "::" + name;   // as the value tables key it, not the def site
    if (!resolvedConstValue(key, d.node, type, init, owner, d.unit, v)) return;
    d.hasValue = true;
    d.value    = ctValueJson(v);
    const std::string spelled = ctValueSpelled(v);
    if (!spelled.empty()) d.signature += " = " + spelled;
}

bool CEmitter::resolvedConstValue(const std::string& key, ASTNode* decl, SharedIdentifier type, SharedExpression init,
                                  const std::string& owner, const CompilationUnit* unit, CTValue& out)
{
    if (_ctErroredConsts.count(key)) return false;   // the build reported it
    auto baked = _comptimeConstVals.find(key);
    if (baked != _comptimeConstVals.end()) { out = baked->second; return true; }
    if (!init) return false;
    bool ok = false;
    indexOnly([&] {   // nothing it registers stays, and nothing it says is reported
        NsCtx savedNs = _nsCtx;
        const long savedSteps = _ctSteps; const int savedDepth = _ctDepth;
        const bool savedFailed = _ctFailed, savedQuiet = _ctQuiet;
        const std::string savedOwner = _ctCurrentOwner;
        auto scopeOf = [&](const auto& info) {
            _nsCtx = NsCtx{}; _nsCtx.scope = info.scope; _nsCtx.usings = info.usings;
            _nsCtx.symbolAliases = info.symbolAliases; restoreFileRung(_nsCtx, info.declFile);
        };
        auto cls = _classes.find(owner);
        auto gen = _genericTypes.find(owner);
        if (owner.empty()) { auto uc = _unitCtx.find(unit); if (uc != _unitCtx.end()) _nsCtx = uc->second; }
        else if (cls != _classes.end()) scopeOf(cls->second);
        else if (gen != _genericTypes.end()) scopeOf(gen->second);
        else if (EnumInfo* ei = enumInfo(owner)) scopeOf(*ei);
        _ctSteps = 0; _ctDepth = 0; _ctFailed = false; _ctQuiet = true; _ctCurrentOwner = owner;
        CTValue v;
        ok = ctEvalConstInit(init, type, key, "a `comptime` initializer", decl ? decl->line : 0, v);
        if (ok) out = v;
        _nsCtx = savedNs; _ctSteps = savedSteps; _ctDepth = savedDepth;
        _ctFailed = savedFailed; _ctQuiet = savedQuiet; _ctCurrentOwner = savedOwner;
    });
    return ok;
}

namespace {
// The shortest spelling that reads back as `d` — as a float32 when the constant is one, so `0.1f32` reads 0.1 and
// not the double it widens to. A whole number keeps its `.0`, as written in source, when `wholeDot` asks for it.
std::string shortestFloat(double d, bool f32, bool wholeDot)
{
    if (d != d) return "nan";
    if (d > 1.7976931348623157e308) return "inf";
    if (d < -1.7976931348623157e308) return "-inf";
    char buf[40];
    if (wholeDot && d == (double)(long long)d && d > -1e16 && d < 1e16) { std::snprintf(buf, sizeof buf, "%.1f", d); return buf; }
    for (int p = 1; p <= 17; ++p) {
        std::snprintf(buf, sizeof buf, "%.*g", p, d);
        if (f32 ? std::strtof(buf, nullptr) == (float)d : std::strtod(buf, nullptr) == d) break;
    }
    return buf;
}

} // namespace

// A text constant as a kama literal that reads back as its bytes (KR-599): a quote, a backslash, a `${` and a control
// character escaped, and every other byte — UTF-8 included — as it is.
std::string kamaTextLiteral(const std::string& s)
{
    std::string r = "\"";
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"' || c == '\\') { r += '\\'; r += (char)c; }
        else if (c == '$' && i + 1 < s.size() && s[i + 1] == '{') r += "\\$";
        else if (c == '\n') r += "\\n";
        else if (c == '\r') r += "\\r";
        else if (c == '\t') r += "\\t";
        else if (c < 0x20 || c == 0x7F) { char b[12]; std::snprintf(b, sizeof b, "\\u{%X}", c); r += b; }
        else r += (char)c;
    }
    return r + "\"";
}
// ...and a `char`.
std::string hexToUTF8(unsigned cp);   // kama.l
std::string kamaCharLiteral(uint32_t c)
{
    if (c == '\'') return "'\\''";
    if (c == '"') return "'\"'";
    std::string s = kamaTextLiteral(hexToUTF8(c));
    s.front() = s.back() = '\'';
    return s;
}

// An integer within ±2^53 is a JSON number; past that a string, which every JSON reader takes exactly (a double cannot).
// A float is a number, and NaN and the infinities, which JSON cannot spell, the strings "nan", "inf" and "-inf".
Json CEmitter::ctValueJson(const CTValue& v)
{
    if (v.isPtr) return Json();
    if (v.isText) return Json(v.text);   // KR-599: the text, as a JSON string
    if (v.isFnRef) return Json(demangleForDisplay(v.fnC));
    if (v.isArray) { Json a = Json::array(); for (auto& e : v.elems) a.push(ctValueJson(e)); return a; }
    if (v.isStruct || v.isVariant) {
        Json o = Json::object();
        if (v.isVariant) o.set("case", v.variant);
        for (size_t k = 0; k < v.elems.size() && k < v.fieldNames.size(); ++k) o.set(v.fieldNames[k], ctValueJson(v.elems[k]));
        return o;
    }
    if (v.kind == CTValue::Bool) return Json(v.i != 0);
    if (v.kind == CTValue::Float) {
        const double d = v.isF32 ? (double)(float)v.f : v.f;
        if (d != d || d > 1.7976931348623157e308 || d < -1.7976931348623157e308) return Json(shortestFloat(d, v.isF32, false));
        return Json(std::strtod(shortestFloat(d, v.isF32, false).c_str(), nullptr));   // the number its spelling reads
    }
    if (!v.enumClass.empty()) { const std::string s = ctValueSpelled(v); return Json(s.substr(s.rfind("::") + 2)); }
    const bool big = v.isSigned ? (v.i > (1LL << 53) || v.i < -(1LL << 53)) : (uint64_t)v.i > (1ULL << 53);
    if (big) return Json(v.isSigned ? std::to_string(v.i) : std::to_string((uint64_t)v.i));
    return Json(v.isSigned ? (double)v.i : (double)(uint64_t)v.i);
}

std::string CEmitter::ctValueSpelled(const CTValue& v)
{
    if (v.isPtr) return "null";
    if (v.isText) return kamaTextLiteral(v.text);
    if (v.isFnRef) return demangleForDisplay(v.fnC);
    if (v.isArray || v.isStruct) return "";
    if (v.isVariant) return v.elems.empty() ? demangleForDisplay(v.structClass) + "::" + v.variant : "";
    if (v.kind == CTValue::Bool) return v.i ? "true" : "false";
    if (v.kind == CTValue::Float) return shortestFloat(v.isF32 ? (double)(float)v.f : v.f, v.isF32, true);
    if (!v.enumClass.empty())
        if (EnumInfo* ei = enumInfo(v.enumClass))
            for (size_t k = 0; k < ei->members.size(); ++k) {
                int64_t mv;
                if (enumMemberValue(*ei, k, mv) && mv == v.i) return demangleForDisplay(v.enumClass) + "::" + ei->members[k].name;
            }
    return v.isSigned ? std::to_string(v.i) : std::to_string((uint64_t)v.i);
}

void CEmitter::addDefSite(const std::string& key, SymKind kind, const CompilationUnit* unit,
                          ASTNode* declNode, const SharedIdentifier& nameId,
                          const std::string& display, const std::string& container,
                          const std::string& builtinFile)
{
    if (key.empty()) return;
    DefSite d;
    d.key            = key;
    d.kind           = kind;
    d.range          = rangeOfNode(declNode);
    d.selectionRange = nameId ? rangeOfId(nameId) : d.range;   // the NAME id is the tighter click target
    d.unit           = unit;
    // The declaring file, which every def-site has and only a USER one has a `unit` for. A user unit
    // carries its own name; a compiler-owned declaration gets the path the driver resolved for the source
    // it was embedded from, which is what lets go-to-definition open `Optional` (see DefSite::file).
    //
    // `builtinFile` is for a MEMBER, whose node is not a top-level declaration and so is in no map — the
    // caller has already worked out its type's file and hands it down.
    if (unit && unit->name)          d.file = *unit->name;
    else if (!builtinFile.empty())   d.file = builtinFile;
    else if (declNode) {
        auto bf = _declBuiltinFile.find(declNode);
        if (bf != _declBuiltinFile.end()) d.file = bf->second;
    }
    d.node           = declNode;
    d.display        = display;
    d.container      = container;
    d.exported       = _exported.count(key) > 0;   // a top-level name: its module's `export` list; a member is set by its owner
    switch (kind) {   // a declaration with a head to show: a callable, and since KR-482 a type
        case SymKind::Function: case SymKind::Method: case SymKind::Ctor: case SymKind::ComptimeFn:
        case SymKind::Value: case SymKind::Resource: case SymKind::View: case SymKind::Contract: case SymKind::Enum:
        case SymKind::Adapter:
            fillDeclSignature(declNode, d);
            break;
        default: break;
    }
    _defSites[key] = d;   // one entry per resolved mangled name (map keys are already unique)
}

// Attribute decls to their owning USER unit. Only user units go in the map, so prelude/std decls fall
// through to nullptr (unitOfDecl) and are excluded from documentSymbols while still resolvable.
//
// Split out of buildDefSites (M6 B3) because generic-instance emission needs unitOfDecl WHILE IT RUNS, to
// attribute a template's body to the template's own unit — and that happens in the header pass, long
// before buildDefSites. collectProgram calls this after pruneInactiveDecls, which is the one real ordering
// constraint: pruning rewrites the decl list in place, so a dropped decl must never get an entry here.
// Idempotent, so buildDefSites still calls it and stays self-sufficient.
void CEmitter::buildDeclUnits(const std::vector<SharedCompilationUnit>& units)
{
    _declUnit.clear();
    for (auto& u : units) {
        if (!u || !u->codeDeclarationList) continue;
        for (auto& decl : *u->codeDeclarationList)
            if (decl) _declUnit[decl.get()] = u.get();
    }
    // ...and the compiler-owned ones, into a SEPARATE map. They deliberately do not join `_declUnit`:
    // that map is what makes `DefSite::unit` non-null, and a non-null unit means "user code" everywhere
    // downstream — the outline filter, the rename-ownership guard, the find-references refusal. Putting
    // the prelude in it would make `Optional` look renameable, which is the one thing it must never be.
    // What they get instead is a FILE, so go-to-definition can open the declaration without any of that
    // following. See DefSite::file.
    _declBuiltinFile.clear();
    auto recordBuiltin = [&](const SharedCompilationUnit& u) {
        if (!u || !u->codeDeclarationList) return;
        auto f = _builtinUnitFile.find(u.get());
        if (f == _builtinUnitFile.end()) return;              // no file on disk (a --no-std install)
        for (auto& decl : *u->codeDeclarationList)
            if (decl) _declBuiltinFile[decl.get()] = f->second;
    };
    recordBuiltin(_preludeUnit);
    for (auto& m : _preludeModuleUnits) recordBuiltin(m);
}

// Def-sites for the C++-registered built-ins, from the documentation file the driver scanned. These have
// no `unit` and no `node` — there is no AST anywhere for `int32` — so they are written straight into the
// table rather than going through addDefSite, which is shaped around a declaration that exists.
//
// Keys are namespaced `builtin:`, which cannot collide with a resolved mangled name, and are attached to
// a reference only when ordinary resolution found nothing (see the resolve-fill in buildPositions). So a
// user declaration always wins, and a name in this file that the compiler does not actually register is
// simply never reached — tools/check-builtin-doc.sh is what catches that, not this code.
void CEmitter::addBuiltinDefSites()
{
    if (!_builtinDocIndex || _builtinDocFile.empty()) return;   // no doc file: keep answering "no definition"
    for (const auto& kv : *_builtinDocIndex) {
        const size_t dot = kv.first.find('.');
        DefSite d;
        d.key            = "builtin:" + kv.first;
        d.kind           = dot == std::string::npos ? SymKind::Value : SymKind::Method;
        d.range          = kv.second;
        d.selectionRange = kv.second;
        d.unit           = nullptr;      // never user code: not in an outline, never renameable
        d.node           = nullptr;
        d.file           = _builtinDocFile;
        d.display        = kv.first;
        if (dot != std::string::npos) d.container = kv.first.substr(0, dot);
        _defSites[d.key] = d;
    }
}

void CEmitter::buildDefSites()
{
    _defSites.clear();
    buildDeclUnits(_units);
    addBuiltinDefSites();

    auto bareOf = [](const SharedIdentifier& id, const std::string& key) -> std::string {
        if (id && id->value) return *id->value;                 // the source spelling, when we have the name id
        const std::string t = instanceTemplate(key);           // else demangle the trailing segment
        auto p = t.rfind("__");
        return p == std::string::npos ? t : t.substr(p + 2);
    };

    // A type's members. Methods + ctors share the type's owning unit (their nodes aren't top-level decls).
    // Used for concrete types AND for generic templates — one body, because a template's members are
    // declared exactly like anyone else's, and a generic member with no def-site would leave B3's node-keyed
    // references pointing at nothing.
    // A member is exported when its type is and it is public (KR-360), the rule `checkDeclaredTypes` holds a
    // signature to.
    auto setExported = [&](const std::string& k, bool ownerExported, Visibility v) {
        auto ds = _defSites.find(k);
        if (ds != _defSites.end()) ds->second.exported = ownerExported && v == Visibility::Public;
    };
    auto addMembers = [&](ClassInfo& ci, const std::string& key, const CompilationUnit* unit,
                          const std::string& bare, const std::string& bfile) {
        const bool ownerExported = _exported.count(key) > 0;
        for (auto& mkv : ci.methods) {
            MethodInfo& mi = mkv.second;
            // An adapter's member is its block's declaration (the adapter loop below), not the type's own (KR-370).
            if (mi.fromAdapter || mkv.first.find("::") != std::string::npos) continue;
            ASTNode* mnode = mi.node ? (ASTNode*)mi.node : (ASTNode*)mi.opDecl;
            if (!mnode) continue;   // intrinsic / synthesized (serde, bag ctor) — no source site
            SharedIdentifier mname = mi.node ? mi.node->name : SharedIdentifier();
            // An operator is keyed by its C name (`kama_op_add`), which no source writes: it is `operator+`.
            const std::string op = mi.isOperator ? operatorSpelling(mkv.first) : std::string();
            addDefSite(mi.cName, mi.isCtor ? SymKind::Ctor : SymKind::Method, unit, mnode, mname,
                       bare + "." + (op.empty() ? mkv.first : op), bare, bfile);
            setExported(mi.cName, ownerExported, mi.visibility);
        }
        // Fields (M3.4). Only the DECLARING type gets an entry: a generic INSTANCE shares the template's
        // field nodes, and instances are skipped by the caller, so a field can never be keyed twice.
        // KR-520: each carries its type, and where a serialization derive reads it, its wire addressing, taken from
        // the derive's own table. A type that extends another is its root's derives' (checkDerivedLeafFields).
        const ClassInfo* root = &ci;
        while (root->base) root = root->base;
        const std::vector<DerivedField> wire = root->genSerialize || root->genDeserialize ? derivedChainFields(ci)
                                                                                          : std::vector<DerivedField>();
        for (auto& fi : ci.fields) {
            if (!fi.nameId) continue;   // synthesized (variant payload of an instantiated template, etc.)
            const std::string fk = fieldKey(key, fi.name);
            addDefSite(fk, SymKind::Field, unit, fi.nameId.get(), fi.nameId, fi.name, bare, bfile);
            setExported(fk, ownerExported, fi.visibility);
            auto ds = _defSites.find(fk);
            if (ds == _defSites.end()) continue;
            fillFieldSignature(ds->second, fi.type, fi.name);
            for (const DerivedField& df : wire) {
                if (df.f != &fi) continue;
                FieldWire& w = ds->second.wire;
                w.present = true;
                w.skip    = fi.serSkip;
                if (w.skip) break;   // on no backend: it has no name or id to address
                w.name       = fi.serName.empty() ? fi.name : fi.serName;
                w.id         = df.id;
                w.isDefault  = fi.serDefault;
                w.deprecated = fi.serDeprecated;
                break;
            }
        }
        for (auto& ckv : ci.ctors) {
            CtorInfo& ctor = ckv.second;
            if (!ctor.node) continue;
            // key the ctor under a synthetic "<type>::ctor <name>" — it is not a resolveFunc target, but it
            // gives the outline a construction entry with a real span.
            addDefSite(key + "::ctor:" + ckv.first, SymKind::Ctor, unit, ctor.node,
                       SharedIdentifier(), bare + "." + ckv.first, bare, bfile);
            setExported(key + "::ctor:" + ckv.first, ownerExported, ctor.visibility);
        }
    };

    // What a declared type IS — a `view` codegens as a value (TypeKind::Value) but is its own kind to the reader.
    auto typeKindOf = [](const ClassInfo& ci) {
        return ci.isBorrow ? SymKind::View
             : ci.kind == TypeKind::Value ? SymKind::Value
             : ci.kind == TypeKind::Resource ? SymKind::Resource
             : SymKind::Class;
    };
    // Concrete user types (value/resource). Skip compiler-synthesized entries: generic instances, intrinsic
    // collections, tagged-union backings, extern FFI structs — none is a user `type` declaration.
    for (auto& kv : _classes) {
        ClassInfo& ci = kv.second;
        if (ci.isGenericInst || ci.isIntrinsicColl || ci.isVariant || ci.isExternStruct || !ci.node || _constInstOf.count(kv.first)) continue;
        const SymKind k = typeKindOf(ci);
        const CompilationUnit* unit = unitOfDecl(ci.node);
        std::string bare = bareOf(ci.node->name, kv.first);
        addDefSite(kv.first, k, unit, ci.node, ci.node->name, bare, "");
        addMembers(ci, kv.first, unit, bare, builtinFileOfDecl(ci.node));
    }

    // Generic type templates (Box<T>) — parked out of _classes; the ClassInfo.node is the template decl.
    // Their MEMBERS are registered here and nowhere else (M6 B3): the template is deliberately kept out of
    // _classes and every instance is skipped there, so this is the only place `Box<T>`'s `v` and `get` can
    // get a def-site. Every instantiation shares these very nodes, which is what makes one declaration one
    // symbol however many instantiations exist.
    for (auto& kv : _genericTypes) {
        ClassInfo& ci = kv.second;
        if (!ci.node) continue;
        const CompilationUnit* unit = unitOfDecl(ci.node);
        std::string bare = bareOf(ci.node->name, kv.first);
        addDefSite(kv.first, typeKindOf(ci), unit, ci.node, ci.node->name, bare, "");
        addMembers(ci, kv.first, unit, bare, builtinFileOfDecl(ci.node));
    }

    // Contracts (non-generic + generic templates). node is the `type contract` ClassDeclarationNode.
    for (auto* table : { &_interfaces, &_genericContracts }) {
        for (auto& kv : *table) {
            InterfaceInfo& ii = kv.second;
            // A generic contract's INSTANCE (`Comparable<Coin>`) shares its template's nodes; keying its members
            // again would leave a member's node naming whichever instance came last (KR-134). The template's
            // def-sites are the one symbol, and buildRenameGroups maps an instance onto them.
            if (!ii.node || ii.isGenericInst) continue;
            const CompilationUnit* unit = unitOfDecl(ii.node);
            const std::string bfile = builtinFileOfDecl(ii.node);
            std::string bare = bareOf(ii.node->name, kv.first);
            addDefSite(kv.first, SymKind::Contract, unit, ii.node, ii.node->name, bare, "", bfile);
            // The contract's METHOD declarations (M6 B3c). They have no `cName` — a contract declares a
            // vtbl slot, not a function — so they get an index-only key in the same style as `field:` /
            // `enum:`. Without these there is no def-site for a fat-pointer call to point at, and renaming
            // an implementing method half-applied: it rewrote the implementation and left the contract
            // saying the old name.
            for (const auto& im : ii.methods) {
                if (!im.nameId) continue;                      // the operator arm carries no name node
                addDefSite(contractMethodKey(kv.first, im.name), SymKind::Method, unit,
                           im.nameId.get(), im.nameId, im.name, bare, bfile);
                setExported(contractMethodKey(kv.first, im.name), _exported.count(kv.first) > 0, Visibility::Public);
            }
            // ...and its required constants (KR-599): a type and no value, each implementer's being its own. The NAME node
            // is the declaration, which is what a read through a bound (`T::NAME`) records.
            for (const auto& rc : ii.consts) {
                if (!rc.nameId) continue;
                const std::string key = typeConstKey(kv.first, rc.name);
                addDefSite(key, SymKind::Constant, unit, rc.nameId.get(), rc.nameId, bare + "::" + rc.name, bare, bfile);
                fillConstant(_defSites[key], rc.type, rc.name, nullptr, kv.first, "comptime");
                setExported(key, _exported.count(kv.first) > 0, Visibility::Public);
            }
        }
    }

    // Enums + their MEMBERS. Driven by _enumDeclNodes, not _enums: a TAGGED enum is lowered to a variant
    // ClassInfo and never reaches _enums, and the _classes loop above skips variant backings — so this is
    // the only place either kind of enum gets a def-site. Every member carries its own identifier node.
    for (auto& kv : _enumDeclNodes) {
        EnumDeclarationNode* en = kv.second;
        if (!en) continue;
        const CompilationUnit* unit = unitOfDecl(en);
        const std::string bfile = builtinFileOfDecl(en);
        std::string bare = bareOf(en->identifier, kv.first);
        addDefSite(kv.first, SymKind::Enum, unit, en, en->identifier, bare, "", bfile);
        if (!en->body) continue;
        for (auto& m : *en->body) {
            if (!m || !m->identifier || !m->identifier->value) continue;
            const std::string mkey = enumMemberKey(kv.first, *m->identifier->value);
            addDefSite(mkey, SymKind::EnumMember, unit, m.get(), m->identifier, *m->identifier->value,
                       bare, bfile);
            setExported(mkey, _exported.count(kv.first) > 0, Visibility::Public);   // a case is as public as its enum
            // A tagged variant's PAYLOAD fields (`Circle(int32 r)`) — M6 B3e. They are real named
            // declarations that construction sites spell as labels, but they live only on the variant
            // BACKING ClassInfo, which the _classes loop skips as compiler-synthesized, so this is their
            // only def-site. Keyed under the member (an index-only key, like every other prefixed one) and
            // noded on the payload parameter's own identifier — which a generic union instance shares, so
            // `Optional<int32>` and `Optional<string>` stay one symbol.
            if (!m->payload) continue;
            for (auto& p : *m->payload) {
                if (!p || !p->identifier || !p->identifier->value) continue;
                addDefSite(fieldKey(mkey, *p->identifier->value), SymKind::Field, unit,
                           p->identifier.get(), p->identifier, *p->identifier->value,
                           bare + "." + *m->identifier->value, bfile);
                setExported(fieldKey(mkey, *p->identifier->value), _exported.count(kv.first) > 0, Visibility::Public);
                auto ds = _defSites.find(fieldKey(mkey, *p->identifier->value));
                if (ds != _defSites.end()) fillFieldSignature(ds->second, p->type, *p->identifier->value);   // KR-520
            }
        }
    }

    // An enum's METHODS (KR-134). Its ClassInfo has no class node, so the type loops above skip it, and a payload-less
    // enum's `size()` was a declaration nothing indexed — go-to-implementation would have had nowhere to land.
    for (auto& kv : _enumDeclNodes) {
        EnumDeclarationNode* en = kv.second;
        if (!en) continue;
        const CompilationUnit* unit = unitOfDecl(en);
        const std::string bfile = builtinFileOfDecl(en), bare = bareOf(en->identifier, kv.first);
        for (auto* table : { &_classes, &_genericTypes }) {
            auto ec = table->find(kv.first);
            if (ec == table->end()) continue;
            for (auto& mkv : ec->second.methods) {
                MethodInfo& mi = mkv.second;
                if (!mi.node || mi.fromAdapter) continue;
                addDefSite(mi.cName, mi.isCtor ? SymKind::Ctor : SymKind::Method, unit, mi.node, mi.node->name,
                           bare + "." + mkv.first, bare, bfile);
                setExported(mi.cName, _exported.count(kv.first) > 0, mi.visibility);
            }
            break;
        }
    }
    // A `type adapter` block and its members (KR-134): the block is a conformance — what go-to-implementation on a
    // contract lists for the primitives it covers — and each member a declaration a call through a bound reaches.
    for (auto& u : _units) {
        if (!u || !u->codeDeclarationList) continue;
        for (auto& decl : *u->codeDeclarationList) {
            auto* ad = dynamic_cast<AdapterNode*>(decl.get());
            if (!ad) continue;
            std::string targets;
            if (ad->targets) for (auto& t : *ad->targets) if (t) targets += (targets.empty() ? "" : ", ") + kamaTypeText(t);
            const std::string disp = "adapter <" + targets + ">";
            addDefSite(adapterKey(u.get(), ad, ""), SymKind::Adapter, u.get(), ad, SharedIdentifier(), disp, "");
            auto members = [&](const SharedClassMemberDeclarationList& ms) {
                if (ms) for (auto& m : *ms)
                    if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(m.get()))
                        if (md->name && md->name->value)
                            addDefSite(adapterKey(u.get(), md, *md->name->value), SymKind::Method, u.get(), md,
                                       md->name, disp + "." + *md->name->value, disp, "");
            };
            members(ad->members);
            if (ad->sections) for (auto& sec : *ad->sections) if (sec) members(sec->members);
        }
    }

    // Free functions (+ generic free-fn templates). node was captured in collectSignatures.
    for (auto& kv : _funcs) {
        FuncSig& sig = kv.second;
        if (!sig.node) continue;
        const CompilationUnit* unit = unitOfDecl(sig.node);
        addDefSite(kv.first, SymKind::Function, unit, sig.node, sig.node->name, bareOf(sig.node->name, kv.first), "");
    }

    // KR-134 — every generic's type and comptime parameters: a declaration each, keyed under its generic and noded on
    // its own name, so go-to-definition on a `T` lands on `<T: Shape>`, references stay inside the generic, and
    // hover reads its bound (`T: Shape`) or its type (`int32 N`).
    auto addTypeParams = [&](const std::string& gkey, const SharedStringList& names, const SharedIdentifierList& ids,
                             const SharedIdentifierList& constTypes, const SharedBoundsList& bounds,
                             const CompilationUnit* unit, const std::string& container) {
        if (!names || !ids) return;
        for (size_t i = 0; i < ids->size(); ++i) {
            const SharedIdentifier& id = (*ids)[i];
            if (!id || !id->value) continue;
            const bool comptime = constTypes && i < constTypes->size() && (*constTypes)[i];
            std::string disp = *id->value;
            if (comptime) disp = kamaTypeText((*constTypes)[i]) + " " + disp;
            else if (bounds && i < bounds->size() && (*bounds)[i] && !(*bounds)[i]->empty()) {
                std::string b;
                for (auto& bn : *(*bounds)[i]) if (bn) b += (b.empty() ? "" : " + ") + kamaTypeText(bn);
                if (!b.empty()) disp += ": " + b;
            }
            addDefSite(typeParamKey(gkey, *id->value), comptime ? SymKind::ComptimeParam : SymKind::TypeParam,
                       unit, id.get(), id, disp, container, "");
        }
    };
    for (auto& kv : _funcs)
        if (FunctionDeclarationNode* fn = kv.second.node)
            if (fn->typeParams && _generics.count(kv.first))
                addTypeParams(kv.first, fn->typeParams, fn->typeParamIds, fn->constTypes, fn->typeBounds,
                              unitOfDecl(fn), bareOf(fn->name, kv.first));
    for (auto& kv : _genericTypes)
        if (ClassDeclarationNode* cd = kv.second.node)
            addTypeParams(kv.first, cd->typeParams, cd->typeParamIds, cd->constTypes, cd->typeBounds,
                          unitOfDecl(cd), bareOf(cd->name, kv.first));
    for (auto& kv : _genericContracts)
        if (ClassDeclarationNode* cd = kv.second.node)
            addTypeParams(kv.first, cd->typeParams, cd->typeParamIds, cd->constTypes, cd->typeBounds,
                          unitOfDecl(cd), bareOf(cd->name, kv.first));
    for (auto& kv : _enumDeclNodes)
        if (EnumDeclarationNode* en = kv.second)
            addTypeParams(kv.first, en->typeParams, en->typeParamIds, en->constTypes, en->typeBounds,
                          unitOfDecl(en), bareOf(en->identifier, kv.first));

    // `extern const T NAME;` (KR-56) — keyed by its literal name, which is what a reference records.
    for (auto& kv : _externConsts)
        if (kv.second.node) {
            addDefSite(kv.first, SymKind::Constant, unitOfDecl(kv.second.node), kv.second.node, kv.second.node->name,
                       kv.first, "");
            fillConstant(_defSites[kv.first], kv.second.node->type, kv.first, nullptr, "", "extern const");
        }

    // KR-97: module `static`s and `comptime` constants, keyed as the resolver keys them (`qualify(name)`). That
    // is also the key an `import { … }` list and an `export { … }` list record, so both resolve with no more work.
    for (auto& kv : _moduleVarDecl) {
        const ModuleVarDecl& mv = kv.second;
        if (!mv.node || !mv.name || !mv.name->value) continue;
        addDefSite(kv.first, _constStatics.count(kv.first) ? SymKind::Constant : SymKind::Static,
                   unitOfDecl(mv.node), mv.node, mv.name, *mv.name->value, "");
        if (auto* md = dynamic_cast<ModuleVariableDeclaration*>(mv.node)) {   // KR-598: its type, and a constant's value
            SharedExpression init;
            if (md->variables) for (auto& vd : *md->variables) if (vd && vd->name == mv.name) init = vd->initializer;
            fillConstant(_defSites[kv.first], md->type, *mv.name->value, init, "", md->isComptime ? "comptime" : "static");
        }
    }
    // KR-97: a module `comptime fn` — the key space `_funcs` uses, since a name is one or the other (KR-95).
    for (auto& kv : _comptimeFns) {
        FunctionDeclarationNode* fn = kv.second.node;
        if (!fn || !fn->name || !fn->name->value) continue;
        addDefSite(kv.first, SymKind::ComptimeFn, unitOfDecl(fn), fn, fn->name, *fn->name->value, "");
    }
    // KR-97: a type's or an enum's `comptime` constant and `comptime fn`. Both tables are keyed
    // "<owner>::<name>", and a member is not a top-level declaration, so the OWNER's declaration supplies the
    // unit and the file — as it does for methods. Shown as spelled at a use: `Palette::K`.
    struct Owner { const CompilationUnit* unit = nullptr; std::string bare, bfile; };
    auto ownerOf = [&](const std::string& owner, Owner& o) -> bool {
        ASTNode* decl = nullptr;
        SharedIdentifier id;
        auto en = _enumDeclNodes.find(owner);
        if (en != _enumDeclNodes.end() && en->second) { decl = en->second; id = en->second->identifier; }
        for (auto* table : { &_classes, &_genericTypes }) {
            if (decl) break;
            auto c = table->find(owner);
            if (c != table->end() && c->second.node) { decl = c->second.node; id = c->second.node->name; }
        }
        if (!decl) return false;
        o.unit = unitOfDecl(decl);
        o.bfile = builtinFileOfDecl(decl);
        o.bare = bareOf(id, owner);
        return true;
    };
    for (auto& kv : _typeConsts) {
        const TypeConstInfo& tc = kv.second;
        Owner o;
        if (!tc.decl || !tc.nameId || !tc.nameId->value || !ownerOf(tc.owner, o)) continue;
        const std::string& nm = *tc.nameId->value;
        addDefSite(typeConstKey(tc.owner, nm), SymKind::Constant, o.unit, tc.decl, tc.nameId,
                   o.bare + "::" + nm, o.bare, o.bfile);
        fillConstant(_defSites[typeConstKey(tc.owner, nm)], tc.type, nm, tc.initializer, tc.owner, "comptime");
        setExported(typeConstKey(tc.owner, nm), _exported.count(tc.owner) > 0, tc.visibility);
    }
    for (auto& kv : _comptimeMethods) {
        const ComptimeMethod& cm = kv.second;
        Owner o;
        if (!cm.node || !cm.node->name || !cm.node->name->value || !ownerOf(cm.owner, o)) continue;
        const std::string& nm = *cm.node->name->value;
        addDefSite(comptimeMethodKey(cm.owner, nm), SymKind::ComptimeFn, o.unit, cm.node, cm.node->name,
                   o.bare + "::" + nm, o.bare, o.bfile);
        setExported(comptimeMethodKey(cm.owner, nm), _exported.count(cm.owner) > 0, cm.vis);
    }

    // Bindings the walk recorded (M3.4): locals, params, foreach/match bindings. Their key already encodes
    // the declaration site, and the identifier node IS the declaration — range and selectionRange coincide.
    // A generic body is walked once per instance and once as written, and the as-written probe's record goes last, so
    // that a binding typed by an instance (a `match` binding's payload) reads the template's spelling, `U v` (KR-521).
    std::stable_partition(_localDefs.begin(), _localDefs.end(), [](const RecordedDef& d) { return !d.priority; });
    for (const auto& d : _localDefs) {
        if (!d.unit || !d.id || !d.id->value) continue;
        DefSite s;
        s.key   = d.key;
        s.kind  = d.kind;
        s.range = s.selectionRange = SrcRange{ d.id->line, d.id->column, d.id->endLine, d.id->endColumn };
        s.unit      = d.unit;
        s.node      = const_cast<IdentifierNode*>(d.id);
        s.display   = *d.id->value;
        s.container = d.container;
        fillFieldSignature(s, d.type, s.display, d.words);
        _defSites[d.key] = s;   // a generic body re-walked per instantiation re-records an identical entry
    }
    _localDefs.clear();
    _localDefs.shrink_to_fit();

    buildConformances();
    buildRenameGroups();
}

// ---- KR-482: what each type satisfies --------------------------------------------------------------------
//
// ONE list per type, read by both directions: a type's `implements` and go-to-implementation's table. Computed
// apart, the two disagreed: `--impl` missed every generic implementer while the bound check took them (fixed in
// 0.9.1085), and a field computed a third way would have been a third answer.
//
// A concrete type's list is the one the bound check reads, `ci.interfaces`: resolved, closed under refinement, a
// `@generate`d contract and an adapter block's conformance already in it. A template has no such list, since each
// instance resolves its own (instanceInterfaces), so it is read off the declaration: its `implements` clause, what
// each contract refines, its `@generate` list and the adapter blocks over it, each with the condition it holds under.

static bool hasConformance(const std::vector<std::pair<std::string, Conformance>>& v, const std::string& key)
{
    for (const auto& c : v) if (c.first == key) return true;
    return false;
}

// One condition into a `when` list, a type named once with all its bounds: `[{T: [Copyable<T>, Hashable]}]`.
static void addCondition(std::vector<ConformanceCond>& when, const std::string& type, const std::string& bound)
{
    for (auto& c : when)
        if (c.type == type) {
            if (!bound.empty() && std::find(c.bounds.begin(), c.bounds.end(), bound) == c.bounds.end()) c.bounds.push_back(bound);
            return;
        }
    when.push_back(ConformanceCond{ type, bound.empty() ? std::vector<std::string>{} : std::vector<std::string>{ bound } });
}

std::vector<std::string> CEmitter::argPathsOf(const SharedIdentifier& t, const std::map<std::string, std::string>* subst)
{
    std::vector<std::string> out;
    if (!t) return out;
    if (t->genericArgs) { for (auto& a : *t->genericArgs) if (a && !a->constArgValue) out.push_back(typePathText(a, subst)); }
    else if (t->genericArg) out.push_back(typePathText(t->genericArg, subst));
    return out;
}

// A conformance as its clause states it, in the current scope: `Copyable<Cell<T>>` holding `when [T: Copyable<T>]`.
Conformance CEmitter::conformanceAsWritten(const SharedIdentifier& itf, const std::map<std::string, std::string>* subst)
{
    Conformance c{ typePathText(itf, subst), {} };
    if (itf->whenParams)
        for (size_t i = 0; i < itf->whenParams->size(); ++i) {
            const SharedIdentifier b = itf->whenBounds && i < itf->whenBounds->size() ? (*itf->whenBounds)[i] : SharedIdentifier();
            addCondition(c.when, typePathText((*itf->whenParams)[i], subst), b ? typePathText(b, subst) : std::string());
        }
    return c;
}

// `This` inside a template: the template over its own parameters, as a use inside it spells them (`Cell<T>`,
// `Buf<T>#(N)`).
std::string CEmitter::templateSelfPath(const std::string& key, const ClassInfo& ci)
{
    SharedStringList names;
    SharedIdentifierList constTypes;
    if (ci.node) { names = ci.node->typeParams; constTypes = ci.node->constTypes; }
    else if (ci.enumNode) { names = ci.enumNode->typeParams; constTypes = ci.enumNode->constTypes; }
    std::string types, values;
    if (names)
        for (size_t i = 0; i < names->size(); ++i) {
            if (!(*names)[i]) continue;
            std::string& into = constTypes && i < constTypes->size() && (*constTypes)[i] ? values : types;
            into += (into.empty() ? "" : ", ") + *(*names)[i];
        }
    return demangleForDisplay(key) + (types.empty() ? "" : "<" + types + ">") + (values.empty() ? "" : "#(" + values + ")");
}

// A resolved contract key as a path: an instance as its template over its arguments (`Comparable<app::Coin>`).
std::string CEmitter::contractPathOfKey(const std::string& key)
{
    GenericTypeInst gi;
    if (!contractInstOf(key, gi)) return demangleForDisplay(key);
    std::string args;
    for (auto& a : gi.typeArgs) args += (args.empty() ? "" : ", ") + typePathText(a);
    return demangleForDisplay(gi.templateKey) + "<" + args + ">";
}

// What `contract` refines, transitively, each a conformance the type has under the same condition. A generic
// contract's parent is spelled through the conformance's own arguments: `Arithmetic<Cell<T>>` gives `Additive<Cell<T>>`,
// read off `implements Additive<T>` in the contract's scope with its `T` standing for `Cell<T>`.
void CEmitter::addRefinedConformances(const std::string& contract, const std::vector<std::string>& argPaths,
                                      const std::vector<ConformanceCond>& when,
                                      std::vector<std::pair<std::string, Conformance>>& out)
{
    auto gc = _genericContracts.find(contract);
    if (gc == _genericContracts.end()) {   // a plain contract's parents are resolved already, an instance included
        if (!_interfaces.count(contract)) return;
        for (const auto& p : refinedAncestors(contract))
            if (!hasConformance(out, p)) out.push_back({ p, Conformance{ contractPathOfKey(p), when } });
        return;
    }
    NsCtx saved = _nsCtx;
    auto ctx = _genericContractCtx.find(contract);
    if (ctx != _genericContractCtx.end()) _nsCtx = ctx->second;
    std::map<std::string, std::string> subst;
    auto ps = _genericContractParams.find(contract);
    if (ps != _genericContractParams.end())
        for (size_t i = 0; i < ps->second.size() && i < argPaths.size(); ++i) subst[ps->second[i]] = argPaths[i];
    for (auto& p : gc->second.refineNodes) {
        if (!p || !p->value) continue;
        const std::string pk = resolveUserName(*p->value, p->qualifier);
        if (hasConformance(out, pk) || (!_interfaces.count(pk) && !_genericContracts.count(pk))) continue;
        out.push_back({ pk, Conformance{ typePathText(p, &subst), when } });
        addRefinedConformances(pk, argPathsOf(p, &subst), when, out);
    }
    _nsCtx = saved;
}

void CEmitter::templateConformances(const std::string& key, const ClassInfo& ci,
                                    std::vector<std::pair<std::string, Conformance>>& out)
{
    NsCtx saved = _nsCtx;
    auto home = _genericTypeCtx.find(key);
    if (home != _genericTypeCtx.end()) _nsCtx = home->second;
    const std::string self = templateSelfPath(key, ci);
    const std::map<std::string, std::string> subst{ { "This", self } };
    if (ClassBaseDeclarationNode* bt = ci.baseTypesDecl())
        if (bt->interfaces)
            for (auto& itf : *bt->interfaces) {
                if (!itf || !itf->value) continue;
                const std::string ck = resolveUserName(*itf->value, itf->qualifier);
                if (!_interfaces.count(ck) && !_genericContracts.count(ck)) continue;
                const Conformance c = conformanceAsWritten(itf, &subst);
                if (!hasConformance(out, ck)) out.push_back({ ck, c });
                addRefinedConformances(ck, argPathsOf(itf, &subst), c.when, out);
            }
    // `@generate(…)`: an instance carries it when every field that names a parameter conforms (registerDerives decides
    // it per instance), so the condition is those fields' types. The same list registerDerives confers; the byte views
    // are minted per concrete type, late (registerByteViewMembers), and no template has one.
    std::set<std::string> params;
    if (SharedStringList ns = ci.node ? ci.node->typeParams : ci.enumNode ? ci.enumNode->typeParams : SharedStringList())
        for (auto& n : *ns) if (n) params.insert(*n);
    std::function<bool(const SharedIdentifier&)> namesParam = [&](const SharedIdentifier& t) -> bool {
        if (!t || !t->value) return false;
        if ((!t->qualifier || t->qualifier->empty()) && params.count(*t->value)) return true;
        if (t->genericArgs) for (auto& a : *t->genericArgs) if (namesParam(a)) return true;
        return namesParam(t->genericArg);
    };
    std::vector<const FieldInfo*> fields;
    for (auto& f : ci.fields) fields.push_back(&f);
    for (auto& v : ci.variants) for (auto& f : v.payload) fields.push_back(&f);
    const bool handDe = ci.methods.count("deserialize") != 0;
    struct Derive { bool on; const char* leaf; bool pinned; };
    const Derive derives[] = {
        { ci.genSerialize, "Serializable", false },
        { ci.genDeserialize, "Deserializable", true },
        { ci.genDeserialize && !handDe && !ci.isVariant && !ci.isScalarEnum(), "MergeDeserializable", true },
        { ci.genFormat, "Formattable", false },
        { ci.genEquatable, "Equatable", true },
        { ci.genHashable, "Hashable", false },
        { ci.genComparable, "Comparable", true },
    };
    for (const Derive& dv : derives) {
        if (!dv.on) continue;
        const std::string ck = preludeKey(dv.leaf);
        if (hasConformance(out, ck) || (!_interfaces.count(ck) && !_genericContracts.count(ck))) continue;
        const std::string head = demangleForDisplay(ck);
        Conformance c{ dv.pinned ? head + "<" + self + ">" : head, {} };
        for (const FieldInfo* f : fields)
            if (!f->serSkip && namesParam(f->type)) {
                const std::string ft = typePathText(f->type);
                addCondition(c.when, ft, dv.pinned ? head + "<" + ft + ">" : head);
            }
        out.push_back({ ck, c });
        addRefinedConformances(ck, dv.pinned ? std::vector<std::string>{ self } : std::vector<std::string>{}, c.when, out);
    }
    _nsCtx = saved;
}

void CEmitter::buildConformances()
{
    _typeConformances.clear();
    auto isContract = [&](const std::string& k) { return _interfaces.count(k) || _genericContracts.count(k); };
    NsCtx saved = _nsCtx;
    for (auto* table : { &_classes, &_genericTypes })
        for (auto& kv : *table) {
            const ClassInfo& ci = kv.second;
            if (ci.isGenericInst || ci.isIntrinsicColl || ci.isExternStruct || ci.isOpaqueParam || _constInstOf.count(kv.first)) continue;
            auto& out = _typeConformances[kv.first];
            if (table == &_genericTypes) { templateConformances(kv.first, ci, out); continue; }
            // An instance argument resolves in the type's own scope, as linkBases resolved the conformance.
            _nsCtx = NsCtx{}; _nsCtx.scope = ci.scope; _nsCtx.usings = ci.usings; _nsCtx.symbolAliases = ci.symbolAliases;
            restoreFileRung(_nsCtx, ci.declFile);
            for (const auto& k : ci.interfaces)
                if (isContract(k) && !hasConformance(out, k)) out.push_back({ k, Conformance{ contractPathOfKey(k), {} } });
        }
    // An adapter block over a generic template (`type adapter <Optional> implements DbParam when [T: DbParam]`) is a
    // conformance of each instance it admits, which only the block states; one over a concrete type is in that type's
    // `ci.interfaces` already. One over a single instance (`<DynamicArray<uint8>>`) is that instance's, which has no
    // entry (KR-482's non-goal): the block's own entry, which lists its contract as written, is where it is read.
    for (auto& u : _units) {
        if (!u || !u->codeDeclarationList) continue;
        auto uc = _unitCtx.find(u.get());
        if (uc == _unitCtx.end()) continue;
        for (auto& decl : *u->codeDeclarationList) {
            auto* ad = dynamic_cast<AdapterNode*>(decl.get());
            if (!ad || !ad->baseTypes || !ad->baseTypes->interfaces) continue;
            _nsCtx = uc->second;
            auto own = _defSites.find(adapterKey(u.get(), ad, ""));
            for (auto& itf : *ad->baseTypes->interfaces) {
                if (!itf || !itf->value) continue;
                const std::string ck = resolveUserName(*itf->value, itf->qualifier);
                if (!isContract(ck)) continue;
                if (own != _defSites.end()) own->second.implements.push_back(conformanceAsWritten(itf, nullptr));
                if (ad->targets)
                    for (auto& t : *ad->targets) {
                        if (!t || !t->value || t->genericArg || (t->genericArgs && !t->genericArgs->empty())) continue;
                        auto gt = _genericTypes.find(resolveUserName(*t->value, t->qualifier));
                        if (gt == _genericTypes.end()) continue;
                        const std::map<std::string, std::string> self{ { "This", templateSelfPath(gt->first, gt->second) } };
                        auto& out = _typeConformances[gt->first];
                        const Conformance c = conformanceAsWritten(itf, &self);
                        if (!hasConformance(out, ck)) out.push_back({ ck, c });
                        addRefinedConformances(ck, argPathsOf(itf, &self), c.when, out);
                    }
            }
        }
    }
    _nsCtx = saved;
    for (const auto& kv : _typeConformances) {
        auto ds = _defSites.find(kv.first);
        if (ds != _defSites.end())
            for (const auto& c : kv.second) ds->second.implements.push_back(c.second);
    }
}

// M6 B3c — the contract-method rename GROUP.
//
// A contract's `fn int32 speak();` and every implementation of it must be renamed together, or the rename
// half-applies: B3a made the direct calls follow the implementation, and this makes the contract
// declaration, the OTHER implementations and the fat-pointer call sites follow it too. This is what every
// mature server does — clangd rewrites the whole override set, rust-analyzer the trait item plus every
// impl, TypeScript the interface member plus all implementations.
//
// The members keep SEPARATE def-sites on purpose (shape (b), not "collapse onto the contract's key"), so
// go-to-definition from `c.speak()` still lands on Cat's implementation rather than on the contract. Only
// referencesAt / renameRangeAt / declarationsAt consult the group.
//
// Union is TRANSITIVE, and that is correct: if one type implements two contracts that both declare
// `speak`, the name genuinely has to move in all three places at once.
//
// Derived from the tables rather than from the conformance loops in collectProgram, so the emission path
// is untouched and both a type's own `implements` clause and a `type adapter` block's conformance are
// covered at once (an injected conformance pushes onto `ci.interfaces` too).
void CEmitter::buildRenameGroups()
{
    _renameGroup.clear();

    std::map<std::string, std::string> parent;          // DSU over def-site keys
    std::function<std::string(std::string)> find = [&](std::string k) {
        while (parent.count(k) && parent[k] != k) k = parent[k];
        return k;
    };
    auto unite = [&](const std::string& a, const std::string& b) {
        if (a.empty() || b.empty() || !_defSites.count(a) || !_defSites.count(b)) return;
        if (!parent.count(a)) parent[a] = a;
        if (!parent.count(b)) parent[b] = b;
        std::string ra = find(a), rb = find(b);
        if (ra != rb) parent[ra] = rb;
    };

    // KR-134 — what implements what, for go-to-implementation: per contract, the types; per contract member, the
    // members. Over the one list a type's `implements` reports (buildConformances, KR-482): its refinement parents, a
    // payload-less enum's and a generic template's included. A generic contract's instance answers as its template,
    // whose members carry the def-sites. The rename group is drawn from the same list.
    _implementers.clear();
    auto addImpl = [&](const std::string& of, const std::string& impl) {
        if (of.empty() || impl.empty() || !_defSites.count(impl)) return;
        auto& v = _implementers[of];
        if (std::find(v.begin(), v.end(), impl) == v.end()) v.push_back(impl);
    };
    for (const auto& kv : _typeConformances) {
        ClassInfo* ci = nullptr;
        for (auto* table : { &_classes, &_genericTypes }) {
            auto f = table->find(kv.first);
            if (f != table->end()) { ci = &f->second; break; }
        }
        if (!ci) continue;
        for (const auto& conf : kv.second) {
            const InterfaceInfo* info = nullptr;
            std::string ckey = conf.first;
            auto it = _interfaces.find(conf.first);
            if (it != _interfaces.end()) { info = &it->second; if (info->isGenericInst) ckey = info->templateKey; }
            else {   // a template's conformance to a generic contract names the contract's template
                auto gc = _genericContracts.find(conf.first);
                if (gc == _genericContracts.end()) continue;
                info = &gc->second;
            }
            addImpl(ckey, kv.first);
            for (const auto& im : info->methods) {
                ClassInfo* owner = nullptr;
                // findMethod, not ci->methods: the implementation may be INHERITED from a base, which is the same rule
                // emitClassInterfaceVtables uses to fill the vtbl slot.
                MethodInfo* mi = findMethod(ci, im.name, &owner);
                if (!mi) continue;
                if (im.nameId) unite(contractMethodKey(ckey, im.name), mi->cName);   // the operator arm has no name node
                if (mi->node && !mi->fromAdapter) addImpl(contractMethodKey(ckey, im.name), mi->cName);
            }
            for (const auto& rc : info->consts) {   // a required constant and each implementer's (KR-599)
                auto tc = findTypeConst(kv.first, rc.name);
                if (tc == _typeConsts.end()) continue;
                const std::string impl = typeConstKey(tc->second.owner, rc.name);
                unite(typeConstKey(ckey, rc.name), impl);
                addImpl(typeConstKey(ckey, rc.name), impl);
            }
        }
    }
    // A `type adapter` block's conformance, from its declaration: the contract it names, under its own unit's scope.
    {
        NsCtx saved = _nsCtx;
        for (auto& u : _units) {
            if (!u || !u->codeDeclarationList) continue;
            auto uc = _unitCtx.find(u.get());
            if (uc == _unitCtx.end()) continue;
            _nsCtx = uc->second;
            for (auto& decl : *u->codeDeclarationList) {
                auto* ad = dynamic_cast<AdapterNode*>(decl.get());
                SharedIdentifier c = ad ? intrinsicContract(ad) : SharedIdentifier();
                if (!c || !c->value) continue;
                std::string ckey = resolveUserName(*c->value, c->qualifier);
                addImpl(ckey, adapterKey(u.get(), ad, ""));
                auto members = [&](const SharedClassMemberDeclarationList& ms) {
                    if (ms) for (auto& m : *ms)
                        if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(m.get()))
                            if (md->name && md->name->value) {
                                const std::string mk = adapterKey(u.get(), md, *md->name->value);
                                addImpl(contractMethodKey(ckey, *md->name->value), mk);
                                unite(contractMethodKey(ckey, *md->name->value), mk);   // and they rename together
                            }
                };
                members(ad->members);
                if (ad->sections) for (auto& sec : *ad->sections) if (sec) members(sec->members);
            }
        }
        _nsCtx = saved;
    }

    // Flatten once, here, so every query stays a pure lookup — the same discipline as buildPositions'
    // resolve-fill. Singletons are dropped: a symbol in no group must cost the query paths nothing.
    std::map<std::string, std::vector<std::string>> byRoot;
    for (const auto& kv : parent) byRoot[find(kv.first)].push_back(kv.first);
    for (auto& g : byRoot) {
        if (g.second.size() < 2) continue;
        std::sort(g.second.begin(), g.second.end());
        for (const auto& k : g.second) _renameGroup[k] = g.second;
    }
}

// ---- position index (T4b) -------------------------------------------------------------------------------
//
// Two position sources, unioned per unit: (1) declaration NAMES — taken straight from _defSites (each
// carries its selectionRange + resolved key + owning unit), so a cursor ON a decl name resolves to its own
// DefSite; (2) signature TYPE references — a small read-only walk over decl/signature structure (params,
// return, base, field, ctor-param types + their nested generic args), recording the raw IdentifierNode so
// definitionAt() can replay resolution at the cursor. The walk NEVER descends into bodies (`block`) — that
// is the M3 use-site walk — and never touches _nsCtx or the tables.

// Record a type-reference identifier and recurse into its generic arguments (List<Point> -> Point).
static void addTypeRef(const SharedIdentifier& t, std::vector<PosEntry>& out)
{
    if (!t) return;
    if (isConstTypeArg(t)) { addTypeRef(t->genericArg, out); return; }   // KR-532: `const X` names only `X`
    out.push_back(PosEntry{ SrcRange{ t->line, t->column, t->endLine, t->endColumn }, t.get(), false, "" });
    if (t->genericArgs) for (auto& a : *t->genericArgs) addTypeRef(a, out);
    else                addTypeRef(t->genericArg, out);   // single-arg collections mirror [0] here
}

static void addParamTypes(const SharedParameterList& params, std::vector<PosEntry>& out)
{
    if (!params) return;
    for (auto& p : *params) if (p) addTypeRef(p->type, out);
}

// A body use-site, recorded by the REAL resolver as the analysis walk resolved it (see resolveUserName /
// resolveFunc). Pure append: no diagnostics, no cType, no table mutation — so instrumenting the resolvers
// cannot perturb emission. Dropped outside a module-body walk (_refUnit == nullptr: header/prelude passes,
// whose type refs buildPositions indexes structurally anyway) and in build mode (_analysis == false).
void CEmitter::recordRef(const std::string& key, const IdentifierNode* site)
{
    if (!_analysis || !_refUnit || !site || key.empty()) return;
    if (site->synthesized) return;   // an emitter-built node: no source text to point at, and often a
                                     // temporary whose address would dangle (see ASTNode::synthesized)
    _bodyRefs.push_back(RecordedRef{ _refUnit, site, key });
}

// A reference to a C++-registered BUILT-IN, for the spellings that never reach the resolver. Only the
// identifier-spelled ones need it (`usize`, `isize`, `UnsafePtr`): a reserved word carries a `builtInVal`
// and its position is indexed either structurally or through the ordinary resolve path, whereas these
// three are short-circuited by `cType` before anything records them. Same gating and same pure-append
// discipline as recordRef, which it delegates to; the key it mints is the one addBuiltinDefSites uses.
void CEmitter::recordBuiltinRef(const std::string& name, const IdentifierNode* site)
{
    if (!_builtinDocIndex || !_builtinDocIndex->count(name)) return;   // no doc file, or not documented
    recordRef("builtin:" + name, site);
}

// A use-site recorded by the DECLARATION NODE it names (M6 A2 for labels, M6 B3 for members). See
// RecordedNodeRef in kama.cemit.h for why the key cannot be built here. Same pure-append discipline as
// recordRef; there is no `key.empty()` guard because there is no key yet.
void CEmitter::recordNodeRef(const IdentifierNode* site, const ASTNode* declNode)
{
    if (!_analysis || !_refUnit || !site || !declNode) return;
    if (site->synthesized || declNode->synthesized) return;   // see recordRef
    _nodeRefs.push_back(RecordedNodeRef{ _refUnit, site, declNode });
}

// A field use-site. The FieldInfo's `nameId` is what buildDefSites keys the field's DefSite on, and a
// generic instance shares the template's, so this collapses every instantiation onto one symbol. A
// synthesized field (a variant payload of an instantiated template) has no nameId and no def-site, so it
// records nothing — exactly as the key-based form dropped it.
void CEmitter::recordFieldRef(const ClassInfo* owner, const std::string& name, const IdentifierNode* site)
{
    if (!_analysis || !_refUnit || !owner || !site) return;
    for (const auto& fi : owner->fields)
        if (fi.name == name) { recordNodeRef(site, fi.nameId.get()); return; }
}

// ---- M3.4 index-only keys -------------------------------------------------------------------------------

std::string CEmitter::bindingKey(const IdentifierNode* declSite) const
{
    if (!declSite || !declSite->value) return "";
    const std::string file = (_refUnit && _refUnit->name) ? *_refUnit->name : "";
    return "local:" + file + ":" + std::to_string(declSite->line) + ":"
         + std::to_string(declSite->column) + ":" + *declSite->value;
}

std::string CEmitter::fieldKey(const std::string& ownerKey, const std::string& name)
{
    if (ownerKey.empty() || name.empty()) return "";
    return "field:" + ownerKey + "::" + name;
}

std::string CEmitter::enumMemberKey(const std::string& enumKey, const std::string& name)
{
    if (enumKey.empty() || name.empty()) return "";
    return "enum:" + enumKey + "::" + name;
}

std::string CEmitter::contractMethodKey(const std::string& contractKey, const std::string& name)
{
    if (contractKey.empty() || name.empty()) return "";
    return "contract:" + contractKey + "::" + name;
}

std::string CEmitter::adapterKey(const CompilationUnit* unit, const ASTNode* n, const std::string& name) const
{
    if (!n) return "";
    const std::string file = unit && unit->name ? *unit->name : "";
    return "adapter:" + file + ":" + std::to_string(n->line) + ":" + std::to_string(n->column)
         + (name.empty() ? "" : "::" + name);
}

std::string CEmitter::typeParamKey(const std::string& genericKey, const std::string& name)
{
    if (genericKey.empty() || name.empty()) return "";
    return "tparam:" + genericKey + "::" + name;
}

std::string CEmitter::typeParamRef(const std::string& genericKey, const IdentifierNode* id) const
{
    if (genericKey.empty() || !id || !id->value || (id->qualifier && !id->qualifier->empty())) return "";
    const std::string k = typeParamKey(genericKey, *id->value);
    return _defSites.count(k) ? k : "";
}

std::string CEmitter::typeConstKey(const std::string& ownerKey, const std::string& name)
{
    if (ownerKey.empty() || name.empty()) return "";
    return "const:" + ownerKey + "::" + name;
}

std::string CEmitter::comptimeMethodKey(const std::string& ownerKey, const std::string& name)
{
    if (ownerKey.empty() || name.empty()) return "";
    return "ctfn:" + ownerKey + "::" + name;
}

std::string CEmitter::constRefKey(const IdentifierNode& id)
{
    if (!id.value) return "";
    if (id.qualifier && !id.qualifier->empty()) {
        auto tq = std::make_shared<StringList>();
        for (size_t i = 0; i + 1 < id.qualifier->size(); ++i) tq->push_back((*id.qualifier)[i]);
        auto tc = findTypeConst(resolveUserName(*id.qualifier->back(), tq), *id.value);
        if (tc != _typeConsts.end()) return typeConstKey(tc->second.owner, *id.value);
    }
    return resolveModuleVar(*id.value, id.qualifier);
}

// The index key for a MODULE/NAMESPACE path, given its dotted source spelling — or "" if the path names
// no namespace in this program (M6 B3f).
//
// `module:` keys are deliberately NOT def-site keys. In kama a module IS a folder (SPEC § Modules:
// `import a::b::c` names project `a`'s module `b::c`, which its manifest maps to a directory), so
// renaming one is a directory move plus a manifest edit, not a symbol rename. Every mature server draws
// the same line — clangd's `#include`, TypeScript's module specifier and gopls' import path are all
// go-to-definition targets that rename never touches. Because nothing registers a DefSite under this
// key, `_refIndex`, rename and semantic tokens never learn it, and that refusal costs no new flag.
std::string CEmitter::moduleKeyOf(const std::string& dotted) const
{
    if (dotted.empty()) return "";
    std::string m = mangleNs(throughRoots(_nsCtx.importRoots, dotted));   // the root as this file's package names it
    if (_namespaces.count(m)) return "module:" + m;
    // A PREFIX of a declared namespace: no file declares `namespace std;`, but `std` in `std::collections`
    // still names a real module directory. _namespaces is sorted, so this is a lower_bound, not a scan.
    auto it = _namespaces.lower_bound(m + "__");
    if (it != _namespaces.end() && it->compare(0, m.size() + 2, m + "__") == 0) return "module:" + m;
    return "";
}

// The index key for ONE segment of a `::`-separated name list (M6 B3f) — segment `i` of `segs`, qualified
// by everything to its left. Requires `_nsCtx` to be the segment's own unit.
//
// A segment is a TYPE (`Color` in `Color::Green`) or a MODULE (`std` in `std::collections::DynamicArray`).
// The type case resolves through the ordinary resolver and gets a real def-site, so go-to-definition and
// rename work on it — that is the gap this closes. Anything that is neither is left unindexed rather than
// given a fabricated key; `resolveUserName` hands an unresolved name back VERBATIM, so a key with no
// def-site behind it says nothing and could collide with a real one.
std::string CEmitter::listSegmentKey(const StringList& segs, size_t i, const std::string& dotted)
{
    if (i >= segs.size() || !segs[i]) return "";
    SharedStringList pre = std::make_shared<StringList>();
    for (size_t j = 0; j < i; ++j) pre->push_back(segs[j]);
    std::string k = resolveUserName(*segs[i], pre);   // no `site` => records nothing
    if (_defSites.count(k)) return k;
    return moduleKeyOf(dotted);
}

void CEmitter::registerBinding(const IdentifierNode* declSite, SymKind kind, const SharedIdentifier& type,
                               const std::string& words)
{
    if (!_analysis || !_refUnit || !declSite || !declSite->value) return;
    if (declSite->synthesized) return;   // no source names it: a `shared fn`'s hidden handle (KR-395) is `this` there
    std::string key = bindingKey(declSite);
    if (key.empty()) return;
    _localDefs.push_back(RecordedDef{ _refUnit, declSite, key, kind, "", type, words, _probingTemplate });
    if (kind == SymKind::Param)      _paramDeclKeys[*declSite->value] = key;
    else if (!_scopes.empty())       _scopes.back().indexDecls.push_back(Scope::IndexDecl{ *declSite->value, key });
}

std::string CEmitter::bindingKeyOf(const std::string& name) const
{
    if (!_analysis || name.empty()) return "";
    for (int i = (int)_scopes.size() - 1; i >= 0; --i)
        for (auto& d : _scopes[i].indexDecls)
            if (d.name == name) return d.key;
    auto p = _paramDeclKeys.find(name);
    return p == _paramDeclKeys.end() ? std::string() : p->second;
}

void CEmitter::buildPositions()
{
    _positions.clear();
    _refIndex.clear();
    _modules.clear();

    // (0) Which unit does a module PATH open? The unit's own SCOPE answers it — the module its path put
    // it in, which `_unitCtx` already holds in mangled form, so no import-resolution state has to be
    // threaded in from the driver. (It used to be read off a `namespace a::b;` declaration; phase 2e
    // deleted the keyword, and a file's identity is its folder.) A module is several units, so pick by
    // lowest path spelling, never by map iteration order, or go-to-definition on the same import would
    // land in a different file run to run.
    //
    // The RANGE is the start of the file. There is no declaration to point at any more, and that is the
    // honest answer rather than a loss: what a module path names is a folder, and the file whose path
    // sorts first is the nearest thing to a place to open.
    for (auto& u : _units) {
        if (!u || !u->name) continue;
        auto ctx = _unitCtx.find(u.get());
        if (ctx == _unitCtx.end() || !ctx->second.isPublic || ctx->second.scope.empty()) continue;
        std::string key = "module:" + ctx->second.scope;
        ModuleSite& ms = _modules[key];
        if (ms.unit && !(*u->name < *ms.unit->name)) continue;
        ms.unit  = u.get();
        ms.range = SrcRange{ 1, 1, 1, 1 };
    }

    // (1) Declaration names — one entry per user-unit DefSite (prelude/std have unit==nullptr, skipped).
    for (auto& kv : _defSites) {
        const DefSite& d = kv.second;
        if (!d.unit) continue;
        _positions[d.unit].push_back(PosEntry{ d.selectionRange, nullptr, true, d.key });
    }

    // (2) Signature type references — structural walk of each user unit's top-level decls. A GENERIC's walk also
    // covers its bounds, and every `T`/`N` it finds is its own parameter (KR-134): kama has no shadowing, so inside a
    // generic an unqualified `T` can mean nothing else. Fixed up per declaration, ahead of the resolve-fill below,
    // which would otherwise read `T` as an unresolved type name.
    std::map<const ASTNode*, std::string> genericKeyOf;
    for (const auto& kv : _defSites) {
        const SymKind k = kv.second.kind;
        if (kv.second.node && ((k == SymKind::Function && _generics.count(kv.first)) || _genericTypes.count(kv.first)
                               || k == SymKind::Contract || k == SymKind::Enum))
            genericKeyOf[kv.second.node] = kv.first;
    }
    auto ownParams = [&](std::vector<PosEntry>& out, size_t from, const ASTNode* decl) {
        auto g = genericKeyOf.find(decl);
        if (g == genericKeyOf.end()) return;
        for (size_t i = from; i < out.size(); ++i)
            if (out[i].declKey.empty()) {
                const std::string k = typeParamRef(g->second, out[i].id);
                if (!k.empty()) out[i].declKey = k;
            }
    };
    auto addBounds = [](const SharedBoundsList& bl, std::vector<PosEntry>& out) {
        if (bl) for (auto& l : *bl) if (l) for (auto& b : *l) addTypeRef(b, out);
    };
    for (auto& u : _units) {
        if (!u || !u->codeDeclarationList) continue;
        auto& out = _positions[u.get()];
        for (auto& decl : *u->codeDeclarationList) {
            const size_t from = out.size();
            if (auto* fn = dynamic_cast<FunctionDeclarationNode*>(decl.get())) {
                addTypeRef(fn->returnType, out);
                addParamTypes(fn->parameters, out);
                addBounds(fn->typeBounds, out);
                ownParams(out, from, fn);
            } else if (auto* ad = dynamic_cast<AdapterNode*>(decl.get())) {   // KR-134: its contract and members
                if (ad->baseTypes && ad->baseTypes->interfaces)
                    for (auto& i : *ad->baseTypes->interfaces) addTypeRef(i, out);
                if (ad->targets) for (auto& t : *ad->targets) addTypeRef(t, out);
                auto members = [&](const SharedClassMemberDeclarationList& ms) {
                    if (ms) for (auto& m : *ms)
                        if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(m.get())) {
                            addTypeRef(md->returnType, out);
                            addParamTypes(md->params, out);
                        }
                };
                members(ad->members);
                if (ad->sections) for (auto& sec : *ad->sections) if (sec) members(sec->members);
            } else if (auto* en = dynamic_cast<EnumDeclarationNode*>(decl.get())) {
                if (en->baseTypes && en->baseTypes->interfaces)
                    for (auto& i : *en->baseTypes->interfaces) addTypeRef(i, out);
                if (en->body) for (auto& m : *en->body) if (m && m->payload) addParamTypes(m->payload, out);
                if (en->members) for (auto& m : *en->members)
                    if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(m.get())) {
                        addTypeRef(md->returnType, out);
                        addParamTypes(md->params, out);
                    }
                addBounds(en->typeBounds, out);
                ownParams(out, from, en);
            } else if (auto* cd = dynamic_cast<ClassDeclarationNode*>(decl.get())) {
                if (cd->baseTypes) {
                    addTypeRef(cd->baseTypes->base, out);
                    if (cd->baseTypes->interfaces) for (auto& i : *cd->baseTypes->interfaces) addTypeRef(i, out);
                }
                if (cd->members) for (auto& m : *cd->members) {
                    if (auto* fld = dynamic_cast<ClassFieldDeclarationNode*>(m.get())) {
                        addTypeRef(fld->type, out);
                    } else if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(m.get())) {
                        addTypeRef(md->returnType, out);
                        addParamTypes(md->params, out);
                    } else if (auto* ct = dynamic_cast<ClassConstructorDeclarationNode*>(m.get())) {
                        if (ct->declarator) addParamTypes(ct->declarator->params, out);
                    } else if (auto* op = dynamic_cast<ClassOperatorDeclarationNode*>(m.get())) {
                        if (auto* d = op->operatorDeclarator.get()) {
                            addTypeRef(d->returnType, out);
                            addTypeRef(d->param1Type, out);
                            addTypeRef(d->param2Type, out);
                        }
                    }
                }
                addBounds(cd->typeBounds, out);
                ownParams(out, from, cd);
            }
        }
    }

    // (2b) `this` (KR-540). The parser recorded where each one is written (CompilationUnit::thisSites), and the member
    // around it says what it is: the type in an ordinary method, `const` in a `const fn`, the `Shared` holding the
    // object in a `shared fn`. An adapter's member receives its target.
    {
        std::map<const ASTNode*, std::string> typeKeyOf;
        for (const auto& kv : _defSites) {
            const SymKind k = kv.second.kind;
            if (kv.second.node && (k == SymKind::Class || k == SymKind::Value || k == SymKind::Resource
                                   || k == SymKind::View || k == SymKind::Enum))
                typeKeyOf[kv.second.node] = kv.first;
        }
        auto spelled = [](const std::string& name, const SharedStringList& params, const SharedStringList& comptimes) {
            std::string angle, hash;
            if (params) for (auto& p : *params) {
                if (!p) continue;
                bool ct = false;
                if (comptimes) for (auto& c : *comptimes) if (c && *c == *p) ct = true;
                (ct ? hash : angle) += ((ct ? hash : angle).empty() ? "" : ", ") + *p;
            }
            return name + (angle.empty() ? "" : "<" + angle + ">") + (hash.empty() ? "" : "#(" + hash + ")");
        };
        NsCtx saved = _nsCtx;
        for (auto& u : _units) {
            if (!u || u->thisSites.empty() || !u->codeDeclarationList) continue;
            auto uit = _unitCtx.find(u.get());
            if (uit != _unitCtx.end()) _nsCtx = uit->second;
            auto& out = _positions[u.get()];
            auto inside = [](const SrcRange& s, const ASTNode* m) {
                if (s.line < m->line || (s.line == m->line && s.column < m->column)) return false;
                return s.endLine < m->endLine || (s.endLine == m->endLine && s.endColumn <= m->endColumn);
            };
            auto members = [&](const SharedClassMemberDeclarationList& ms, const std::string& self, const std::string& key) {
                if (!ms) return;
                for (auto& m : *ms) {
                    std::string form = self;
                    if (auto* md = dynamic_cast<ClassMethodDeclarationNode*>(m.get())) {
                        if (md->isShared) form = "Shared<" + self + ">";
                        if (md->isConst) form = "const " + form;
                    } else if (!dynamic_cast<ClassConstructorDeclarationNode*>(m.get())
                               && !dynamic_cast<ClassDestructorDeclarationNode*>(m.get())
                               && !dynamic_cast<ClassOperatorDeclarationNode*>(m.get())) {
                        continue;                            // a field, a constant: no receiver
                    }
                    for (const SrcRange& s : u->thisSites)
                        if (inside(s, m.get())) out.push_back(PosEntry{ s, nullptr, false, key, "this: " + form });
                }
            };
            // One target is what `this` is; several share the body, and `This` is whichever one runs.
            auto target = [&](const SharedIdentifierList& ts, std::string& key) -> std::string {
                if (!ts || ts->size() != 1 || !(*ts)[0] || !(*ts)[0]->value) { key.clear(); return "This"; }
                const std::string& n = *(*ts)[0]->value;
                key = resolveUserName(n, (*ts)[0]->qualifier);
                if (!_defSites.count(key))   // a built-in target: its documentation, as step (4) gives the name itself
                    key = _builtinDocIndex && _builtinDocIndex->count(n) ? "builtin:" + n : std::string();
                return kamaTypeText((*ts)[0]);
            };
            for (auto& decl : *u->codeDeclarationList) {
                auto k = typeKeyOf.find(decl.get());
                const std::string key = k == typeKeyOf.end() ? std::string() : k->second;
                if (auto* cd = dynamic_cast<ClassDeclarationNode*>(decl.get())) {
                    if (!cd->name || !cd->name->value) continue;   // a contract's members have no bodies, so no `this`
                    members(cd->members, spelled(*cd->name->value, cd->typeParams, cd->comptimeParams), key);
                } else if (auto* en = dynamic_cast<EnumDeclarationNode*>(decl.get())) {
                    if (!en->identifier || !en->identifier->value) continue;
                    members(en->members, spelled(*en->identifier->value, en->typeParams, en->comptimeParams), key);
                } else if (auto* ad = dynamic_cast<AdapterNode*>(decl.get())) {
                    std::string tk;
                    std::string self = target(ad->targets, tk);
                    members(ad->members, self, tk);
                    if (ad->sections) for (auto& sec : *ad->sections) if (sec) {
                        std::string sk;
                        std::string sself = target(sec->targets, sk);
                        members(sec->members, sself, sk);
                    }
                }
            }
        }
        _nsCtx = saved;
    }

    // (3) Body use-sites (M3) — merge what the real resolver recorded during the analysis walk. Dedup by
    // identifier NODE: an expression re-walked by an analysis helper, or a generic template body re-emitted
    // per instantiation, hands us the same source node repeatedly, and one source spelling is one reference.
    //
    // Each is filed under the unit its NAME was parsed from (IdentifierNode::file), never the unit the walk was in. A
    // walk resolves names written elsewhere — a callee's return type at a call, a std signature while collecting — and
    // filed under the walking unit, such a name sat in the wrong file at its own line and column, answering for whatever
    // that file has there (KR-540: 15,771 of them across the corpus on 0.9.1174). A name no user unit holds is dropped.
    {
        std::map<const std::string*, const CompilationUnit*> unitOfFile;
        for (auto& u : _units) if (u && u->name) unitOfFile[u->name.get()] = u.get();
        auto own = [&](const IdentifierNode* id) -> const CompilationUnit* {
            auto it = unitOfFile.find(id->file);
            return it == unitOfFile.end() ? nullptr : it->second;
        };
        std::map<const CompilationUnit*, std::set<const IdentifierNode*>> seen;
        for (auto& kv : _positions)
            for (const auto& e : kv.second) if (e.id) seen[kv.first].insert(e.id);
        // A generic's own `T`/`N` in its body, and calls through its bound, first (KR-134): see ::priority.
        for (const auto& r : _bodyRefs) {
            const CompilationUnit* u = r.unit && r.id ? own(r.id) : nullptr;
            if (!r.priority || !u || !seen[u].insert(r.id).second) continue;
            _positions[u].push_back(
                PosEntry{ SrcRange{ r.id->line, r.id->column, r.id->endLine, r.id->endColumn },
                          const_cast<IdentifierNode*>(r.id), false, r.key });
        }
        // A contract's member, called through a bound, or its required constant, read through one (`T::NAME`, KR-599).
        std::map<const ASTNode*, const std::string*> boundKeyOf;
        for (const auto& kv : _defSites)
            if (kv.second.node && (kv.second.kind == SymKind::Method || kv.second.kind == SymKind::Constant))
                boundKeyOf[kv.second.node] = &kv.first;
        for (const auto& nr : _nodeRefs) {
            const CompilationUnit* u = nr.unit && nr.site ? own(nr.site) : nullptr;
            if (!nr.priority || !u || !nr.declNode) continue;
            auto k = boundKeyOf.find(nr.declNode);
            if (k == boundKeyOf.end() || !seen[u].insert(nr.site).second) continue;
            _positions[u].push_back(
                PosEntry{ SrcRange{ nr.site->line, nr.site->column, nr.site->endLine, nr.site->endColumn },
                          const_cast<IdentifierNode*>(nr.site), false, *k->second });
        }
        for (const auto& r : _bodyRefs) {
            const CompilationUnit* u = r.unit && r.id ? own(r.id) : nullptr;
            if (!u) continue;
            if (!seen[u].insert(r.id).second) continue;   // already indexed (sig ref or earlier record)
            _positions[u].push_back(
                PosEntry{ SrcRange{ r.id->line, r.id->column, r.id->endLine, r.id->endColumn },
                          const_cast<IdentifierNode*>(r.id), false, r.key });
        }
        // (3b) Use-sites recorded by DECLARATION NODE — argument labels (M6 A2) and members (M6 B3). These
        // arrive without a key because a key built at the record site would embed ambient context that is
        // wrong for the referent (the caller's unit for a label, the instance's mangled name for a generic
        // member — see RecordedNodeRef). Invert it here instead: _defSites is already populated
        // (buildDefSites ran before this function), so one pass builds decl-node -> key and the answer no
        // longer depends on whether the callee's module happened to be walked before the caller's.
        //
        // Keyed by ASTNode* and matched by UPCASTING the recorded node, never by downcasting the DefSite's:
        // an upcast is unconditionally safe, and identity is all this needs.
        //
        // Restricted to the MEMBER-ish kinds on purpose. Functions are excluded because a generic free fn's
        // instances share the template's `sig.node`, so several keys would collapse onto one node and the
        // last one to be walked would win.
        std::map<const ASTNode*, const std::string*> keyOfDeclNode;
        for (const auto& kv : _defSites) {
            if (!kv.second.node) continue;
            SymKind k = kv.second.kind;
            if (k == SymKind::Param || k == SymKind::Field || k == SymKind::Method || k == SymKind::Ctor)
                keyOfDeclNode[kv.second.node] = &kv.first;
        }
        for (const auto& nr : _nodeRefs) {
            const CompilationUnit* u = nr.unit && nr.site ? own(nr.site) : nullptr;
            if (!u || !nr.declNode) continue;
            auto k = keyOfDeclNode.find(nr.declNode);
            if (k == keyOfDeclNode.end()) continue;   // prelude/builtin/intrinsic: no def-site, so no rename
            if (!seen[u].insert(nr.site).second) continue;
            _positions[u].push_back(
                PosEntry{ SrcRange{ nr.site->line, nr.site->column, nr.site->endLine, nr.site->endColumn },
                          const_cast<IdentifierNode*>(nr.site), false, *k->second });
        }
        _nodeRefs.clear();
        _nodeRefs.shrink_to_fit();
        _bodyRefs.clear();
        _bodyRefs.shrink_to_fit();
    }

    // (4) Resolve-fill — give every remaining entry its DefSite key. Only the signature type refs from
    // addTypeRef arrive empty; resolve them in their own unit's namespace context, exactly as the old
    // per-query replay did (resolveUserName reads only _nsCtx + the tables, both stable after analyze()),
    // so precomputing here is equivalent and lets the query facade stay const and replay-free.
    //
    // (4b) then indexes the `::`-separated NAME LISTS (M6 B3f). A qualifier, an import path and an export
    // manifest keep their spellings as plain strings, so their segments have no identifier node and no
    // entry from any step above — the grammar carries a parallel span per segment instead
    // (CodeGenContext::listSegPos -> the `…Pos` node fields). It belongs here and not in a recorder
    // because resolving a segment needs `_nsCtx` set to its own unit, which this loop already does.
    {
        NsCtx saved = _nsCtx;
        for (auto& kv : _positions) {
            auto uit = _unitCtx.find(kv.first);
            if (uit == _unitCtx.end()) continue;
            _nsCtx = uit->second;
            for (auto& e : kv.second) {
                if (e.declKey.empty() && e.id && e.id->value) {
                    e.declKey = resolveUserName(*e.id->value, e.id->qualifier);   // no `site` => not re-recorded
                    // A signature type's SIZE (`InlineArray<int32>#(LIMIT) a`) is the one non-type a type
                    // spells, and it names a constant. No binding shares a type's name in scope, so a miss as
                    // a type is not ambiguous (KR-97).
                    if (!_defSites.count(e.declKey)) {
                        const std::string ck = constRefKey(*e.id);
                        if (_defSites.count(ck)) e.declKey = ck;
                    }
                }
                // A BUILT-IN: `int32`, `string`, `isize`. Resolution had nothing to find — these are
                // reserved words, not declarations — so the entry is left naming a key no def-site
                // answers, which is why the jump landed nowhere. Point it at the documentation file.
                //
                // LAST, and only when nothing else resolved, so a user declaration always wins and this
                // can never shadow real code with a doc stub.
                if (e.id && e.id->value && !_defSites.count(e.declKey) && _builtinDocIndex
                    && _builtinDocIndex->count(*e.id->value))
                    e.declKey = "builtin:" + *e.id->value;
            }

            // (4b) Appending while iterating would invalidate, so collect first and merge after. The
            // gather below is deliberately the cheap half: an identifier with no qualifier costs one
            // compare, and most of them have none — only a unit that actually spells `::` pays for the
            // dedup structure, which is why it is built lazily down below.
            const CompilationUnit* u = kv.first;
            std::vector<PosEntry> segs;
            // Register a module key's source spelling as we go, so hover can name it and
            // go-to-definition can find its unit without unmangling anything.
            auto noteModule = [&](const std::string& key, const std::string& dotted) {
                if (key.compare(0, 7, "module:") != 0) return;
                ModuleSite& ms = _modules[key];
                if (ms.display.empty()) {
                    ms.display = dotted;
                    for (size_t p = ms.display.find('.'); p != std::string::npos;
                         p = ms.display.find('.', p + 2))
                        ms.display.replace(p, 1, "::");
                }
            };

            // A qualifier: `Color` in `Color::Green`, `Point` in `Point::origin()`, `std::collections::X`.
            for (const auto& e : kv.second) {
                const IdentifierNode* id = e.id;
                if (!id || !id->qualifier || id->qualifier->empty()) continue;
                if (id->qualifierPos.size() != id->qualifier->size()) continue;   // synthesized: no spans
                std::string dotted;
                for (size_t i = 0; i < id->qualifier->size(); ++i) {
                    if (!(*id->qualifier)[i]) break;
                    if (i) dotted += ".";
                    dotted += *(*id->qualifier)[i];
                    const SrcRange& r = id->qualifierPos[i];
                    if (r.line <= 0) continue;
                    std::string k = listSegmentKey(*id->qualifier, i, dotted);
                    if (k.empty()) continue;
                    noteModule(k, dotted);
                    segs.push_back(PosEntry{ r, nullptr, false, k });
                }
            }
            // An import PATH — every segment of it names a module, end to end.
            auto addModulePath = [&](const StringList& names, const std::vector<SrcRange>& pos) {
                if (pos.size() != names.size()) return;
                std::string dotted;
                for (size_t i = 0; i < names.size(); ++i) {
                    if (!names[i]) return;
                    if (i) dotted += ".";
                    dotted += *names[i];
                    if (pos[i].line <= 0) continue;
                    std::string k = moduleKeyOf(dotted);
                    if (k.empty()) continue;
                    noteModule(k, dotted);
                    segs.push_back(PosEntry{ pos[i], nullptr, false, k });
                }
            };
            if (u->importDeclarationList)
                for (const auto& imp : *u->importDeclarationList)
                    if (imp && imp->modulePath) addModulePath(*imp->modulePath, imp->modulePathPos);
            // A file used to name its own module here, with a `namespace a::b;` declaration. Phase 2e
            // deleted it: a file's module is its folder, so there is no token in the source to index.
            // An export manifest. The key is `qualify(name)` — the same key the export-validation loop
            // builds, and deliberately NOT a scope search: SPEC requires a listed name to be a top-level
            // declaration in this very file.
            if (u->exportList && u->exportListPos.size() == u->exportList->size())
                for (size_t i = 0; i < u->exportList->size(); ++i) {
                    if (!(*u->exportList)[i] || u->exportListPos[i].line <= 0) continue;
                    std::string k = qualify(*(*u->exportList)[i]);
                    if (_defSites.count(k))
                        segs.push_back(PosEntry{ u->exportListPos[i], nullptr, false, k });
                }

            // Dedup by POSITION, not by node: these entries have no node, and two IdentifierNodes can
            // carry the same segment spans (the emitter copies identifier nodes, sharing the qualifier
            // list they came from). Built only now, so a unit that spells no `::` never pays for it.
            if (!segs.empty()) {
                std::set<std::pair<int, int>> at;
                for (const auto& e : kv.second) at.insert({ e.range.line, e.range.column });
                for (auto& s : segs)
                    if (at.insert({ s.range.line, s.range.column }).second)
                        kv.second.push_back(std::move(s));
            }
        }
        _nsCtx = saved;
    }

    // Sort each unit's entries by start position so posAt can scan deterministically.
    for (auto& kv : _positions) {
        auto& v = kv.second;
        std::sort(v.begin(), v.end(), [](const PosEntry& a, const PosEntry& b) {
            if (a.range.line != b.range.line) return a.range.line < b.range.line;
            return a.range.column < b.range.column;
        });
    }

    // (5) The reverse index: DefSite key -> every USE of it. Declaration names are excluded (they are the
    // definition, added back only when a caller asks for includeDecl); prelude/std targets are filtered by
    // the same `!unit` guard the outline and go-to-definition use.
    for (auto& kv : _positions) {
        const CompilationUnit* u = kv.first;
        if (!u || !u->name) continue;
        for (const auto& e : kv.second) {
            if (e.isDeclName || e.declKey.empty() || !e.receiver.empty()) continue;   // a `this` is not a use of the name
            auto d = _defSites.find(e.declKey);
            if (d == _defSites.end() || !d->second.unit) continue;
            // A "use" sitting exactly on its own declaration's name IS the declaration, however it got
            // recorded — includeDecl adds it back, so letting it through would double-count. It reaches
            // here for a type that declares a `ctor`: the ctor's implicit result type resolves through the
            // class's OWN decl identifier, so recordRef stamps the decl name's range as a reference. Left
            // in, find-references shows the declaration twice and rename emits two identical TextEdits over
            // one range — which the LSP spec forbids within a file.
            const DefSite& s = d->second;
            if (s.unit == u && e.range.line == s.selectionRange.line &&
                e.range.column == s.selectionRange.column) continue;
            _refIndex[e.declKey].push_back(Location{ *u->name, e.range });
        }
    }
}

// The smallest-span indexed position containing (line,col), or nullptr. Smallest-span-wins disambiguates
// overlapping approximate spans (e.g. a decl name inside its own decl's coarser range).
const PosEntry* CEmitter::posAt(const CompilationUnit* unit, int line, int col) const
{
    auto it = _positions.find(unit);
    if (it == _positions.end()) return nullptr;
    const PosEntry* best = nullptr;
    for (const auto& e : it->second) {
        if (!e.range.contains(line, col)) continue;
        if (!best || e.range.span() < best->range.span()) { best = &e; continue; }
        // Equal spans: prefer the DECLARATION. A type that declares a `ctor` gets both entries over one
        // range (the ctor's implicit result type resolves through the class's own decl identifier — see
        // the reverse-index note in buildPositions), and without this the winner is decided by an unstable
        // sort. Both carry the same key, so only the decl/ref marker differed, but a query answer must not
        // depend on sort order.
        if (e.range.span() == best->range.span() && e.isDeclName && !best->isDeclName) best = &e;
    }
    return best;
}

// ---- query facade (T4c + T5) ----------------------------------------------------------------------------

const CompilationUnit* CEmitter::unitForUri(const std::string& uri) const
{
    for (auto& u : _units) if (u && u->name && *u->name == uri) return u.get();
    return nullptr;
}

// The DefSite key the cursor names, or "" if it names nothing indexed. Every PosEntry carries its key
// already (buildPositions' resolve-fill), so this is a pure lookup — no resolution replay, no _nsCtx
// mutation, and correct for FUNCTION references, which the old replay would have run through the TYPE
// resolver. cType is still deliberately never called from a query path: its unsupported() side effect
// would pollute _diagnostics.
std::string CEmitter::declKeyAt(const CompilationUnit* unit, int line, int col) const
{
    const PosEntry* e = posAt(unit, line, col);
    return e ? e->declKey : std::string();
}

// Go-to-definition. On a decl name -> itself; on a reference -> the def-site its resolved key names.
Location CEmitter::definitionAt(const std::string& uri, int line, int col) const
{
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return Location{};
    const PosEntry* e = posAt(unit, line, col);
    if (!e) return Location{};

    // A MODULE path segment opens the module (M6 B3f) — the `#include` / import-specifier gesture. There
    // is no def-site behind the key, on purpose; see moduleKeyOf.
    if (e->declKey.compare(0, 7, "module:") == 0) {
        auto m = _modules.find(e->declKey);
        if (m == _modules.end() || !m->second.unit || !m->second.unit->name) return Location{};
        return Location{ *m->second.unit->name, m->second.range };
    }

    // Cursor on a declaration name: the definition is here.
    if (e->isDeclName) {
        auto it = _defSites.find(e->declKey);
        if (it == _defSites.end()) return Location{};
        return Location{ uri, it->second.selectionRange };
    }
    auto it = _defSites.find(e->declKey);
    if (it == _defSites.end()) return Location{};
    const DefSite& d = it->second;
    // A compiler-owned declaration has no `unit` and IS still openable: `Optional`, `Result`, `Ordering`,
    // `Deref` and the smart-pointer triad are ordinary kama declarations in real files that merely got
    // embedded into the binary. Nothing is synthesized here — the definition is already written; it just
    // lost its path on the way in, and `DefSite::file` is that path handed back by the driver.
    //
    // ⚠️ This is where go-to-definition parts company with rename and find-references, deliberately.
    // They keep testing `unit` and keep refusing, because not owning a declaration is a reason not to
    // REWRITE it. It was never a reason not to OPEN it, and treating the two the same is why the
    // most-navigated names in the language went nowhere.
    if (!d.unit) {
        if (d.file.empty()) return Location{};       // a builtin registered in C++, or a --no-std install
        return Location{ d.file, d.selectionRange };
    }
    return Location{ d.unit->name ? *d.unit->name : uri, d.selectionRange };
}

// Where an auto-import's one edit goes. There is exactly ONE `import { … };` block per file and it is
// always at the top — a second `import` statement is a parse error, and so is one below a declaration —
// so this returns a single position rather than a choice among directives with an ordering to guess.
// That is a consequence of the module campaign's syntax, not luck, and it is what makes the quick fix an
// insertion instead of a rewrite.
SrcRange CEmitter::importInsertionAt(const std::string& uri, bool& hasBlock) const
{
    hasBlock = false;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return SrcRange{};

    // (1) The block exists: aim at the FIRST entry's start and insert `"X, "` there. Deliberately the
    // head and not the tail — the tail would mean finding the closing brace, which no node's span
    // records, whereas every entry's own start IS indexed (it is what go-to-definition on an import line
    // already answers from).
    if (unit->importDeclarationList && !unit->importDeclarationList->empty()) {
        for (const auto& imp : *unit->importDeclarationList) {
            if (!imp) continue;
            // A qualified entry starts at its first module segment (`std` of `std::collections::Map`); a
            // same-module entry has no module path, so its own symbol identifier is the start.
            if (!imp->modulePathPos.empty() && imp->modulePathPos.front().line > 0) {
                hasBlock = true;
                return imp->modulePathPos.front();
            }
            if (imp->symbols && !imp->symbols->empty()) {
                const auto& first = imp->symbols->front();
                if (first && first->identifier && first->identifier->line > 0) {
                    hasBlock = true;
                    return rangeOfId(first->identifier);
                }
            }
        }
        // A block whose entries carry no usable span: better to write a fresh block than to guess a
        // position, so fall through rather than returning something that would corrupt the file.
    }

    // (2) No block. A new one goes on the line of the `export { … };` when there is one — exports sit
    // exactly where an import block belongs, immediately above them — else on the first declaration's
    // line, else line 1.
    int line = 0;
    if (!unit->exportListPos.empty() && unit->exportListPos.front().line > 0)
        line = unit->exportListPos.front().line;
    if (line == 0 && unit->codeDeclarationList)
        for (const auto& d : *unit->codeDeclarationList)
            if (d && d->line > 0) { line = d->line; break; }
    if (line == 0) line = 1;
    return SrcRange{ line, 0, line, 0 };
}

// Hover: a short "<kind> <name>" for a declaration or a resolved reference.
std::string CEmitter::typeAtPosition(const std::string& uri, int line, int col) const
{
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return "";
    const PosEntry* e = posAt(unit, line, col);
    if (!e) return "";
    if (!e->receiver.empty()) return e->receiver;

    auto m = _modules.find(e->declKey);
    if (m != _modules.end()) return "module " + m->second.display;
    auto it = _defSites.find(e->declKey);
    if (it != _defSites.end())
        return std::string(symKindName(it->second.kind)) + " " + it->second.display
             + (it->second.signature.empty() ? std::string() : ": " + it->second.signature);
    if (e->isDeclName || !e->id || !e->id->value) return "";
    return *e->id->value;   // a builtin/unresolved type — echo the source spelling
}

// Find-references. The cursor may sit on the declaration or on any use — both resolve to the same key, so
// both return the same set (that is the point of keying the index the way go-to-definition keys it).
// Spans every unit analyze() was given, i.e. the open file plus its transitive imports.
std::vector<Location> CEmitter::referencesAt(const std::string& uri, int line, int col,
                                             bool includeDecl, bool group) const
{
    std::vector<Location> out;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return out;
    std::string key = declKeyAt(unit, line, col);
    if (key.empty()) return out;

    auto d = _defSites.find(key);
    if (d == _defSites.end() || !d->second.unit) return out;   // builtin / prelude / unresolved: not renameable

    // A contract method and its implementations are ONE renameable name (M6 B3c) — see buildRenameGroups — so the
    // RENAME asks for the group. A find-references does not: it lists the symbol's own uses (KR-134), and what
    // implements a contract member is go-to-implementation's to answer.
    auto g = group ? _renameGroup.find(key) : _renameGroup.end();
    const std::vector<std::string> self{ key };
    const std::vector<std::string>& keys = g == _renameGroup.end() ? self : g->second;

    for (const auto& k : keys) {
        auto s = _defSites.find(k);
        if (s == _defSites.end() || !s->second.unit) continue;
        if (includeDecl)
            out.push_back(Location{ s->second.unit->name ? *s->second.unit->name : uri,
                                    s->second.selectionRange });
        auto r = _refIndex.find(k);
        if (r != _refIndex.end()) out.insert(out.end(), r->second.begin(), r->second.end());
    }
    return out;
}

// Every DECLARATION the cursor's rename would have to rewrite — the symbol itself, plus the rest of its
// rename group (M6 B3c). The rename path's ownership guard needs this and not `definitionAt`: with groups,
// renaming a type's `next` that implements `std::Iterator` has an OWNED definition at the cursor while the
// contract's declaration sits in the stdlib, and rewriting one without the other silently breaks
// conformance. Every mature server refuses exactly this case.
std::vector<Location> CEmitter::declarationsAt(const std::string& uri, int line, int col) const
{
    std::vector<Location> out;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return out;
    std::string key = declKeyAt(unit, line, col);
    if (key.empty()) return out;

    auto g = _renameGroup.find(key);
    const std::vector<std::string> self{ key };
    const std::vector<std::string>& keys = g == _renameGroup.end() ? self : g->second;
    for (const auto& k : keys) {
        auto s = _defSites.find(k);
        if (s == _defSites.end()) continue;
        // An unowned def-site with no unit (prelude/builtin) still has to be REPORTED, or the guard cannot
        // refuse on it. Name it with the empty uri the caller already treats as "not a project file".
        out.push_back(Location{ s->second.unit && s->second.unit->name ? *s->second.unit->name : std::string(),
                                s->second.selectionRange });
    }
    return out;
}

// KR-134 — go-to-implementation. The cursor's symbol is a contract (its implementing types), a contract member (its
// implementing members), or a call through a generic's bound, which refers to the contract member — so the same answer
// follows. Anything else implements nothing and is answered empty, as every server answers a concrete method.
std::vector<Location> CEmitter::implementationsAt(const std::string& uri, int line, int col) const
{
    std::vector<Location> out;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return out;
    const std::string key = declKeyAt(unit, line, col);
    auto im = _implementers.find(key);
    if (key.empty() || im == _implementers.end()) return out;
    for (const auto& k : im->second) {
        auto s = _defSites.find(k);
        if (s == _defSites.end()) continue;
        out.push_back(Location{ s->second.unit && s->second.unit->name ? *s->second.unit->name : s->second.file,
                                s->second.selectionRange });
    }
    std::sort(out.begin(), out.end(), [](const Location& a, const Location& b) {   // in source order, file by file
        if (a.uri != b.uri) return a.uri < b.uri;
        if (a.range.line != b.range.line) return a.range.line < b.range.line;
        return a.range.column < b.range.column;
    });
    return out;
}

// prepareRename: the click-target range, non-empty only when the cursor names a user symbol we can
// actually rewrite. Returning an empty range makes the editor grey out F2 rather than offer a rename that
// would silently do nothing (builtins, prelude/std, unresolved names, and — until M3.4 — locals).
SrcRange CEmitter::renameRangeAt(const std::string& uri, int line, int col) const
{
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return SrcRange{};
    const PosEntry* e = posAt(unit, line, col);
    if (!e || e->declKey.empty() || !e->receiver.empty()) return SrcRange{};   // `this` is a keyword
    auto d = _defSites.find(e->declKey);
    if (d == _defSites.end() || !d->second.unit) return SrcRange{};
    return e->range;
}

// Document outline: every user-unit def-site in this file, sorted by declaration order. Function-scoped
// bindings are indexed (for go-to-def / references / rename) but deliberately NOT outlined — an outline
// listing every local is noise, and no editor expects one.
// The counts only the analysis has (KR-60, `kama stats`). Read straight off the tables, with no walk of
// its own: `_genericTypes` holds one entry per TEMPLATE, `_classes` one per emitted type — and an instance
// is marked `isGenericInst`, which is what separates "declared" from "produced". Conformance edges are
// counted over every type, so a template's `implements` is counted once per monomorph that exists, which is
// the honest number: that is how many vtables the program has.
CEmitter::ProgramStats CEmitter::programStats(const std::set<std::string>& ownFiles) const
{
    // `ownFiles` empty means "the whole program"; otherwise only types DECLARED in those files count, which
    // is what makes this a report about a project rather than about the prelude it inherited. An INSTANCE
    // is attributed to the file that declared its template — `Optional<MyType>` is the prelude's `Optional`,
    // and counting it as the project's would say the project has generics it never wrote.
    auto mine = [&](const std::string& declFile) {
        return ownFiles.empty() || ownFiles.count(declFile) != 0;
    };
    ProgramStats st;
    for (const auto& kv : _genericTypes) if (mine(kv.second.declFile)) ++st.genericTemplates;
    for (const auto& kv : _interfaces)   if (mine(kv.second.declFile)) ++st.contracts;
    for (const auto& kv : _classes) {
        if (!mine(kv.second.declFile)) continue;
        if (kv.second.isGenericInst) ++st.genericInstances;
        else                         ++st.plainTypes;
        st.conformances += kv.second.interfaces.size();
    }
    return st;
}

std::vector<SymbolInfo> CEmitter::documentSymbols(const std::string& uri) const
{
    const CompilationUnit* unit = unitForUri(uri);
    std::vector<SymbolInfo> out;
    if (!unit) return out;
    for (auto& kv : _defSites) {
        if (kv.second.kind == SymKind::Local || kv.second.kind == SymKind::Param
            || kv.second.kind == SymKind::TypeParam || kv.second.kind == SymKind::ComptimeParam) continue;
        const DefSite& d = kv.second;
        if (d.unit != unit) continue;
        out.push_back(SymbolInfo{ d.display, d.kind, d.range, d.selectionRange, d.container, uri, d.signature, d.params,
                                  d.returns, d.returnsPath, d.exported, d.typeParams, d.comptimeParams, d.implements,
                                  d.type, d.path, d.wire, d.hasValue, d.value });
    }
    std::sort(out.begin(), out.end(), [](const SymbolInfo& a, const SymbolInfo& b) {
        if (a.range.line != b.range.line) return a.range.line < b.range.line;
        return a.range.column < b.range.column;
    });
    return out;
}

// Semantic tokens for one file (M6 B2) — every indexed position in it that resolves to a known
// declaration, classified by that declaration's kind. A pure read off the already-built index: no
// re-analysis, no resolution replay, and `_positions[unit]` is ALREADY sorted by (line, column), which is
// exactly the order the protocol's delta encoding wants.
//
// Unlike find-references this does NOT filter out prelude/std targets. A def-site with `unit == nullptr`
// is one the project does not own — which is the right reason to refuse to RENAME it, and the wrong reason
// to refuse to COLOUR it. `DynamicArray` should look like a type wherever it appears.
//
// Four properties of `_positions` make the filtering below load-bearing rather than defensive:
//
//   1. It contains DUPLICATE and potentially OVERLAPPING ranges. The dedup in buildPositions is keyed on
//      `IdentifierNode*`, but decl-name entries are pushed with `id == nullptr` and so never enter that
//      set; the known collision (a type declaring a `ctor`, whose implicit result type resolves through
//      the class's own decl identifier) is filtered only in `_refIndex`, not here. The protocol FORBIDS
//      overlapping tokens, so a token that starts before the previous one ended is dropped outright —
//      which subsumes exact duplicates.
//   2. `selectionRange` can be MULTI-LINE when a decl has no name identifier and falls back to the whole
//      node's span. A token cannot span lines, so those are dropped.
//   3. `endLine`/`endColumn == 0` means UNKNOWN, not "column zero". Length then comes from the
//      identifier's own text, and the entry is dropped if even that is unavailable — guessing a length
//      would mis-colour a range the editor then can't correct.
//   4. An EMPTY `declKey` means the name resolved to nothing (a builtin like `int32`, or an unresolved
//      identifier). Emitting nothing lets the TextMate layer underneath colour it, which for a builtin is
//      already correct.
std::vector<SemanticToken> CEmitter::semanticTokensFor(const std::string& uri) const
{
    std::vector<SemanticToken> out;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return out;
    auto it = _positions.find(unit);
    if (it == _positions.end()) return out;

    int lastLine = -1, lastEnd = -1;
    for (const auto& e : it->second) {
        if (e.declKey.empty()) continue;                                   // (4)
        if (!e.receiver.empty()) continue;                                 // `this`: a keyword, coloured as one
        // A BUILT-IN is a reserved WORD, and every grammar already colours it as one. Giving it a
        // semantic token would OVERRIDE that with `struct`/`method`, so `int32` would stop looking like
        // a keyword and start looking like a type someone declared — a downgrade the moment
        // prelude/builtin.kama gave these names a def-site to be found through. The rule for prelude and
        // std is the opposite and stays: those ARE declarations, and the resolver knows more about them
        // than a regex can.
        if (e.declKey.compare(0, 8, "builtin:") == 0) continue;
        auto d = _defSites.find(e.declKey);
        if (d == _defSites.end()) continue;
        const SrcRange& r = e.range;
        if (r.line <= 0 || r.column < 0) continue;
        if (r.endLine != 0 && r.endLine != r.line) continue;               // (2)

        int len = (r.endLine == r.line && r.endColumn > r.column) ? r.endColumn - r.column
                : (e.id && e.id->value)                           ? (int)e.id->value->size()
                : 0;                                                       // (3)
        if (len <= 0) continue;
        if (r.line == lastLine && r.column < lastEnd) continue;            // (1)

        out.push_back(SemanticToken{ r.line, r.column, len, d->second.kind, e.isDeclName });
        lastLine = r.line;
        lastEnd  = r.column + len;
    }
    return out;
}

// Project-wide symbol search (M3.5) — documentSymbols without the single-unit filter, so every symbol
// carries its own `uri`. Name matching only: restricting the result to the PROJECT (this index also holds
// std and dependency units, which a project symbol picker must not offer) is the driver seam's job, since
// deciding whether a path is inside a directory needs real-path resolution the facade has no business
// owning. Sorted by file then position; the caller caps.
std::vector<SymbolInfo> CEmitter::workspaceSymbols(const std::string& query) const
{
    std::vector<SymbolInfo> out;
    std::string needle;
    for (char c : query) needle += (char)tolower((unsigned char)c);

    for (auto& kv : _defSites) {
        const DefSite& d = kv.second;
        if (d.kind == SymKind::Local || d.kind == SymKind::Param                // as in the outline: noise
            || d.kind == SymKind::TypeParam || d.kind == SymKind::ComptimeParam) continue;
        if (!d.unit || !d.unit->name) continue;                               // prelude / builtin
        if (!needle.empty()) {
            std::string hay;
            for (char c : d.display) hay += (char)tolower((unsigned char)c);
            if (hay.find(needle) == std::string::npos) continue;
        }
        out.push_back(SymbolInfo{ d.display, d.kind, d.range, d.selectionRange, d.container, *d.unit->name, d.signature,
                                  d.params, d.returns, d.returnsPath, d.exported, d.typeParams, d.comptimeParams,
                                  d.implements, d.type, d.path, d.wire, d.hasValue, d.value });
    }
    std::sort(out.begin(), out.end(), [](const SymbolInfo& a, const SymbolInfo& b) {
        if (a.uri != b.uri) return a.uri < b.uri;
        if (a.range.line != b.range.line) return a.range.line < b.range.line;
        return a.range.column < b.range.column;
    });
    return out;
}

// Diagnostics for one file. Single-program M0: filter the accumulated semantic diagnostics by file. (Parse
// diagnostics live on CodeGenContext and are merged by the driver/server, which owns both streams.)
std::vector<Diagnostic> CEmitter::diagnosticsFor(const std::string& uri) const
{
    std::vector<Diagnostic> out;
    for (auto& d : _diagnostics) if (d.file == uri) out.push_back(d);
    return out;
}

// ---- M4.1: the semantic layer — member completion after `.` ---------------------------------------------
//
// Three pieces: find the callable the cursor is in, collect the bindings it declares (with their declared
// TYPE nodes — the one thing no recorded state retains), and walk a canonicalized receiver path to a class
// key whose members can be listed.
//
// Everything here avoids `cType`, whose `unsupported()` side effect would land a phantom diagnostic on the
// very file the editor is showing. That rules out the three helpers the kickoff brief proposed reusing:
// `exprClass` (calls cType on six paths, and reads `_localTypes`, which is cleared at every function entry
// and after analyze() holds the LAST emitted function's locals), `isTypeReceiver` (calls both), and
// `canAccess` (calls unsupported() on denial and decides from `_currentClass`/`_currentFunc`, both dead).
// The substitutes are `mangleElem` — the exact "type node -> mangled key" function, generic instances
// included — plus `findMethod` / `findFieldOwner` for the inheritance walks, each verified clean.

std::string CEmitter::classKeyOfName(const SharedIdentifier& name)
{
    if (!name || !name->value) return "";
    std::string key = resolveUserName(*name->value, name->qualifier);   // site=nullptr => records nothing
    if (_classes.count(key) || _genericTypes.count(key) || _interfaces.count(key)
        || _genericContracts.count(key) || _enums.count(key)) return key;
    return "";
}

CEmitter::QueryCtx CEmitter::enclosingCallable(const CompilationUnit* unit, int line, int col)
{
    QueryCtx qc;
    qc.unit = unit;
    if (!unit || !unit->codeDeclarationList) return qc;
    auto holds = [&](const ASTNode* n) { return n && rangeOfNode(n).contains(line, col); };
    auto take = [&](SharedParameterList ps, SharedBlock body, const SharedIdentifier& nm) {
        qc.params = ps; qc.body = body;
        if (!nm || !nm->value) return;
        qc.funcName = *nm->value;
        // ...and the key a `friend` grant is recorded under, which is the C name. A member's comes from
        // its own type (`qc.typeKey` is filled before the member walk reaches here, and a generic type's
        // methods live on the template); a free function's from the function table.
        if (!qc.typeKey.empty()) {
            const std::map<std::string, MethodInfo>* ms = nullptr;
            auto c = _classes.find(qc.typeKey);
            if (c != _classes.end()) ms = &c->second.methods;
            else { auto t = _genericTypes.find(qc.typeKey); if (t != _genericTypes.end()) ms = &t->second.methods; }
            if (ms) { auto mi = ms->find(qc.funcName); if (mi != ms->end()) qc.funcKey = mi->second.cName; }
        } else {
            auto f = _funcs.find(resolveFunc(qc.funcName, nm->qualifier));
            if (f != _funcs.end()) qc.funcKey = f->second.cName;
        }
    };
    auto takeBounds = [&](const SharedStringList& ps, const SharedBoundsList& bs) {
        if (!ps || !bs) return;
        for (size_t i = 0; i < ps->size() && i < bs->size(); ++i)
            if ((*ps)[i] && (*bs)[i]) qc.typeParamBounds[*(*ps)[i]] = (*bs)[i];
    };
    for (auto& d : *unit->codeDeclarationList) {
        if (!d || !holds(d.get())) continue;
        if (auto* fn = dynamic_cast<FunctionDeclarationNode*>(d.get())) {
            take(fn->parameters, fn->block, fn->name);
            takeBounds(fn->typeParams, fn->typeBounds);
            return qc;
        }
        ClassMemberDeclarationList* members = nullptr;
        if (auto* cd = dynamic_cast<ClassDeclarationNode*>(d.get())) {
            qc.typeKey = classKeyOfName(cd->name);
            takeBounds(cd->typeParams, cd->typeBounds);
            members = cd->members.get();
        } else if (auto* ii = dynamic_cast<AdapterNode*>(d.get())) {
            // `type adapter <T1, T2> implements C { … <T1> { … } … }`. The enclosing type has no
            // ClassDeclarationNode here at all, and the block has N targets but only ONE source span, so
            // the key is the FIRST target by definition — there is no cursor position that could pick
            // between them. (Every scalar target keys to "".)
            if (ii->targets && !ii->targets->empty()) qc.typeKey = classKeyOfName((*ii->targets)[0]);
            members = ii->members.get();
            // A member lives EITHER in the shared body or in a specialization section, so find the list
            // that actually holds the cursor before the member loop below walks it.
            if (ii->sections)
                for (auto& sec : *ii->sections) {
                    if (!sec || !sec->members) continue;
                    for (auto& m : *sec->members)
                        if (m && holds(m.get())) { members = sec->members.get(); break; }
                }
        }
        if (!members) return qc;
        for (auto& m : *members) {
            if (!m || !holds(m.get())) continue;
            if (auto* me = dynamic_cast<ClassMethodDeclarationNode*>(m.get()))
                take(me->params, me->body, me->name);
            else if (auto* ct = dynamic_cast<ClassConstructorDeclarationNode*>(m.get())) {
                if (ct->declarator) take(ct->declarator->params, ct->body, ct->declarator->constructorName);
            } else if (auto* dt = dynamic_cast<ClassDestructorDeclarationNode*>(m.get()))
                take(SharedParameterList(), dt->body, dt->destructorName);
            else if (auto* op = dynamic_cast<ClassOperatorDeclarationNode*>(m.get()))
                take(SharedParameterList(), op->body, SharedIdentifier());
            break;
        }
        return qc;   // inside the type but not inside a member body: typeKey alone is still worth having
    }
    return qc;
}

// The callable's parameters plus every binding it declares at or above `line`. A binding declared BELOW
// the cursor is not in scope at it; sibling scopes are deliberately NOT separated (see QueryBinding).
std::vector<CEmitter::QueryBinding> CEmitter::bindingsAt(const QueryCtx& qc, int line) const
{
    std::vector<QueryBinding> binds;
    if (qc.params) for (auto& p : *qc.params)
        if (p && p->identifier && p->identifier->value)
            binds.push_back(QueryBinding{ *p->identifier->value, p->type, p->identifier->line, true, "" });
    collectBindings(qc.body, binds);
    binds.erase(std::remove_if(binds.begin(), binds.end(),
                               [&](const QueryBinding& b) { return b.line > line; }), binds.end());
    return binds;
}

void CEmitter::collectBindings(SharedStatement s, std::vector<QueryBinding>& out, bool stmtOnly) const
{
    if (!s) return;
    ASTNode* n = s.get();
    auto add = [&](const SharedIdentifier& name, const SharedIdentifier& type) {
        if (name && name->value) out.push_back(QueryBinding{ *name->value, type, name->line, false });
    };
    if (auto* b = dynamic_cast<BlockNode*>(n)) {
        if (b->statements) for (auto& st : *b->statements) collectBindings(st, out, stmtOnly);
    } else if (auto* sc = dynamic_cast<ScopeNode*>(n)) {
        collectBindings(sc->body, out, stmtOnly);
    } else if (auto* i = dynamic_cast<IfNode*>(n)) {
        if (!stmtOnly) collectBindingsExpr(i->booleanExpression, out);
        collectBindings(i->ifStatement, out, stmtOnly);
        collectBindings(i->elseStatement, out, stmtOnly);
    } else if (auto* w = dynamic_cast<WhileNode*>(n)) {
        if (!stmtOnly) collectBindingsExpr(w->booleanExpression, out);
        collectBindings(w->whileStatement, out, stmtOnly);
    } else if (auto* dw = dynamic_cast<DoWhileNode*>(n)) {
        if (!stmtOnly) collectBindingsExpr(dw->booleanExpression, out);
        collectBindings(dw->doWhileStatement, out, stmtOnly);
    } else if (auto* f = dynamic_cast<ForNode*>(n)) {
        if (f->initializerStatements) for (auto& st : *f->initializerStatements) collectBindings(st, out, stmtOnly);
        if (!stmtOnly) collectBindingsExpr(f->booleanExpression, out);
        if (f->iteratorStatements) for (auto& st : *f->iteratorStatements) collectBindings(st, out, stmtOnly);
        collectBindings(f->body, out, stmtOnly);
    } else if (auto* fe = dynamic_cast<ForEachNode*>(n)) {
        add(fe->name, fe->type);
        if (!stmtOnly) collectBindingsExpr(fe->expression, out);
        collectBindings(fe->body, out, stmtOnly);
    } else if (auto* pf = dynamic_cast<ParallelForNode*>(n)) {
        add(pf->name, pf->type);
        if (!stmtOnly) { collectBindingsExpr(pf->expression, out); collectBindingsExpr(pf->chunks, out);
                         collectBindingsExpr(pf->stack, out); }
        collectBindings(pf->body, out, stmtOnly);
    } else if (auto* bn = dynamic_cast<BorrowNode*>(n)) {
        // A `borrow` alias carries NO declared type — it is inferred from the host's `.view()` return —
        // so it registers with a null type node rather than a synthesized one.
        if (bn->bindings) for (auto& b : *bn->bindings) if (b) {
            add(b->alias, nullptr);
            if (!stmtOnly) collectBindingsExpr(b->host, out);
        }
        collectBindings(bn->body, out, stmtOnly);
    } else if (auto* lv = dynamic_cast<LocalVariableDeclaration*>(n)) {
        if (lv->variables) for (auto& d : *lv->variables) if (d) {
            add(d->name, lv->type);
            if (!stmtOnly) collectBindingsExpr(d->initializer, out);
        }
    } else if (auto* cl = dynamic_cast<ConstLocalVariableDeclaration*>(n)) {
        if (cl->variables) for (auto& d : *cl->variables) if (d) {
            add(d->name, cl->type);
            if (!stmtOnly) collectBindingsExpr(d->initializer, out);
        }
    } else if (auto* r = dynamic_cast<ReturnNode*>(n)) {
        if (!stmtOnly) collectBindingsExpr(r->expression, out);
    } else if (dynamic_cast<ExpressionStatementNode*>(n)) {
        // Assignment / invocation / object-creation / match / isolate in statement position: all of these
        // are BOTH an ExpressionNode and a StatementNode, so re-enter through the expression side.
        if (!stmtOnly) collectBindingsExpr(std::dynamic_pointer_cast<ExpressionNode>(s), out);
    }
}

// The expression half exists for ONE reason: a `match` in expression position (`int32 x = match (o) { … };`)
// whose arms bind payloads and may open blocks. Mirrors scanExprForCollections' composite set so a match
// nested inside an assignment, a call argument or a ternary is still reached.
void CEmitter::collectBindingsExpr(SharedExpression e, std::vector<QueryBinding>& out) const
{
    if (!e) return;
    ASTNode* n = e.get();
    if (auto* mm = dynamic_cast<MatchNode*>(n)) {
        collectBindingsExpr(mm->subject, out);
        // A payload binding's TYPE comes from the subject's variant case. The subject is a plain local in
        // the overwhelming majority of matches, and that is the only shape resolved here — anything more
        // would be re-implementing exprClass, which this file exists to avoid. An unresolved binding still
        // completes as a NAME; only `binding.` cannot resolve.
        std::string subjKey;
        if (auto* sid = dynamic_cast<IdentifierNode*>(mm->subject.get()))
            if (sid->value && (!sid->qualifier || sid->qualifier->empty()))
                for (auto it = out.rbegin(); it != out.rend(); ++it)
                    if (it->name == *sid->value) {
                        subjKey = const_cast<CEmitter*>(this)->classOfTypeNodeIn(it->ownerKey, it->type);
                        break;
                    }
        const ClassInfo* subj = nullptr;
        { auto c = _classes.find(subjKey); if (c != _classes.end()) subj = &c->second; }
        if (mm->arms) for (auto& a : *mm->arms) if (a) {
            if (a->bindingIds) {
                const std::vector<FieldInfo>* payload = nullptr;
                if (subj && a->variantName)
                    for (auto& vc : subj->variants) if (vc.name == *a->variantName) { payload = &vc.payload; break; }
                for (size_t i = 0; i < a->bindingIds->size(); ++i) {
                    const SharedIdentifier& id = (*a->bindingIds)[i];
                    if (!id || !id->value) continue;
                    SharedIdentifier ty = (payload && i < payload->size()) ? (*payload)[i].type : SharedIdentifier();
                    out.push_back(QueryBinding{ *id->value, ty, id->line, false, subjKey });
                }
            }
            collectBindingsExpr(a->body, out);
            collectBindings(a->block, out);
        }
        return;
    }
    if (auto* as = dynamic_cast<AssignmentNode*>(n)) {
        collectBindingsExpr(as->unaryExpression, out); collectBindingsExpr(as->expression, out);
    } else if (auto* b = dynamic_cast<BinaryExpressionNode*>(n)) {
        collectBindingsExpr(b->LHS, out); collectBindingsExpr(b->RHS, out);
    } else if (auto* l = dynamic_cast<LogicalAndOrNode*>(n)) {
        collectBindingsExpr(l->LHS, out); collectBindingsExpr(l->RHS, out);
    } else if (auto* t = dynamic_cast<TernaryExpressionNode*>(n)) {
        collectBindingsExpr(t->condition, out); collectBindingsExpr(t->LHS, out); collectBindingsExpr(t->RHS, out);
    } else if (auto* inv = dynamic_cast<InvocationNode*>(n)) {
        collectBindingsExpr(inv->expression, out);
        if (inv->args) for (auto& a : *inv->args) if (a) collectBindingsExpr(a->expression, out);
    } else if (auto* oc = dynamic_cast<ObjectCreationNode*>(n)) {
        if (oc->args) for (auto& a : *oc->args) if (a) collectBindingsExpr(a->expression, out);
        collectBindingsExpr(oc->value, out);   // `new give v` (KR-470)
    } else if (auto* ea = dynamic_cast<ElementAccessNode*>(n)) {
        collectBindingsExpr(ea->expression, out);
        if (ea->expressionlist) for (auto& x : *ea->expressionlist) collectBindingsExpr(x, out);
    } else if (auto* ma = dynamic_cast<MemberAccessNode*>(n)) {
        collectBindingsExpr(ma->expression, out);
    } else if (auto* c = dynamic_cast<CastNode*>(n)) {
        collectBindingsExpr(c->unaryExpression, out);
    } else if (auto* ad = dynamic_cast<AsDowncastNode*>(n)) {
        collectBindingsExpr(ad->operand, out);
    } else if (auto* su = dynamic_cast<SimpleUnaryExpressionNode*>(n)) {
        collectBindingsExpr(su->expression, out);
    } else if (auto* pe = dynamic_cast<PreIncrDecrNode*>(n)) {
        collectBindingsExpr(pe->expression, out);
    } else if (auto* po = dynamic_cast<PostIncrDecrNode*>(n)) {
        collectBindingsExpr(po->expression, out);
    } else if (auto* al = dynamic_cast<ArrayLiteralNode*>(n)) {
        if (al->elements) for (auto& x : *al->elements) collectBindingsExpr(x, out);
        collectBindingsExpr(al->fillValue, out);
    }
}

// ---- type resolution, cType-free -------------------------------------------------------------------------

// Point `_nsCtx` (and, for a generic instance, `_typeSubst`) at the context in which `ownerKey`'s member
// declarations were written, so their type spellings resolve the way emission resolves them. Callers must
// hold a QueryScope; this only installs.
void CEmitter::installOwnerScope(const std::string& ownerKey)
{
    if (ownerKey.empty()) return;
    auto ic = _genericTypeInstCtx.find(ownerKey);
    if (ic != _genericTypeInstCtx.end()) _nsCtx = ic->second;
    else {
        auto c = _classes.find(ownerKey);
        if (c != _classes.end()) { _nsCtx.scope = c->second.scope; _nsCtx.usings = c->second.usings;
                                   _nsCtx.symbolAliases = c->second.symbolAliases; }
        else {
            auto i = _interfaces.find(ownerKey);
            if (i != _interfaces.end()) { _nsCtx.scope = i->second.scope; _nsCtx.usings = i->second.usings;
                                          _nsCtx.symbolAliases = i->second.symbolAliases; }
        }
    }
    // A generic INSTANCE stores its members with the TEMPLATE's type spellings (`T`), resolved at emit
    // under `_typeSubst`. mangleElem already consults that map, so binding it here is all it takes.
    auto gi = _genericTypeInsts.find(ownerKey);
    if (gi == _genericTypeInsts.end()) return;
    auto ps = _genericTypeParams.find(gi->second.templateKey);
    if (ps == _genericTypeParams.end()) return;
    _typeSubst.clear();
    for (size_t i = 0; i < ps->second.size() && i < gi->second.typeArgs.size(); ++i)
        if (gi->second.typeArgs[i]) _typeSubst[ps->second[i]] = gi->second.typeArgs[i];
}

std::string CEmitter::classOfTypeNodeIn(const std::string& ownerKey, SharedIdentifier t)
{
    if (!t) return "";
    QueryScope guard(this);
    installOwnerScope(ownerKey);
    std::string key = mangleElem(t);            // resolveUserName inside passes site=nullptr: records nothing
    if (_classes.count(key) || _interfaces.count(key) || _genericTypes.count(key)
        || _genericContracts.count(key) || _enums.count(key)) return key;
    return "";
}

std::string CEmitter::spellTypeIn(const std::string& ownerKey, const SharedIdentifier& t)
{
    if (!t) return "";
    QueryScope guard(this);
    installOwnerScope(ownerKey);
    // Recursive so a nested generic reads as it was written. A bare type-param bound by the instance
    // substitution spells its concrete argument, which is what the reader of `detail` wants to see.
    std::function<std::string(const SharedIdentifier&)> spell = [&](const SharedIdentifier& id) -> std::string {
        if (!id) return "";
        if (isConstTypeArg(id)) return "const " + spell(id->genericArg);   // KR-532: `View<const X>`
        switch (id->builtInVal) {
            case IDENTIFIER_STRING_VAL:  return "string";
            case IDENTIFIER_INT8_VAL:    return "int8";
            case IDENTIFIER_INT16_VAL:   return "int16";
            case IDENTIFIER_INT32_VAL:   return "int32";
            case IDENTIFIER_INT64_VAL:   return "int64";
            case IDENTIFIER_UINT8_VAL:   return "uint8";
            case IDENTIFIER_UINT16_VAL:  return "uint16";
            case IDENTIFIER_UINT32_VAL:  return "uint32";
            case IDENTIFIER_UINT64_VAL:  return "uint64";
            case IDENTIFIER_BOOL_VAL:    return "bool";
            case IDENTIFIER_FLOAT32_VAL: return "float32";
            case IDENTIFIER_FLOAT64_VAL: return "float64";
            case IDENTIFIER_ISIZE_VAL:   return "isize";
            case IDENTIFIER_USIZE_VAL:   return "usize";
            case IDENTIFIER_CCHAR_VAL:   return "cchar";
            case IDENTIFIER_CLONG_VAL:   return "clong";
            case IDENTIFIER_CULONG_VAL:  return "culong";
            default: break;
        }
        if (!id->value) return "";
        if (!id->genericArg && !id->genericArgs) {
            auto s = _typeSubst.find(*id->value);
            if (s != _typeSubst.end()) return spell(s->second);
        }
        // An INTRINSIC member's type node is synthesized from an already-mangled name (a smart pointer's
        // `deref` returns `ns__Node`); a user-written node holds the source spelling and has no `__`, so
        // stripping the namespace prefix is a no-op there. Same convention as buildDefSites' bareOf.
        // An instance's key reads by its markers (KR-319): `ns__Box__kama_of__int32__kama_end` is `Box<int32>`.
        std::function<std::string(const std::string&)> leaf = [&](const std::string& k) {
            std::string tmpl, rest; std::vector<std::string> args;
            if (splitInstance(k, tmpl, args, rest)) {
                std::string s = leaf(tmpl) + "<";
                for (size_t i = 0; i < args.size(); ++i) s += (i ? ", " : "") + leaf(args[i]);
                return s + ">";
            }
            size_t sep = k.rfind("__");
            return sep == std::string::npos ? k : k.substr(sep + 2);
        };
        std::string out = leaf(*id->value);
        if (id->genericArgs && !id->genericArgs->empty()) {
            out += "<";
            for (size_t i = 0; i < id->genericArgs->size(); ++i) out += (i ? ", " : "") + spell((*id->genericArgs)[i]);
            out += ">";
        } else if (id->genericArg) {
            out += "<" + spell(id->genericArg) + ">";
        }
        return out;
    };
    return spell(t);
}

// ---- receiver path -> class key --------------------------------------------------------------------------

namespace {
// Split a canonicalized path into (separator, segment) pairs. The first pair's separator is "".
struct PathSeg { std::string sep, name, suffix; };   // suffix is "()" / "[]" / ""
std::vector<PathSeg> splitPath(const std::string& path)
{
    std::vector<PathSeg> segs;
    size_t i = 0;
    std::string sep;
    while (i < path.size()) {
        size_t b = i;
        while (i < path.size() && (isalnum((unsigned char)path[i]) || path[i] == '_')) ++i;
        PathSeg s; s.sep = sep; s.name = path.substr(b, i - b);
        while (i + 1 < path.size() && (path[i] == '(' || path[i] == '[')) { s.suffix += path.substr(i, 2); i += 2; }
        segs.push_back(s);
        if (i + 1 < path.size() && path[i] == ':' && path[i + 1] == ':') { sep = "::"; i += 2; }
        else if (i < path.size() && path[i] == '.')                     { sep = ".";  i += 1; }
        else break;
    }
    return segs;
}
}  // namespace

std::string CEmitter::classOfPath(const QueryCtx& qc, const std::vector<QueryBinding>& binds,
                                  const std::string& path, bool& isType)
{
    isType = false;
    std::vector<PathSeg> segs = splitPath(path);
    if (segs.empty() || segs[0].name.empty()) return "";

    // ---- head ----
    // The head NAME is resolved independently of its suffixes: `cells[0]` still starts from the local
    // `cells`. Only a leading `()` on a name that is not a binding means "call the free function".
    std::string cur;
    const PathSeg& h = segs[0];
    size_t sfx = 0;                                  // first suffix pair not yet applied
    if (h.name == "this") {
        cur = qc.typeKey;
    } else {
        // A live binding WINS over a same-spelled type — the precedence isTypeReceiver uses. Last match
        // wins so a later declaration in a sibling scope beats an earlier one.
        for (auto it = binds.rbegin(); it != binds.rend(); ++it)
            if (it->name == h.name) { cur = classOfTypeNodeIn(it->ownerKey, it->type);
                                     cur = boundOfTypeParam(qc, it->type, cur); break; }
        if (cur.empty() && h.suffix.compare(0, 2, "()") == 0) {
            // A free-function call. Take the RETURN TYPE NODE off the signature rather than its retCType
            // string: the node re-mangles cleanly, the C string would have to be reverse-engineered.
            auto f = _funcs.find(resolveFunc(h.name, nullptr));
            if (f != _funcs.end() && f->second.node) {
                cur = classOfTypeNodeIn("", f->second.node->returnType);
                sfx = 2;                             // the `()` was the call itself
            }
        }
        if (cur.empty()) {
            std::string k = resolveUserName(h.name, nullptr);
            if (_classes.count(k) || _interfaces.count(k) || _enums.count(k)
                || _genericTypes.count(k) || _genericContracts.count(k)) {
                cur = k;
                isType = h.suffix.empty();           // `Point.` offers ctors; `Point().` would not be a type
            }
        }
    }
    if (cur.empty()) return "";
    if (!cur.empty() && sfx < h.suffix.size()) cur = stepMemberType(qc, cur, "", h.suffix.substr(sfx));

    // ---- tail ----
    for (size_t i = 1; i < segs.size() && !cur.empty(); ++i) {
        isType = false;                       // only the HEAD can be a type; `Type.member` does not chain
        cur = stepMemberType(qc, cur, segs[i].name, segs[i].suffix);
    }
    return cur;
}

// A receiver typed by a bare type-param (`fn f<T: Drawable>(T x) { x.| }`) has no concrete class — `T` is in
// no table. Its BOUND contract is the only thing that can answer, and `linkContracts()` has already merged
// every parent `refines` into the contract's method list. Returns `fallback` unchanged when `t` is not an
// in-scope type-param, so the ordinary path is untouched.
std::string CEmitter::boundOfTypeParam(const QueryCtx& qc, const SharedIdentifier& t, const std::string& fallback)
{
    if (!fallback.empty() || !t || !t->value || t->genericArg || t->genericArgs) return fallback;
    auto b = qc.typeParamBounds.find(*t->value);
    if (b == qc.typeParamBounds.end() || !b->second) return fallback;
    for (auto& bound : *b->second) {
        if (!bound || !bound->value) continue;
        std::string k = resolveUserName(*bound->value, bound->qualifier);
        if (_interfaces.count(k) || _genericContracts.count(k)) return k;
    }
    return fallback;
}

// One step along a receiver path: the member `name` of `cls`, followed by whatever `()` / `[]` suffixes that
// segment carried. Whether the segment is CALLED decides field-vs-method precedence, and it genuinely
// matters: a type may carry both spellings (std::process::Command has a `args` field AND an `args` method),
// and `this.args.add(…)` names the field. Auto-derefs a smart pointer or a user `Deref<T>` when the member
// is not found directly, mirroring emitDispatch's fallback.
std::string CEmitter::stepMemberType(const QueryCtx& qc, const std::string& cls, const std::string& name,
                                     const std::string& suffix)
{
    std::string cur = cls;
    size_t p = 0;
    if (!name.empty()) {
        bool called = suffix.compare(0, 2, "()") == 0;
        cur = memberTypeOf(qc, cur, name, called);
        if (called) p = 2;                                    // that `()` WAS the call
    }
    // Remaining suffixes. A `()` here applied to no name (`f()()`) leaves the value as it is; only `[]`
    // steps to an element type.
    for (; !cur.empty() && p + 1 < suffix.size(); p += 2)
        if (suffix.compare(p, 2, "[]") == 0) cur = elementTypeOf(cur);
    return cur;
}

// The type of `cls`'s member `name`. `preferMethod` reflects whether the source called it. A member of a handle that the
// site `qc` may not name is passed for the object's of that name, as the compiler passes it (fieldOnWrapper,
// methodPastWrapper): `w.twin().` on a `Deref` wrapper with a private `twin` completes the object's `twin()` result,
// and completed the wrapper's through 0.9.1272 (KR-663).
std::string CEmitter::memberTypeOf(const QueryCtx& qc, const std::string& cls, const std::string& name, bool preferMethod)
{
    auto ci = _classes.find(cls);
    if (ci == _classes.end()) return "";
    ClassInfo* c = &ci->second;
    const std::string pointee = derefTargetForQuery(cls);
    auto pc = pointee.empty() || pointee == cls ? _classes.end() : _classes.find(pointee);
    if (pc != _classes.end()) {
        auto fieldOf = [&](ClassInfo* k, ClassInfo*& owner) -> const FieldInfo* {
            for (ClassInfo* fo = k; fo; fo = fo->base)
                for (auto& f : fo->fields) if (f.name == name) { owner = fo; return &f; }
            return nullptr;
        };
        ClassInfo* o = nullptr;
        bool past = false;
        MethodInfo* m = (preferMethod || !fieldOf(c, o)) ? findMethod(c, name, &o) : nullptr;
        if (m && o) past = !visibleFrom(o, m->visibility, name, qc) && queryFurtherHas(cls, name, /*method=*/true);
        else if (const FieldInfo* f = fieldOf(c, o)) past = !visibleFrom(o, f->visibility, name, qc) && queryFurtherHas(cls, name, false);
        if (past) return memberTypeOf(qc, pointee, name, preferMethod);
    }
    auto asMethod = [&]() -> std::string {
        ClassInfo* owner = nullptr;
        MethodInfo* mi = findMethod(c, name, &owner);
        return (mi && owner) ? classOfTypeNodeIn(owner->name, mi->returnType) : "";
    };
    auto asField = [&]() -> std::string {
        // Walk `fields` rather than findFieldOwner: same base chain, but one list instead of two, and the
        // list is the one addMembers offers from — so what completes is what resolves.
        for (ClassInfo* fo = c; fo; fo = fo->base)
            for (auto& f : fo->fields) if (f.name == name) return classOfTypeNodeIn(fo->name, f.type);
        return "";
    };
    std::string hit = preferMethod ? asMethod() : asField();
    if (hit.empty()) hit = preferMethod ? asField() : asMethod();
    if (!hit.empty()) return hit;
    return pointee.empty() ? "" : memberTypeOf(qc, pointee, name, preferMethod);
}

// The element type behind `coll[i]`.
std::string CEmitter::elementTypeOf(const std::string& cls)
{
    auto ci = _classes.find(cls);
    if (ci == _classes.end()) return "";
    ClassInfo* c = &ci->second;
    if (c->isIntrinsicColl && !c->collElemClass.empty()) return c->collElemClass;
    ClassInfo* owner = nullptr;
    MethodInfo* op = findMethod(c, "kama_op_index", &owner);      // `a[i]` is registered under this name,
    if (!op) op = findMethod(c, "kama_op_index__const", &owner);  // ...or its `const ref` twin under this one
    if (op && owner) return classOfTypeNodeIn(owner->name, op->returnType);
    std::string pointee = derefTargetForQuery(cls);
    return pointee.empty() ? "" : elementTypeOf(pointee);
}

// Does a type past `cls` on its deref chain have a member `name` (a method when `method`), at any visibility? Whether a
// member of a handle the site may not name is passed for one further on: the compiler's rule (memberHolder). Through
// 0.9.1274 only the next type was asked, so completion and signature help after `a.` answered `A`'s private `peek`
// where the program calls `Counter`'s, two steps in (KR-664). Bounded by a visited set, as resolveCallee's walk is.
bool CEmitter::queryFurtherHas(const std::string& cls, const std::string& name, bool method)
{
    std::set<std::string> seen{ cls };
    for (std::string t = derefTargetForQuery(cls); !t.empty() && seen.insert(t).second; t = derefTargetForQuery(t)) {
        auto k = _classes.find(t);
        if (k == _classes.end()) return false;
        if (method) { if (findMethod(&k->second, name, nullptr)) return true; continue; }
        for (ClassInfo* fo = &k->second; fo; fo = fo->base)
            for (auto& f : fo->fields) if (f.name == name) return true;
    }
    return false;
}

// The pointee of a smart pointer or a user `Deref<T>`, "" if `cls` is neither. The cType-free counterpart of
// derefTarget, which resolves through cTypeInInstance.
std::string CEmitter::derefTargetForQuery(const std::string& cls)
{
    auto it = _classes.find(cls);
    if (it == _classes.end()) return "";
    ClassInfo& c = it->second;
    if (c.isIntrinsicColl && (c.collKind == CollKind::Owned || c.collKind == CollKind::Shared
                              || c.collKind == CollKind::Weak || c.collKind == CollKind::Bindable))
        return c.collElemClass;
    if (_derefContract.empty()) return "";
    for (auto& ifn : c.interfaces) {
        auto ii = _interfaces.find(ifn);
        if (ii == _interfaces.end() || !ii->second.isGenericInst || ii->second.templateKey != _derefContract)
            continue;
        ClassInfo* owner = nullptr;
        MethodInfo* mi = findMethod(&c, "deref", &owner);
        if (mi && owner) return classOfTypeNodeIn(owner->name, mi->returnType);
    }
    return "";
}

// ---- member listing --------------------------------------------------------------------------------------

bool CEmitter::visibleFrom(const ClassInfo* owner, Visibility vis, const std::string& member,
                           const QueryCtx& qc) const
{
    if (vis == Visibility::Public || !owner) return true;
    const ClassInfo* from = nullptr;
    // BOTH tables, as `QueryCtx::typeKey` says it may name either: a cursor inside a generic type's body
    // has the TEMPLATE key, which `_classes` never holds, so `from` came back null and a private member
    // was invisible in completion inside its own type — the answer the compiler gives one line away being
    // "yes, it is the owner". The twin of the friend gap below, and the same table omission.
    { auto f = _classes.find(qc.typeKey); if (f != _classes.end()) from = &f->second;
      else { auto t = _genericTypes.find(qc.typeKey); if (t != _genericTypes.end()) from = &t->second; } }
    if (vis == Visibility::Protected) {
        for (const ClassInfo* c = from; c; c = c->base) if (c == owner) return true;
        return false;
    }
    if (from == owner) return true;
    // This is the non-throwing twin of canAccess, and row 9 was a twin predicate that had drifted, so the
    // two answers have to agree. They do here, with one deliberate difference about generics stated below.
    for (auto& g : owner->friendGrants) {                       // an owner-granted `friend`
        if (!g.members.empty() && !g.members.count(member)) continue;
        if (g.accessorIsTemplate) {
            // The accessor is a generic type, and the emitter matches only the CORRESPONDING instance.
            // Here the cursor is inside a DECLARATION, so `from` is the template itself and no instance
            // is in play — correspondence cannot be judged from here, and does not need to be: the
            // author is writing the body of the instance where the grant DOES hold, and the compiler
            // judges each instance. Being permissive is also the safe direction for completion, which
            // advises rather than decides.
            if (!from) continue;
            std::string fromTmpl = from->name;
            auto cf = _genericTypeInstOf.find(from->name);
            if (cf != _genericTypeInstOf.end()) fromTmpl = cf->second;
            if (fromTmpl != g.accessor) continue;
            if (g.accessorMethod.empty()) return true;          // `friend Tree[m]` — any of its bodies
            auto mi = from->methods.find(g.accessorMethod);     // `friend Tree::m[x]` — only that one
            if (mi != from->methods.end() && !qc.funcKey.empty() && qc.funcKey == mi->second.cName) return true;
            continue;
        }
        if (g.accessorIsClass) { if (from && from->name == g.accessor) return true; }
        // A function or method accessor is recorded as a C NAME (resolveFriends keeps `FuncSig::cName` /
        // `MethodInfo::cName`, which is what `_currentFunc` holds on the emitter's side). Comparing the
        // KAMA name here answered no for every one of them: measured on tests/friend_grant, where the
        // class-form grant offered `balance` in completion and both the free-function and `Type::method`
        // forms offered nothing at all, while the compiler accepts all three.
        //
        // A GENERIC free function (`g.accessorIsFnTemplate`) needs nothing extra here, and that is not an
        // omission. The emitter has to compute correspondence because `_currentFunc` is an INSTANCE
        // (`reader__int32`); a cursor is always inside the TEMPLATE's body, where `qc.funcKey` is the
        // template's own cName — exactly what the grant recorded — so this comparison already answers yes.
        // It is permissive in the same direction, and for the same reason, as the template-accessor arm
        // above: no instance is in play at a declaration, and completion advises rather than decides.
        else if (!qc.funcKey.empty() && qc.funcKey == g.accessor) return true;
    }
    return false;
}

void CEmitter::addMembers(const std::string& clsKey, bool wantStatic, const QueryCtx& qc,
                          std::vector<CompletionItem>& out)
{
    auto found = _classes.find(clsKey);
    if (found == _classes.end()) {
        // A CONTRACT receiver (a type-param bound, or a contract-typed value): `linkContracts()` has
        // already merged every parent `refines` into `methods`, so this IS the full slot set.
        auto ic = _interfaces.find(clsKey);
        if (ic == _interfaces.end()) return;
        for (auto& m : ic->second.methods) {
            if (m.isCtor != wantStatic) continue;
            std::string detail = "fn " + spellTypeIn(clsKey, m.returnType) + " " + m.name + "(";
            if (m.params) for (size_t i = 0; i < m.params->size(); ++i) {
                const auto& p = (*m.params)[i];
                if (!p || !p->identifier || !p->identifier->value) continue;
                detail += (i ? ", " : "") + labelled(*p->identifier->value, paramWords(p.get()), spellTypeIn(clsKey, p->type));
            }
            out.push_back(CompletionItem{ m.name, CompletionKind::Method, detail + ")", ic->second.name });
        }
        return;
    }

    std::set<std::string> seen;
    auto emit = [&](CompletionItem it) {
        if (seen.insert(it.label).second) out.push_back(std::move(it));
    };
    auto renderParams = [&](const std::string& ownerKey, const std::vector<ParamSig>& ps,
                            const SharedParameterList& nodes) {
        std::string s = "(";
        for (size_t i = 0; i < ps.size(); ++i) {
            s += (i ? ", " : "") + labelled(ps[i].name, paramWords(ps[i]),
                                            (nodes && i < nodes->size() && (*nodes)[i]) ? spellTypeIn(ownerKey, (*nodes)[i]->type)
                                                                                       : ps[i].className);
        }
        return s + ")";
    };

    for (ClassInfo* c = &found->second; c; c = c->base) {
        if (!wantStatic) for (auto& f : c->fields) {
            if (f.name.rfind("__", 0) == 0) continue;
            if (!visibleFrom(c, f.visibility, f.name, qc)) continue;
            emit(CompletionItem{ f.name, CompletionKind::Field, spellTypeIn(c->name, f.type), c->name });
        }
        for (auto& kv : c->methods) {
            const MethodInfo& m = kv.second;
            // Operators are not spellable as members; the synthesized serde/format bodies have no source
            // form a user would call. `of`/`zero` (isSynthBag) and the intrinsic collection ops ARE
            // user-callable and are exactly what a `.` on a collection should offer.
            if (m.isOperator || m.isSynthSer || m.isSynthDe || m.isSynthFormat || m.isSynthMerge) continue;
            if (kv.first.rfind("__", 0) == 0) continue;
            // An adapter's member is its contract's, kept under the contract's key (`Hashable::hash`): it is not the
            // type's own, and `x.` does not reach it (KR-370).
            if (kv.first.find("::") != std::string::npos) continue;
            bool isStaticish = m.isStatic || m.isCtor;
            if (isStaticish != wantStatic) continue;
            if (!visibleFrom(c, m.visibility, kv.first, qc)) continue;
            emit(CompletionItem{ kv.first, m.isCtor ? CompletionKind::Ctor : CompletionKind::Method,
                                 "fn " + spellTypeIn(c->name, m.returnType) + " " + kv.first
                                     + renderParams(c->name, m.params, m.node ? m.node->params : SharedParameterList()),
                                 c->name });
        }
        if (wantStatic) for (auto& kv : c->ctors) {
            if (!visibleFrom(c, kv.second.visibility, kv.first, qc)) continue;
            emit(CompletionItem{ kv.first, CompletionKind::Ctor,
                                 "ctor " + kv.first + renderParams(c->name, kv.second.params,
                                     kv.second.node && kv.second.node->declarator
                                         ? kv.second.node->declarator->params : SharedParameterList()),
                                 c->name });
        }
    }

    // A smart pointer or a user `Deref<T>` also offers the pointee's members, AFTER its own — strictly more
    // helpful than emitDispatch's either/or, and the wrapper-first order matches how dispatch resolves.
    std::string pointee = derefTargetForQuery(clsKey);
    if (!pointee.empty() && pointee != clsKey) {
        std::vector<CompletionItem> inner;
        addMembers(pointee, wantStatic, qc, inner);
        for (auto& it : inner) emit(std::move(it));
    }
}

// ---- M4.2: after `::` -------------------------------------------------------------------------------
//
// A `::` head is always a TYPE or a NAMESPACE — never a value (SPEC forbids it, and the emitter rejects it
// outright). So there are exactly two answers: the type's scope-level members (enum cases, statics, ctors,
// type-associated constants), or everything the namespace declares.

std::string CEmitter::resolvePathAsType(const std::string& path)
{
    std::vector<PathSeg> segs = splitPath(path);
    if (segs.empty() || segs.back().name.empty()) return "";
    auto qual = std::make_shared<StringList>();
    for (size_t i = 0; i + 1 < segs.size(); ++i) qual->push_back(std::make_shared<std::string>(segs[i].name));
    std::string key = resolveUserName(segs.back().name, qual->empty() ? SharedStringList() : qual);
    if (_classes.count(key) || _enums.count(key) || _interfaces.count(key)
        || _genericTypes.count(key) || _genericContracts.count(key)) return key;
    return "";
}

void CEmitter::addScopeMembers(const std::string& key, const QueryCtx& qc, std::vector<CompletionItem>& out)
{
    // A plain enum keeps its members in _enums; a TAGGED enum becomes a variant ClassInfo and never reaches
    // that table, so both spellings have to be consulted. A generic variant template (`Optional`) keeps its
    // cases on the template shape, which _classes does not hold either.
    auto e = _enums.find(key);
    if (e != _enums.end())
        for (auto& m : e->second.members)
            out.push_back(CompletionItem{ m.name, CompletionKind::EnumMember, "", e->second.name });
    for (const std::map<std::string, ClassInfo>* tbl : { &_classes, &_genericTypes }) {
        auto c = tbl->find(key);
        if (c == tbl->end() || !c->second.isVariant) continue;
        for (auto& v : c->second.variants) {
            std::string detail;
            for (size_t i = 0; i < v.payload.size(); ++i)
                detail += (i ? ", " : "(") + v.payload[i].name + ": " + spellTypeIn(key, v.payload[i].type);
            out.push_back(CompletionItem{ v.name, CompletionKind::Variant,
                                          detail.empty() ? "" : detail + ")", c->second.name });
        }
        break;
    }
    // Type-associated `comptime fn`s, called `Type::name(…)` — beside the constants, since both read the same way.
    for (auto& kv : _comptimeMethods) {
        const ComptimeMethod& cm = kv.second;
        if (cm.owner != key || !cm.node || !cm.node->name || !cm.node->name->value) continue;
        const std::string& nm = *cm.node->name->value;
        const ClassInfo* owner = nullptr;
        { auto c = _classes.find(key); if (c != _classes.end()) owner = &c->second; }
        if (!visibleFrom(owner, cm.vis, nm, qc)) continue;
        out.push_back(CompletionItem{ nm, CompletionKind::ComptimeFn,
                                      comptimeFnDetail(key, cm.node->returnType, cm.node->params, nm), key });
    }
    // Type-associated `comptime` constants, read as `Type::NAME`.
    for (auto& kv : _typeConsts) {
        if (kv.second.owner != key) continue;
        size_t sep = kv.first.rfind("::");
        if (sep == std::string::npos) continue;
        std::string nm = kv.first.substr(sep + 2);
        const ClassInfo* owner = nullptr;
        { auto c = _classes.find(key); if (c != _classes.end()) owner = &c->second; }
        if (!visibleFrom(owner, kv.second.visibility, nm, qc)) continue;
        out.push_back(CompletionItem{ nm, CompletionKind::Constant, spellTypeIn(key, kv.second.type), key });
    }
    // Static methods and named constructors. A primitive or intrinsic-collection head carries its statics
    // through a `type adapter` conformance, which lives in a different table.
    if (_classes.count(key)) addMembers(key, /*wantStatic*/ true, qc, out);
    else if (ClassInfo* rt = implTargetInfo(key)) addMembers(rt->name, /*wantStatic*/ true, qc, out);
}

// `comptime fn int32 twice(n: int32)` — a completion's detail for a `comptime fn`, at either scope.
std::string CEmitter::comptimeFnDetail(const std::string& ownerKey, const SharedIdentifier& ret,
                                       const SharedParameterList& params, const std::string& name)
{
    std::string d = "comptime fn " + spellTypeIn(ownerKey, ret) + " " + name + "(";
    if (params) for (size_t i = 0; i < params->size(); ++i) {
        const auto& p = (*params)[i];
        if (!p || !p->identifier || !p->identifier->value) continue;
        d += (i ? ", " : "") + *p->identifier->value + ": " + spellTypeIn(ownerKey, p->type);
    }
    return d + ")";
}

// ---- M4.3: bare names ---------------------------------------------------------------------------------

// The bare spelling `key` would answer to at this cursor, or "" if it is unreachable from here. This is the
// exact inverse of resolveUserNameImpl's lookup order — the file's own scope, then each `using`d namespace,
// then the bare/global floor — and it is what keeps the list honest: `_classes` and `_funcs` span the entire
// import closure, thousands of entries, and a name that cannot be spelled here must not be offered.
// A remainder still containing `__` means the key sits in a DEEPER namespace than any `using` reaches
// (`std__collections__X` under a `using std`), and is likewise unspellable.
std::string CEmitter::bareNameOf(const std::string& key) const
{
    auto under = [&](const std::string& ns) -> std::string {
        if (ns.empty()) return "";
        std::string pre = ns + "__";
        if (key.compare(0, pre.size(), pre) != 0) return "";
        std::string rest = key.substr(pre.size());
        return (rest.empty() || rest.find("__") != std::string::npos) ? "" : rest;
    };
    std::string n = under(_nsCtx.privScope);   // this file's own unexported names (their key carries the file)
    if (!n.empty()) return n;
    n = under(_nsCtx.scope);
    if (!n.empty()) return n;
    for (auto& u : _nsCtx.usings) { n = under(u); if (!n.empty()) return n; }
    // The PRELUDE is the floor, and its scope is implicit in source (KR-67 stage 4a): a user writes
    // `print`, never `kama::print`, so completion must offer the spelling they can type.
    n = under(std::string(kamaPreludeScope()).substr(0, 4));   // "kama"
    if (!n.empty()) return n;
    return key.find("__") == std::string::npos ? key : "";   // the bare floor, in scope everywhere
}

void CEmitter::addNamesInScope(const QueryCtx& qc, const std::vector<QueryBinding>& binds,
                               std::vector<CompletionItem>& out)
{
    std::set<std::string> seen;
    auto emit = [&](const std::string& label, CompletionKind k, const std::string& detail,
                    const std::string& container) {
        if (!label.empty() && seen.insert(label).second)
            out.push_back(CompletionItem{ label, k, detail, container });
    };

    // Innermost first, so a local shadows nothing but still sorts ahead of a same-named global.
    for (auto it = binds.rbegin(); it != binds.rend(); ++it)
        emit(it->name, it->isParam ? CompletionKind::Param : CompletionKind::Local,
             spellTypeIn(it->ownerKey, it->type), "");

    // Inside a method, a field or method of the enclosing type is spellable bare (that is precisely why
    // a local may not shadow one).
    if (!qc.typeKey.empty()) {
        std::vector<CompletionItem> mine;
        addMembers(qc.typeKey, /*wantStatic*/ false, qc, mine);
        for (auto& m : mine) emit(m.label, m.kind, m.detail, m.container);
        emit("this", CompletionKind::Keyword, qc.typeKey, "");
    }

    for (auto& kv : _classes) {
        if (kv.second.isGenericInst || kv.second.isIntrinsicColl || kv.second.isVariant
            || kv.second.isExternStruct || _constInstOf.count(kv.first)) continue;   // not names anyone can spell
        emit(bareNameOf(kv.first), CompletionKind::Type, "", "");
    }
    for (auto& kv : _genericTypes)     emit(bareNameOf(kv.first), CompletionKind::Type, "", "");
    for (auto& kv : _enums)            emit(bareNameOf(kv.first), CompletionKind::Type, "enum", "");
    for (auto& kv : _interfaces)       { if (!kv.second.isGenericInst) emit(bareNameOf(kv.first), CompletionKind::Contract, "", ""); }
    for (auto& kv : _genericContracts) emit(bareNameOf(kv.first), CompletionKind::Contract, "", "");
    for (auto& kv : _funcs) {
        std::string label = bareNameOf(kv.first);
        if (label.empty()) continue;
        // An `extern fn` is a C-ABI BINDING, not language surface — `kama_args_at`,
        // `kama_ctrl_release_strong`, `malloc`/`free`. They are spellable, which is exactly why the
        // namespace walk finds them, and offering them would bury `print` and `args` under plumbing.
        // Offer one only when it is declared in the file being edited, so a user's own FFI still
        // completes. "Not in the prelude" is NOT the test: `free` is declared in the prelude AND in
        // std::collections::allocator, and the std unit is a real analyzed unit.
        if (isExtern(kv.second.node)) {
            auto d = _defSites.find(kv.first);
            if (d == _defSites.end() || d->second.unit != qc.unit) continue;
        }
        // `main` is the one name the resolver rewrites unconditionally (resolveFuncImpl), so the table
        // key is `kama_main` and the walk would otherwise offer that unspellable spelling.
        if (kv.first == "kama_main") label = "main";
        std::string detail = "fn " + (kv.second.node ? spellTypeIn("", kv.second.node->returnType) : std::string())
                           + " " + label + "(";
        for (size_t i = 0; i < kv.second.params.size(); ++i) {
            detail += (i ? ", " : "") + labelled(kv.second.params[i].name, paramWords(kv.second.params[i]),
                                                 (kv.second.node && kv.second.node->parameters
                                                  && i < kv.second.node->parameters->size() && (*kv.second.node->parameters)[i])
                                                     ? spellTypeIn("", (*kv.second.node->parameters)[i]->type)
                                                     : kv.second.params[i].className);
        }
        emit(label, CompletionKind::Function, detail + ")", "");
    }
    // An `extern const` is a C binding like an `extern fn`, offered on the same terms: in the file that declares it.
    for (auto& kv : _externConsts) {
        auto d = _defSites.find(kv.first);
        if (d != _defSites.end() && d->second.unit == qc.unit)
            emit(kv.first, CompletionKind::Constant, "extern const " + spellTypeIn("", kv.second.type), "");
    }
    // Module `static`s, `comptime` constants and `comptime fn`s (KR-97): offered when the bare name resolves
    // back to the very declaration from here AND the file rung lets this file name it — the resolver's own
    // answer, asked backwards, as bareNameOf does for types. A `static` is file-private, so only its own file.
    const std::string here = (qc.unit && qc.unit->name) ? *qc.unit->name : std::string();
    auto reachable = [&](const std::string& key, const std::string& nm) {
        return checkReach(key, nm, "this reference", 0, here, false, /*quiet*/ true);
    };
    auto emitModuleVar = [&](const std::string& label, const std::string& key) {
        auto t = _moduleStatics.find(key);
        emit(label, _constStatics.count(key) ? CompletionKind::Constant : CompletionKind::Static,
             t == _moduleStatics.end() ? std::string() : spellTypeIn("", t->second), "");
    };
    auto emitComptimeFn = [&](const std::string& label, const std::string& key) {
        FunctionDeclarationNode* fn = _comptimeFns[key].node;
        if (fn) emit(label, CompletionKind::ComptimeFn, comptimeFnDetail("", fn->returnType, fn->parameters, label), "");
    };
    for (auto& kv : _moduleVarDecl) {
        if (!kv.second.name || !kv.second.name->value) continue;
        const std::string& nm = *kv.second.name->value;
        if (resolveModuleVar(nm, nullptr) == kv.first && reachable(kv.first, nm)) emitModuleVar(nm, kv.first);
    }
    for (auto& kv : _comptimeFns) {
        if (!kv.second.node || !kv.second.node->name || !kv.second.node->name->value) continue;
        const std::string& nm = *kv.second.node->name->value;
        std::string k;
        if (isComptimeFnName(nm, nullptr, k) && k == kv.first && reachable(kv.first, nm)) emitComptimeFn(nm, kv.first);
    }
    // Per-symbol imports (`import a::b::{X as Y}`) bind a LOCAL spelling that no key-prefix walk can find.
    // A COPY: the detail's `spellTypeIn` swaps `_nsCtx` out and back by value, which reassigns this very map
    // under a live iterator — completion spun forever the first time a detail was spelled from in here.
    const std::map<std::string, std::string> aliases = _nsCtx.symbolAliases;
    for (auto& a : aliases) {
        if (_classes.count(a.second) || _funcs.count(a.second) || _enums.count(a.second)
            || _interfaces.count(a.second) || _genericTypes.count(a.second))
            emit(a.first, _funcs.count(a.second) ? CompletionKind::Function : CompletionKind::Type, "", "");
        else if (_externConsts.count(importedExtern(a.second)))
            emit(a.first, CompletionKind::Constant, "", "");
        else if (_moduleStatics.count(a.second))
            emitModuleVar(a.first, a.second);
        else if (_comptimeFns.count(a.second))
            emitComptimeFn(a.first, a.second);
    }

    for (size_t i = 0; i < kamaKeywordCount(); ++i) emit(kamaKeywordAt(i), CompletionKind::Keyword, "", "");
}

// ---- M4.4: signature help + argument labels -------------------------------------------------------------
//
// kama has NO positional arguments — kama.y's `argument` productions are all `IDENTIFIER COLON …` — so
// "which parameter am I on" and "what labels may I type here" are one question with one answer, and the
// callee resolution below serves both.

CEmitter::CalleeSig CEmitter::resolveCallee(const QueryCtx& qc, const std::vector<QueryBinding>& binds,
                                            const std::string& callee)
{
    CalleeSig sig;
    if (callee.empty()) return sig;
    std::vector<PathSeg> segs = splitPath(callee);
    if (segs.empty() || segs.back().name.empty()) return sig;
    const std::string name = segs.back().name;

    auto fromParamSigs = [&](const std::vector<ParamSig>& ps, const SharedParameterList& nodes,
                             const std::string& ownerKey) {
        for (size_t i = 0; i < ps.size(); ++i) {
            std::string ty = (nodes && i < nodes->size() && (*nodes)[i])
                                 ? spellTypeIn(ownerKey, (*nodes)[i]->type) : ps[i].className;
            sig.params.push_back(SignatureParam{ ps[i].name, ty, paramMode(ps[i]), std::string(), ps[i].isConst, ps[i].isHardware });
        }
        sig.found = true;
    };
    auto fromNodes = [&](const SharedParameterList& nodes, const std::string& ownerKey) {
        if (nodes) for (auto& p : *nodes)
            if (p && p->identifier && p->identifier->value)
                sig.params.push_back(SignatureParam{ *p->identifier->value, spellTypeIn(ownerKey, p->type), paramMode(p.get()),
                                                     std::string(), p->isConst, p->isHardware });
        sig.found = true;
    };

    sig.display = callee;
    if (segs.size() == 1) {
        auto f = _funcs.find(resolveFunc(name, nullptr));
        if (f != _funcs.end()) {
            sig.ret = f->second.node ? spellTypeIn("", f->second.node->returnType) : "";
            fromParamSigs(f->second.params, f->second.node ? f->second.node->parameters : SharedParameterList(), "");
            return sig;
        }
        // A local bound to a function-POINTER typedef is callable by the same spelling.
        for (auto it = binds.rbegin(); it != binds.rend(); ++it) {
            if (it->name != name || !it->type || !it->type->value) continue;
            auto si = _sigs.find(resolveUserName(*it->type->value, it->type->qualifier));
            if (si != _sigs.end()) { fromParamSigs(si->second.params, SharedParameterList(), ""); return sig; }
            break;
        }
        return sig;
    }

    // A qualified head (`a::B.make`) needs the qualifier-aware resolver; a value receiver needs the path
    // walker. Try the one that can see qualifiers first, since classOfPath's head drops them.
    std::string recvPath = callee.substr(0, callee.size() - name.size());
    while (!recvPath.empty() && (recvPath.back() == '.' || recvPath.back() == ':')) recvPath.pop_back();
    bool isType = false;
    std::string recv;
    if (recvPath.find("::") != std::string::npos) { recv = resolvePathAsType(recvPath); isType = !recv.empty(); }
    if (recv.empty()) recv = classOfPath(qc, binds, recvPath, isType);
    if (recv.empty()) return sig;

    // Walk the receiver, auto-dereferencing a smart pointer / user `Deref<T>` until the member is found.
    // Bounded by a visited set: `derefTargetForQuery` can hand back the same key for a self-referential
    // wrapper, and re-entering resolveCallee with an unchanged path recurses forever.
    std::set<std::string> seen;
    for (std::string cls = recv; !cls.empty() && seen.insert(cls).second; cls = derefTargetForQuery(cls)) {
        // A variant CASE is callable with its payload as labelled arguments (`Optional::Some(value: …)`).
        if (isType) for (const std::map<std::string, ClassInfo>* tbl : { &_classes, &_genericTypes }) {
            auto c = tbl->find(cls);
            if (c == tbl->end() || !c->second.isVariant) continue;
            for (auto& v : c->second.variants) if (v.name == name) {
                for (auto& f : v.payload) sig.params.push_back(SignatureParam{ f.name, spellTypeIn(cls, f.type) });
                sig.found = true;
                return sig;
            }
            break;
        }
        auto ci = _classes.find(cls);
        if (ci != _classes.end()) {
            ClassInfo* owner = nullptr;
            MethodInfo* mi = findMethod(&ci->second, name, &owner);
            // passed for the object's (KR-663), however far down the chain it is (KR-664)
            if (mi && owner && !visibleFrom(owner, mi->visibility, name, qc) && queryFurtherHas(cls, name, /*method=*/true))
                mi = nullptr;
            if (mi) {
                sig.ret = spellTypeIn(owner->name, mi->returnType);
                fromParamSigs(mi->params, mi->node ? mi->node->params : SharedParameterList(), owner->name);
                return sig;
            }
            auto ct = ci->second.ctors.find(ctorNameOfCall(ci->second, name));   // `T.default(` too (KR-358)
            if (ct != ci->second.ctors.end()) {
                sig.ret = cls;
                fromParamSigs(ct->second.params,
                              ct->second.node ? ct->second.node->declarator->params : SharedParameterList(), cls);
                return sig;
            }
            continue;
        }
        // A CONTRACT receiver keeps its parameters as AST nodes, not ParamSigs.
        auto ii = _interfaces.find(cls);
        if (ii != _interfaces.end()) for (auto& m : ii->second.methods) if (m.name == name) {
            sig.ret = spellTypeIn(cls, m.returnType);
            fromNodes(m.params, cls);
            return sig;
        }
    }
    return sig;
}

SignatureHelp CEmitter::signatureAt(const std::string& uri, const CompletionContext& ctx)
{
    SignatureHelp help;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit || ctx.callee.empty()) return help;
    QueryScope guard(this);
    auto uc = _unitCtx.find(unit);
    if (uc != _unitCtx.end()) _nsCtx = uc->second;
    _typeSubst.clear();

    QueryCtx qc = enclosingCallable(unit, ctx.line, ctx.column);
    std::vector<QueryBinding> binds = bindingsAt(qc, ctx.line);
    CalleeSig sig = resolveCallee(qc, binds, ctx.callee);
    if (!sig.found) return help;

    help.params = sig.params;
    // The ACTIVE parameter is the one the cursor's label names, not the comma count: kama arguments are
    // named, so they may be written in any order and `f(b: 1, |` is on `a`, not on "the second parameter".
    help.activeParam = -1;
    for (size_t i = 0; i < sig.params.size(); ++i) {
        bool used = false;
        for (auto& f : ctx.filled) if (f == sig.params[i].label) { used = true; break; }
        if (!used) { help.activeParam = (int)i; break; }
    }
    if (ctx.activeParam >= 0 && (size_t)ctx.activeParam < sig.params.size() && ctx.filled.empty())
        help.activeParam = ctx.activeParam;
    help.label = sig.display + "(";
    for (size_t i = 0; i < sig.params.size(); ++i)
        help.label += (i ? ", " : "") + labelled(sig.params[i].label, paramWords(sig.params[i]), sig.params[i].detail);
    help.label += ")";
    if (!sig.ret.empty()) help.label += " -> " + sig.ret;
    return help;
}

std::vector<CompletionItem> CEmitter::completionsAt(const std::string& uri, const CompletionContext& ctx)
{
    std::vector<CompletionItem> out;
    const CompilationUnit* unit = unitForUri(uri);
    if (!unit) return out;
    QueryScope guard(this);                    // every path below resolves names; restore on ANY exit
    auto uc = _unitCtx.find(unit);
    if (uc != _unitCtx.end()) _nsCtx = uc->second;
    _typeSubst.clear();

    if (ctx.trigger == CompletionTrigger::Scope) {
        QueryCtx sqc = enclosingCallable(unit, ctx.line, ctx.column);
        std::string key = resolvePathAsType(ctx.receiver);
        // Only a TYPE's scope completes here: a module path is written only in an `import` (KR-87), so
        // `geo::` in code has nothing legal to offer — the import list is where its symbols complete.
        if (!key.empty()) addScopeMembers(key, sqc, out);
        std::sort(out.begin(), out.end(), [](const CompletionItem& a, const CompletionItem& b) {
            if (a.kind != b.kind) return (int)a.kind < (int)b.kind;
            return a.label < b.label;
        });
        return out;
    }
    if (ctx.trigger != CompletionTrigger::Dot && ctx.trigger != CompletionTrigger::Bare
        && ctx.trigger != CompletionTrigger::ArgLabel) return out;

    QueryCtx qc = enclosingCallable(unit, ctx.line, ctx.column);
    std::vector<QueryBinding> binds = bindingsAt(qc, ctx.line);

    if (ctx.trigger == CompletionTrigger::ArgLabel) {
        // Every kama argument is named, so an empty slot admits exactly the callee's unsupplied labels.
        CalleeSig sig = resolveCallee(qc, binds, ctx.callee);
        for (auto& p : sig.params) {
            bool used = false;
            for (auto& f : ctx.filled) if (f == p.label) { used = true; break; }
            // The detail carries the mode, so the label says whether the argument is written `a: ref x`.
            if (!used) out.push_back(CompletionItem{ p.label + ":", CompletionKind::Label,
                                                     paramWords(p).empty() ? p.detail : paramWords(p) + " " + p.detail, sig.display });
        }
    } else if (ctx.trigger == CompletionTrigger::Bare) {
        addNamesInScope(qc, binds, out);
    } else {
        bool isType = false;
        std::string cls = classOfPath(qc, binds, ctx.receiver, isType);
        if (!cls.empty()) addMembers(cls, isType, qc, out);
    }
    // Rank by RELEVANCE at this trigger, not by enum order: at a bare position the nearest names win
    // (a local beats a keyword); after a `.` the member kinds are already in the right order.
    bool bare = (ctx.trigger == CompletionTrigger::Bare);
    auto rank = [&](CompletionKind k) {
        if (!bare) return (int)k;
        switch (k) {
            case CompletionKind::Local: case CompletionKind::Param:    return 0;
            case CompletionKind::Field: case CompletionKind::Method:   return 1;
            case CompletionKind::Function:                             return 2;
            case CompletionKind::Type: case CompletionKind::Contract:  return 3;
            case CompletionKind::Keyword:                              return 5;
            default:                                                   return 4;
        }
    };
    std::sort(out.begin(), out.end(), [&](const CompletionItem& a, const CompletionItem& b) {
        int ra = rank(a.kind), rb = rank(b.kind);
        if (ra != rb) return ra < rb;
        if (a.kind != b.kind) return (int)a.kind < (int)b.kind;
        return a.label < b.label;
    });
    return out;
}
