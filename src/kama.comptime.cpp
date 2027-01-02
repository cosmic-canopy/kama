// kama.comptime.cpp — const-eval 6b-3: the compile-time function (`comptime fn`) subsystem.
//
// A `comptime fn` is a bounded, pure function the compiler RUNS at compile time to bake a `static const`
// scalar or table (a CRC/gamma/trig LUT) into the emitted C — zero runtime cost, sits in .rodata/flash.
// It is comptime-ONLY: never emitted as a C symbol, callable only from a comptime context.
//
// This translation unit is the interpreter — a sibling of the emitter that produces *values*, not C text.
// It is kept as its own TU (defining CEmitter methods) so the eval kernel stays modular: a future
// scripting/REPL backend (GOALS §6/§10) can reuse the walk + value model under a permissive policy, while
// purity/budget are the compile-time policy layered on top here. PURITY is enforced structurally: any node
// the interpreter has no case for yields a clean "unsupported in comptime fn" diagnostic (the C++ constexpr
// model), which automatically rejects new/spawn/unsafe/asm/FFI/strings/pointers/mutable-static reads.

#include "kama.cemit.h"
#include "kama.ast.h"
#include "kama.context.h"
#include "kama.parser.hpp"   // token constants (PLUS, EQEQ, LTLT, …)

#include <cstdio>
#include <cmath>
#include <sstream>

// Does `name` (with an optional scope qualifier) resolve to a registered `comptime fn`? The interpreter's
// callee lookup, and the call-emit sites' too, which reject a runtime-position call with a diagnostic that
// points at the `comptime` constant form. Climbs resolveFuncImpl's ladder, minus the rungs a runtime call
// leaves to checkReach (the interpreter has no reach check): what this file IMPORTS — which the import site
// already held to the exporting file's `export` and the module's `visibility` — then what it declares, then
// its `using`s. The import rung was missing, so an exported comptime fn was "not one" to its importer (KR-95).
// ---- The compile-time subset, stated once (KR-102) ----------------------------------------------------------
// The kinds the dispatch in ctEvalExpr / ctEvalStmt evaluates. Each is asked FIRST there, so an arm added below
// without its kind here is refused before it is reached — the drift is loud — and the check walk asks the same
// question of every node on every path, including the ones no evaluation takes.
bool CEmitter::ctExprKindSupported(const ASTNode* n)
{
    return dynamic_cast<const Int8Node*>(n)    || dynamic_cast<const Int16Node*>(n)   || dynamic_cast<const Int32Node*>(n)
        || dynamic_cast<const Int64Node*>(n)   || dynamic_cast<const UInt8Node*>(n)   || dynamic_cast<const UInt16Node*>(n)
        || dynamic_cast<const UInt32Node*>(n)  || dynamic_cast<const UInt64Node*>(n)  || dynamic_cast<const Float32Node*>(n)
        || dynamic_cast<const Float64Node*>(n) || dynamic_cast<const BooleanNode*>(n) || dynamic_cast<const CharNode*>(n)
        || dynamic_cast<const SizeofNode*>(n)  || dynamic_cast<const IdentifierNode*>(n) || dynamic_cast<const NullNode*>(n)
        || dynamic_cast<const ThisAccessNode*>(n) || dynamic_cast<const MemberAccessNode*>(n)
        || dynamic_cast<const CastNode*>(n)    || dynamic_cast<const SimpleUnaryExpressionNode*>(n)
        || dynamic_cast<const LogicalAndOrNode*>(n) || dynamic_cast<const BinaryExpressionNode*>(n)
        || dynamic_cast<const TernaryExpressionNode*>(n) || dynamic_cast<const ElementAccessNode*>(n)
        || dynamic_cast<const MatchNode*>(n)
        || dynamic_cast<const StringNode*>(n) || dynamic_cast<const InterpolatedStringNode*>(n)   // text (KR-599)
        || (dynamic_cast<const InvocationNode*>(n) && !dynamic_cast<const InvocationNode*>(n)->consumesReceiver);
    // A consuming call (`give w.finish()`, KR-261) never runs at compile time: only a `type value`'s methods do, and a
    // value declares no `give fn`.
}
bool CEmitter::ctStmtKindSupported(const ASTNode* n)
{
    return dynamic_cast<const BlockNode*>(n) || dynamic_cast<const LocalVariableDeclaration*>(n)
        || dynamic_cast<const ConstLocalVariableDeclaration*>(n) || dynamic_cast<const AssignmentNode*>(n)
        || dynamic_cast<const IfNode*>(n) || dynamic_cast<const WhileNode*>(n) || dynamic_cast<const DoWhileNode*>(n)
        || dynamic_cast<const ForNode*>(n) || dynamic_cast<const ForEachNode*>(n) || dynamic_cast<const BreakNode*>(n)
        || dynamic_cast<const ContinueNode*>(n) || dynamic_cast<const ReturnNode*>(n)
        || dynamic_cast<const ExpressionStatementNode*>(n) || dynamic_cast<const BorrowNode*>(n);
}
std::string CEmitter::ctFlowLeavesInit(const char* keyword)
{
    return std::string("`") + keyword + "` cannot leave a compile-time initializer: it runs when the program is built, "
           "apart from any function or loop around it — a `match` arm gives the initializer its value with `:=`";
}
const char* const CEmitter::kCtUnsupportedExpr = "unsupported expression in comptime fn (no I/O, allocation, pointers, or strings)";
const char* const CEmitter::kCtTextInFn = "a `comptime fn` builds no text yet (KR-605) — state the text in a `comptime string` "
                                          "constant: a literal, another text constant, `+` of them, or an interpolation of them";
const char* const CEmitter::kCtTextHole = "a hole in a compile-time text must be text: formatting a number at compile time is "
                                          "KR-605 — state the digits in the literal";
const char* const CEmitter::kCtTextSpec = "a format spec in a compile-time text formats a number, which is KR-605 — state the "
                                          "digits in the literal";
const char* const CEmitter::kCtTextTag = "a tagged interpolation runs its tag at run time, so it is no compile-time text";
const char* const CEmitter::kCtTextOperator = "compile-time text is joined with `+` and read; no other operator applies to it";
const char* const CEmitter::kCtUnsupportedStmt = "unsupported statement in comptime fn (no I/O, allocation, unsafe, or spawn)";
const char* const CEmitter::kCtPlainAssign = "only plain `=` assignment is supported in a comptime fn";
const char* const CEmitter::kCtLocalType =
    "a compile-time local holds a number, `bool`, `char`, an enum that owns nothing, an `fnptr`, a fixed array, or a "
    "`type value` of those";
const char* const CEmitter::kCtConstLocalType =
    "a compile-time const local holds a number, `bool`, `char`, an enum that owns nothing, an `fnptr`, or a `type value` "
    "of those";
const char* const CEmitter::kCtParamType =
    "a comptime fn parameter holds a number, `bool`, `char`, an enum that owns nothing, an `fnptr`, a fixed array, or a "
    "`type value` of those";
const char* const CEmitter::kCtForeachRef =
    "`foreach (ref …)` write-back is not supported in a comptime fn — use indexed `a[i] = …`";
const char* const CEmitter::kCtForeachArray = "`foreach` in a comptime fn iterates a fixed array only";
std::string CEmitter::ctUnknownIdentifier(const std::string& name)
{
    return "unknown identifier `" + name + "` — a compile-time expression reads only `comptime` constants, comptime "
           "parameters, and (inside a `comptime fn`) that function's params and locals";
}
std::string CEmitter::ctNotComptimeCall(const std::string& name, bool inComptimeFn)
{
    return inComptimeFn ? "a comptime fn may call only another `comptime fn` — `" + name + "` is not one"
                        : "a compile-time expression may call only a `comptime fn` — `" + name + "` is not one";
}
std::string CEmitter::ctNotCompileTimeCallee(const std::string& shown)
{
    return "a compile-time call names a `comptime fn`, a value type's ctor, method or `static fn` — `" + shown
         + "` is none of those";
}
std::string CEmitter::ctNotValueMethod(const std::string& member)
{
    return "`" + member + "` — only a `type value`'s methods run at compile time";
}
std::string CEmitter::argNoParam(const std::string& callee, const std::string& nm, const std::string& meant)
{
    return "`" + callee + "` has no parameter `" + nm + "`" + (meant.empty() ? "" : " — did you mean `" + meant + ":`?");
}
std::string CEmitter::argTwice(const std::string& callee, const std::string& nm)
{
    return "`" + callee + "` is given `" + nm + "` twice";
}
std::string CEmitter::argMissing(const std::string& callee, const std::string& nm)
{
    return "`" + callee + "` is missing the argument `" + nm + ":`";
}

bool CEmitter::isComptimeFnName(const std::string& name, SharedStringList /*qualifier*/, std::string& outKey) const
{
    auto hit = [&](const std::string& k) -> bool {
        auto i = _comptimeFns.find(k);
        if (i != _comptimeFns.end()) { outKey = k; return true; }
        return false;
    };
    auto sa = _nsCtx.symbolAliases.find(name);                           // `import { m::f };` (or `as g`)
    if (sa != _nsCtx.symbolAliases.end() && hit(sa->second)) return true;
    if (hit(qualify(name))) return true;                                  // this file's own `f()`
    for (auto& u : _nsCtx.usings) if (hit(u + "__" + name)) return true;  // imported via `using`
    return hit(name);                                                     // prelude / global namespace
}

// Does `owner` grant `member` to `fromType` by a `friend`? The comptime interpreter's slice of the same
// question canAccess answers, kept separate because the interpreter has no `_currentClass`/`_currentFunc`:
// its whole notion of "where am I" is `_ctCurrentOwner`, a type name. So this matches CLASS accessors only
// — including the corresponding instance of a generic one, by the same rule canAccess uses — and answers
// no for a function accessor, which cannot be the context here.
//
// The owner may be a template (`_genericTypes`) or a concrete class; a grant lives on whichever holds it.
bool CEmitter::comptimeFriendGrants(const std::string& ownerKey, const std::string& member,
                                    const std::string& fromType)
{
    if (fromType.empty()) return false;
    const ClassInfo* oc = nullptr;
    { auto c = _classes.find(ownerKey); if (c != _classes.end()) oc = &c->second;
      else { auto g = _genericTypes.find(ownerKey); if (g != _genericTypes.end()) oc = &g->second; } }
    if (!oc) return false;
    std::string ownerArgs;
    { auto of = _genericTypeInstOf.find(ownerKey);
      if (of != _genericTypeInstOf.end() && ownerKey.size() > of->second.size())
          ownerArgs = ownerKey.substr(of->second.size()); }
    for (auto& g : oc->friendGrants) {
        if (!g.members.empty() && !g.members.count(member)) continue;
        if (!g.accessorIsClass) continue;
        if (!g.accessorArgs.empty()) {
            const std::vector<SharedIdentifier>* oa = nullptr;
            auto oi = _genericTypeInsts.find(ownerKey);
            if (oi != _genericTypeInsts.end()) oa = &oi->second.typeArgs;
            std::vector<std::string> args; bool ok = true;
            for (auto& e : g.accessorArgs) {
                if (e.first < 0) { args.push_back(e.second); continue; }
                if (!oa || (size_t)e.first >= oa->size()) { ok = false; break; }
                args.push_back(mangleElem((*oa)[e.first]));
            }
            if (ok && fromType == instanceName(g.accessor, args)) return true;
            continue;
        }
        std::string acc = g.accessor;
        if (g.accessorIsTemplate) {
            if (ownerArgs.empty()) {
                auto cf = _genericTypeInstOf.find(fromType);
                std::string fromTmpl = (cf != _genericTypeInstOf.end()) ? cf->second : fromType;
                if (fromTmpl != g.accessor) continue;
                return true;
            }
            acc += ownerArgs;
            if (!g.accessorMethod.empty()) continue;   // `Type::method` names a method, not this context
        }
        if (fromType == acc) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Value helpers
// ---------------------------------------------------------------------------

int64_t CEmitter::ctAsI(const CTValue& v) { return v.kind == CTValue::Float ? (int64_t)v.f : v.i; }
double  CEmitter::ctAsF(const CTValue& v) { return v.kind == CTValue::Float ? v.f : (double)v.i; }

// Wrap an integer value to its declared width, sign-extending (signed) or masking (unsigned) — the
// point where narrow-type arithmetic matches the emitted C. Intermediate results compute in full int64
// (C promotes narrow operands to int); truncation happens only here, at a cast and a typed store.
void CEmitter::ctTruncate(CTValue& v)
{
    if (v.kind == CTValue::Float || v.width >= 64 || v.width <= 0) return;
    uint64_t mask = (v.width >= 64) ? ~0ULL : ((1ULL << v.width) - 1);
    uint64_t raw  = (uint64_t)v.i & mask;
    if (v.isSigned) {
        uint64_t signbit = 1ULL << (v.width - 1);
        if (raw & signbit) raw |= ~mask;   // sign-extend into the int64 lane
    }
    v.i = (int64_t)raw;
}

// Map a Kama scalar type to a CTValue "prototype" (kind/width/sign/isF32). Returns false for a type the
// interpreter does not model as a comptime scalar (arrays are handled by the caller in Stage 3).
bool CEmitter::ctTypeInfo(SharedIdentifier type, CTValue& proto)
{
    if (!type || !type->value) return false;
    const std::string& t = *type->value;
    // A type parameter is what the owner scope binds it to: `T` in `Box<int32>`'s ctor is `int32` (CtOwnerScope). Read
    // by its spelling alone, `cast<T>(0)` in a generic's ctor stopped every `static` that ran it at compile time.
    auto sub = _typeSubst.find(t);
    if ((!type->qualifier || type->qualifier->empty()) && sub != _typeSubst.end() && sub->second && sub->second.get() != type.get())
        return ctTypeInfo(sub->second, proto);
    auto setInt = [&](int w, bool s) { proto.kind = CTValue::Int; proto.width = w; proto.isSigned = s; };
    if      (t == "int8")   setInt(8,  true);
    else if (t == "int16")  setInt(16, true);
    else if (t == "int32" || t == "int") setInt(32, true);
    else if (t == "int64")  setInt(64, true);
    else if (t == "uint8")  setInt(8,  false);
    else if (t == "uint16") setInt(16, false);
    else if (t == "uint32") setInt(32, false);
    else if (t == "uint64") setInt(64, false);
    // The target-width four, at the width of the target being built, as `sizeof` folds: `usize` was an unsigned
    // 64-bit here on every target, so on wasm32 `(Big + 1) / 2` baked 2^31 where run time gives 0, and `isize`,
    // `clong` and `culong` were no compile-time scalar at all (KR-357). 64 when no target is modelled.
    else if (t == "usize" || t == "isize" || t == "clong" || t == "culong") {
        const int w = targetIntBits(t);
        setInt(w ? w : 64, t == "isize" || t == "clong");
    }
    else if (t == "char")   setInt(32, false);
    else if (t == "bool")   { proto.kind = CTValue::Bool; proto.width = 1; proto.isSigned = false; }
    else if (t == "float32") { proto.kind = CTValue::Float; proto.isF32 = true; }
    else if (t == "float64" || t == "double") { proto.kind = CTValue::Float; proto.isF32 = false; }
    else return false;
    return true;
}

// Shape of an `InlineArray<T, N>` type for the interpreter: the element scalar prototype, the size N, and
// the element C type (for baking). Mirrors registerFixed's extraction. Returns false for a non-array type
// or a non-scalar / unbound element (arrays of arrays / class elements are out of scope for v1).
bool CEmitter::ctArrayInfo(SharedIdentifier type, CTValue& elemProto, int64_t& n, std::string& elemCType)
{
    if (!type || !type->value || *type->value != "InlineArray") return false;
    auto args = type->genericArgs;
    if (!args || args->size() != 2 || !(*args)[0] || !(*args)[1]) return false;
    // The element is any shape a compile-time value holds: a scalar, a null pointer, a `type value`, another array.
    if (!ctTypeInfo((*args)[0], elemProto) && !ctValueProto((*args)[0], elemProto)) return false;
    if (!constArgN((*args)[1], n) || n <= 0) return false;
    elemCType = cType((*args)[0]);
    return true;
}

// Coerce a computed value to a declared type (a typed store: the local decl, an assignment target, a
// param bind, a return). Integer stores truncate to the target width; a float32 store rounds through float.
void CEmitter::ctCoerce(const CTValue& proto, CTValue& v)
{
    if (proto.isStruct || proto.isArray || v.isStruct || v.isArray) return;   // an aggregate keeps its shape (KR-93)
    if (proto.isVariant || v.isVariant) return;                                // ...and so does an enum with payloads
    if (proto.isFnRef || v.isFnRef) return;                                    // ...and a function, which the bind judged
    if (proto.isPtr || v.isPtr) return;                                       // a pointer is `null` whatever its type
    if (proto.isText || v.isText) return;                                     // text is its bytes (KR-599)
    if (proto.kind == CTValue::Float) {
        // A literal stored to a float32 is its own float32 value, never its float64 value rounded again.
        double d = (proto.isF32 && v.kind == CTValue::Float && v.isLit) ? (double)v.lit32 : ctAsF(v);
        v.kind = CTValue::Float; v.isF32 = proto.isF32; v.isLit = false;
        v.f = proto.isF32 ? (double)(float)d : d;
        return;
    }
    // Int / Bool target
    int64_t iv = ctAsI(v);
    v.kind = proto.kind; v.width = proto.width; v.isSigned = proto.isSigned; v.f = 0.0; v.isLit = false;
    v.enumClass = proto.enumClass;   // an enum's place stamps its type; an integer's clears it (KR-417)
    v.i = iv;
    ctTruncate(v);
}

bool CEmitter::ctFail(const char* what, int line)
{
    const ASTNode* p = _posNode;   // a line-only site takes the span being emitted on that line, as `unsupported` does
    return p && p->line == line ? ctFailAt(what, line, p->column, p->endLine, p->endColumn) : ctFailAt(what, line, 0, 0, 0);
}
bool CEmitter::ctFail(const char* what, const ASTNode* at)
{
    if (!at) return ctFailAt(what, 0, 0, 0, 0);
    if (at->synthesized) return ctFail(what, at);
    return ctFailAt(what, at->line, at->column, at->endLine, at->endColumn);
}
bool CEmitter::ctFailAt(const char* what, int line, int column, int endLine, int endColumn)
{
    if (_ctQuiet || _indexWalk) { _ctFailed = true; return false; }   // a pre-pass reports at emission; an
                                                                      // index-only walk never does (KR-97)
    if (!_ctFailed) {
        ++_unsupported;
        // The structured form is the ONLY form. `kama check` and the language server decide purely from the
        // Diagnostic list (`_unsupported` is a build-path counter they never read), so a comptime failure
        // that only reached stderr made the editor call a file clean that `kama build` rejects — the same
        // "check and build disagree" defect this pass exists to close. Guarded by the check/build agreement
        // assertion in run_tests.sh. A stderr line printed here as well was the OTHER half of that defect:
        // it duplicated every comptime failure under a second wording, exactly as `unsupported` once did.
        //
        // `diagFile()`, not `_sourcePath` — the latter is "" in a multi-file build, so a comptime failure
        // inside an imported module reported no file at all.
        Diagnostic d;
        d.line = line;
        d.severity = DiagSeverity::Error;
        d.code = "comptime";
        // Inside a value type's member, say WHICH member cannot run at compile time — the construct that
        // failed is in its body, not at the constant the author is looking at (KR-93). Demangled as
        // `unsupported` demangles: a C name in a diagnostic is the C-name family leaking into the language.
        const std::string body = _ctRunning.empty() ? std::string(what)
                               : "`" + _ctRunning + "` cannot run at compile time — " + what;
        d.message = std::string("comptime evaluation: ") + demangleForDisplay(body);
        d.file = reportPath(diagFile());   // the prelude names its own file when the install has it — see reportPath
        const std::string f0 = d.file; const int l0 = d.line;
        attributeToInstSite(d.file, d.line, d.message);   // a stdlib type's assert names the author's instantiation (KR-38)
        if (d.file == f0 && d.line == l0) {   // still at this node: its span (KR-147)
            d.column = column;
            if (endLine > line || (endLine == line && endColumn > column)) { d.endLine = endLine; d.endColumn = endColumn; }
        }
        _diagnostics.push_back(d);
        _ctFailed = true;
    }
    return false;
}

// Render a scalar comptime value as a C initializer. Integers bake as decimal (with a width-appropriate
// suffix avoided — the declared type on the LHS carries it); float as a literal; bool as true/false.
// Is this value all zero bytes? A float's `-0.0` is not, nor any variant (its tag is a name, not a number).
bool CEmitter::ctIsZero(const CTValue& v)
{
    if (v.isVariant || v.isFnRef || v.isText) return false;
    if (v.isPtr) return true;   // null
    if (v.isStruct || v.isArray) {
        for (const auto& e : v.elems) if (!ctIsZero(e)) return false;
        return true;
    }
    if (v.kind == CTValue::Float) return v.f == 0.0 && !std::signbit(v.f);
    return v.i == 0;
}

std::string CEmitter::ctRender(const CTValue& v) const
{
    // An aggregate of zeros is C's `{0}`: a static buffer stated `= [0; 65536]` is one token in the C, not 65,536, and
    // lands in zero-fill as the implicit zero did.
    if ((v.isStruct || v.isArray) && ctIsZero(v)) return "{0}";
    // An enum with payloads → the tagged union's designated initializer, spelled as emitVariantConstruction spells
    // its compound literal: `{ .kama_tag = E__V, .kama_u.k_V = { .k_field = … } }`.
    if (v.isVariant) {
        if (!const_cast<CEmitter*>(this)->fnOfOptional(v.structClass).empty())   // C's nullable callback (KR-817)
            return v.elems.empty() ? "0" : ctRender(v.elems[0]);
        std::string s = "{ .kama_tag = " + enumConst(v.structClass, v.variant);
        if (!v.elems.empty()) {
            auto it = _classes.find(v.structClass);
            s += ", .kama_u." + kName(v.variant) + " = {";
            for (size_t k = 0; k < v.elems.size(); ++k) {
                const std::string fn = k < v.fieldNames.size() ? v.fieldNames[k] : std::string();
                s += (k ? ", ." : " .") + (it != _classes.end() ? kMember(it->second, fn) : kName(fn)) + " = " + ctRender(v.elems[k]);
            }
            s += " }";
        }
        return s + " }";
    }
    if (v.isFnRef) return v.fnC;
    if (v.isPtr) return "0";
    // Text → a borrowed `kama_string` over the literal's static bytes, as `kama_string_lit` builds one at run time: `cap` 0
    // is never written or freed, so the constant owns nothing and drops nothing (KR-599). The length carries a NUL.
    if (v.isText)
        return "{ .kama_data = (char*)\"" + cEscapeStringBody(v.text) + "\", .kama_len = " + std::to_string(v.text.size())
             + ", .kama_cap = 0 }";
    // A `type value` → a designated initializer over the emitter's own C field names (KR-93).
    if (v.isStruct) {
        if (v.elems.empty()) return "{0}";
        auto it = _classes.find(v.structClass);
        std::string s = "{ ";
        for (size_t k = 0; k < v.elems.size(); ++k) {
            const std::string fn = k < v.fieldNames.size() ? v.fieldNames[k] : std::string();
            s += (k ? ", ." : ".") + (it != _classes.end() ? kMember(it->second, fn) : kName(fn)) + " = " + ctRender(v.elems[k]);
        }
        return s + " }";
    }
    // Fixed array → a C initializer for the `struct { T kama_v[N]; }` (KAMA_FIXED_TYPE) carrier: `{ .kama_v = {…} }`.
    if (v.isArray) {
        std::string s = "{ .kama_v = { ";
        for (size_t k = 0; k < v.elems.size(); ++k) { if (k) s += ", "; s += ctRender(v.elems[k]); }
        s += " } }";
        return s;
    }
    if (v.kind == CTValue::Bool)  return v.i ? "true" : "false";
    if (v.kind == CTValue::Float) {
        // A value with no decimal spelling — compile-time arithmetic can reach one (`1.0 / 0.0`, a float32 product
        // past its range) — spelled the way C constant expressions can: `inf`/`nan` are no C names at all.
        if (std::isinf(v.f)) return std::string(v.f < 0 ? "(-" : "(") + (v.isF32 ? "__builtin_inff()" : "__builtin_inf()") + ")";
        if (std::isnan(v.f)) return v.isF32 ? "__builtin_nanf(\"\")" : "__builtin_nan(\"\")";
        std::ostringstream os;
        os.precision(17);
        os << v.f;
        std::string s = os.str();
        if (s.find('.') == std::string::npos && s.find('e') == std::string::npos &&
            s.find("inf") == std::string::npos && s.find("nan") == std::string::npos) s += ".0";
        if (v.isF32) s += "f";
        return s;
    }
    // Int: emit unsigned values as unsigned decimal so a uint64 top-bit value is not a negative literal.
    std::ostringstream os;
    if (!v.isSigned) os << (uint64_t)v.i << "u";
    else             os << cSignedLiteral(v.i);
    return os.str();
}

// Resolve an identifier to a module/type `comptime` constant as a CTValue. Consults, in order: a baked
// comptime-fn-derived value (_comptimeConstVals), a module `comptime` int (_moduleConsts), a type-associated
// `Type::NAME` (_typeConsts / its baked value), and the const-generic/local folds shared with 6b-1/6b-2.
bool CEmitter::ctResolveConst(SharedIdentifier id, CTValue& out)
{
    if (!id || !id->value) return false;
    // A fold kept as a bare int64 has no type here, so it is read as a literal is — it takes the type of the operand
    // beside it — except a module constant, which is read at its declared type (KR-357: `Big + 1` on a 32-bit `usize`).
    auto asInt = [&](int64_t val) { out = CTValue{}; out.width = 64; out.isSigned = true; out.i = val; out.isLit = true; };
    auto asModuleInt = [&](const std::string& key, int64_t val) {
        asInt(val);
        auto ms = _moduleStatics.find(key);
        CTValue proto;
        if (ms != _moduleStatics.end() && ctValueProto(ms->second, proto) && proto.kind != CTValue::Float) ctCoerce(proto, out);
    };
    // A module constant only the interpreter folds, and not evaluated yet: evaluate it NOW, so a constant may
    // read one declared later — in the same file or another. One already mid-evaluation is a cycle.
    auto forceDeferred = [&](const std::string& key) -> bool {
        auto st = _ctDeferredState.find(key);
        if (st == _ctDeferredState.end() || st->second == CTConstState::Done) return true;
        if (st->second == CTConstState::Evaluating)
            return ctFail(("`" + *id->value + "` is defined in terms of itself").c_str(), id);
        if (!evalDeferredConst(key)) { _ctFailed = true; return false; }   // it already said why
        return true;
    };

    // Type-associated `Type::NAME`.
    if (id->qualifier && !id->qualifier->empty()) {
        auto tq = std::make_shared<StringList>();
        for (size_t i = 0; i + 1 < id->qualifier->size(); ++i) tq->push_back((*id->qualifier)[i]);
        const std::string owner = resolveUserName(*id->qualifier->back(), tq);
        if (!id->synthesized)
            checkReach(owner, *id->qualifier->back(), "this reference", id->line, _refUnit ? refFilePath() : _collectingUnitPath, !tq->empty());
        auto tc = findTypeConst(owner, *id->value);   // an instance's `This::K` is its template's
        std::string key = tc != _typeConsts.end() ? tc->first : owner + "::" + *id->value;
        if (tc != _typeConsts.end()) {
            // Member visibility, as at run time (KR-93: this read used to skip it), and then ON DEMAND
            // evaluation — a type constant the interpreter folds may be read before its turn, as a module
            // constant may, and one mid-evaluation is a cycle.
            if (!typeConstReadable(tc->second, *id->value, id.get())) {
                reportTypeConstAccess(tc->second, *id->value, id->line);
                _ctFailed = true;
                return false;
            }
            if (!forceDeferred(key)) return false;
        }
        auto cv = _comptimeConstVals.find(key);
        if (cv != _comptimeConstVals.end()) { out = cv->second; return true; }
        if (tc != _typeConsts.end() && tc->second.hasValue) {
            asInt(tc->second.value);
            const std::string ct = typeConstCType(tc->second);
            if (isEnum(ct)) out.enumClass = ct;   // an enum's constant is a value of it, which `match` reads (KR-417)
            return true;
        }
        // A plain enum's member (`K::A`), folded ON DEMAND — so an enum initializer may name a sibling
        // declared after it, or another enum's member, whatever order the enums are collected in.
        if (EnumInfo* ei = enumInfo(owner))
            for (size_t i = 0; i < ei->members.size(); ++i)
                if (ei->members[i].name == *id->value) {
                    if (ei->isExtern)   // KR-55: named where it is USED, which is the line the author can change
                        return ctFail(("`" + ei->name + "::" + *id->value + "` is a constant of a `type extern enum`, "
                                       "whose values the C header defines — kama cannot fold one; compare against "
                                       "the constant at run time").c_str(), id);
                    int64_t v;
                    if (!enumMemberValue(*ei, i, v)) return false;
                    // Its enum, which `match` reads (KR-417); still a literal, so an enum initializer's arithmetic on
                    // it (`B = S::A + 100`) is judged against the tag by the fit check, never wrapped at the tag's width.
                    asInt(v);
                    out.enumClass = owner;
                    return true;
                }
        // …and if it is not a type-associated constant, it may be a MODULE one reached by its module
        // path (`cfg::CAP`). The two spellings are indistinguishable here — both are a qualifier and a
        // name — so the type reading is tried first and this is the fallback, not a competing arm.
        const std::string qk = resolveModuleVar(*id->value, id->qualifier);
        if (!qk.empty()) {
            if (!forceDeferred(qk)) return false;
            auto qv = _comptimeConstVals.find(qk);
            if (qv != _comptimeConstVals.end()) { out = qv->second; return true; }
            auto qm = _moduleConsts.find(qk);
            if (qm != _moduleConsts.end()) { asModuleInt(qk, qm->second); return true; }
        }
        if (!resolveExternConst(*id->value, id->qualifier).empty())   // KR-56, the qualified spelling
            return ctFail(("`" + *id->value + "` is an `extern const`, whose value the C header defines — kama cannot "
                           "fold one; use it at run time, or state the number in a `comptime` constant of your own").c_str(),
                          id);
        return false;
    }

    // Bare name. Through `resolveModuleVar` so a per-symbol `import { m::cfg::CAP }` resolves to the
    // DECLARING module's key rather than this file's scope, where nothing of that name exists.
    const std::string mk = resolveModuleVar(*id->value, id->qualifier);
    if (!forceDeferred(mk.empty() ? qualify(*id->value) : mk)) return false;
    auto cv = _comptimeConstVals.find(mk.empty() ? qualify(*id->value) : mk);
    if (cv != _comptimeConstVals.end()) { out = cv->second; return true; }
    if (!mk.empty()) {
        auto mc = _moduleConsts.find(mk);
        if (mc != _moduleConsts.end()) { asModuleInt(mk, mc->second); return true; }
    }
    auto cs = _comptimeSubst.find(*id->value);
    if (cs != _comptimeSubst.end()) { asInt(cs->second.value); return true; }
    auto cl = _comptimeLocalVals.find(*id->value);   // a local `comptime`, whatever its type (KR-93)
    if (cl != _comptimeLocalVals.end()) { out = cl->second; return true; }
    auto lv = _constLocalVals.find(*id->value);
    if (lv != _constLocalVals.end()) { asInt(lv->second); return true; }
    if (!_localTypes.count(*id->value) && !resolveExternConst(*id->value, id->qualifier).empty())   // KR-56
        return ctFail(("`" + *id->value + "` is an `extern const`, whose value the C header defines — kama cannot "
                       "fold one; use it at run time, or state the number in a `comptime` constant of your own").c_str(),
                      id);
    return false;
}

// ---------------------------------------------------------------------------
// Expression evaluation
// ---------------------------------------------------------------------------

bool CEmitter::ctEvalExpr(SharedExpression e, CTEnv& env, CTValue& out)
{
    if (_ctFailed || _ctPending != CTFlow::Normal) return false;   // a failure, or an arm's `return` unwinding (KR-417)
    if (!e) return ctFail("empty expression", 0);
    if (++_ctSteps > CT_STEP_BUDGET) return ctFail("step budget exceeded — a comptime fn must terminate quickly (raise the loop bound or simplify)", e);
    if (!ctExprKindSupported(e.get())) return ctFail(kCtUnsupportedExpr, e);
    ASTNode* n = e.get();

    // --- literals ---
    if (dynamic_cast<NullNode*>(n)) { out = CTValue{}; out.isPtr = true; return true; }   // a raw pointer's one value
    // An unsuffixed integer is `isLit`: beside a typed operand it takes that operand's type, as at run time (KR-357).
    if (auto* v = dynamic_cast<Int8Node*>(n))   { out = CTValue{}; out.width = 8;  out.i = v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<Int16Node*>(n))  { out = CTValue{}; out.width = 16; out.i = v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<Int32Node*>(n))  { out = CTValue{}; out.width = 32; out.i = v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<Int64Node*>(n))  { out = CTValue{}; out.width = 64; out.i = (int64_t)v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<UInt8Node*>(n))  { out = CTValue{}; out.width = 8;  out.isSigned = false; out.i = v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<UInt16Node*>(n)) { out = CTValue{}; out.width = 16; out.isSigned = false; out.i = v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<UInt32Node*>(n)) { out = CTValue{}; out.width = 32; out.isSigned = false; out.i = v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<UInt64Node*>(n)) { out = CTValue{}; out.width = 64; out.isSigned = false; out.i = (int64_t)v->value; out.isLit = n->unsuffixed; return true; }
    if (auto* v = dynamic_cast<Float32Node*>(n)) { out = CTValue{}; out.kind = CTValue::Float; out.isF32 = true;  out.f = v->value; return true; }
    if (auto* v = dynamic_cast<Float64Node*>(n)) { out = CTValue{}; out.kind = CTValue::Float; out.isF32 = false; out.f = v->value;
                                                   out.isLit = v->unsuffixed; out.lit32 = v->value32; return true; }
    if (auto* v = dynamic_cast<BooleanNode*>(n)) { out = CTValue{}; out.kind = CTValue::Bool; out.width = 1; out.isSigned = false; out.i = v->value ? 1 : 0; return true; }
    if (auto* v = dynamic_cast<CharNode*>(n))    { out = CTValue{}; out.width = 32; out.isSigned = false; out.i = (int64_t)v->value; return true; }

    // --- text (KR-599): a literal, and interpolation whose every hole is text, as a constant's initializer states it ---
    // Concatenation is all a constant needs, and it is what Go, Java and C# fold. Formatting a number at compile time and a
    // `comptime fn` that returns text are KR-605: the interpreter would have to build text, where here it only joins it.
    if (dynamic_cast<StringNode*>(n) || dynamic_cast<InterpolatedStringNode*>(n)) {
        if (_ctDepth > 0) return ctFail(kCtTextInFn, e);
        out = CTValue{}; out.isText = true;
        if (auto* s = dynamic_cast<StringNode*>(n)) { if (s->value) out.text = *s->value; return true; }
        auto* is = dynamic_cast<InterpolatedStringNode*>(n);
        if (is->tag) return ctFail(kCtTextTag, e);
        for (size_t k = 0; k < is->parts.size(); ++k) {
            if (is->parts[k]) out.text += *is->parts[k];
            if (k >= is->holes.size()) continue;
            if (k < is->specs.size() && is->specs[k]) return ctFail(kCtTextSpec, e);
            CTValue h;
            if (!ctEvalExpr(is->holes[k], env, h)) return false;
            if (!h.isText) return ctFail(kCtTextHole, is->holes[k].get());
            out.text += h.text;
        }
        return true;
    }

    // --- sizeof(T) / alignof(T) on this build's target (KR-94) ---
    // constValue already folds this on the fast path; the interpreter needs its own arm for the cases
    // that reach here instead — a `comptime fn` body, and a deferred module constant whose initializer
    // mixes `sizeof` with a comptime-fn call (`comptime int32 X = round8(sizeof(Header));`). Both yield a
    // `usize`, at the target's width. The one fold behind both paths is CEmitter::foldLayout.
    if (auto* s = dynamic_cast<SizeofNode*>(n)) {
        int64_t sz;
        std::string why;
        if (!foldLayout(s, sz, &why))
            return ctFail((std::string(s->isAlign ? "`alignof(" : "`sizeof(") + kamaTypeText(s->type)
                           + ")` does not fold: " + why + " — use it in a run-time position, or in a `comptime "
                             "assert`, which the C compiler answers").c_str(), e);
        const int w = targetIntBits("usize");
        out = CTValue{}; out.width = w ? w : 64; out.isSigned = false; out.i = sz;
        return true;
    }

    // --- identifier: a local frame var, else a module/type comptime constant ---
    if (auto* id = dynamic_cast<IdentifierNode*>(n)) {
        if (id->value) {
            auto al = (!id->qualifier || id->qualifier->empty()) ? env.aliases.find(*id->value) : env.aliases.end();
            if (al != env.aliases.end()) {   // a `borrow` alias reads the place its window named
                CTValue* slot = ctSlot(env, al->second, n);
                if (!slot) return false;
                out = *slot;
                return true;
            }
            auto it = env.vars.find(*id->value);
            if (it != env.vars.end()) { out = it->second; return true; }
            if (ctResolveConst(std::static_pointer_cast<IdentifierNode>(e), out)) return true;
            if (_ctFailed) return false;
            // `E::V` of an enum with payloads, a variant that carries none (`Optional::None`).
            if (id->qualifier && !id->qualifier->empty()) {
                auto tq = std::make_shared<StringList>();
                for (size_t i = 0; i + 1 < id->qualifier->size(); ++i) tq->push_back((*id->qualifier)[i]);
                bool handled = false;
                bool ok = ctVariant(resolveUserName(*id->qualifier->back(), tq), *id->value, nullptr, env, e->line, out, handled);
                if (handled) return ok;
            }
            // A function's name, where an `fnptr` is wanted: the C symbol it decays to. The place it is stored judges the
            // bind by the rule every run-time bind position takes, once: a constant in ctEvalConstInit, a payload field
            // in ctVariant (rejectValueKindMismatch), so a function of another shape is refused at compile time too.
            if (isSigType(_variantTargetType)) {
                FnPtrTarget t;
                if (resolveFnPtrTarget(e, t) && (t.kind == FnPtrTarget::Function || t.kind == FnPtrTarget::Method)) {
                    out = CTValue{}; out.isFnRef = true; out.fnC = t.cName;   // its place judged the bind (below)
                    noteNoParksBind(_variantTargetType, t.cName, t.display, e->line);   // ...and a call through it may run it
                    return true;
                }
            }
            // A bare field name inside a value type's member reads `this`'s field (KR-93).
            auto self = env.vars.find("this");
            if (self != env.vars.end() && self->second.isStruct && (!id->qualifier || id->qualifier->empty()))
                for (size_t k = 0; k < self->second.fieldNames.size(); ++k)
                    if (self->second.fieldNames[k] == *id->value) { out = self->second.elems[k]; return true; }
        }
        // A type's own constant read bare, in that type's `comptime fn`: the run-time body's hint, in its words
        // (rejectUnresolvedName) — one mistake is told one thing, whichever scope it is made in (KR-97).
        if (id->value && (!id->qualifier || id->qualifier->empty()) && !_ctCurrentOwner.empty()
            && findTypeConst(_ctCurrentOwner, *id->value) != _typeConsts.end())
            return ctFail(("`" + *id->value + "` is a `comptime` constant of `" + _ctCurrentOwner
                           + "` — read it as `" + _ctCurrentOwner + "::" + *id->value + "`").c_str(), e);
        // Phrased for BOTH callers: a `comptime fn` body and (M7) a `comptime assert` predicate, which has
        // no params or locals of its own. Naming only the comptime-fn rule read as a non-sequitur there.
        if (!_ctQuiet && !_indexWalk && reportUnreachedIn(e, "a compile-time expression", e->line)) { _ctFailed = true; return false; }
        return ctFail(ctUnknownIdentifier(id->value ? *id->value : std::string("?")).c_str(), e);
    }

    // --- `this` and a field read `x.f` — a value type's member, running (KR-93) ---
    if (dynamic_cast<ThisAccessNode*>(n)) {
        auto it = env.vars.find("this");
        if (it == env.vars.end()) return ctFail("`this` is read only inside a value type's member", e);
        out = it->second;
        return true;
    }
    if (auto* ma = dynamic_cast<MemberAccessNode*>(n)) {
        if (!ma->identifier || !ma->identifier->value || !ma->expression)
            return ctFail("unsupported member access at compile time", e);
        CTValue base; if (!ctEvalExpr(ma->expression, env, base)) return false;
        const std::string& fname = *ma->identifier->value;
        if (!base.isStruct)
            return ctFail(("`." + fname + "` — only a `type value`'s fields are read at compile time").c_str(), e);
        ClassInfo& ci = _classes[base.structClass];
        for (size_t k = 0; k < base.fieldNames.size(); ++k)
            if (base.fieldNames[k] == fname) {
                Visibility fv = k < ci.fields.size() ? ci.fields[k].visibility : Visibility::Public;
                if (!ctMemberVisible(ci, fv, fname))
                    return ctFail(("'" + fname + "' is private in '" + ci.name + "'").c_str(), e);
                out = base.elems[k];
                return true;
            }
        return ctFail(("`" + demangleForDisplay(ci.name) + "` has no field `" + fname + "`").c_str(), e);
    }

    // --- cast ---
    // The run-time verbs, at compile time (KR-506): `cast` refuses what it would trap on, `try cast` builds its
    // `Optional`, and only `truncate` narrows. The interpreter used to narrow for all three.
    if (auto* c = dynamic_cast<CastNode*>(n)) {
        const std::string optDest = c->isTry ? _variantTargetType : std::string();   // its destination, as ctVariant reads it
        CTValue v; if (!ctEvalExpr(c->unaryExpression, env, v)) return false;
        const std::string dst = ctDest(c->type);   // a generic instance registered, as a destination is (KR-507)
        if (v.isStruct || (_classes.count(dst) && !isEnum(dst))) return ctMemberCast(c, dst, optDest, v, out);
        if (c->isTry) return ctTryCast(c, dst, optDest, v, out);
        CTValue proto;
        if (!ctTypeInfo(c->type, proto))
            return ctFail("cast target is not a comptime scalar type", e);
        if (!c->isTruncate && !ctCastFits(c, dst, proto, v)) return false;
        out = v; ctCoerce(proto, out); return true;
    }

    // --- unary ---
    if (auto* u = dynamic_cast<SimpleUnaryExpressionNode*>(n)) {
        CTValue v; if (!ctEvalExpr(u->expression, env, v)) return false;
        if (v.isStruct) return ctStructOperator(u->token, v, nullptr, e->line, out);   // the type's operator (KR-93)
        switch (u->token) {
            case PLUS:  out = v; return true;
            case MINUS:
                if (v.kind == CTValue::Float) { out = v; out.f = -v.f; out.lit32 = -v.lit32; return true; }
                // `-TYPE_MIN` traps at run time (KAMA_NEG), so it is refused here; an unsigned negation wraps (KR-357).
                if (v.kind == CTValue::Int && v.isSigned && (v.isLit ? v.i == INT64_MIN
                        : v.i == (v.width >= 64 ? INT64_MIN : -(int64_t)(1ULL << (v.width - 1)))))
                    return ctFail(("`-` overflows the " + std::to_string(v.isLit ? 64 : v.width)
                                   + "-bit signed type it computes in, at compile time, where run time traps").c_str(), e);
                out = v; out.i = (int64_t)(0 - (uint64_t)v.i); if (!v.isLit) ctTruncate(out); return true;
            case TILDE:
                if (v.kind == CTValue::Float) return ctFail("`~` needs an integer operand", e);
                out = v; out.i = ~v.i; if (!v.isLit) ctTruncate(out); return true;
            case EXCLAMATION:
                out = CTValue{}; out.kind = CTValue::Bool; out.width = 1; out.isSigned = false;
                out.i = (ctAsI(v) == 0) ? 1 : 0; return true;
            default: return ctFail("unsupported unary operator in comptime fn", e);
        }
    }

    // --- short-circuit logical `&&` / `||` ---
    if (auto* l = dynamic_cast<LogicalAndOrNode*>(n)) {
        CTValue lv; if (!ctEvalExpr(l->LHS, env, lv)) return false;
        bool lb = ctAsI(lv) != 0;
        out = CTValue{}; out.kind = CTValue::Bool; out.width = 1; out.isSigned = false;
        if (l->token == ANDAND) { if (!lb) { out.i = 0; return true; } }
        else                    { if (lb)  { out.i = 1; return true; } }   // OROR
        CTValue rv; if (!ctEvalExpr(l->RHS, env, rv)) return false;
        out.i = (ctAsI(rv) != 0) ? 1 : 0; return true;
    }

    // --- binary ---
    if (auto* b = dynamic_cast<BinaryExpressionNode*>(n)) {
        CTValue lv, rv;
        if (!ctEvalExpr(b->LHS, env, lv) || !ctEvalExpr(b->RHS, env, rv)) return false;
        // Text joins with `+` and nothing else (KR-599); the type rules have already refused text beside a number.
        if (lv.isText || rv.isText) {
            if (b->token != PLUS || !lv.isText || !rv.isText)
                return ctFail(kCtTextOperator, e);
            out = CTValue{}; out.isText = true; out.text = lv.text + rv.text;
            return true;
        }
        // A value type's operand: `==`/`!=` is its equality, anything else its declared operator (KR-93).
        if (lv.isStruct || rv.isStruct) {
            if (b->token == EQEQ || b->token == NOTEQ) {
                bool eq = false;
                if (!ctStructEquals(lv, rv, e->line, eq)) return false;
                out = CTValue{}; out.kind = CTValue::Bool; out.width = 1; out.isSigned = false;
                out.i = (eq == (b->token == EQEQ)) ? 1 : 0;
                return true;
            }
            return ctStructOperator(b->token, lv, &rv, e->line, out);
        }
        // An enum with payloads and a function have `==` and `!=`. Through 0.10.21 they were compared as the integer neither
        // holds, so `Some(1) == None` and two different functions were equal in a constant and not at run time.
        if (lv.isVariant || rv.isVariant || lv.isFnRef || rv.isFnRef) {
            if (b->token != EQEQ && b->token != NOTEQ)
                return ctFail("an enum with payloads and a function compare by `==` and `!=` alone at compile time", e);
            bool eq = false;
            if (!ctSame(lv, rv, e->line, eq)) return false;
            out = CTValue{}; out.kind = CTValue::Bool; out.width = 1; out.isSigned = false;
            out.i = (eq == (b->token == EQEQ)) ? 1 : 0;
            return true;
        }
        bool flt = (lv.kind == CTValue::Float || rv.kind == CTValue::Float);
        auto mkInt = [&](int64_t r) { out = CTValue{}; out.width = 64; out.isSigned = true; out.i = r; };
        auto mkBool = [&](bool r) { out = CTValue{}; out.kind = CTValue::Bool; out.width = 1; out.isSigned = false; out.i = r ? 1 : 0; };
        if (flt) {
            // The run-time rule, at compile time: a literal takes the other operand's type. Beside a typed
            // `float32` it is its float32 value and the arithmetic is float32's — each result rounded to float, which
            // is what one C `float` operation gives, since a double holds the exact result of one. Beside a typed
            // `float64` it is its float64 value. Between two literals the result is still a literal, carried as both.
            auto typedF32 = [](const CTValue& v) { return v.kind == CTValue::Float && v.isF32 && !v.isLit; };
            auto typedFloat = [](const CTValue& v) { return v.kind == CTValue::Float && !v.isLit; };
            const bool f32 = typedF32(lv) || typedF32(rv);
            const bool lit = !typedFloat(lv) && !typedFloat(rv);   // literals, and integers beside one
            auto as32 = [&](const CTValue& v) -> double {
                return v.kind == CTValue::Float ? (v.isLit ? (double)v.lit32 : v.f) : (double)(float)ctAsI(v);
            };
            double a = f32 ? as32(lv) : ctAsF(lv), c = f32 ? as32(rv) : ctAsF(rv);
            auto mkFloat = [&](double r, double r32) {
                out = CTValue{}; out.kind = CTValue::Float;
                if (f32)      { out.isF32 = true; out.f = (double)(float)r; }
                else if (lit) { out.isLit = true; out.f = r; out.lit32 = (float)r32; }
                else          out.f = r;
            };
            const double a32 = as32(lv), c32 = as32(rv);
            switch (b->token) {
                case PLUS:  mkFloat(a + c, a32 + c32); return true;
                case MINUS: mkFloat(a - c, a32 - c32); return true;
                case STAR:  mkFloat(a * c, a32 * c32); return true;
                case SLASH: mkFloat(a / c, a32 / c32); return true;
                case EQEQ:  mkBool(a == c); return true;
                case NOTEQ: mkBool(a != c); return true;
                case LT:    mkBool(a <  c); return true;
                case GT:    mkBool(a >  c); return true;
                case LEQ:   mkBool(a <= c); return true;
                case GEQ:   mkBool(a >= c); return true;
                default:    return ctFail("unsupported float operator in comptime fn", e);
            }
        }
        // Integer arithmetic at the operation's own type, as the emitted C computes it (KR-357): `T op T` is a `T`
        // (D-arith), an unsuffixed literal beside a typed operand takes that operand's type, and a shift has its left
        // operand's. Unsigned wraps at its width; signed overflow, which traps at run time, is refused. Until this,
        // every result was an unbounded int64 narrowed only at a typed store, so `(Big + 1) / 2` on a 32-bit
        // `usize` (or `uint32`, or `uint8`) read the carry run time never has. Between two literals, and beside a
        // `bool`, the result stays the unbounded literal it was: the store that types it judges it.
        const bool shiftOp = b->token == LTLT || b->token == GTGT;
        const bool ints = lv.kind == CTValue::Int && rv.kind == CTValue::Int;
        const CTValue* ty = !ints ? nullptr
                          : shiftOp ? (lv.isLit ? nullptr : &lv)
                          : (!lv.isLit && !rv.isLit) ? ((rv.width > lv.width || (rv.width == lv.width && !rv.isSigned)) ? &rv : &lv)
                          : !lv.isLit ? &lv : !rv.isLit ? &rv : nullptr;
        if (ty) {
            const int w = ty->width > 0 && ty->width < 64 ? ty->width : 64;
            const bool sg = ty->isSigned;
            const uint64_t mask = w >= 64 ? ~0ULL : ((1ULL << w) - 1);
            auto norm = [&](int64_t x) -> int64_t {   // x's low `w` bits, read as the type
                uint64_t r = (uint64_t)x & mask;
                if (sg && w < 64 && ((r >> (w - 1)) & 1)) r |= ~mask;
                return (int64_t)r;
            };
            const std::string tyName = "the " + std::to_string(w) + "-bit signed type it computes in";   // `isize`, `clong` vary
            // A literal operand must fit the type it takes, as a literal in a run-time expression must.
            for (const CTValue* o : { &lv, &rv })
                if (o->isLit && !(shiftOp && o == &rv) && norm(o->i) != o->i)
                    return ctFail(("`" + (o->isSigned || o->i >= 0 ? std::to_string(o->i) : std::to_string((uint64_t)o->i))
                                   + "` does not fit the " + std::to_string(w) + "-bit " + (sg ? "signed" : "unsigned")
                                   + " type of this operation").c_str(), e);
            const int64_t a = norm(lv.i), c = shiftOp ? rv.i : norm(rv.i);
            const uint64_t ua = (uint64_t)a & mask, uc = (uint64_t)c & mask;
            const int64_t smin = w >= 64 ? INT64_MIN : -(int64_t)(1ULL << (w - 1));
            const int64_t smax = w >= 64 ? INT64_MAX : (int64_t)((1ULL << (w - 1)) - 1);
            auto mk = [&](int64_t r) { out = CTValue{}; out.width = w; out.isSigned = sg; out.i = norm(r); };
            auto overflow = [&](const char* op) {
                return ctFail(("`" + std::string(op) + "` overflows " + tyName + ", at compile time, where run time "
                               "traps — compute in a wider type, or write `truncate<T>` to keep the low bits").c_str(), e);
            };
            int64_t r = 0;
            const int pw = w < 32 ? 32 : w;   // a shift's amount is checked against the PROMOTED width, as at run time
            switch (b->token) {
                case PLUS:  if (!sg) { mk((int64_t)(ua + uc)); return true; }
                            if (__builtin_add_overflow(a, c, &r) || r < smin || r > smax) return overflow("+");
                            mk(r); return true;
                case MINUS: if (!sg) { mk((int64_t)(ua - uc)); return true; }
                            if (__builtin_sub_overflow(a, c, &r) || r < smin || r > smax) return overflow("-");
                            mk(r); return true;
                case STAR:  if (!sg) { mk((int64_t)(ua * uc)); return true; }
                            if (__builtin_mul_overflow(a, c, &r) || r < smin || r > smax) return overflow("*");
                            mk(r); return true;
                case SLASH:
                    if (c == 0) return ctFail("division by zero in comptime fn", e);
                    if (sg && a == smin && c == -1) return overflow("/");
                    mk(sg ? a / c : (int64_t)(ua / uc)); return true;
                case PERCENT:
                    if (c == 0) return ctFail("remainder by zero in comptime fn", e);
                    if (sg && a == smin && c == -1) return overflow("%");
                    mk(sg ? a % c : (int64_t)(ua % uc)); return true;
                case LTLT: if (c < 0 || c >= pw) return ctFail("shift amount out of range in comptime fn", e);
                           mk((int64_t)((uint64_t)a << c)); return true;
                case GTGT: if (c < 0 || c >= pw) return ctFail("shift amount out of range in comptime fn", e);
                           mk(sg ? (c >= 64 ? (a < 0 ? -1 : 0) : a >> c) : (int64_t)(c >= 64 ? 0 : ua >> c)); return true;
                case AMP:   mk(a & c); return true;
                case BAR:   mk(a | c); return true;
                case CARET: mk(a ^ c); return true;
                case EQEQ:  mkBool(a == c); return true;
                case NOTEQ: mkBool(a != c); return true;
                case LT:    mkBool(sg ? a <  c : ua <  uc); return true;
                case GT:    mkBool(sg ? a >  c : ua >  uc); return true;
                case LEQ:   mkBool(sg ? a <= c : ua <= uc); return true;
                case GEQ:   mkBool(sg ? a >= c : ua >= uc); return true;
                default:    return ctFail("unsupported binary operator in comptime fn", e);
            }
        }
        int64_t a = ctAsI(lv), c = ctAsI(rv);
        // Between literals: unbounded, as before, but never past int64 — that is the C++ compiler's own overflow.
        auto lit64 = [&](bool ovf, int64_t r) {
            if (ovf) return ctFail("integer arithmetic past 64 bits at compile time", e);
            mkInt(r); out.isLit = ints; return true;
        };
        int64_t r64 = 0;
        switch (b->token) {
            case PLUS:    return lit64(__builtin_add_overflow(a, c, &r64), r64);
            case MINUS:   return lit64(__builtin_sub_overflow(a, c, &r64), r64);
            case STAR:    return lit64(__builtin_mul_overflow(a, c, &r64), r64);
            case SLASH:   if (c == 0 || (a == INT64_MIN && c == -1)) return ctFail("division by zero (or overflow) in comptime fn", e); return lit64(false, a / c);
            case PERCENT: if (c == 0 || (a == INT64_MIN && c == -1)) return ctFail("remainder by zero (or overflow) in comptime fn", e); return lit64(false, a % c);
            case LTLT:    if (c < 0 || c >= 64) return ctFail("shift amount out of range in comptime fn", e); return lit64(false, (int64_t)((uint64_t)a << c));
            case GTGT:    if (c < 0 || c >= 64) return ctFail("shift amount out of range in comptime fn", e); return lit64(false, a >> c);
            case AMP:     return lit64(false, a & c);
            case BAR:     return lit64(false, a | c);
            case CARET:   return lit64(false, a ^ c);
            case EQEQ:    mkBool(a == c); return true;
            case NOTEQ:   mkBool(a != c); return true;
            case LT:      mkBool(a <  c); return true;
            case GT:      mkBool(a >  c); return true;
            case LEQ:     mkBool(a <= c); return true;
            case GEQ:     mkBool(a >= c); return true;
            default:      return ctFail("unsupported binary operator in comptime fn", e);
        }
    }

    // --- ternary ---
    if (auto* t = dynamic_cast<TernaryExpressionNode*>(n)) {
        CTValue cnd; if (!ctEvalExpr(t->condition, env, cnd)) return false;
        return ctEvalExpr(ctAsI(cnd) != 0 ? t->LHS : t->RHS, env, out);
    }

    // --- `match` (KR-417): its value, or an arm's `return`/`break`/`continue` left pending for the statement ---
    if (auto* m = dynamic_cast<MatchNode*>(n)) {
        CTValue r;
        const CTFlow f = ctEvalMatch(m, env, true, out, r);
        if (f == CTFlow::Normal) return true;
        if (f == CTFlow::Fail) return false;
        if (env.stmtDepth == 0)   // an initializer's: no function or loop is around it at compile time
            return ctFail(ctFlowLeavesInit(f == CTFlow::Return ? "return" : f == CTFlow::Break ? "break" : "continue").c_str(),
                          _ctFlowAt ? _ctFlowAt : static_cast<const ASTNode*>(m));
        _ctPending = f; _ctPendingRet = r;
        return false;
    }

    // --- fixed-array element read `a[i]` ---
    if (auto* ea = dynamic_cast<ElementAccessNode*>(n)) {
        SharedExpression base = ea->expression ? ea->expression
                              : (ea->identifier ? std::static_pointer_cast<ExpressionNode>(ea->identifier) : SharedExpression());
        if (!base || !ea->expressionlist || ea->expressionlist->size() != 1)
            return ctFail("only single-index fixed-array access is supported in a comptime fn", e);
        CTValue arr; if (!ctEvalExpr(base, env, arr)) return false;
        if (!arr.isArray) return ctFail("indexed value is not a fixed array in comptime fn", e);
        CTValue idx; if (!ctEvalExpr((*ea->expressionlist)[0], env, idx)) return false;
        int64_t i = ctAsI(idx);
        if (i < 0 || (size_t)i >= arr.elems.size())
            return ctFail("comptime fixed-array index out of bounds", e);
        out = arr.elems[(size_t)i];
        return true;
    }

    // --- call to another comptime fn (free `f()` or type-associated `Type::name()`) ---
    if (auto* inv = dynamic_cast<InvocationNode*>(n)) {
        if (!inv->identifier) return ctEvalCallExpr(inv, env, out);   // `Type.ctor(…)` / `value.method(…)` (KR-93)
        if (!inv->identifier->value)
            return ctFail("a comptime fn may call only another `comptime fn` by name", e);
        std::vector<std::string> argNames;
        auto evalArgs = [&](std::vector<CTValue>& args, SharedParameterList params, const NsCtx& ctx) -> bool {
            return ctCallArgs(inv, env, args, argNames,
                              [&](const std::string& nm) { return ctParamDest(params, nm, nullptr, &ctx); });
        };
        // Type-associated `Type::name()` — resolve the owner type, honor visibility (private is callable
        // only from within the same type's comptime fns).
        if (inv->identifier->qualifier && !inv->identifier->qualifier->empty()) {
            auto tq = std::make_shared<StringList>();
            for (size_t i = 0; i + 1 < inv->identifier->qualifier->size(); ++i) tq->push_back((*inv->identifier->qualifier)[i]);
            std::string owner = resolveUserName(*inv->identifier->qualifier->back(), tq);
            std::string disp = *inv->identifier->qualifier->back() + "::" + *inv->identifier->value;   // source-written name
            // The owner as emission names it (KR-507): a turbofish on the qualifier names the instance (`Box::<int64>`,
            // `Fixed::<B>#(F)` with this instance's arguments), and a type parameter its argument, a class or a
            // number, whose bound's statics are then in reach.
            SharedIdentifierList qArgs = inv->identifier->qualifierGenericArgs;
            if (qArgs && !qArgs->empty() && !_classes.count(owner) && _genericTypeParams.count(owner)) {
                for (auto& ta : *qArgs) scanTypeForCollections(ta);
                registerGenericTypeInst(owner, qArgs);
                owner = genericTypeMangle(owner, qArgs);
            }
            ClassInfo* holder = nullptr;
            auto ps = inv->identifier->qualifier->size() == 1 ? _typeSubst.find(*inv->identifier->qualifier->back())
                                                              : _typeSubst.end();
            const bool viaParam = ps != _typeSubst.end() && ps->second;
            if (viaParam) {
                holder = conformanceHolderOf(ps->second);
                if (holder && _classes.count(holder->name) && &_classes[holder->name] == holder) owner = holder->name;
            } else {
                auto oc = _classes.find(owner);
                if (oc != _classes.end()) holder = &oc->second;
            }
            {   // `E::V(field: …)`, a variant with its payload
                bool handled = false;
                bool ok = ctVariant(owner, *inv->identifier->value, inv, env, e->line, out, handled);
                if (handled) return ok;
            }
            auto mit = _comptimeMethods.find(owner + "::" + *inv->identifier->value);
            if (mit == _comptimeMethods.end()) {
                bool handled = false;   // a value type's `static fn` runs too (KR-93), and a number's through its bound
                bool ok = ctStaticMember(holder, viaParam, *inv->identifier->value, disp, inv, env, e->line, out, handled);
                if (handled) return ok;
                return ctFail(ctNotCompileTimeCallee(disp).c_str(), e);
            }
            // ...or a `friend` grant names it. This is the THIRD access-check path — canAccess (emitter)
            // and visibleFrom (query) are the other two — and it was the one that knew nothing about
            // grants, so `friend P[secret]` on a `comptime fn` resolved and was then refused here anyway
            // (KR-80). SPEC says a type's `comptime` members are visibility-controlled like any other, so
            // "controlled" has to include who the owner lets in.
            //
            // The accessing context is a TYPE (`_ctCurrentOwner`, the type whose comptime fn is running),
            // never a function, so only a class-accessor grant can match — a `friend someFn[…]` cannot
            // reach here, because there is no function context at compile-time evaluation to be.
            if (mit->second.vis == Visibility::Private && _ctCurrentOwner != owner
                && !comptimeFriendGrants(owner, *inv->identifier->value, _ctCurrentOwner))
                // The hint names the owner the way the SOURCE does (the qualifier as written), never the
                // mangled key `_ctCurrentOwner` holds — a diagnostic that prints `kF_probe__Holder` at a
                // reader is the C-name family leaking into the language (KR-67).
                return ctFail(("`" + disp + "` is a private `comptime fn` — not accessible here; "
                               "mark it `public` to call it from another scope, or have `"
                               + *inv->identifier->qualifier->back()
                               + "` grant it to the calling type: `friend <ThatType>["
                               + *inv->identifier->value + "];`").c_str(), e);
            std::vector<CTValue> args; if (!evalArgs(args, mit->second.node->params, mit->second.ctx)) return false;
            if (!ctBindByName(mit->second.node->params, argNames, args, disp, e->line)) return false;
            std::string saved = _ctCurrentOwner; _ctCurrentOwner = owner;
            const ComptimeMethod& cm = mit->second;
            bool ok = ctInDeclaringFile(cm.ctx, [&] {
                return ctEvalBody(cm.node->params, cm.node->body, cm.node->returnType, args, e->line, out); });
            _ctCurrentOwner = saved;
            return ok;
        }
        // Free `comptime fn`.
        std::string key;
        if (!isComptimeFnName(*inv->identifier->value, inv->identifier->qualifier, key)) {
            // Say what is CALLING: a type member run by name, a comptime fn's body (depth > 0), or a
            // compile-time expression itself — a constant's initializer was told "a comptime fn may call only
            // another comptime fn", about a caller that is not one (KR-95).
            const std::string& nm = *inv->identifier->value;
            // ...unless it IS one, declared where this file cannot reach it — then say that, and why.
            for (auto& kv : _comptimeFns)
                if (kv.first.size() > nm.size() + 2
                    && kv.first.compare(kv.first.size() - nm.size() - 2, std::string::npos, "__" + nm) == 0)
                    return ctFail(("`" + nm + "` is a `comptime fn` of `" + kv.second.ctx.unitPath + "`, out of this "
                                   "file's reach — " + (_exported.count(kv.first)
                                       ? std::string("import it (`import { … };`)")
                                       : std::string("it is private to that file, and leaves it only through that "
                                                     "file's `export { … };`"))).c_str(), e);
            return ctFail((!_ctRunning.empty() ? "it calls `" + nm + "`, which is not a `comptime fn`"
                                               : ctNotComptimeCall(nm, _ctDepth > 0)).c_str(), e);
        }
        const ComptimeFn& cf = _comptimeFns[key];
        std::vector<CTValue> args; if (!evalArgs(args, cf.node->parameters, cf.ctx)) return false;
        if (!ctBindByName(cf.node->parameters, argNames, args, *inv->identifier->value, e->line)) return false;
        std::string saved = _ctCurrentOwner; _ctCurrentOwner.clear();   // a free fn has no owning type
        bool ok = ctInDeclaringFile(cf.ctx, [&] { return ctEvalCall(cf.node, args, e->line, out); });
        _ctCurrentOwner = saved;
        return ok;
    }

    return ctFail(kCtUnsupportedExpr, e);
}

// Build a fixed array's element values from its initializer: `[v; N]` (fill), `[a, b, c]` (list), or
// another array expression (a var / a comptime-fn call returning an array). Each element is a typed store.
// A value for a place whose shape is known: a field, an element, a local, an array's element. An array literal has no
// element type or length of its own, so it takes both from the place it is written into, as a declaration gives them
// to `ctBuildArrayInit`; a value type or an enum names its instance from the place, as `ctEvalTo` does, and an `fnptr`
// slot (its type in `structClass`) reads a function's name as that function.
bool CEmitter::ctEvalForSlot(SharedExpression e, CTEnv& env, const CTValue& slot, CTValue& out)
{
    if (slot.isArray && dynamic_cast<ArrayLiteralNode*>(e.get())) {
        out = CTValue{}; out.isArray = true; out.elemCType = slot.elemCType;
        return ctBuildArrayInit(e, env, slot.elems.empty() ? CTValue{} : slot.elems[0], slot.elems.size(), out.elems);
    }
    return ctEvalTo(e, env, slot.isStruct || slot.isVariant || slot.isFnRef ? slot.structClass : std::string(), out);
}

bool CEmitter::ctBuildArrayInit(SharedExpression init, CTEnv& env, const CTValue& elemProto, size_t n, std::vector<CTValue>& out)
{
    auto* al = dynamic_cast<ArrayLiteralNode*>(init.get());
    if (!al) {   // an array-valued expression
        CTValue src; if (!ctEvalExpr(init, env, src)) return false;
        if (!src.isArray || src.elems.size() != n) return ctFail("comptime array initializer shape mismatch", init);
        out = src.elems; return true;
    }
    if (al->fillValue && al->fillCount) {
        CTValue fv; if (!ctEvalForSlot(al->fillValue, env, elemProto, fv)) return false;
        int64_t fc;
        if (!constValue(al->fillCount, fc)) { CTValue c; if (!ctEvalExpr(al->fillCount, env, c)) return false; fc = ctAsI(c); }
        if (fc < 0 || (size_t)fc != n) return ctFail("comptime array fill count does not match the declared size", init);
        ctCoerce(elemProto, fv);
        out.assign(n, fv);
        return true;
    }
    if (al->elements) {
        if (al->elements->size() != n) return ctFail("comptime array literal length does not match the declared size", init);
        out.clear();
        for (auto& el : *al->elements) { CTValue ev; if (!ctEvalForSlot(el, env, elemProto, ev)) return false; ctCoerce(elemProto, ev); out.push_back(ev); }
        return true;
    }
    return ctFail("unsupported comptime array initializer", init);
}

// ---------------------------------------------------------------------------
// Statement evaluation
// ---------------------------------------------------------------------------

// A statement whose expression held a value-producing `match` that took a `return`, `break` or `continue` (KR-417)
// takes that flow here: its own evaluation stopped where the arm left, as the run-time statement does.
CEmitter::CTFlow CEmitter::ctEvalStmt(SharedStatement s, CTEnv& env, CTValue& ret)
{
    ++env.stmtDepth;
    CTFlow f = ctRunStmt(s, env, ret);
    --env.stmtDepth;
    if (f == CTFlow::Fail && !_ctFailed && _ctPending != CTFlow::Normal) {
        f = _ctPending;
        if (f == CTFlow::Return) ret = _ctPendingRet;
        _ctPending = CTFlow::Normal;
    }
    return f;
}

CEmitter::CTFlow CEmitter::ctRunStmt(SharedStatement s, CTEnv& env, CTValue& ret)
{
    if (_ctFailed) return CTFlow::Fail;
    if (!s) return CTFlow::Normal;
    if (++_ctSteps > CT_STEP_BUDGET) { ctFail("step budget exceeded — a comptime fn must terminate quickly", s); return CTFlow::Fail; }
    if (!ctStmtKindSupported(s.get())) { ctFail(kCtUnsupportedStmt, s); return CTFlow::Fail; }
    ASTNode* n = s.get();

    if (auto* blk = dynamic_cast<BlockNode*>(n)) {
        if (blk->statements) for (auto& st : *blk->statements) {
            CTFlow f = ctEvalStmt(st, env, ret);
            if (f != CTFlow::Normal) return f;
        }
        return CTFlow::Normal;
    }

    // `borrow <place> as L { … }` (KR-123): `L` names the place for the block — resolved now, indices and all, so a later
    // change to an index variable does not move it, as the run-time alias's pointer does not move. The run-time
    // checks (the host's roots frozen, a read-only place's alias `const`) already held when the body was emitted.
    if (auto* bw = dynamic_cast<BorrowNode*>(n)) {
        std::vector<std::string> added;
        if (bw->bindings)
            for (auto& b : *bw->bindings) {
                if (!b || !b->host || !b->alias || !b->alias->value) continue;
                if (!dynamic_cast<ElementAccessNode*>(b->host.get()) && !dynamic_cast<MemberAccessNode*>(b->host.get())) {
                    ctFail("a `comptime fn` borrows an element or a field path of its own locals — a call that returns a "
                           "place, or a view, has no compile-time form", s);
                    return CTFlow::Fail;
                }
                CTPlace p;
                if (!ctPlaceOf(b->host, env, p) || !ctSlot(env, p, n)) return CTFlow::Fail;
                env.aliases[*b->alias->value] = p;
                added.push_back(*b->alias->value);
            }
        CTFlow f = ctEvalStmt(bw->body, env, ret);
        for (auto& al : added) env.aliases.erase(al);
        return f;
    }

    if (auto* d = dynamic_cast<LocalVariableDeclaration*>(n)) {
        // Fixed-array local (`InlineArray<T,N> t = [0; N];` / `= [a, b, c];`) — the table carrier.
        CTValue elemProto; int64_t n64; std::string elemCType;
        if (ctArrayInfo(d->type, elemProto, n64, elemCType)) {
            if (d->variables) for (auto& v : *d->variables) {
                if (!v || !v->name || !v->name->value) continue;
                // An empty value, never a copy of the element's: an array of `type value`s would inherit `isStruct`
                // and the element's field names, and render as one element (`{ .k_x = {…}, .k_y = {…} }`).
                CTValue arr; arr.isArray = true; arr.elemCType = elemCType;
                arr.elems.assign((size_t)n64, [&]{ CTValue z = elemProto; z.i = 0; z.f = 0.0; return z; }());
                if (v->initializer) {
                    if (!ctBuildArrayInit(v->initializer, env, elemProto, (size_t)n64, arr.elems)) return CTFlow::Fail;
                }
                env.vars[*v->name->value] = arr;
            }
            return CTFlow::Normal;
        }
        CTValue proto;
        if (!ctValueProto(d->type, proto)) {
            ctFail(kCtLocalType, s);
            return CTFlow::Fail;
        }
        if (d->variables) for (auto& v : *d->variables) {
            if (!v || !v->name || !v->name->value) continue;
            CTValue val;
            if (v->initializer) { if (!ctEvalTo(v->initializer, env, ctDest(d->type), val)) return CTFlow::Fail; }
            else                { val = proto; }   // zero-init
            ctCoerceTo(proto, val);
            env.vars[*v->name->value] = val;
            env.types[*v->name->value] = d->type;
        }
        return CTFlow::Normal;
    }

    if (auto* d = dynamic_cast<ConstLocalVariableDeclaration*>(n)) {
        CTValue proto;
        if (!ctValueProto(d->type, proto)) {
            ctFail(kCtConstLocalType, s);
            return CTFlow::Fail;
        }
        if (d->variables) for (auto& v : *d->variables) {
            if (!v || !v->name || !v->name->value) continue;
            CTValue val;
            if (!v->initializer || !ctEvalTo(v->initializer, env, ctDest(d->type), val)) return CTFlow::Fail;
            ctCoerceTo(proto, val);
            env.vars[*v->name->value] = val;
            env.types[*v->name->value] = d->type;
        }
        return CTFlow::Normal;
    }

    if (auto* a = dynamic_cast<AssignmentNode*>(n)) {
        if (a->token != EQ) { ctFail(kCtPlainAssign, s); return CTFlow::Fail; }
        // A write through a `borrow` alias, or into a place inside one: the root is the alias, and the place is the one
        // its window named, extended by this target's own fields and indices.
        {
            SharedExpression r = a->unaryExpression;
            for (;;) {
                if (auto* m = dynamic_cast<MemberAccessNode*>(r.get())) { r = m->expression; continue; }
                if (auto* ea = dynamic_cast<ElementAccessNode*>(r.get())) {
                    r = ea->expression ? ea->expression : std::static_pointer_cast<ExpressionNode>(ea->identifier); continue;
                }
                break;
            }
            auto* rid = dynamic_cast<IdentifierNode*>(r.get());
            if (rid && rid->value && (!rid->qualifier || rid->qualifier->empty()) && env.aliases.count(*rid->value)) {
                CTPlace p;
                if (!ctPlaceOf(a->unaryExpression, env, p)) return CTFlow::Fail;
                CTValue shape; { CTValue* s0 = ctSlot(env, p, n); if (!s0) return CTFlow::Fail; shape = *s0; }
                CTValue val; if (!ctEvalForSlot(a->expression, env, shape, val)) return CTFlow::Fail;
                CTValue* slot = ctSlot(env, p, n);
                if (!slot) return CTFlow::Fail;
                ctCoerceTo(*slot, val);
                *slot = val;
                return CTFlow::Normal;
            }
        }
        // An element write `t[i] = v`, `this.xs[i] = v`, `this.rows[r].xs[i] = v` — the table-fill primitive, into any
        // place a local or `this` reaches, as the alias write above resolves one (it took a bare local only, so a ctor
        // filling its own array field in a loop could not run at compile time).
        if (dynamic_cast<ElementAccessNode*>(a->unaryExpression.get())) {
            CTPlace p;
            if (!ctPlaceOf(a->unaryExpression, env, p)) return CTFlow::Fail;
            CTValue shape; { CTValue* s0 = ctSlot(env, p, n); if (!s0) return CTFlow::Fail; shape = *s0; }
            CTValue val; if (!ctEvalForSlot(a->expression, env, shape, val)) return CTFlow::Fail;
            CTValue* slot = ctSlot(env, p, n);
            if (!slot) return CTFlow::Fail;
            ctCoerceTo(shape, val);
            *slot = val;
            return CTFlow::Normal;
        }
        // A field write `this.f = v` / `p.f = v` / `this.a.f = v` — a value type's member, running (KR-93).
        if (dynamic_cast<MemberAccessNode*>(a->unaryExpression.get())) {
            std::vector<std::string> path;
            SharedExpression cur = a->unaryExpression;
            while (auto* m = dynamic_cast<MemberAccessNode*>(cur.get())) {
                if (!m->identifier || !m->identifier->value) { ctFail("unsupported field write at compile time", s); return CTFlow::Fail; }
                path.insert(path.begin(), *m->identifier->value);
                cur = m->expression;
            }
            std::string root;
            if (dynamic_cast<ThisAccessNode*>(cur.get())) root = "this";
            else if (auto* rid = dynamic_cast<IdentifierNode*>(cur.get()))
                if (rid->value && (!rid->qualifier || rid->qualifier->empty())) root = *rid->value;
            auto it = root.empty() ? env.vars.end() : env.vars.find(root);
            if (it == env.vars.end()) { ctFail("a compile-time field write targets `this` or a local value", s); return CTFlow::Fail; }
            CTValue shape;      // the field's shape, read before the value runs (which may rewrite `this`)
            {
                const CTValue* at = &it->second;
                for (auto& fname : path) {
                    const CTValue* next = nullptr;
                    if (at->isStruct)
                        for (size_t k = 0; k < at->fieldNames.size(); ++k)
                            if (at->fieldNames[k] == fname) { next = &at->elems[k]; break; }
                    if (!(at = next)) break;
                }
                if (at) shape = *at;
            }
            CTValue val; if (!ctEvalForSlot(a->expression, env, shape, val)) return CTFlow::Fail;
            CTValue* slot = &it->second;
            for (auto& fname : path) {
                if (!slot->isStruct) { ctFail(("`." + fname + "` is not a field of a value").c_str(), s); return CTFlow::Fail; }
                size_t k = 0;
                while (k < slot->fieldNames.size() && slot->fieldNames[k] != fname) ++k;
                if (k == slot->fieldNames.size()) { ctFail(("no field `" + fname + "`").c_str(), s); return CTFlow::Fail; }
                slot = &slot->elems[k];
            }
            ctCoerceTo(*slot, val);   // store into the field's declared width/kind
            *slot = val;
            return CTFlow::Normal;
        }
        auto* tgt = dynamic_cast<IdentifierNode*>(a->unaryExpression.get());
        if (!tgt || !tgt->value) { ctFail("comptime assignment target must be a local or an element of a local array (`a[i] = …`)", s); return CTFlow::Fail; }
        auto it = env.vars.find(*tgt->value);
        // A bare field of `this` inside a value type's member (KR-93).
        if (it == env.vars.end()) {
            auto self = env.vars.find("this");
            if (self != env.vars.end() && self->second.isStruct)
                for (size_t k = 0; k < self->second.fieldNames.size(); ++k)
                    if (self->second.fieldNames[k] == *tgt->value) {
                        const CTValue f = self->second.elems[k];
                        CTValue val; if (!ctEvalForSlot(a->expression, env, f, val)) return CTFlow::Fail;
                        ctCoerceTo(self->second.elems[k], val);
                        self->second.elems[k] = val;
                        return CTFlow::Normal;
                    }
        }
        if (it == env.vars.end()) { ctFail(("assignment to unknown local `" + *tgt->value + "` in comptime fn").c_str(), s); return CTFlow::Fail; }
        CTValue val;
        { const CTValue shape = it->second; if (!ctEvalForSlot(a->expression, env, shape, val)) return CTFlow::Fail; }
        ctCoerceTo(it->second, val);   // store into the target's declared width/kind
        it->second = val;
        return CTFlow::Normal;
    }

    if (auto* iff = dynamic_cast<IfNode*>(n)) {
        CTValue c; if (!ctEvalExpr(iff->booleanExpression, env, c)) return CTFlow::Fail;
        if (ctAsI(c) != 0) return ctEvalStmt(iff->ifStatement, env, ret);
        if (iff->elseStatement) return ctEvalStmt(iff->elseStatement, env, ret);
        return CTFlow::Normal;
    }

    if (auto* w = dynamic_cast<WhileNode*>(n)) {
        for (;;) {
            CTValue c; if (!ctEvalExpr(w->booleanExpression, env, c)) return CTFlow::Fail;
            if (ctAsI(c) == 0) break;
            CTFlow f = ctEvalStmt(w->whileStatement, env, ret);
            if (f == CTFlow::Return || f == CTFlow::Fail) return f;
            if (f == CTFlow::Break) break;
        }
        return CTFlow::Normal;
    }

    if (auto* w = dynamic_cast<DoWhileNode*>(n)) {
        for (;;) {
            CTFlow f = ctEvalStmt(w->doWhileStatement, env, ret);
            if (f == CTFlow::Return || f == CTFlow::Fail) return f;
            if (f == CTFlow::Break) break;
            CTValue c; if (!ctEvalExpr(w->booleanExpression, env, c)) return CTFlow::Fail;
            if (ctAsI(c) == 0) break;
        }
        return CTFlow::Normal;
    }

    if (auto* f = dynamic_cast<ForNode*>(n)) {
        if (f->initializerStatements) for (auto& is : *f->initializerStatements) {
            CTFlow r = ctEvalStmt(is, env, ret);
            if (r == CTFlow::Fail) return r;
        }
        for (;;) {
            if (f->booleanExpression) {
                CTValue c; if (!ctEvalExpr(f->booleanExpression, env, c)) return CTFlow::Fail;
                if (ctAsI(c) == 0) break;
            }
            CTFlow r = ctEvalStmt(f->body, env, ret);
            if (r == CTFlow::Return || r == CTFlow::Fail) return r;
            if (r == CTFlow::Break) break;
            if (f->iteratorStatements) for (auto& is : *f->iteratorStatements) {
                CTFlow ir = ctEvalStmt(is, env, ret);
                if (ir == CTFlow::Fail) return ir;
            }
        }
        return CTFlow::Normal;
    }

    if (auto* fe = dynamic_cast<ForEachNode*>(n)) {
        if (fe->isRef) { ctFail(kCtForeachRef, s); return CTFlow::Fail; }
        CTValue arr; if (!ctEvalExpr(fe->expression, env, arr)) return CTFlow::Fail;
        if (!arr.isArray) { ctFail(kCtForeachArray, s); return CTFlow::Fail; }
        if (!fe->name || !fe->name->value) return CTFlow::Normal;
        const std::string& bind = *fe->name->value;
        for (auto& elv : arr.elems) {
            env.vars[bind] = elv;   // by value (a fresh copy per iteration)
            env.types.erase(bind);   // its type is the element's, which the frame does not record
            CTFlow f = ctEvalStmt(fe->body, env, ret);
            if (f == CTFlow::Return || f == CTFlow::Fail) return f;
            if (f == CTFlow::Break) break;
        }
        return CTFlow::Normal;
    }

    if (dynamic_cast<BreakNode*>(n))    { _ctFlowAt = n; return CTFlow::Break; }
    if (dynamic_cast<ContinueNode*>(n)) { _ctFlowAt = n; return CTFlow::Continue; }

    if (auto* r = dynamic_cast<ReturnNode*>(n)) {
        _ctFlowAt = n;
        if (!r->expression) { ret = CTValue{}; ret.isVoid = true; return CTFlow::Return; }   // a `void` member's `return;`
        if (!ctEvalTo(r->expression, env, _ctReturnDest, ret)) return CTFlow::Fail;
        return CTFlow::Return;
    }

    // A `match` used as a statement: an arm's `return`, `break` or `continue` is this statement's flow (KR-417).
    if (auto* m = dynamic_cast<MatchNode*>(n)) {
        CTValue unused;
        return ctEvalMatch(m, env, false, unused, ret);
    }

    // A bare expression-statement (e.g. a call whose result is discarded).
    if (dynamic_cast<ExpressionStatementNode*>(n)) {
        if (auto ex = std::dynamic_pointer_cast<ExpressionNode>(s)) {
            CTValue tmp; if (!ctEvalExpr(ex, env, tmp)) return CTFlow::Fail;
            return CTFlow::Normal;
        }
    }

    ctFail(kCtUnsupportedStmt, s);
    return CTFlow::Fail;
}

// `match` at compile time (KR-417), by the run-time rules: the arm naming the subject's case, else `_`; a payload's fields
// bound by name into that arm (a `_` binds nothing); then the arm's expression, or its block, whose final `:=` is the
// value. The arms were held to the run-time rules where the body was checked (exhaustive, one type, every case known),
// so one arm takes every value.
CEmitter::CTFlow CEmitter::ctEvalMatch(MatchNode* m, CTEnv& env, bool asValue, CTValue& val, CTValue& ret)
{
    // The subject is typed by itself, never by the place the match's value goes (`Optional<int32> r = match (s) …`).
    const std::string dest = _variantTargetType;
    _variantTargetType.clear();
    CTValue subj;
    const bool ok = ctEvalExpr(m->subject, env, subj);
    _variantTargetType = dest;
    if (!ok) return CTFlow::Fail;
    EnumInfo* ei = subj.isVariant ? nullptr : enumInfo(subj.enumClass);
    if (!subj.isVariant && !ei) { ctFail("`match` branches on an enum's variants", m); return CTFlow::Fail; }
    MatchArmNode* arm = nullptr;
    MatchArmNode* wild = nullptr;
    if (m->arms) for (auto& a : *m->arms) {
        if (!a || !a->variantName) continue;
        if (a->isWildcard()) { wild = a.get(); continue; }
        bool hit = false;
        if (subj.isVariant) hit = *a->variantName == subj.variant;
        else for (size_t i = 0; i < ei->members.size(); ++i)
            if (ei->members[i].name == *a->variantName) {
                int64_t v;
                if (!enumMemberValue(*ei, i, v)) return CTFlow::Fail;
                hit = v == subj.i;
                break;
            }
        if (hit) { arm = a.get(); break; }
    }
    if (!arm) arm = wild;
    if (!arm) { ctFail("no `match` arm takes this value", m); return CTFlow::Fail; }

    std::vector<std::string> bound;
    if (subj.isVariant && arm->bindings)
        for (size_t b = 0; b < arm->bindings->size(); ++b) {
            const std::string& local = *(*arm->bindings)[b];
            if (local == "_") continue;
            const std::string& field = arm->labels && b < arm->labels->size() ? *(*arm->labels)[b] : local;
            size_t k = 0;
            while (k < subj.fieldNames.size() && subj.fieldNames[k] != field) ++k;
            if (k == subj.fieldNames.size()) {
                ctFail(("`" + subj.variant + "` has no field `" + field + "`").c_str(), arm);
                return CTFlow::Fail;
            }
            env.vars[local] = subj.elems[k];
            env.types.erase(local);   // a payload's type is its case's, which the frame does not record
            bound.push_back(local);
        }

    CTFlow f = CTFlow::Normal;
    if (arm->body) {
        auto st = std::dynamic_pointer_cast<StatementNode>(arm->body);
        if (!asValue && st) f = ctEvalStmt(st, env, ret);   // `case Red: x = 10;`, a call, a nested `match`
        else if (!ctEvalExpr(arm->body, env, val)) f = CTFlow::Fail;
    } else if (arm->block) {
        _variantTargetType.clear();   // the block's statements type their own places; only its `:=` takes the match's
        const auto& stmts = arm->block->statements;
        const size_t n = stmts ? stmts->size() : 0;
        for (size_t i = 0; i < n && f == CTFlow::Normal; ++i) {
            auto* av = asValue && i + 1 == n ? dynamic_cast<ArmValueNode*>((*stmts)[i].get()) : nullptr;
            if (!av) { f = ctEvalStmt((*stmts)[i], env, ret); continue; }
            _variantTargetType = dest;
            if (!ctEvalExpr(av->value, env, val)) f = CTFlow::Fail;
        }
        _variantTargetType = dest;
    }
    for (auto& b : bound) env.vars.erase(b);
    return f;
}

// ---------------------------------------------------------------------------
// Call + top-level const evaluation
// ---------------------------------------------------------------------------

// Put a call's arguments in PARAMETER order. kama arguments are named and may be written in any order, and the
// interpreter bound them by POSITION, so `sub(b: 1, a: 10)` computed `1 - 10` — a silent miscompile of every
// comptime call whose arguments were not written in declaration order (KR-93). A comptime-only call is never
// emitted, so the emitter's named-argument checks never saw it either: an unknown, missing or repeated label
// is refused here.
bool CEmitter::ctBindByName(SharedParameterList params, const std::vector<std::string>& names,
                            std::vector<CTValue>& args, const std::string& callee, int line)
{
    const size_t np = params ? params->size() : 0;
    auto pname = [&](size_t i) {
        return (*params)[i] && (*params)[i]->identifier && (*params)[i]->identifier->value
                   ? *(*params)[i]->identifier->value : std::string("?");
    };
    // The one parameter a single mistyped label left unfilled, named as the fix — as the matcher does (KR-103).
    std::string meant;
    {
        size_t unknown = 0;
        std::vector<std::string> unfilled;
        for (size_t i = 0; i < np; ++i)
            if (std::find(names.begin(), names.end(), pname(i)) == names.end()) unfilled.push_back(pname(i));
        for (auto& nm : names) {
            bool known = false;
            for (size_t i = 0; i < np; ++i) known = known || pname(i) == nm;
            if (!known) ++unknown;
        }
        if (unknown == 1 && unfilled.size() == 1) meant = unfilled[0];
    }
    std::vector<CTValue> ordered(np);
    std::vector<bool> seen(np, false);
    for (size_t k = 0; k < args.size(); ++k) {
        const std::string& nm = k < names.size() ? names[k] : std::string();
        size_t at = np;
        for (size_t i = 0; i < np; ++i)
            if (pname(i) == nm) { at = i; break; }
        if (at == np)
            return ctFail(argNoParam(callee, nm, meant).c_str(), line);
        if (seen[at])
            return ctFail(argTwice(callee, nm).c_str(), line);
        seen[at] = true;
        ordered[at] = args[k];
    }
    for (size_t i = 0; i < np; ++i)
        if (!seen[i])
            return ctFail(argMissing(callee, pname(i)).c_str(), line);
    args.swap(ordered);
    return true;
}

// Run a comptime fn's body where it was WRITTEN: its file's scope, imports and file rung, and that file named
// by a diagnostic. The caller's context is the wrong one the moment the two files differ — an exported fn
// calling its own private helper resolved the helper in the IMPORTER's file, and a failure in the body was
// blamed on the importer's file at the body's line (KR-95). Argument values are the caller's, evaluated first.
bool CEmitter::ctInDeclaringFile(const NsCtx& ctx, const std::function<bool()>& run)
{
    NsCtx saved = _nsCtx; std::string savedUnit = _collectingUnitPath;
    _nsCtx = ctx;
    if (!ctx.unitPath.empty()) _collectingUnitPath = ctx.unitPath;
    bool ok = run();
    _nsCtx = saved; _collectingUnitPath = savedUnit;
    return ok;
}

bool CEmitter::ctEvalCall(FunctionDeclarationNode* fn, const std::vector<CTValue>& args, int line, CTValue& out)
{
    if (!fn) return ctFail("comptime fn has no body", line);
    return ctEvalBody(fn->parameters, fn->block, fn->returnType, args, line, out);
}

// Shared call core: bind args to params (each a typed store), walk the body, coerce the return value.
// Used by both free `comptime fn`s and type-associated ones (whose params/body/returnType have the same shape).
bool CEmitter::ctEvalBody(SharedParameterList params, SharedBlock body, SharedIdentifier retType,
                          const std::vector<CTValue>& args, int line, CTValue& out)
{
    if (!body) return ctFail("comptime fn has no body", line);
    if (++_ctDepth > CT_MAX_DEPTH) { _ctDepth--; return ctFail("comptime fn recursion too deep", line); }

    CTEnv env;
    size_t np = params ? params->size() : 0;
    if (args.size() != np) { _ctDepth--; return ctFail("comptime fn called with the wrong number of arguments", line); }
    for (size_t i = 0; i < np; ++i) {
        auto& p = (*params)[i];
        if (!p || !p->identifier || !p->identifier->value || !p->type) { _ctDepth--; return ctFail("malformed comptime fn parameter", line); }
        CTValue proto;
        if (!ctValueProto(p->type, proto)) {
            _ctDepth--;
            // At the PARAMETER, which is where the fix goes — and where the check walk, which reads every
            // `comptime fn`, reports the same thing, so the two are one diagnostic (KR-102).
            return ctFail(kCtParamType, p->identifier);
        }
        CTValue v = args[i]; ctCoerceTo(proto, v);
        env.vars[*p->identifier->value] = v;
        env.types[*p->identifier->value] = p->type;
    }

    CTValue ret;
    std::string savedRet = _ctReturnDest; _ctReturnDest = ctDest(retType);
    CTFlow f = ctEvalStmt(body, env, ret);
    _ctReturnDest = savedRet;
    _ctDepth--;
    if (f == CTFlow::Fail) return false;
    if (f != CTFlow::Return) return ctFail("a comptime fn must return a value on every path", line);
    if (ret.isVoid) return ctFail("a comptime fn must return a value", line);

    CTValue proto;
    if (ctValueProto(retType, proto)) ctCoerceTo(proto, ret);   // scalar return coercion (aggregates pass through)
    out = ret;
    return true;
}

// ---------------------------------------------------------------------------
// KR-93: a `type value` at compile time
//
// A `comptime` may hold a small value type — `public comptime Permissions OwnerRead = Permissions.fromBits(bits:
// 0o400);` — so the interpreter runs a value type's ctor, and its methods and operators when a compile-time
// expression calls them: the dual-use widening SPEC reserved when `comptime fn` was made comptime-only. There
// is no marker on the ctor — the `comptime` at the use site is the explicit part — and a body that leaves the
// comptime subset (a print, an allocation, a call into C) is refused at the constant, naming the construct.
// ---------------------------------------------------------------------------

// A primitive C type's scalar prototype — what a generic instance's field (`T v` in `Box<int32>`) resolves to.
bool CEmitter::ctProtoOfCType(const std::string& ct, CTValue& proto)
{
    auto setInt = [&](int w, bool sgn) { proto = CTValue{}; proto.kind = CTValue::Int; proto.width = w; proto.isSigned = sgn; };
    if      (ct == "int8_t")    setInt(8, true);
    else if (ct == "int16_t")   setInt(16, true);
    else if (ct == "int32_t")   setInt(32, true);
    else if (ct == "int64_t")   setInt(64, true);
    else if (ct == "uint8_t")   setInt(8, false);
    else if (ct == "uint16_t")  setInt(16, false);
    else if (ct == "uint32_t")  setInt(32, false);
    else if (ct == "uint64_t")  setInt(64, false);
    else if (ct == "size_t" || ct == "ptrdiff_t" || ct == "long" || ct == "unsigned long") {   // KR-357
        const int w = targetIntBits(ct);
        setInt(w ? w : 64, ct == "ptrdiff_t" || ct == "long");
    }
    else if (ct == "kama_char") setInt(32, false);
    else if (ct == "bool")      { proto = CTValue{}; proto.kind = CTValue::Bool; proto.width = 1; proto.isSigned = false; }
    else if (ct == "float")     { proto = CTValue{}; proto.kind = CTValue::Float; proto.isF32 = true; }
    else if (ct == "double")    { proto = CTValue{}; proto.kind = CTValue::Float; proto.isF32 = false; }
    else if (!ct.empty() && ct.back() == '*') { proto = CTValue{}; proto.isPtr = true; }   // `UnsafePtr<T>`: null
    else return false;
    return true;
}

// The C type a compile-time value stored to `type` takes — and the DESTINATION a bare generic ctor reads its instance
// from (`comptime Metric<Vm> CPU = Metric.of(counter: 2);`), as `dotOnTypeInstance` reads it at run time: a phantom
// `E` has no other source. A generic instance it names is registered here when nothing has named it yet, because
// module and type constants fold before the pass that discovers instances (collectCollections), and a value is
// built against its class (KR-239).
std::string CEmitter::ctDest(SharedIdentifier type)
{
    if (!type) return "";
    const std::string ct = cType(type);
    if ((type->genericArgs || type->genericArg) && !_classes.count(ct)) scanTypeForCollections(type);
    return ct;
}

// Evaluate `e` for a place of class `dest` — a constant, a local, a `return`, an argument, a field.
bool CEmitter::ctEvalTo(SharedExpression e, CTEnv& env, const std::string& dest, CTValue& out)
{
    std::string saved = _variantTargetType; _variantTargetType = dest;
    bool ok = ctEvalExpr(e, env, out);
    _variantTargetType = saved;
    return ok;
}

// Run as `ci`: its scope and file, and for a generic INSTANCE its type arguments bound — `T` in `Box<int32>`'s body
// is `int32` — exactly as the emitter emits an instance's members (installOwnerScope). The file is the one the
// member was written in for the visibility check and for a diagnostic's location too: a `static` in another file
// that runs this type's ctor judged the ctor's names from the static's file, so a private field's private element
// type was refused as not exported, and at the type's line numbers under the static's file name.
CEmitter::CtOwnerScope::CtOwnerScope(CEmitter& em, const ClassInfo& ci, const MethodInfo* mi)
    : e(em), ns(em._nsCtx), subst(em._typeSubst), ref(em._refUnit), unit(em._collectingUnitPath),
      consts(em._comptimeSubst), overlay(em._boundOverlay), thisType(em._thisType), synth(em._synthContract)
{
    e._nsCtx = NsCtx{}; e._nsCtx.scope = ci.scope; e._nsCtx.usings = ci.usings; e._nsCtx.symbolAliases = ci.symbolAliases;
    e.restoreFileRung(e._nsCtx, ci.declFile);
    e._typeSubst.clear();
    e.installOwnerScope(ci.name);
    // An instance's const arguments and bound overlay, as emitGenericTypeInst binds them for its bodies (KR-507): `F`
    // in `Fixed<int32>#(16)` is 16, and `this.raw.wide()` reaches the member `B`'s bound supplies. Another type's member
    // sees neither: the names are lexical.
    e._comptimeSubst.clear();
    e._boundOverlay.clear();
    e._synthContract.clear();
    auto gi = e._genericTypeInsts.find(ci.name);
    if (gi != e._genericTypeInsts.end()) {
        e._comptimeSubst = e.foldInstConstParams(gi->second.templateKey, gi->second.typeArgs, false);
        e.overlayTypeInst(gi->second, ci);
    }
    e._thisType = ci.name;
    // An adapter's member was written in the adapter's module, and over a built-in `This` is the target as written
    // (`int32`, not the `int32_t` the entry is named by), as implSigOf binds it.
    auto ac = mi && mi->fromAdapter ? e._adapterMethodCtx.find(mi->cName) : e._adapterMethodCtx.end();
    if (ac != e._adapterMethodCtx.end()) e._nsCtx = ac->second.first;
    if (ci.builtinTargetNode) e._typeSubst["This"] = ci.builtinTargetNode;
    // A compiler-owned type has no user unit, and a null one judges nothing, as a std template's body is walked.
    e._refUnit = e.unitOfDecl(ci.node ? static_cast<const ASTNode*>(ci.node) : ci.enumNode);
    if (ac != e._adapterMethodCtx.end()) e._collectingUnitPath = ac->second.second;
    else if (!ci.declFile.empty()) e._collectingUnitPath = ci.declFile;
}

CEmitter::CtOwnerScope::~CtOwnerScope()
{
    e._nsCtx = ns; e._typeSubst = subst; e._refUnit = ref; e._collectingUnitPath = unit;
    e._comptimeSubst = consts; e._boundOverlay = overlay; e._thisType = thisType; e._synthContract = synth;
}

// The argument a bare type parameter names where a type is written: `T` in `T::fromInt64(…)`, `B` in `B.fromWide(…)`.
SharedIdentifier CEmitter::ctTypeParamArg(IdentifierNode* id)
{
    if (!id || !id->value || (id->qualifier && !id->qualifier->empty())) return nullptr;
    auto it = _typeSubst.find(*id->value);
    return it == _typeSubst.end() ? nullptr : it->second;
}

// The type `e` was written with, as receiverTypeNode answers it at run time but from the frame: a binding's declared
// type, a field's as its type declares it (`raw` is `B` in `Fixed`'s own body), `this` the running type (a built-in's
// target). A field of another type is read at that type's home, where its parameters are bound.
SharedIdentifier CEmitter::ctReceiverTypeNode(SharedExpression e, CTEnv& env)
{
    if (!e) return nullptr;
    if (dynamic_cast<ThisAccessNode*>(e.get())) {
        auto bt = _typeSubst.find("This");
        return bt != _typeSubst.end() ? bt->second : (_ctCurrentOwner.empty() ? nullptr : synthId(_ctCurrentOwner));
    }
    if (auto* id = dynamic_cast<IdentifierNode*>(e.get())) {
        if (!id->value || (id->qualifier && !id->qualifier->empty())) return nullptr;
        auto t = env.types.find(*id->value);
        if (t != env.types.end()) return t->second;
        auto cs = _comptimeSubst.find(*id->value);
        return cs != _comptimeSubst.end() ? primTypeNode(cs->second.kind) : nullptr;
    }
    auto* ma = dynamic_cast<MemberAccessNode*>(e.get());
    if (!ma || !ma->identifier || !ma->identifier->value) return nullptr;
    SharedIdentifier bt = ctReceiverTypeNode(ma->expression, env);
    const std::string cls = bt ? cType(bt) : std::string();
    auto c = _classes.find(cls);
    ClassInfo* owner = c == _classes.end() ? nullptr : findFieldOwner(&c->second, *ma->identifier->value);
    if (!owner) return nullptr;
    for (auto& f : owner->fields)
        if (f.name == *ma->identifier->value)
            return owner->name == _ctCurrentOwner ? f.type : declaredTypeAtHome(owner->name, f.type);
    return nullptr;
}

// The destination parameter `name` of `params` gives its argument, read where the parameter was written: `owner`'s
// scope (a member), or the `declared` file (a `comptime fn`).
std::string CEmitter::ctParamDest(SharedParameterList params, const std::string& name, const ClassInfo* owner,
                                  const NsCtx* declared)
{
    if (params) for (auto& p : *params) {
        if (!p || !p->identifier || !p->identifier->value || *p->identifier->value != name) continue;
        if (owner) { CtOwnerScope as(*this, *owner); return ctDest(p->type); }
        NsCtx ns = _nsCtx; auto subst = _typeSubst; std::string unit = _collectingUnitPath;
        if (declared) { _nsCtx = *declared; if (!declared->unitPath.empty()) _collectingUnitPath = declared->unitPath; }
        const std::string d = ctDest(p->type);
        _nsCtx = ns; _typeSubst = subst; _collectingUnitPath = unit;
        return d;
    }
    return "";
}

// What a compile-time local, parameter or return of `type` holds: a scalar, a fixed array, a payload-less
// enum (its integer), or a `type value` whose every field is one of those. Silent — a caller says why.
bool CEmitter::ctValueProto(SharedIdentifier type, CTValue& proto)
{
    if (!type) return false;
    if (ctTypeInfo(type, proto)) return true;
    CTValue ep; int64_t n = 0; std::string ec;
    if (ctArrayInfo(type, ep, n, ec)) {
        proto = CTValue{}; proto.isArray = true; proto.elemCType = ec;
        CTValue z = ep; z.i = 0; z.f = 0.0;
        proto.elems.assign((size_t)n, z);
        return true;
    }
    const std::string ct = ctDest(type);
    if (ctProtoOfCType(ct, proto)) return true;
    if (ctEnumProto(ct, proto)) return true;
    if (ctVariantProto(ct, proto)) return true;
    if (isSigType(ct)) { proto = CTValue{}; proto.isFnRef = true; proto.structClass = ct; return true; }   // an `fnptr`
    std::string why;
    return _classes.count(ct) && ctStructProto(ct, proto, why);
}

// A payload-less enum's value: its tag's declared width (`: int64`, `: uint8`), else C's `int32_t`, and the enum itself,
// which a `match` reads its arms' values from (KR-417). It was 32 bits whatever the enum declared, so an `: int64` enum's
// `5000000000` handed to a `comptime fn` came back 705032704.
bool CEmitter::ctEnumProto(const std::string& ct, CTValue& proto)
{
    EnumInfo* ei = enumInfo(ct);
    if (!ei) return false;
    if (ei->underlyingCType.empty() || !ctProtoOfCType(ei->underlyingCType, proto)) { proto = CTValue{}; proto.width = 32; }
    proto.enumClass = ct;
    return true;
}

// An enum with payloads that owns nothing (`Optional<int32>`, `Pick::One(v: 3)`): its shape is the case not yet chosen,
// which only a store fills: a ctor sets it, or the default its type elects does (`ctFillFields`); one with neither is
// refused where the type is declared (KR-413, KR-416).
bool CEmitter::ctVariantProto(const std::string& ct, CTValue& proto)
{
    auto it = _classes.find(ct);
    if (it == _classes.end() || !it->second.isVariant || it->second.destructible) return false;   // owns a resource: never
    proto = CTValue{}; proto.isVariant = true; proto.structClass = ct;
    return true;
}

// A field's starting value on entry to every ctor of `ci`, as `emitAggregateFill` gives it at run time: its initializer
// (`int32 fd = -1;`), evaluated as the type, in the type's scope, where it was written; else the default its type
// elected (a `Level` field is `Level.info()`'s, an `Optional` field `None`), which compile time skipped, so a constant
// read `Debug` where the same ctor at run time gave `Info` (KR-416). A default by nature is the proto's zero already.
bool CEmitter::ctFillFields(ClassInfo& ci, CTValue& self, int line)
{
    for (size_t i = 0; i < ci.fields.size() && i < self.elems.size(); ++i) {
        CTValue fv;
        if (ci.fields[i].initializer) {
            std::string savedOwner = _ctCurrentOwner; _ctCurrentOwner = ci.name;
            bool ok;
            {
                CtOwnerScope as(*this, ci);
                CTEnv fenv;
                const CTValue& slot = self.elems[i];
                ok = ctEvalTo(ci.fields[i].initializer, fenv,
                              slot.isStruct || slot.isVariant || slot.isFnRef ? slot.structClass : std::string(), fv);
            }
            _ctCurrentOwner = savedOwner;
            if (!ok) return false;
        } else if (self.elems[i].isArray) {
            // A fixed array's elements, read off the field's own shape: a module constant folds before the array's
            // collection is registered, so `InlineArray<Level>#(2)` read as having no default there (`{0}`).
            CTValue e; bool has = false;
            if (!ctDefaultOf(self.elems[i].elemCType, line, e, has)) return false;
            if (!has) continue;
            fv = self.elems[i];
            for (auto& el : fv.elems) el = e;
        } else {
            bool has = false;
            if (!ctDefaultOf(fieldCType(ci.name, ci.fields[i]), line, fv, has)) return false;
            if (!has) continue;
        }
        ctCoerceTo(self.elems[i], fv);
        self.elems[i] = fv;
    }
    return true;
}

// The default `ct` ELECTED, run at compile time (`has` false when its default is its zero, by nature, or it has none):
// a type's `default ctor`, or a fixed array of elements that elect one, element by element.
bool CEmitter::ctDefaultOf(const std::string& ct, int line, CTValue& out, bool& has)
{
    has = false;
    if (!isDefaultFillable(ct) || defaultValueExpr(ct).empty()) return true;
    auto c = _classes.find(ct);
    if (c == _classes.end()) return true;
    if (c->second.isIntrinsicColl) {
        auto co = _collections.find(ct);
        if (co == _collections.end() || co->second.kind != CollKind::Fixed) return true;
        CTValue e; bool eh = false;
        if (!ctDefaultOf(co->second.elemCType, line, e, eh)) return false;
        if (!eh) return true;
        out = CTValue{}; out.isArray = true; out.elemCType = co->second.elemCType;
        out.elems.assign((size_t)co->second.constValue, e);
        has = true;
        return true;
    }
    CTEnv env;
    if (!ctConstruct(c->second, "default", nullptr, env, line, out)) return false;
    has = true;
    return true;
}

// The zeroed shape of a `type value` a compile-time value can hold. `why` names the first thing it cannot.
bool CEmitter::ctStructProto(const std::string& cls, CTValue& proto, std::string& why)
{
    auto it = _classes.find(cls);
    const std::string shown = demangleForDisplay(cls);
    if (it == _classes.end()) { why = "`" + shown + "` is not a type a compile-time value can hold"; return false; }
    ClassInfo& ci = it->second;
    if (ci.kind != TypeKind::Value) why = "`" + shown + "` is not a `type value`, and a compile-time value owns nothing";
    else if (ci.isBorrow)           why = "`" + shown + "` is a `view`";
    else if (ci.isExternStruct)     why = "`" + shown + "` has a layout a C header owns";
    else if (ci.isIntrinsicColl)    why = "`" + shown + "` is a collection";
    else if (ci.isVariant)          why = "`" + shown + "` is an enum with payloads";
    if (!why.empty()) return false;
    proto = CTValue{}; proto.isStruct = true; proto.structClass = cls;
    for (auto& f : ci.fields) {
        CTValue fv;
        // A field's type is read where the TYPE was declared, as `fieldCType` reads it: a static of std's `F32Mat3` in a
        // file that never imports `F32Vec3` still holds `F32Mat3`'s `InlineArray<F32Vec3>#(3)`.
        bool ok;
        {
            CtOwnerScope as(*this, ci);
            ok = ctTypeInfo(f.type, fv);
            if (!ok) {
                CTValue ep; int64_t n = 0; std::string ec;
                if (ctArrayInfo(f.type, ep, n, ec)) {
                    fv = CTValue{}; fv.isArray = true; fv.elemCType = ec;
                    CTValue z = ep; z.i = 0; z.f = 0.0; fv.elems.assign((size_t)n, z);
                    ok = true;
                }
            }
            // A generic field's instance (`Optional<int32>`), made here if nothing has named it yet: module constants
            // fold before the emitter reaches the code that would.
            if (!ok && f.type && (f.type->genericArgs || f.type->genericArg)) (void)ctDest(f.type);
        }
        if (!ok) {
            const std::string fct = fieldCType(ci.name, f);   // resolved where the TYPE was declared
            auto fc = _classes.find(fct);
            if (ctProtoOfCType(fct, fv)) ok = true;
            else if (ctEnumProto(fct, fv)) ok = true;
            else if (ctVariantProto(fct, fv)) ok = true;
            else if (isSigType(fct)) { fv = CTValue{}; fv.isFnRef = true; fv.structClass = fct; ok = true; }   // the ctor sets it
            else if (fc != _classes.end() && fc->second.kind == TypeKind::Value && !fc->second.isIntrinsicColl
                     && !fc->second.isBorrow && !fc->second.isExternStruct && !fc->second.isVariant) {
                std::string inner;
                if (!ctStructProto(fct, fv, inner)) { why = "`" + shown + "`'s field `" + f.name + "`: " + inner; return false; }
                ok = true;
            }
        }
        if (!ok) {
            // An instance's field is shown as its type argument (`Shape`), never the template's `T`; a fixed array as its
            // element, the part that cannot be held (a fixed array itself can be).
            const bool inst = _genericTypeInsts.count(ci.name) > 0;
            auto ga = f.type ? f.type->genericArgs : nullptr;
            const bool arr = !inst && f.type && f.type->value && *f.type->value == "InlineArray" && ga && !ga->empty()
                             && (*ga)[0] && (*ga)[0]->value;
            why = "`" + shown + "`'s field `" + f.name + "` is "
                + (arr ? "a fixed array of `" + *(*ga)[0]->value + "`, an element"
                       : "a `" + (inst ? demangleForDisplay(fieldCType(ci.name, f))
                                       : f.type && f.type->value ? *f.type->value : std::string("?")) + "`, which")
                + " a compile-time value cannot hold (a number, `bool`, `char`, an enum that owns nothing, an `fnptr`, a null "
                  "`UnsafePtr`, a fixed array, or a `type value` of those)";
            return false;
        }
        proto.fieldNames.push_back(f.name);
        proto.elems.push_back(fv);
    }
    return true;
}

void CEmitter::ctCoerceTo(const CTValue& proto, CTValue& v)
{
    if (proto.isStruct || proto.isArray || v.isStruct || v.isArray || proto.isVariant || v.isVariant) return;   // the emitter typed the aggregate
    ctCoerce(proto, v);
}

// May the code the interpreter is running reach `ci`'s member? The reader is the type whose body is running,
// else the type being collected; with neither, a function body is reading and the run-time rule answers.
bool CEmitter::ctMemberVisible(const ClassInfo& ci, Visibility vis, const std::string& member)
{
    if (vis == Visibility::Public) return true;
    const std::string& reader = !_ctCurrentOwner.empty() ? _ctCurrentOwner : _constReaderType;
    if (!reader.empty()) {
        if (reader == ci.name) return true;
        if (vis == Visibility::Protected) {
            auto rc = _classes.find(reader);
            for (ClassInfo* c = rc != _classes.end() ? rc->second.base : nullptr; c; c = c->base)
                if (c->name == ci.name) return true;
        }
        return comptimeFriendGrants(ci.name, member, reader);
    }
    return accessAllowed(const_cast<ClassInfo*>(&ci), vis, member);
}

// A call's arguments, evaluated in the CALLER's frame, with the labels they were written with.
// Each argument's destination is its parameter's type when that names a generic instance, and otherwise the
// call's own, exactly as the emitter threads an argument's (`genericCtorDest`).
bool CEmitter::ctCallArgs(InvocationNode* inv, CTEnv& env, std::vector<CTValue>& args, std::vector<std::string>& names,
                          const std::function<std::string(const std::string&)>& destOf)
{
    if (inv && inv->args) for (auto& a : *inv->args) {
        if (!a) return false;
        const std::string nm = a->name && a->name->value ? *a->name->value : std::string();
        std::string d = destOf ? destOf(nm) : std::string();
        if (!_genericTypeInstOf.count(d) && !isSigType(d)) d = _variantTargetType;   // ...or a `fnptr`, which a function's name needs
        CTValue av; if (!ctEvalTo(a->expression, env, d, av)) return false;
        args.push_back(av);
        names.push_back(nm);
    }
    return true;
}

// Run a member's body AS its type — its own privates in reach — and in its type's scope, where the names in
// the body were written. `self` is the receiver (a ctor's value under construction), written back after.
bool CEmitter::ctRunMember(ClassInfo& ci, std::vector<CTArg> bound, SharedStatement body, SharedIdentifier retType,
                           CTValue* self, const std::string& what, int line, CTValue& out, const MethodInfo* mi)
{
    if (!body) return ctFail(("`" + what + "` has no body to run at compile time").c_str(), line);
    if (++_ctDepth > CT_MAX_DEPTH) { _ctDepth--; return ctFail("comptime evaluation recursion too deep", line); }
    std::string savedOwner = _ctCurrentOwner; _ctCurrentOwner = ci.name;
    std::string savedRunning = _ctRunning; _ctRunning = what;
    std::string savedRet = _ctReturnDest;
    CTEnv env;
    CTValue ret;
    CTFlow f;
    {
        CtOwnerScope as(*this, ci, mi);
        _ctReturnDest = retType ? ctDest(retType) : ci.name;   // a ctor's `return` hands back its own type
        for (auto& b : bound) {
            CTValue proto;
            if (b.type && ctValueProto(b.type, proto)) ctCoerceTo(proto, b.value);
            env.vars[b.name] = b.value;
            if (b.type) env.types[b.name] = b.type;
        }
        if (self) env.vars["this"] = *self;
        f = ctEvalStmt(body, env, ret);
        // The return type is read as it was written, in the owner's scope: `Optional<This>` is the adapter's target.
        CTValue proto;
        if (f == CTFlow::Return && !ret.isVoid && retType && ctValueProto(retType, proto)) ctCoerceTo(proto, ret);
    }
    _ctDepth--;
    _ctReturnDest = savedRet;
    _ctCurrentOwner = savedOwner;
    _ctRunning = savedRunning;
    if (f == CTFlow::Fail) return false;
    if (self) { auto t = env.vars.find("this"); if (t != env.vars.end()) *self = t->second; }
    out = CTValue{};
    if (f == CTFlow::Return && !ret.isVoid) out = ret;
    return true;
}

// `Type.ctor(…)` at compile time: the value type's shape, zeroed, its field initializers, then the ctor body
// with `this` bound. A ctor's value is what it returned (`return this;`, a delegation `return T.other(…)`),
// else `this`. `@generate(of)` and `@generate(zero)` have no body and are built directly.
bool CEmitter::ctConstruct(ClassInfo& ci, const std::string& calledName, InvocationNode* inv, CTEnv& env, int line,
                           CTValue& out)
{
    const std::string ctorName = ctorNameOfCall(ci, calledName);   // `T.default()` runs the elected ctor (KR-358)
    const std::string shown = demangleForDisplay(ci.name) + "." + ctorName;
    // An enum's ctor builds no `this`: its body returns a case (`return Level::Info;`), run as a static member is. As a
    // value's it built an empty struct, so `comptime Level L = Level.default();` was refused against itself (KR-416).
    if (ci.isVariant || ci.isScalarEnum()) {
        auto em = ci.methods.find(ctorName);
        if (em == ci.methods.end() || !em->second.isCtor || !em->second.node)
            return ctFail(("`" + demangleForDisplay(ci.name) + "` has no ctor `" + ctorName + "`").c_str(), line);
        if (!ctMemberVisible(ci, em->second.visibility, ctorName))
            return ctFail(("'" + ctorName + "' is private in '" + ci.name + "'").c_str(), line);
        std::vector<CTValue> eargs; std::vector<std::string> enames;
        if (!ctCallArgs(inv, env, eargs, enames,
                        [&](const std::string& nm) { return ctParamDest(em->second.node->params, nm, &ci, nullptr); }))
            return false;
        if (!ctBindByName(em->second.node->params, enames, eargs, shown, line)) return false;
        std::vector<CTArg> ebound;
        for (size_t i = 0; i < eargs.size(); ++i) {
            auto& p = (*em->second.node->params)[i];
            ebound.push_back({ *p->identifier->value, p->type, eargs[i] });
        }
        return ctRunMember(ci, ebound, em->second.node->body, SharedIdentifier(), nullptr, shown, line, out, &em->second);
    }
    CTValue self; std::string why;
    if (!ctStructProto(ci.name, self, why))
        return ctFail((why + " — so `" + shown + "` cannot build a compile-time value").c_str(), line);
    auto mit = ci.methods.find(ctorName);
    const bool bodiless = mit == ci.methods.end() || !mit->second.node;
    // An argument's destination: a ctor's parameter, or for a generated `of` the field it fills.
    auto destOf = [&](const std::string& nm) -> std::string {
        if (!bodiless) return ctParamDest(mit->second.node->params, nm, &ci, nullptr);
        for (size_t i = 0; i < self.fieldNames.size(); ++i)
            if (self.fieldNames[i] == nm && self.elems[i].isStruct) return self.elems[i].structClass;
        return "";
    };
    std::vector<CTValue> args; std::vector<std::string> names;
    if (!ctCallArgs(inv, env, args, names, destOf)) return false;
    if (ctorName == "of" && ci.genOf && bodiless) {
        std::vector<bool> seen(self.elems.size(), false);
        for (size_t k = 0; k < args.size(); ++k) {
            size_t at = self.fieldNames.size();
            for (size_t i = 0; i < self.fieldNames.size(); ++i) if (self.fieldNames[i] == names[k]) { at = i; break; }
            if (at == self.fieldNames.size())
                return ctFail(("`" + shown + "` has no parameter `" + names[k] + "`").c_str(), line);
            if (seen[at]) return ctFail(("`" + shown + "` is given `" + names[k] + "` twice").c_str(), line);
            seen[at] = true;
            ctCoerceTo(self.elems[at], args[k]);
            self.elems[at] = args[k];
        }
        for (size_t i = 0; i < seen.size(); ++i)
            if (!seen[i]) return ctFail(("`" + shown + "` is missing the argument `" + self.fieldNames[i] + ":`").c_str(), line);
        out = self;
        return true;
    }
    // The bag's elected default, each field its own (KR-416, KR-418), and a C struct's zero, whose fields are C's and so
    // take their types' zero.
    if (((ctorName == "default" && ci.genDefault) || (ctorName == "zero" && ci.genZero)) && bodiless) {
        if (!args.empty()) return ctFail(("`" + shown + "` takes no arguments").c_str(), line);
        if (!ctFillFields(ci, self, line)) return false;
        out = self;
        return true;
    }
    if (mit == ci.methods.end() || !mit->second.isCtor)
        return ctFail(("`" + demangleForDisplay(ci.name) + "` has no ctor `" + ctorName + "`").c_str(), line);
    MethodInfo& mi = mit->second;
    if (!ctMemberVisible(ci, mi.visibility, ctorName))
        return ctFail(("'" + ctorName + "' is " + (mi.visibility == Visibility::Protected ? "protected" : "private")
                       + " in '" + ci.name + "'").c_str(), line);
    auto cit = ci.ctors.find(ctorName);
    if (cit != ci.ctors.end() && cit->second.isFallible)
        return ctFail(("`" + shown + "` returns a `Result`, and a compile-time value is built by a ctor that cannot "
                       "fail").c_str(), line);
    if (!mi.node || !mi.node->body) return ctFail(("`" + shown + "` has no body to run at compile time").c_str(), line);
    if (!ctBindByName(mi.node->params, names, args, shown, line)) return false;
    if (!ctFillFields(ci, self, line)) return false;
    std::vector<CTArg> bound;
    for (size_t i = 0; i < args.size(); ++i) {
        auto& p = (*mi.node->params)[i];
        bound.push_back({ *p->identifier->value, p->type, args[i] });
    }
    CTValue result;
    if (!ctRunMember(ci, bound, mi.node->body, SharedIdentifier(), &self, shown, line, result, &mi)) return false;
    out = result.isStruct ? result : self;
    if (!out.isStruct || out.structClass != ci.name)
        return ctFail(("`" + shown + "` must produce a `" + demangleForDisplay(ci.name) + "`").c_str(), line);
    return true;
}

// A call through `.`: `Type.ctor(…)` constructs; `value.method(…)` runs a method of the value's own type, and a
// method that is not `const fn` writes its receiver back when the receiver is a local or `this`.
// Which instance `Box.of(…)` on a generic builds at compile time: the run-time rule, `dotOnTypeInstance` — a
// turbofish on the type, then the destination, then the arguments — with the instance registered when it
// is the first to name it, since a constant folds before the pass that discovers instances (KR-239). The template
// comes back when nothing names one, and the caller says so.
std::string CEmitter::ctGenericInstance(MemberAccessNode* ma, const std::string& tmpl, InvocationNode* inv)
{
    if (auto* rid = dynamic_cast<IdentifierNode*>(ma->expression.get()))
        if (rid->genericArgs && !rid->genericArgs->empty())
            ctDest(std::static_pointer_cast<IdentifierNode>(ma->expression));
    std::string cls = dotOnTypeInstance(ma, tmpl, inv);
    if (!_classes.count(cls))
        if (SharedIdentifier inst = inferDotCtorInstance(inv, _localTypeNodes)) { ctDest(inst); cls = cType(inst); }
    return cls;
}

bool CEmitter::ctEvalCallExpr(InvocationNode* inv, CTEnv& env, CTValue& out)
{
    auto* ma = inv ? dynamic_cast<MemberAccessNode*>(inv->expression.get()) : nullptr;
    const int line = inv ? inv->line : 0;
    if (!ma || !ma->identifier || !ma->identifier->value || !ma->expression)
        return ctFail("a compile-time call names a `comptime fn`, a value type's ctor, or a method of a value", line);
    const std::string& member = *ma->identifier->value;
    // `Type.ctor(…)` — the receiver names a TYPE (a binding can never be named like one in reach).
    if (auto* rid = dynamic_cast<IdentifierNode*>(ma->expression.get()))
        if (rid->value && !env.vars.count(*rid->value)) {
            // A type parameter names its argument (KR-507): `B.fromWide(…)` in `Fixed<int32>`'s body is the ctor
            // `B`'s bound supplies to `int32`.
            SharedIdentifier arg = ctTypeParamArg(rid);
            ClassInfo* h = arg ? conformanceHolderOf(arg) : nullptr;
            if (h && !(_classes.count(h->name) && &_classes[h->name] == h)) {
                const std::string shown = *rid->value + "." + member;
                MethodInfo* ctor = ctFindMember(h, member, false);
                if (!ctor || !ctor->isCtor)
                    return ctFail(("`" + shown + "` — `" + demangleForDisplay(primKey(arg)) + "` has no ctor `" + member
                                   + "` that a bound of `" + *rid->value + "` supplies").c_str(), line);
                return ctCallMember(*h, *ctor, inv, env, nullptr, shown, line, out);
            }
            std::string cls = arg ? cType(arg) : resolveUserName(*rid->value, rid->qualifier);
            if (_genericTypeParams.count(cls)) cls = ctGenericInstance(ma, cls, inv);
            auto cit = _classes.find(cls);
            if (cit != _classes.end() && findTypeConst(cls, member) == _typeConsts.end())
                return ctConstruct(cit->second, member, inv, env, line, out);
            if (_genericTypeParams.count(cls))   // the run-time sentence, not "unknown identifier"
                return ctFail(unpinnedCtor(*rid->value, member).c_str(), line);
        }
    CTValue recv; if (!ctEvalExpr(ma->expression, env, recv)) return false;
    // The member as emission finds it: a receiver written with a type parameter reaches what its bound supplies (the
    // overlay), a concrete one only its type's own members. A number's members are its adapters', so a number reaches
    // them only through a bound, and the frame must say which type it was written with.
    SharedIdentifier tn = ctReceiverTypeNode(ma->expression, env);
    const bool concrete = tn && !(tn->value && _typeSubst.count(*tn->value));
    ClassInfo* holder = recv.isStruct ? &_classes[recv.structClass]
                      : tn && !recv.isVariant && !recv.isArray ? conformanceHolderOf(tn) : nullptr;
    if (!holder) return ctFail(ctNotValueMethod(member).c_str(), line);
    ClassInfo& ci = *holder;
    const std::string typeShown = demangleForDisplay(recv.isStruct ? ci.name : primKey(tn));
    const std::string shown = typeShown + "." + member;
    MethodInfo* found = ctFindMember(&ci, member, concrete);
    if (!found || found->isCtor || found->isStatic || found->isOperator)
        return ctFail(("`" + typeShown + "` has no method `" + member + "`").c_str(), line);
    MethodInfo& mi = *found;
    if (!ctMemberVisible(ci, mi.visibility, member))
        return ctFail(("'" + member + "' is " + (mi.visibility == Visibility::Protected ? "protected" : "private")
                       + " in '" + ci.name + "'").c_str(), line);
    CTValue self = recv;
    if (!ctCallMember(ci, mi, inv, env, &self, shown, line, out)) return false;
    if (!mi.isConst && recv.isStruct) {   // a number is its method's `this` by value, as at run time
        if (auto* rid = dynamic_cast<IdentifierNode*>(ma->expression.get())) {
            if (rid->value && (!rid->qualifier || rid->qualifier->empty())) {
                auto it = env.vars.find(*rid->value);
                if (it != env.vars.end()) it->second = self;
            }
        } else if (dynamic_cast<ThisAccessNode*>(ma->expression.get())) {
            env.vars["this"] = self;
        }
    }
    return true;
}

// `Type::name(…)` naming a value type's `static fn` — the dual-use widening reaches it too. `handled` is false
// when `owner` has no such static, so the caller keeps its own diagnostic.
bool CEmitter::ctStaticMember(ClassInfo* holder, bool viaParam, const std::string& name, const std::string& shown,
                              InvocationNode* inv, CTEnv& env, int line, CTValue& out, bool& handled)
{
    handled = false;
    if (!holder) return false;
    ClassInfo& ci = *holder;
    MethodInfo* found = ctFindMember(&ci, name, !viaParam);
    if (!found || !found->isStatic || found->isCtor || found->isOperator || !found->node) return false;
    handled = true;
    MethodInfo& mi = *found;
    if (!ctMemberVisible(ci, mi.visibility, name))
        return ctFail(("'" + name + "' is private in '" + ci.name + "'").c_str(), line);
    return ctCallMember(ci, mi, inv, env, nullptr, shown, line, out);
}

MethodInfo* CEmitter::ctFindMember(ClassInfo* ci, const std::string& name, bool concrete)
{
    const bool saved = _concreteReceiver;
    _concreteReceiver = concrete;
    MethodInfo* mi = findMethod(ci, name, nullptr);
    _concreteReceiver = saved;
    return mi;
}

// `mi` of `ci` called with `inv`'s arguments, each read for its parameter's type, `self` the receiver if it has one.
bool CEmitter::ctCallMember(ClassInfo& ci, MethodInfo& mi, InvocationNode* inv, CTEnv& env, CTValue* self,
                            const std::string& shown, int line, CTValue& out)
{
    if (!mi.node || !mi.node->body) return ctFail(("`" + shown + "` has no body to run at compile time").c_str(), line);
    std::vector<CTValue> args; std::vector<std::string> names;
    if (!ctCallArgs(inv, env, args, names,
                    [&](const std::string& nm) { return ctParamDest(mi.node->params, nm, &ci, nullptr); })) return false;
    if (!ctBindByName(mi.node->params, names, args, shown, line)) return false;
    std::vector<CTArg> bound;
    for (size_t i = 0; i < args.size(); ++i) {
        auto& p = (*mi.node->params)[i];
        bound.push_back({ *p->identifier->value, p->type, args[i] });
    }
    return ctRunMember(ci, bound, mi.node->body, mi.returnType, self, shown, line, out, &mi);
}

// `E::V` and `E::V(field: …)` of an enum with payloads: the tag and the payload, each field built for its own type,
// as emitVariantConstruction builds it at run time. A generic enum's instance is the destination's (`Optional::None`
// stored to an `Optional<F>`), read by resolveVariantType as the run-time construction reads it.
bool CEmitter::ctVariant(const std::string& owner, const std::string& name, InvocationNode* inv, CTEnv& env, int line,
                         CTValue& out, bool& handled)
{
    handled = false;
    ClassInfo* vt = resolveVariantType(owner);
    if (!vt) return false;
    const VariantCase* vc = nullptr;
    for (auto& c : vt->variants) if (c.name == name) { vc = &c; break; }
    if (!vc) return false;
    handled = true;
    const std::string shown = demangleForDisplay(vt->name) + "::" + name;
    const size_t argc = inv && inv->args ? inv->args->size() : 0;
    if (!inv && !vc->payload.empty())
        return ctFail(("`" + shown + "` carries a payload — write `" + name + "(…)` with its fields").c_str(), line);
    if (argc != vc->payload.size())
        return ctFail(("`" + shown + "` takes " + std::to_string(vc->payload.size()) + " payload field(s), got "
                       + std::to_string(argc)).c_str(), line);
    CTValue v; v.isVariant = true; v.structClass = vt->name; v.variant = name;
    for (const auto& f : vc->payload) {
        ArgumentNode* arg = nullptr;
        if (inv && inv->args)
            for (auto& a : *inv->args) if (a && a->name && a->name->value && *a->name->value == f.name) arg = a.get();
        if (!arg) return ctFail(("missing payload field `" + f.name + "` for `" + shown + "`").c_str(), line);
        const std::string fdest = fieldCType(vt->name, f);
        // The kind rule a run-time payload takes (emitVariantConstruction): `Some(value: true)` into an `int32` is
        // refused, not folded to 1.
        if (!_ctQuiet && !_indexWalk) rejectValueKindMismatch(fdest, arg->expression, ("payload field `" + f.name + "`").c_str(), line);
        CTValue fv;
        if (!ctEvalTo(arg->expression, env, fdest, fv)) return false;
        CTValue proto;
        if (ctProtoOfCType(fdest, proto)) ctCoerceTo(proto, fv);   // a literal takes the field's width, as a store does
        v.fieldNames.push_back(f.name);
        v.elems.push_back(fv);
    }
    out = v;
    return true;
}

// The three verbs with a type that converts through its contract's members at either end (KR-504): the members run,
// as the run-time conversion calls them (boundConversion, boundTryConversion), so one expression has one answer on
// either side (KR-506). `cast` refuses a `None` where run time traps, and `try cast` answers it. A number in is the
// widest of its family; a number out is the member for its family, then the destination's own conversion; between two
// such types the value goes through `float64`. `truncate` goes through `lowBits` and the ctor `fromLowBits`.
bool CEmitter::ctMemberCast(CastNode* c, const std::string& dst, const std::string& optDest, const CTValue& v, CTValue& out)
{
    const int line = c->line;
    const std::string conv = std::string(c->isTruncate ? "truncate<" : c->isTry ? "try cast<" : "cast<")
                           + demangleForDisplay(_classes.count(dst) ? dst : primKeyOfCType(dst)) + ">(…)";
    const bool toType = _classes.count(dst) && !isEnum(dst);
    auto run = [&](const std::string& owner, const char* name, const CTValue* arg, const CTValue* self, CTValue& r) {
        ClassInfo& ci = _classes[owner];
        MethodInfo* mi = conversionMember(&ci, name);
        if (!mi || !mi->node || !mi->node->params)
            return ctFail(("`" + demangleForDisplay(owner) + "` has no `" + name + "` to run at compile time").c_str(), line);
        std::vector<CTArg> bound;
        if (arg && !mi->node->params->empty()) {
            auto& p = (*mi->node->params)[0];
            bound.push_back({ *p->identifier->value, p->type, *arg });
        }
        const std::string shown = demangleForDisplay(owner) + "::" + name;
        if (!mi->isCtor) {
            CTValue s; if (self) s = *self;
            return ctRunMember(ci, bound, mi->node->body, mi->returnType, self ? &s : nullptr, shown, line, r, mi);
        }
        CTValue made, result; std::string why;   // `fromLowBits` builds its `this`, as ctConstruct runs a ctor
        if (!ctStructProto(owner, made, why)) return ctFail((why + " — so `" + shown + "` cannot run at compile time").c_str(), line);
        if (!ctFillFields(ci, made, line) || !ctRunMember(ci, bound, mi->node->body, SharedIdentifier(), &made, shown, line, result, mi))
            return false;
        r = result.isStruct ? result : made;
        return true;
    };
    // `Some`'s value, or a `None`: refused for `cast`, where run time traps, and the answer's `None` for `try cast`.
    bool none = false;
    auto unwrap = [&](const CTValue& opt, CTValue& r) {
        if (opt.isVariant && opt.variant == "Some" && !opt.elems.empty()) { r = opt.elems[0]; return true; }
        if (c->isTry) { none = true; return true; }
        return ctFail(("`" + conv + "` is out of range (or NaN) at compile time, where it traps at run time").c_str(), line);
    };
    auto answer = [&](const CTValue& r) { return c->isTry ? ctTryAnswer(c, dst, optDest, none ? nullptr : &r, out) : (out = r, true); };
    CTValue r, f;
    if (v.isStruct && v.structClass == dst) return answer(v);
    if (c->isTruncate) {
        if (v.kind == CTValue::Float && !v.isStruct)
            return ctFail(("`" + conv + "` keeps the low bits of an integer, and a float has none").c_str(), line);
        CTValue bits;
        if (v.isStruct) { if (!run(v.structClass, "lowBits", nullptr, &v, bits)) return false; }
        else            { bits = v; bits.kind = CTValue::Int; bits.width = 64; bits.isSigned = false; bits.isLit = false; }
        if (toType) return run(dst, "fromLowBits", &bits, nullptr, out);
        CTValue proto;
        if (!ctTypeInfo(c->type, proto)) return ctFail(("`" + conv + "` — its target is not a comptime scalar type").c_str(), line);
        out = bits; ctCoerce(proto, out);   // the low bits, as `(T)` keeps them at run time
        return true;
    }
    if (v.isStruct && toType) {   // between two such types: through `float64`
        if (!run(v.structClass, "toFloat64", nullptr, &v, r) || !unwrap(r, f)) return false;
        if (none) return answer(f);
        return run(dst, "fromFloat64", &f, nullptr, r) && unwrap(r, f) && answer(f);
    }
    if (!v.isStruct) {   // a number in, by its family
        const char* name = v.kind == CTValue::Float ? "fromFloat64" : (v.kind == CTValue::Int && !v.isSigned) ? "fromUint64"
                                                                                                          : "fromInt64";
        return run(dst, name, &v, nullptr, r) && unwrap(r, f) && answer(f);
    }
    // A type out to a number: the member for the number's family, then the number's own conversion.
    CTValue wide, proto;
    if (!ctTypeInfo(c->type, proto)) return ctFail(("`" + conv + "` — its target is not a comptime scalar type").c_str(), line);
    const char* name = proto.kind == CTValue::Float ? (proto.isF32 ? "toFloat32" : "toFloat64")
                     : proto.isSigned ? "toInt64" : "toUint64";
    if (!run(v.structClass, name, nullptr, &v, r) || !unwrap(r, wide)) return false;
    if (c->isTry) return none ? answer(wide) : ctTryCast(c, dst, optDest, wide, out);
    if (!ctCastFits(c, dst, proto, wide)) return false;   // a narrower integer, as run time judges it (ctCoerce would wrap)
    out = wide; ctCoerce(proto, out);
    return true;
}

// The run-time test for a `cast` to an integer or `char`, on a value the compiler holds (KR-506), so one expression has
// one answer whichever side evaluates it. A float fits when its truncation does: `kama_f2i_ok`'s `lo - 1 < v < hi + 1`,
// so `cast<uint8>(-0.5)` is 0, `cast<int8>(-128.5)` is -128, and a NaN or an infinity fits nothing. An integer is read at
// its own signedness, the full width included, as `kama_narrow_chk_s`/`_u` read it: -1 is no `uint64`, and a `uint64`
// past INT64_MAX no `int64`. A `char` then refuses the surrogates. `to` is the target's shape, the width the store
// truncates at, so `usize` is the target's.
CEmitter::CtCast CEmitter::ctCastJudge(const CTValue& to, bool toChar, const CTValue& v, int64_t& lo, uint64_t& hi)
{
    const int w = to.width >= 64 || to.width <= 0 ? 64 : to.width;
    if (toChar)            { lo = 0; hi = 0x10FFFF; }
    else if (to.isSigned)  { lo = w == 64 ? INT64_MIN : -(int64_t)(1ULL << (w - 1)); hi = (1ULL << (w - 1)) - 1; }
    else                   { lo = 0; hi = w == 64 ? UINT64_MAX : (1ULL << w) - 1; }
    int64_t at;   // the value converted, for the surrogate test
    if (v.kind == CTValue::Float) {
        const double d = v.f;
        if (!((d >= (double)lo || d > (double)lo - 1.0) && d < (double)hi + 1.0)) return CtCast::OutOfRange;
        at = (int64_t)d;
    } else {
        at = v.i;
        const bool fits = (v.isSigned || v.kind == CTValue::Bool)
                        ? at >= lo && (at < 0 || (uint64_t)at <= hi)
                        : (uint64_t)at <= hi;
        if (!fits) return CtCast::OutOfRange;
    }
    return toChar && at >= 0xD800 && at <= 0xDFFF ? CtCast::Surrogate : CtCast::Fits;
}

// `cast<T>(x)` at compile time: judged, and a failure in the emitter's own words (KR-506).
bool CEmitter::ctCastFits(CastNode* c, const std::string& dst, const CTValue& to, const CTValue& v)
{
    if (to.kind != CTValue::Int || v.isStruct || v.isArray || v.isVariant || v.isPtr || v.isFnRef) return true;
    int64_t lo; uint64_t hi;
    const CtCast verdict = ctCastJudge(to, dst == "kama_char", v, lo, hi);
    if (verdict == CtCast::Fits) return true;
    if (verdict == CtCast::Surrogate) return ctFail(constSurrogateText(v.kind == CTValue::Float ? (int64_t)v.f : v.i).c_str(), c);
    const std::string nm = demangleForDisplay(primKeyOfCType(dst));
    if (v.kind == CTValue::Float) return ctFail(constFloatCastText(nm, v.f, std::to_string(lo), std::to_string(hi)).c_str(), c);
    const std::string val = v.isSigned || v.kind == CTValue::Bool ? std::to_string(v.i) : std::to_string((uint64_t)v.i);
    return ctFail(constCastOverflowText(nm, val, std::to_string(lo), std::to_string(hi)).c_str(), c);
}

// `try cast<T>`'s answer: `Some(value)`, or `None` for a null `value`, as the `Optional<T>` its destination declares,
// the destination checked as emitTryCast checks it (KR-506).
bool CEmitter::ctTryAnswer(CastNode* c, const std::string& dst, const std::string& optDest, const CTValue* value, CTValue& out)
{
    const std::string nm = (c->type && c->type->value) ? *c->type->value
                         : demangleForDisplay(_classes.count(dst) ? dst : primKeyOfCType(dst));
    auto oc = optDest.empty() ? _classes.end() : _classes.find(optDest);
    const VariantCase* someV = nullptr;
    if (oc != _classes.end() && oc->second.isVariant)
        for (auto& vc : oc->second.variants) if (vc.name == "Some" && !vc.payload.empty()) { someV = &vc; break; }
    if (!someV)
        return ctFail(("`try cast<" + nm + ">(…)` needs a declared `Optional<" + nm + ">` destination — a local, an "
                       "argument, or the function's return type — that is where its result type comes from").c_str(), c);
    const std::string held = fieldCType(optDest, someV->payload[0]);
    if (held != dst)
        return ctFail(("`try cast<" + nm + ">(…)` yields `Optional<" + nm + ">`, but this destination holds `"
                       + demangleForDisplay(_classes.count(held) ? held : primKeyOfCType(held)) + "`").c_str(), c);
    out = CTValue{}; out.isVariant = true; out.structClass = optDest; out.variant = value ? "Some" : "None";
    if (value) { out.fieldNames.push_back(someV->payload[0].name); out.elems.push_back(*value); }
    return true;
}

// `try cast<T>(x)` at compile time from a number: `Some` where `cast` converts and `None` exactly where `cast` would
// trap, as emitTryCast builds it at run time (KR-506). It yielded the bare number.
bool CEmitter::ctTryCast(CastNode* c, const std::string& dst, const std::string& optDest, const CTValue& v, CTValue& out)
{
    const std::string nm = (c->type && c->type->value) ? *c->type->value : demangleForDisplay(primKeyOfCType(dst));
    if (v.isStruct || v.isArray || v.isVariant || v.isPtr || v.isFnRef)
        return ctFail(("`try cast<" + nm + ">(…)` converts a number").c_str(), c);
    CTValue to;
    bool some = true;
    if (EnumInfo* ei = isEnum(dst) ? enumInfo(dst) : nullptr) {   // membership in the variants' values, as run time tests
        if (v.kind == CTValue::Float)
            return ctFail(("`try cast<" + nm + ">(…)` from a float: an enum's values are integers, so convert with "
                           "`try cast<int64>(…)` first").c_str(), c);
        if (ei->isExtern)
            return ctFail(("`try cast<" + nm + ">(…)` — a `type extern enum`'s values are the C header's, which kama "
                           "cannot read at compile time").c_str(), c);
        if (!ctEnumProto(dst, to)) return false;
        some = false;
        for (size_t i = 0; i < ei->members.size() && !some; ++i) {
            int64_t mv;
            if (!enumMemberValue(*ei, i, mv)) return false;
            some = v.isSigned ? mv == v.i : (mv >= 0 && (uint64_t)mv == (uint64_t)v.i);
        }
    } else if (!ctTypeInfo(c->type, to) || to.kind == CTValue::Bool) {
        return ctFail(("`try cast<" + nm + ">(…)` — only a numeric or `enum` conversion can fail, and `" + nm
                       + "` is neither. Use `cast<" + nm + ">(…)`").c_str(), c);
    } else if (to.kind == CTValue::Int) {   // into a float it is always `Some`: `cast<float32>` never traps
        int64_t lo; uint64_t hi;
        some = ctCastJudge(to, dst == "kama_char", v, lo, hi) == CtCast::Fits;
    }
    CTValue val = v; ctCoerce(to, val);
    return ctTryAnswer(c, dst, optDest, some ? &val : nullptr, out);
}

// A constant operand at a run-time site (KR-506): evaluated QUIETLY, so one that is no constant fails silently and the
// site keeps its run-time check. Its own budget, as a constant's evaluation has.
bool CEmitter::ctEvalQuiet(SharedExpression e, CTValue& out)
{
    long savedSteps = _ctSteps; int savedDepth = _ctDepth; bool savedFailed = _ctFailed, savedQuiet = _ctQuiet;
    _ctSteps = 0; _ctDepth = 0; _ctFailed = false; _ctQuiet = true;
    CTEnv env;
    const bool ok = ctEvalExpr(e, env, out) && !_ctFailed;
    _ctSteps = savedSteps; _ctDepth = savedDepth; _ctFailed = savedFailed; _ctQuiet = savedQuiet;
    return ok;
}

// An operator on a value at compile time — found as the emitter finds it: the method form (arity 1, or 0 for a
// unary) on the left operand's type, else the free form (arity 2) on either operand's type — matched by the
// token and the operand types, then its body run.
bool CEmitter::ctStructOperator(int token, const CTValue& lv, const CTValue* rv, int line, CTValue& out)
{
    const bool unary = rv == nullptr;
    // Does a declared parameter type accept this operand? A class must be the operand's own; a scalar
    // parameter takes a scalar.
    auto accepts = [&](ClassInfo& owner, SharedIdentifier pt, const CTValue& v) -> bool {
        if (!pt) return false;
        std::string pc;
        { CtOwnerScope as(*this, owner); pc = (pt->value && *pt->value == "This") ? owner.name : cType(pt); }
        if (v.isStruct) return pc == v.structClass;
        return !_classes.count(pc) || _classes[pc].isScalarEnum();   // a scalar operand takes a scalar parameter
    };
    std::vector<ClassInfo*> owners;
    if (lv.isStruct) owners.push_back(&_classes[lv.structClass]);
    if (rv && rv->isStruct && (!lv.isStruct || rv->structClass != lv.structClass)) owners.push_back(&_classes[rv->structClass]);
    for (int pass = 0; pass < 2; ++pass)
        for (ClassInfo* ci : owners)
            for (auto& kv : ci->methods) {
                MethodInfo& mi = kv.second;
                if (!mi.isOperator || !mi.opDecl || !mi.opDecl->operatorDeclarator) continue;
                auto* d = mi.opDecl->operatorDeclarator.get();
                if (d->opToken != token) continue;
                std::vector<CTArg> bound;
                CTValue self; CTValue* selfp = nullptr;
                if (pass == 0) {
                    // the method form, on the left operand's type only
                    if (ci != (lv.isStruct ? &_classes[lv.structClass] : nullptr)) continue;
                    if (unary ? mi.arity != 0 : (mi.arity != 1 || !accepts(*ci, d->param1Type, *rv))) continue;
                    if (!unary) bound.push_back({ d->param1Name && d->param1Name->value ? *d->param1Name->value : std::string(),
                                                  d->param1Type, *rv });
                    self = lv; selfp = &self;
                } else {
                    if (unary || mi.arity != 2) continue;
                    if (!accepts(*ci, d->param1Type, lv) || !accepts(*ci, d->param2Type, *rv)) continue;
                    bound.push_back({ d->param1Name && d->param1Name->value ? *d->param1Name->value : std::string(), d->param1Type, lv });
                    bound.push_back({ d->param2Name && d->param2Name->value ? *d->param2Name->value : std::string(), d->param2Type, *rv });
                }
                const std::string shown = demangleForDisplay(ci->name) + " operator" + binaryOperator(token);
                if (!ctMemberVisible(*ci, mi.visibility, kv.first))
                    return ctFail(("`" + shown + "` is private in '" + ci->name + "'").c_str(), line);
                return ctRunMember(*ci, bound, mi.opDecl->body, d->returnType, selfp, shown, line, out, &mi);
            }
    return ctFail((std::string("no `operator") + binaryOperator(token) + "` for these operands at compile time").c_str(), line);
}

// `==` on any two compile-time values, each by its own rule, as the generated C compares a field or a payload.
bool CEmitter::ctSame(const CTValue& x, const CTValue& y, int line, bool& eq)
{
    if (x.isStruct || x.isVariant) return ctStructEquals(x, y, line, eq);
    eq = false;
    if (x.isArray) {
        if (!y.isArray || x.elems.size() != y.elems.size()) return true;
        for (size_t i = 0; i < x.elems.size(); ++i) {
            if (!ctSame(x.elems[i], y.elems[i], line, eq)) return false;
            if (!eq) return true;
        }
        eq = true;
    } else if (x.isPtr || y.isPtr) eq = x.isPtr && y.isPtr;                // both null
    else if (x.isFnRef || y.isFnRef) eq = x.isFnRef && y.isFnRef && x.fnC == y.fnC;
    else if (x.isText || y.isText) eq = x.isText && y.isText && x.text == y.text;
    else eq = x.kind == CTValue::Float ? ctAsF(x) == ctAsF(y) : ctAsI(x) == ctAsI(y);
    return true;
}

// `==` on two values of one type: a hand-written `equals` (Equatable) runs; `@generate(Equatable)` compares
// memberwise, as the generated C does. A type with neither has no equality, as at run time.
bool CEmitter::ctStructEquals(const CTValue& a, const CTValue& b, int line, bool& eq)
{
    if (a.isStruct != b.isStruct || a.isVariant != b.isVariant || a.structClass != b.structClass)
        return ctFail("`==` compares two values of one type", line);
    ClassInfo& ci = _classes[a.structClass];
    auto mit = ci.methods.find("equals");
    if (mit != ci.methods.end() && mit->second.node && mit->second.node->body && mit->second.node->params
        && mit->second.node->params->size() == 1) {
        auto& p = (*mit->second.node->params)[0];
        CTValue self = a, r;
        if (!ctRunMember(ci, { { *p->identifier->value, p->type, b } }, mit->second.node->body,
                         mit->second.returnType, &self, demangleForDisplay(ci.name) + ".equals", line, r, &mit->second)) return false;
        eq = ctAsI(r) != 0;
        return true;
    }
    if (!ci.genEquatable)
        return ctFail(("`" + demangleForDisplay(ci.name) + "` has no equality — implement `Equatable`, or "
                       "`@generate(Equatable)`").c_str(), line);
    eq = a.variant == b.variant && a.elems.size() == b.elems.size();
    for (size_t i = 0; eq && i < a.elems.size(); ++i)
        if (!ctSame(a.elems[i], b.elems[i], line, eq)) return false;
    return true;
}

// A constant's initializer, for a place of `type` — a module or type `comptime`, and a module `static` (every static
// states its start, as a local does: the one rule, ruled 2026-11-15). The caller owns the evaluation's state.
bool CEmitter::ctEvalConstInit(SharedExpression init, SharedIdentifier type, const std::string& shown,
                               const std::string& what, int line, CTValue& v)
{
    CTEnv env;
    // An ARRAY-typed constant may be initialized by an array literal (`[1, 2, 3]`, `[v; N]`) as well as
    // by a `comptime fn` call: the literal goes through `ctBuildArrayInit`, the same arm a comptime
    // LOCAL's initializer takes, and bakes through the same `ctRender`. It used to be refused as
    // "unsupported expression in comptime fn" — the general evaluator has no array-literal case, on
    // purpose (an array is not a scalar value) — so a real package built a 64-entry table
    // by assignment inside a `comptime fn`. The consumer-driven audit (0.9.221) admitted the literal.
    CTValue elemProto; int64_t an; std::string aelem;
    const bool isArrayConst = ctArrayInfo(type, elemProto, an, aelem);
    const std::string dest = ctDest(type);   // the declared type names a bare generic ctor's or variant's instance
    if (isSigType(dest) && !_ctQuiet && !_indexWalk) checkFnPtrValueBind(dest, init, line);   // a function of its shape
    // ...and each element of a table of them, here, where the static is written: the walk of compile-time code that also
    // judges it runs after every graph walk, so through 0.9.1188 what a call through `table[0]` may run went unseen by
    // them all (`@noparks`, a region's reach, an isolate's boundary). A twin it reports is dropped (dropUnlocatedTwins).
    if (isArrayConst && isSigType(aelem) && !_ctQuiet && !_indexWalk)
        if (auto* al = dynamic_cast<ArrayLiteralNode*>(init.get())) {
            auto bind = [&](const SharedExpression& el) {
                const int at = el->line > 0 ? el->line : line;
                if (!rejectNullValue(aelem, el, "an element", at)) checkFnPtrValueBind(aelem, el, at);
            };
            if (al->elements) for (auto& el : *al->elements) if (el) bind(el);
            if (al->fillValue) bind(al->fillValue);
        }
    bool ok;
    if (isArrayConst && dynamic_cast<ArrayLiteralNode*>(init.get())) {
        v = CTValue{};
        v.isArray = true;
        ok = ctBuildArrayInit(init, env, elemProto, (size_t)an, v.elems);
    } else {
        ok = ctEvalTo(init, env, dest, v);
    }
    if (!ok) {
        if (!_ctFailed)
            ctFail((what + " must be a compile-time constant (a literal, an array literal, `sizeof` of a fixed-width "
                    "scalar, const arithmetic, an enum's variant, a value type built from constants, a function's name "
                    "for an `fnptr`, another `comptime`, or a `comptime fn` call) — `" + shown + "`").c_str(), line);
        return false;
    }
    // Coerce/validate against the constant's declared type, then bake.
    if (isArrayConst) {
        if (!v.isArray || (int64_t)v.elems.size() != an)
            return ctFail((what + " of an array must return an `InlineArray` of the declared size — `" + shown + "`").c_str(),
                          line);
        v.elemCType = aelem;   // bake with the constant's declared element C type
        return true;
    }
    // A constant's initializer is never emitted, so no run-time type check sees it: a value-type constant
    // must be given a value of its own type, and a scalar one a scalar (KR-93) — an enum with payloads its own
    // variant, and an `fnptr` a function.
    const std::string declared = type ? typeArgDisplay(type) : std::string("?");
    auto built = [&]() -> std::string {
        if (v.isStruct || v.isVariant) return "a `" + demangleForDisplay(v.structClass) + "`";
        if (v.isFnRef) return "a function";
        if (v.isText) return "text";
        return "a number";
    };
    // A `string` constant holds text, and text is held by a `string` constant alone (KR-599).
    if ((dest == "kama_string") != v.isText)
        return ctFail(("`" + shown + "` is declared a `" + declared + "`, and its initializer builds " + built()).c_str(), line);
    if (v.isText) return true;
    auto dcls = _classes.find(dest);
    const bool destVariant = dcls != _classes.end() && dcls->second.isVariant;
    if (v.isVariant != destVariant || (v.isVariant && v.structClass != dest) || v.isFnRef != isSigType(dest))
        return ctFail(("`" + shown + "` is declared a `" + declared + "`, and its initializer builds " + built()).c_str(), line);
    if (v.isVariant || v.isFnRef) return true;
    CTValue shape;
    const bool shaped = ctValueProto(type, shape);
    if ((shaped && shape.isStruct) != v.isStruct || (shape.isStruct && v.structClass != shape.structClass))
        return ctFail(("`" + shown + "` is declared a `" + declared + "`, and its initializer builds " + built()).c_str(), line);
    if (shaped) ctCoerce(shape, v);   // a scalar's width, an enum's type (KR-417); an aggregate keeps its shape
    return true;
}

// Evaluate the module `comptime` constants whose fold needed the interpreter (a `comptime fn` call), BEFORE
// collectCollections so a comptime-fn-derived scalar can size an array. Each is evaluated ON DEMAND — a
// constant that reads one not evaluated yet evaluates that one first (ctResolveConst) — so declaration order
// and file order do not matter, and a cycle is caught as one. Scalar results are mirrored into _moduleConsts
// (int sizing) and _comptimeConstVals (emit).
void CEmitter::evalComptimeConsts()
{
    for (auto& dc : _ctDeferredConsts) _ctDeferredState[dc.cName] = CTConstState::Pending;
    for (auto& dc : _ctDeferredConsts) evalDeferredConst(dc.cName);
}

bool CEmitter::evalDeferredConst(const std::string& cName)
{
    auto st = _ctDeferredState.find(cName);
    if (st == _ctDeferredState.end()) return true;                  // not a deferred constant
    if (st->second == CTConstState::Done) return !_ctErroredConsts.count(cName);
    CTDeferredConst* found = nullptr;
    for (auto& d : _ctDeferredConsts) if (d.cName == cName) { found = &d; break; }
    if (!found) return true;
    CTDeferredConst& dc = *found;
    st->second = CTConstState::Evaluating;
    // Its own evaluation, with its own budget and file; the reader that forced it resumes where it was.
    NsCtx saved = _nsCtx;
    long savedSteps = _ctSteps; int savedDepth = _ctDepth; bool savedFailed = _ctFailed;
    std::string savedOwner = _ctCurrentOwner;
    std::string savedUnit = _collectingUnitPath;
    _nsCtx = dc.ctx;
    // A type constant evaluates AS its type — its own private members in reach, exactly as its comptime fns
    // are — and a module constant as no type at all (KR-93).
    _ctSteps = 0; _ctDepth = 0; _ctFailed = false; _ctCurrentOwner = dc.owner;
    if (!dc.ctx.unitPath.empty()) _collectingUnitPath = dc.ctx.unitPath;   // a failure names the DECLARING file
    // The name a diagnostic shows: a type constant as the source spells it (`Palette::SIZE`), never the
    // mangled owner key it is filed under.
    const std::string shown = dc.owner.empty() ? dc.cName
                            : demangleForDisplay(dc.owner) + dc.cName.substr(dc.owner.size());
    bool good = [&]() -> bool {
        CTValue v;
        if (!ctEvalConstInit(dc.init, dc.type, shown, "a `comptime` initializer", dc.line, v)) {
            _ctErroredConsts.insert(dc.cName);   // a precise error was emitted; suppress the emit-time duplicate
            return false;
        }
        _comptimeConstVals[dc.cName] = v;
        if (v.isArray) return true;
        if (v.kind == CTValue::Int || v.kind == CTValue::Bool) {
            // Mirror an integer for const-generic array sizing, into the table that size reads: a module
            // constant's, or the type constant's own record (constArgN reads `hasValue`).
            if (dc.owner.empty()) _moduleConsts[dc.cName] = v.i;
            else {
                auto tc = _typeConsts.find(dc.cName);
                if (tc != _typeConsts.end()) { tc->second.hasValue = true; tc->second.value = v.i; }
            }
        }
        return true;
    }();
    _nsCtx = saved;
    _ctSteps = savedSteps; _ctDepth = savedDepth; _ctFailed = savedFailed;
    _ctCurrentOwner = savedOwner;
    _collectingUnitPath = savedUnit;
    _ctDeferredState[cName] = CTConstState::Done;
    return good;
}

// KR-93. A LOCAL `comptime`, evaluated by the same interpreter a module or type constant runs — so one keyword
// takes one set of initializers at every scope (a `comptime fn` call, a float, a table, another constant) — with
// the enclosing type's private members in reach, as its methods have them. It used to be checked only for
// "C can compute this", which accepted a struct's `sizeof` (a value the target's ABI decides) and refused a
// `comptime fn` call while the second diagnostic told the author to assign the call to a `comptime` constant.
bool CEmitter::evalLocalComptime(SharedIdentifier type, SharedExpression init, const std::string& name, int line,
                                 CTValue& out)
{
    long savedSteps = _ctSteps; int savedDepth = _ctDepth; bool savedFailed = _ctFailed;
    std::string savedOwner = _ctCurrentOwner;
    _ctSteps = 0; _ctDepth = 0; _ctFailed = false;
    _ctCurrentOwner = _currentClass ? _currentClass->name : std::string();
    bool ok = [&]() -> bool {
        CTEnv env; CTValue v;
        CTValue elemProto; int64_t an; std::string aelem;
        const bool isArray = ctArrayInfo(type, elemProto, an, aelem);
        bool good = (isArray && dynamic_cast<ArrayLiteralNode*>(init.get()))
                  ? (v.isArray = true, ctBuildArrayInit(init, env, elemProto, (size_t)an, v.elems))
                  : ctEvalTo(init, env, ctDest(type), v);
        if (!good) {
            if (!_ctFailed)
                ctFail(("a `comptime` local must have a compile-time-constant initializer (a literal, an array "
                        "literal, `sizeof` of a fixed-width scalar, const arithmetic, another `comptime`, or a "
                        "`comptime fn` call) — `" + name + "`; use `const` for a runtime-initialized immutable").c_str(),
                       line);
            return false;
        }
        if ((ctDest(type) == "kama_string") != v.isText)   // as ctEvalConstInit: text is a `string` constant's alone
            return ctFail(("`" + name + "` is declared a `" + (type ? typeArgDisplay(type) : std::string("?"))
                           + "`, and its initializer builds " + (v.isText ? "text" : "a number")).c_str(), line);
        if (v.isText) { out = v; return true; }
        if (isArray) {
            if (!v.isArray || (int64_t)v.elems.size() != an)
                return ctFail(("a `comptime` array local's initializer must produce an `InlineArray` of the declared "
                               "size — `" + name + "`").c_str(), line);
            v.elemCType = aelem;
            out = v;
            return true;
        }
        CTValue shape;
        const bool shaped = ctValueProto(type, shape);
        if ((shaped && shape.isStruct) != v.isStruct || (shape.isStruct && v.structClass != shape.structClass))
            return ctFail(("`" + name + "` is declared a `" + (type ? typeArgDisplay(type) : std::string("?"))
                           + "`, and its initializer builds " + (v.isStruct ? "a `" + demangleForDisplay(v.structClass) + "`"
                                                                            : std::string("a number"))).c_str(), line);
        if (shaped) ctCoerce(shape, v);   // as evalDeferredConst
        out = v;
        return true;
    }();
    _ctSteps = savedSteps; _ctDepth = savedDepth; _ctFailed = savedFailed; _ctCurrentOwner = savedOwner;
    return ok;
}

// ---------------------------------------------------------------------------
// Plain enum member values
//
// `type enum K { A = 1, B = K::A + 1 }` had no spelling that built: the initializer went to the RUNTIME
// expression emitter, so `K::A + 1` was refused by the enum-arithmetic rule (right for a VALUE, beside
// the point when the member is being DEFINED as an integer), `cast<int32>(K::A) + 1` reached clang as
// `KAMA_ADD(...)` — a `_Generic` function call in a debug build, not a constant expression, and a plain
// `+` in release: a build-mode divergence — and a cross-enum alias or a `comptime` constant emitted a C
// token that `_enums`' map order had not declared yet. Folding here, with the interpreter that already
// evaluates every `comptime` initializer, takes the initializer out of the emitter's reach entirely: the
// value-side rules never see it, and what is emitted is a decimal.
//
// A member is folded on demand and memoised, so a forward reference to a later sibling and a reference
// into another enum both work, and the only order that matters is the one C also imposes: an implicit
// member is one more than the member before it.
bool CEmitter::enumMemberValue(EnumInfo& ei, size_t idx, int64_t& out)
{
    EnumMember& m = ei.members[idx];
    if (ei.isExtern) return false;   // KR-55: never folded; the one caller that reaches here reports at the use
    if (m.hasFolded) { out = m.folded; return true; }
    if (m.folding)
        return ctFail(("enum member `" + demangleForDisplay(ei.name) + "::" + m.name
                       + "` is defined in terms of itself").c_str(), m.line);
    m.folding = true;
    bool ok = false;
    if (!m.value) {
        int64_t prev = -1;
        ok = (idx == 0) || enumMemberValue(ei, idx - 1, prev);
        if (ok) m.folded = prev + 1;
    } else {
        // Under the DECLARING enum's scope and file: an initializer reached on demand from another
        // enum's fold must still resolve its names where it was written, and blame its own file.
        NsCtx savedCtx = _nsCtx;
        std::string savedFile = _collectingUnitPath;
        // The whole context a class body gets, not scope + usings alone: without the per-symbol imports and
        // the file rung, a module constant — even one declared in the SAME file of a module — was an
        // "unknown identifier" here, so an enum in any project could not read one.
        _nsCtx = NsCtx{}; _nsCtx.scope = ei.scope; _nsCtx.usings = ei.usings; _nsCtx.symbolAliases = ei.symbolAliases;
        restoreFileRung(_nsCtx, ei.declFile);
        _collectingUnitPath = ei.declFile;

        // A sibling is spelled `K::A`, as a variant is everywhere else. Said here, with the hint the
        // identifier arm already gives, rather than left to the interpreter's "unknown identifier".
        std::function<bool(const SharedExpression&)> bareSibling = [&](const SharedExpression& e) -> bool {
            ASTNode* n = e.get();
            if (!n) return false;
            if (auto* id = dynamic_cast<IdentifierNode*>(n)) {
                if (id->value && (!id->qualifier || id->qualifier->empty()))
                    for (auto& s : ei.members)
                        if (s.name == *id->value) {
                            unsupported(("`" + s.name + "` is a variant of `" + ei.name + "` — write `"
                                         + ei.name + "::" + s.name + "`").c_str(), m.line);
                            return true;
                        }
                return false;
            }
            if (auto* b = dynamic_cast<BinaryExpressionNode*>(n))      return bareSibling(b->LHS) || bareSibling(b->RHS);
            if (auto* u = dynamic_cast<SimpleUnaryExpressionNode*>(n)) return bareSibling(u->expression);
            if (auto* c = dynamic_cast<CastNode*>(n))                  return bareSibling(c->unaryExpression);
            if (auto* l = dynamic_cast<LogicalAndOrNode*>(n))          return bareSibling(l->LHS) || bareSibling(l->RHS);
            if (auto* t = dynamic_cast<TernaryExpressionNode*>(n))
                return bareSibling(t->condition) || bareSibling(t->LHS) || bareSibling(t->RHS);
            return false;
        };
        if (!bareSibling(m.value)) {
            CTEnv env; CTValue v;
            // ...and read BY the enum, which may read its own private constants (KR-93). Through 0.9.1201 no owner was
            // set here, so `Low = Level::BASE` was refused "'BASE' is private in 'Level'".
            std::string savedOwner = _ctCurrentOwner; _ctCurrentOwner = ei.name;
            const bool evaluated = ctEvalExpr(m.value, env, v);
            _ctCurrentOwner = savedOwner;
            if (evaluated) {
                const std::string member = "`" + ei.name + "::" + m.name + "`";
                if (v.kind != CTValue::Int) {
                    unsupported(("enum member " + member + " must be an integer — its initializer is a "
                                 + std::string(v.kind == CTValue::Float ? "float" : "bool")).c_str(), m.line);
                } else {
                    // It must fit the tag: the pinned `IntType`, or C's `int` for an unpinned enum. C
                    // would truncate a pinned one in silence (`: uint8 { A = 300 }` built, and `A` was 44).
                    const bool pinned = !ei.underlyingCType.empty();
                    int  bits = 32;
                    bool sgn  = true;
                    auto dn = _enumDeclNodes.find(ei.name);
                    CTValue tag;
                    if (pinned && dn != _enumDeclNodes.end() && dn->second
                        && ctTypeInfo(dn->second->underlyingType, tag) && tag.kind == CTValue::Int) {
                        bits = tag.width; sgn = tag.isSigned;
                    }
                    bool fits = true;
                    if (bits > 0 && bits < 64) {
                        const int64_t hi = sgn ? ((int64_t)1 << (bits - 1)) - 1 : ((int64_t)1 << bits) - 1;
                        const int64_t lo = sgn ? -((int64_t)1 << (bits - 1)) : 0;
                        fits = v.i >= lo && v.i <= hi;
                    } else if (bits == 64 && !sgn) {
                        fits = v.i >= 0;   // held in int64; a `uint64` value past INT64_MAX has no spelling here
                    }
                    if (!fits)
                        unsupported(("enum member " + member + " is " + std::to_string((long long)v.i)
                                     + ", which does not fit the enum's `"
                                     + (pinned ? primKeyOfCType(ei.underlyingCType) : std::string("int32"))
                                     + "` tag" + (pinned ? "" : " (an unpinned enum's tag is `int32`; pin it with "
                                                                 "`type enum E : IntType`)")).c_str(), m.line);
                    else { m.folded = v.i; ok = true; }
                }
            }
        }
        _nsCtx = savedCtx;
        _collectingUnitPath = savedFile;
    }
    m.folding = false;
    // A member that failed counts as folded (to 0) from here on: its diagnostic has been emitted and the
    // build is refused, and re-evaluating it from every member that names it would only repeat the message.
    m.hasFolded = true;
    out = m.folded;
    return ok;
}

// Every plain enum, every member, after the module `comptime` constants are baked (an initializer may
// read one). Each top-level evaluation resets the interpreter's budget the way evalComptimeConsts does.
void CEmitter::foldEnumMembers()
{
    for (auto& kv : _enums)
        for (size_t i = 0; i < kv.second.members.size() && !kv.second.isExtern; ++i) {
            _ctSteps = 0; _ctDepth = 0; _ctFailed = false; _ctCurrentOwner.clear();
            int64_t v;
            enumMemberValue(kv.second, i, v);
        }
}

// A place expression — a local, `this`, a `borrow` alias, and fields and indices inside them — resolved to its root and
// the steps that reach it, each index evaluated once (KR-123).
bool CEmitter::ctPlaceOf(SharedExpression e, CTEnv& env, CTPlace& out)
{
    ASTNode* n = e.get();
    if (dynamic_cast<ThisAccessNode*>(n)) { out.root = "this"; out.steps.clear(); return true; }
    if (auto* id = dynamic_cast<IdentifierNode*>(n)) {
        if (!id->value || (id->qualifier && !id->qualifier->empty())) return ctFail("a compile-time place is a local, `this` or a field or element inside one", e);
        auto al = env.aliases.find(*id->value);
        if (al != env.aliases.end()) { out = al->second; return true; }
        if (env.vars.count(*id->value)) { out.root = *id->value; out.steps.clear(); return true; }
        auto self = env.vars.find("this");   // a bare field of `this`, inside a value type's member
        if (self != env.vars.end() && self->second.isStruct)
            for (auto& fname : self->second.fieldNames)
                if (fname == *id->value) { out.root = "this"; out.steps.clear(); CTStep st; st.field = fname; out.steps.push_back(st); return true; }
        return ctFail(ctUnknownIdentifier(*id->value).c_str(), e);
    }
    if (auto* m = dynamic_cast<MemberAccessNode*>(n)) {
        if (!m->identifier || !m->identifier->value || !ctPlaceOf(m->expression, env, out)) return m->identifier ? false : ctFail("unsupported field place at compile time", e);
        CTStep st; st.field = *m->identifier->value; out.steps.push_back(st);
        return true;
    }
    if (auto* ea = dynamic_cast<ElementAccessNode*>(n)) {
        SharedExpression base = ea->expression ? ea->expression : std::static_pointer_cast<ExpressionNode>(ea->identifier);
        if (!base || !ea->expressionlist || ea->expressionlist->size() != 1) return ctFail("a compile-time element place takes one index", e);
        if (!ctPlaceOf(base, env, out)) return false;
        CTValue idx; if (!ctEvalExpr((*ea->expressionlist)[0], env, idx)) return false;
        CTStep st; st.isIndex = true; st.index = ctAsI(idx); out.steps.push_back(st);
        return true;
    }
    return ctFail("a compile-time place is a local, `this` or a field or element inside one", e);
}

CEmitter::CTValue* CEmitter::ctSlot(CTEnv& env, const CTPlace& p, ASTNode* at)
{
    auto it = env.vars.find(p.root);
    if (it == env.vars.end()) { ctFail(ctUnknownIdentifier(p.root).c_str(), at); return nullptr; }
    CTValue* slot = &it->second;
    for (const CTStep& st : p.steps) {
        if (st.isIndex) {
            if (!slot->isArray) { ctFail("an index applies to a fixed array", at); return nullptr; }
            if (st.index < 0 || (size_t)st.index >= slot->elems.size()) { ctFail("comptime fixed-array index out of bounds", at); return nullptr; }
            slot = &slot->elems[(size_t)st.index];
        } else {
            if (!slot->isStruct) { ctFail(("`." + st.field + "` is not a field of a value").c_str(), at); return nullptr; }
            size_t k = 0;
            while (k < slot->fieldNames.size() && slot->fieldNames[k] != st.field) ++k;
            if (k == slot->fieldNames.size()) { ctFail(("no field `" + st.field + "`").c_str(), at); return nullptr; }
            slot = &slot->elems[k];
        }
    }
    return slot;
}
