#ifndef __KAMA_CEMIT_H__
#define __KAMA_CEMIT_H__

// C-emitting backend. An external visitor over the AST (dispatch via
// dynamic_cast for now) that writes portable C. Kept entirely out of the AST
// headers so emission can evolve without recompiling the world.

#include <ostream>
#include <sstream>     // analysis-mode throwaway sink (analyze() — the LSP query path)
#include <string>
#include <vector>
#include <map>
#include <unordered_map>   // ClassifierMemo (KR-78)
#include <unordered_set>
#include <set>
#include <algorithm>   // std::find (contract-implementor lookups in the graph-node closure)
#include <tuple>       // the frame drop's order (emitFrameDrop)
#include <functional>  // the package resolver the driver installs (setPackageResolver)
#include <cstdint>     // fixed-width ints — not transitive on all libcs (e.g. Windows UCRT)
#include <climits>     // INT_MAX — kViewUnbounded, the window rule's "nothing bounds it"
#include "kama.forward.h"
#include "kama.diagnostic.h"   // structured Diagnostic accumulated by unsupported() (query surface)
#include "kama.testrun.h"      // TestCase: what `kama test` runs (KR-747)
#include "kama.query.h"        // LSP query surface: SrcRange / DefSite / PosEntry / SymbolInfo / Location

// ---------------------------------------------------------------------------------------------
// INHERITANCE — a build-time feature switch, not a runtime one.
//
//     make                      # inheritance in
//     make KAMA_INHERITANCE=0   # a compiler built without it
//
// Two purposes, and only a preprocessor gate serves either:
//
//   1. ISOLATE THE SIZE DELTA. "What does inheritance cost the compiler?" is answerable only by
//      building the compiler both ways and subtracting. A runtime flag leaves every byte in place.
//   2. BE THE EXTRACTION POINT. kama is still deciding whether to keep inheritance at all
//      (docs/design/inheritance.md). If the answer becomes no, the `#if KAMA_INHERITANCE` blocks ARE
//      the deletion list — mechanical, complete, and already proven to compile without their contents.
//
// Purpose 2 is why the gate must stay honest: `tools/check-no-inheritance.sh` builds the KAMA_INHERITANCE=0
// compiler and exercises it, because an untested build variant rots within weeks.
//
// SCOPE: the emitter only. The grammar still PARSES `extends`/`virtual`/`base` in an inheritance-free
// build and the emitter answers with a real diagnostic, rather than the syntax error that removing the
// productions would give. That is also where the bytes are — the parser tables are generated either way,
// so gating the grammar would buy almost no delta for real bison risk (every `_opt` rule must set `$$`).
// Removing the grammar later is 5 tokens, 3 productions and 3 AST node types.
#ifndef KAMA_INHERITANCE
#define KAMA_INHERITANCE 1
#endif

// The CEILING on how many `extends` hops a class may sit below its root. Each `virtual`/`abstract class`
// still has to state its OWN budget (`virtual(maxDepth: N)`), which may not exceed this; a type whose
// budget reaches 0 must be written `final`. The compiler could infer that last step and deliberately does
// not — a designer should meet the limit as an intentional marker on the type they are writing, not as a
// surprise the first time they try to extend it once more.
//
// 2 — a root, a middle layer and a leaf — because that is what mainstream OOP designs actually use, and
// stopping short of it would push a shape people legitimately want into composition for no gain. Beyond
// it the failure modes turn asymmetric: too strict pushes a middle layer into COMPOSITION, which this
// design is happy with, while too loose grows the deep hierarchies the restriction exists to prevent.
//
// ⚠️ Objects do NOT depend on the Makefile, so changing this needs a clean rebuild of out/<platform>/
// (unlike KAMA_INHERITANCE=0, which gets its own directory).
#ifndef KAMA_INHERIT_DEPTH
#define KAMA_INHERIT_DEPTH 2
#endif
// ---------------------------------------------------------------------------------------------

// A function parameter, in declared order. Named kama arguments are matched
// against these to recover C's positional order at each call site.
struct ParamSig {
    std::string name;
    // DEFAULTED, and it has to be: a default-constructed `ParamSig` left this indeterminate, so a
    // synthesized signature built field-by-field passed `&i` where the runtime wanted a `size_t`. It
    // compiled clean on one host and failed on another, which is the worst way to find out.
    bool        byRef = false;   // ref/out => passed as a pointer (call site emits &arg)
    std::string className;    // class type (for ref upcast at call sites), "" if primitive
    // `out T x` — a WRITE-ONLY borrow: the callee must assign it on every path before returning, and may
    // not read the incoming value. Lowers identically to `ref` (a `T*`); the difference is entirely in the
    // rules, which is why the call site must SAY `out` (see emitReorderedCall) — the marker is what lets
    // the caller's definite-assignment analysis mark an otherwise-unassigned local live across the call.
    bool        isOut = false;
    bool        isConst = false;   // `const` param — emits `const T*` for FFI pointers
    bool        isHardware = false; // `hardware UnsafePtr<T>` param — emits `volatile T*` for MMIO
    // The parameter's declaration identifier — the SAME node registerBinding keys its DefSite on, which
    // is what lets a call-site LABEL be indexed as a reference to it (LSP M6 A2). Analysis-only; null for
    // the synthesized signatures of string/collection intrinsics, which have no source declaration.
    const IdentifierNode* declSite = nullptr;
    // The C type for the KIND rule alone. `className` cannot carry it for a SYNTHESIZED intrinsic
    // signature, because that field is overloaded: `ownsByValue(p.className)` is what makes a
    // by-value collection argument demand `give`/`copy`, and the read-only `kama_string__*` intrinsics
    // are deliberately exempt from that — they borrow. Naming their parameter `kama_string` to teach
    // the kind rule made 51 fixtures demand a hand-off marker for `s.contains(substring: t)`. So the
    // type checker gets a field that means exactly one thing. Empty => fall back to `className`,
    // which for every DECLARED parameter already IS the C type spelling (`paramSigsOf`).
    std::string kindCType;
    // R5 (KR-532): the C this parameter has where the callee is compiled, when it differs from `className`. A handle's
    // read-only form types `UnsafePtr<T>` as `X const*` and emits no C of its own: its members are the plain instance's
    // functions, which take an `X*`. The argument is cast to that at the call. Empty everywhere else.
    std::string cArgCast;
};

struct FuncSig {
    std::string            cName;    // mangled C name (e.g. main -> kama_main)
    // `@linkName("sym")` — the C symbol an `extern fn` binds or an `expose fn` exports, when it differs
    // from the kama name. `cName` stays the kama-derived name because it is ALSO the `_funcs` key, the
    // name every call site resolves, and what `kama query` and the LSP label a function by; only EMISSION
    // reads the symbol, through `symbolOf`. Empty when the attribute is absent.
    std::string            linkName;
    std::string            retCType; // resolved C return type (signature check)
    std::vector<ParamSig>  params;
    bool                   isPlaceReturn = false;  // `fn ref T …` — returns a place (T*), deref'd at the call site
    bool                   trackCaller = false;    // `@trackCaller`: takes the caller's location as hidden args
    bool                   isConstPlace  = false;  // `fn const ref T …` — the place is read-only (`T const*`)
    bool                   isUnsafe = false;       // `unsafe fn …` — the body may touch raw memory
    // The declaration site. Read by the LSP def-site table, and by `resolveFnPtrTarget` for the one
    // question a bind needs and `FuncSig` does not otherwise carry: whether the function is `@noheap`.
    FunctionDeclarationNode* node = nullptr;
    // The unit that DECLARED it. `node` carries a line but no file, so without this a diagnostic about
    // two declarations can only name one of them — which is what made "first declared at line 2" useless
    // once the two `main`s moved into different directories. Same record `ClassInfo::declFile` keeps for
    // a type and `_genericDeclFile` for a generic; filled from `_collectingUnitPath` at the same point.
    // It is also the file rung's key: visibility is per FILE, so "may this name reach here" is answered
    // by comparing this against the referencing unit (see `checkReach`).
    std::string            declFile;
};
// The C symbol a call, a decay to a function pointer or a definition emits for a free function.
inline const std::string& symbolOf(const FuncSig& s) { return s.linkName.empty() ? s.cName : s.linkName; }
// A signed 64-bit value as C text, for every place kama writes a value it folded. INT64_MIN has no C literal:
// `-9223372036854775808` is unary minus on a magnitude past LLONG_MAX, which C types as unsigned (clang warns
// `-Wimplicitly-unsigned-literal`), so it is spelled as <stdint.h> spells INT64_MIN. Any other value is a
// decimal literal, which C gives the first of `int`/`long`/`long long` that holds it.
inline std::string cSignedLiteral(int64_t v)
{
    return v == INT64_MIN ? "(-9223372036854775807LL - 1)" : std::to_string((long long)v);
}

// A function-pointer signature type: a bodiless `fn ret Name(params);`.
// Lowers to `typedef ret (*cName)(paramtypes);`. FunctionPtr<Name> spells `cName`.
struct SigInfo {
    std::string            cName;       // typedef name (namespace-mangled)
    FunctionDeclarationNode* node = nullptr;   // the declaration, for refreshStaleParamTypes
    std::string            retCType;    // resolved C return type (for the typedef)
    std::vector<ParamSig>  params;      // names (named-arg invoke) + C types (className)
    std::string            declFile;    // the unit that declared it — the file rung's key (see `checkReach`)
                         // `@noheap` on the `fnptr` declaration. Signature-level for the same reason
                         // `InterfaceMethod::noHeap` is: a call through the pointer is dispatched to a
                         // target the compiler cannot see, so inference stops at the slot. Declaring it
                         // is what lets the proof cross — the signature PROMISES the callee allocates
                         // nothing, every function bound to it is checked against that promise, and a
                         // `@noheap` caller may then call through it.
    bool                   isConst = false;   // `const fnptr`: every method bound to it is a `const fn`, so a
                                              // bindable over it may be called through a `const` place (KR-534)
    bool                   noHeap = false;
                         // The THREADING contract of the C API this signature is handed to (ROADMAP row
                         // 1). A callback crossing to C must say which, and it is a declaration rather
                         // than an inference because the compiler genuinely cannot know: `kama_run_loop`
                         // is `while (tick(state)) { }` and CoreAudio's render callback is another
                         // thread, and nothing in either signature says so. `@foreignEntry` makes every
                         // function bound to this type a region the module-static check walks;
                         // `@callerThread` says the callee runs on the calling isolate and nothing
                         // changes.
    bool                   foreignEntry = false;
    bool                   callerThread = false;
                         // `@noparks` (KR-3 decision 5): every function bound to this type is held to a job's rule
                         // where it is bound, so a job may call through the pointer (checkJobChunks).
    bool                   noParks = false;
    std::string            shown;   // the declaration as written, `fnptr void PanicHandler(const ref PanicInfo info)`
};

// What a `fnptr`-typed destination is being bound to, as resolved by `resolveFnPtrTarget`. One record
// for the two paths that must agree — `emitFnPtrBind` lowers it, `checkFnPtrValueBind` judges it — so a
// bind position cannot be lowered by one and checked by neither.
struct FnPtrTarget {
    enum Kind { None, Function, Method, SigValue };
    Kind                    kind = None;
    std::string             cName;        // the C symbol that decays to the pointer (Function/Method)
    FuncSig                 sig;          // receiver-first signature, to compare against the fnptr
    std::string             display;      // "function 'dbl'" / "method 'Vec2::dot'" — diagnostic subject
    std::string             name;         // the bare spelling, for "declare `dbl` `@noheap` too"
    std::string             mismatchNote; // the extra clause a METHOD's shape error needs, else ""
    std::string             constOf;      // the class whose `const fn` this is, "" for one a `const` receiver cannot call
    std::string             refusal;      // a name that is no function value (a ctor): checkFnPtrBind says so
    bool                    saidAlready = false;   // refused where it was discovered: nothing more to say
    bool                    noHeap = false;   // the target's own `@noheap` declaration
    bool                    isCtor = false;   // `Type::ctor`: a value position names the `.` call instead of `refusal`
    IdentifierNode*         id   = nullptr;   // the name node — LSP reference recording, EMIT path only
    ASTNode*                node = nullptr;   // ...and the declaration it refers to
};

// ---- Class model ----------------------------------------------------------

// Member access level. Default Private; `value` fields are forced Public.
enum class Visibility { Private, Protected, Public };

struct FieldInfo {
    std::string      name;
    SharedIdentifier nameId;         // LSP (M3.4): the name's own identifier node — `name` alone has no span
    SharedIdentifier type;
    SharedExpression initializer;    // optional; applied in the constructor
    Visibility       visibility = Visibility::Private;
    // The field's C type, resolved ONCE in the DECLARING class's scope by bakeFieldCTypes(). "" = not
    // baked (a type parameter, or a class registered after the pass), which `fieldCType` falls back on.
    // A field's type is a fact about its class, never about whoever reads it — see bakeFieldCTypes.
    // Sibling of ParamSig::className and ClassInfo::tagCType, which bake the same kind of answer.
    std::string      cTypeBaked;
    // `@linkName("…")` on a field of a `type extern value`: the header's spelling of the member, when the
    // kama name differs (a C field named with a kama keyword, `base`). "" = the kama name. Read by kMember.
    std::string      cName;
    // Serialization metadata (from `@field`/`@skip`/`@deprecated` on a `@generate`d type; see collectClasses).
    bool             serSkip = false;   // `@skip` — omit from serialization
    std::string      serName;           // wire name (`@field(name: "…")`; empty => use `name`)
    // Wire id (`@field(id: N)`). -1 = defaulted, and the default is the field's index in `ClassInfo::fields`
    // — ALL of them, `@skip`ped and `@deprecated` included. Indexing among only the serialized fields would
    // renumber every later field the moment a `@skip` was inserted, which is the exact silent wire break
    // ids exist to prevent. Gaps are harmless: a positional backend uses rank in the emitted sequence, a
    // numbered one uses this value.
    int              serId = -1;
    // `@deprecated` — read when present, never written. Its name and id stay RESERVED (it still takes part
    // in duplicate detection, which is the whole of that guarantee).
    bool             serDeprecated = false;
    // `@field(default)` — may be ABSENT from the data, and then keeps its declared value (schema evolution's
    // ADD, the counterpart of `@deprecated`). Every other field that is neither `Optional` nor `@deprecated`
    // must be present, or the derived `deserialize` returns `Err(MissingField)`.
    bool             serDefault = false;
    // Whether the field carried a mark (`@field`/`@skip`). Kept for a type that extends another, whose fields are
    // judged by its ROOT's derives once bases link (checkDerivedLeafFields): its root may be collected after it.
    bool             serMarked = false;
};

// One case of a discriminated-union `enum` (tagged union). `name` is the variant, `payload`
// its named fields (empty = no payload); the tag value is the declaration index. Stored on ClassInfo
// (a payload/generic enum is backed by a ClassInfo, reusing monomorphization + RAII + move analysis).
struct VariantCase {
    std::string            name;      // "Circle"
    std::vector<FieldInfo> payload;   // named fields (name + type); empty for a no-payload variant
};

// A type's ownership kind. `Value` owns nothing (copies); `Resource` owns/has identity (moves,
// RAII-dropped); `Contract` is the interface path (handled via InterfaceInfo) — these three come
// from a user `type <kind> Name` marker. `Neutral` is the kind for compiler-built types with no
// marker (collections, smart-ptrs, tagged-union enums); their ownership is driven by their own
// machinery (isIntrinsicColl/isSmartPtr/isVariant + destructibility), not the kind.
//
// NOTE `Neutral` is unrelated to the `type adapter <…> implements C` SURFACE syntax, which confers a
// contract on a type declared elsewhere and declares no type of its own. It was spelled `Intrinsic`
// until that syntax existed; the two never named the same concept.
enum class TypeKind { Value, Resource, Contract, Neutral };

struct MethodInfo {
    std::string                  cName;   // Class__method (declaring class)
    SharedIdentifier             returnType;
    std::vector<ParamSig>        params;
    ClassMethodDeclarationNode*  node = nullptr;   // for body emission (null for intrinsics)
    bool                         isVirtual  = false;  // virtual/override/abstract
    bool                         isOverride = false;
    bool                         isAbstract = false;  // null body
    bool                         isIntrinsic = false; // collection op: body is in kama_runtime.h, not AST
    bool                         takesLoc = false;    // an intrinsic that can trap: the call passes `"file", line` (KR-179)
    bool                         trackCaller = false; // `@trackCaller`: takes the caller's location as hidden args
    bool                         isConst = false;     // `const fn …` — non-mutating
    bool                         isConsuming = false; // `give fn …` — consumes its receiver (KR-261); read it through
                                                      // isConsumingMethod, which also asks the declaration
    bool                         isShared = false;    // `shared fn …` — its receiver is the `Shared` holding the object
                                                      // (KR-395); read it through isSharedMethod, as above
    // `@serializedGraphEdges` — this nullary accessor hands out the mutable iterator over the elements
    // that carry this container's graph EDGES, so the serde read half rewires them through it. Opt-in and
    // mandatory, the same rule `@field` already applies to a `@generate`d product's fields: serde walks
    // what you MARK, never what it guesses. Marking the method rather than adding a contract keeps the
    // accessor's NAME free — a container may call it `valuesMut`, `cellsMut`, anything.
    bool                         serdeGraphEdges = false;
    bool                         noHeap = false;      // `@noheap …` — see InterfaceMethod::noHeap. On a
                                                      // VIRTUAL method it is the same promise across the
                                                      // same kind of blind slot, so an override inherits
                                                      // the obligation exactly as it inherits `const`.
    bool                         isUnsafe = false;    // `unsafe fn …` — the BODY may touch raw memory (C#'s
                                                      // meaning). Calling one is unrestricted; it is the
                                                      // signature, not the marker, that bounds the danger.
    Visibility                   visibility = Visibility::Private;
    bool                         isFinal = false;     // `final fn` — seals a virtual slot
    bool                         isStatic = false;    // `static fn` — no implicit `self`; called `Type::m(...)`
    bool                         isCtor = false;      // a named constructor (`ctor name(…)`) — a static factory
                                                      // returning the enclosing type (or `Result<This,E>`)
    bool                         isDefaultCtor = false; // `default ctor …()` — the canonical zero-arg ctor (M8b);
                                                        // the field-fill target for complete-init (Part 2). Explicit only.
    // The contract this method came from, empty for a method declared in the type's OWN body. It is what
    // separates an injected method from a native one sharing a ClassInfo — `string` carries an injected
    // `compareTo` beside its built-in `equals` — which is the discriminator the contract-scope rule needs,
    // and the one that says "supplied by a `type adapter` block", so the impl passes emit it rather than
    // the per-class proto/body loops.
    std::string                  fromContract;
    // Supplied by a `type adapter` block over a DECLARED type (a class, an enum, a generic instance): its body
    // resolves names under the adapter's module, so it is emitted there (implEmitsOf), never by the target's
    // own per-class prototype/body loops, which run under the target's module.
    bool                         fromAdapter = false;
    // Compiler-synthesized by-value serialization (a `@generate` tree struct with no hand impl). `node` is
    // null: the proto/body loops skip these and emit via emitSerializeDefinition/emitDeserializeDefinition.
    bool                         isSynthSer = false;  // synthesized `serialize(ref Serializer)`
    bool                         isSynthDe  = false;  // synthesized static `deserialize(Deserializer) -> This`
    // Compiler-synthesized `@generate(Formattable)` field-dump `format(ref Formatter)`. `node` is null: the
    // proto/body loops skip the ordinary path and emit via emitFormatDefinition.
    bool                         isSynthFormat = false;
    // Compiler-synthesized `@generate(of|zero)` bag ctor (M6). `node` is null: the proto/body loops skip the
    // ordinary path and emit via bagCtorSig/emitBagCtorBody, dispatching on the method key ("of"/"zero").
    bool                         isSynthBag = false;
    // Compiler-synthesized `@generate(Equatable|Hashable)` — memberwise `equals` / field-walked `hash`.
    // `node` is null: emitted via emitEqualsDefinition / emitHashDefinition, keyed on the method name.
    bool                         isSynthCmp = false;
    // Compiler-synthesized `@generate(BytesViewable|Blittable)` `bytes()`/`bytesMut()` on a plain `value` (KR-127):
    // a view over the value's own storage. `node` is null: emitted via emitBytesDefinition, keyed on the name.
    bool                         isSynthBytes = false;
    // Compiler-synthesized `mergeFrom` (KR-125), written by `@generate(Deserializable)` on a record: an in-place merge
    // of the data into `this`, atomic through a commit log. `node` is null: emitted via emitMergeDefinition.
    bool                         isSynthMerge = false;
    // A member a generic's opaque parameter has because its BOUND declares it (buildOpaqueParams): the contract
    // member's own name node, so a call through the bound indexes as a reference to it (KR-134).
    const IdentifierNode*        boundNameId = nullptr;
    // A bound member that a SECOND, unrelated bound also declares (`T: A + B`, each with `code()`): those contracts.
    // A bare call on it cannot say which is meant, and is refused naming both (KR-370).
    std::vector<std::string>     alsoDeclaredBy;
    // `fn … when [P1: B1, …]` — the gated type-params + required contracts (index-aligned, AND). Empty = unconditional.
    std::vector<std::string>     whenParams;
    std::vector<std::string>     whenBounds;
    std::vector<SharedIdentifier> whenBoundNodes;   // each bound as WRITTEN — its type arguments (exactBoundName)
    // Operator overloads register as methods under a synthetic name (`kama_op_add`, `kama_op_neg`, …).
    // They are NOT ClassMethodDeclarationNode, so `node` stays null: emit from `opDecl` instead.
    bool                         isOperator = false;
    int                          arity = 0;           // 0 = unary-on-this, 1 = binary method (`this`+rhs), 2 = binary free
    ClassOperatorDeclarationNode* opDecl = nullptr;   // the operator decl (body/params) when isOperator
    bool                         isPlaceReturn = false;  // `ref T operator[]` — returns a PLACE (T*), deref'd at the caller
    bool                         isConstPlace  = false;  // `const ref T …` — that place is READ-ONLY (`T const*`): no
                                                         // assignment, `give`, `ref`/`out` pass or non-const call through it
};

// A built-in generic collection / smart-pointer kind. Backed by a C runtime template. Owned<T> is a
// unique heap-owning pointer kind. (The growable/fixed heap arrays are the pure-kama library types
// `DynamicArray`/`FixedArray`, not kinds here; `Fixed` is `InlineArray<T,N>`, the const-generic value array.)
// `Simd` and `Mask` are here rather than beside `Fixed` for one reason worth stating: they are the only
// kinds whose C type is NOT a struct. It lowers to a `vector_size` typedef over a primitive, so it needs no forward
// `typedef struct`, has no by-value struct dependency, and its `_TYPE` goes out in the EARLY types pass
// where `Fixed`'s cannot. Every `collKind == Fixed` test in the struct-ordering passes is therefore a
// test these kinds must NOT accidentally join — and every `!= Fixed` test is one they must not join
// EITHER, which is what `isValueVectorKind` below is for. A `Mask` is a `Simd` in every structural
// respect; it is a separate kind so that `select` cannot be handed a data vector.
enum class CollKind { String, Owned, Shared, Weak, Bindable, Fixed, Simd, Mask, Storage };
// A `Simd` and a `Mask` are both bare `vector_size` typedefs over a primitive: no struct, no forward
// declaration, no by-value dependency, no heap, nothing to drop. Every rule that asks "is this an
// intrinsic collection that owns something" must answer NO for both, and asking it as `!= Fixed` — which
// several sites did — silently answered yes. Use this instead of naming the kinds.
inline bool isValueVectorKind(CollKind k) { return k == CollKind::Simd || k == CollKind::Mask; }

// Whether a file of one module may import another, and if not, which half of the manifest says no: the
// imported module's `visibility`, or the importer's own `importsOnly` (KR-308). The driver answers it.
enum class ModuleReach { Ok, NotVisible, NotInImportsOnly };

// Per-file namespace context. A file with `namespace X;` is public (scope
// = mangled X); a file without one is private (scope = "kF_<file>"). Bare names
// resolve to the file's own scope, then its `using`s — never another file's
// private symbols (private-by-default).
// A table of a file's names. A type keeps its file's tables, and a walk that enters the type's scope saves the ones it was
// in, so a copy shares the table and only a write (`edit`) makes one: a copied map had cost a quarter of a check's time.
template <class T> class SharedTable {
    std::shared_ptr<T> _t;   // null: empty
public:
    SharedTable() = default;
    SharedTable(T t) : _t(t.empty() ? nullptr : std::make_shared<T>(std::move(t))) {}
    const T& operator*() const { static const T none; return _t ? *_t : none; }
    operator const T&() const  { return **this; }
    T& edit()
    {
        if (!_t) _t = std::make_shared<T>();
        else if (_t.use_count() > 1) _t = std::make_shared<T>(*_t);
        return *_t;
    }
    void clear()                                 { _t.reset(); }
    bool empty() const                           { return (**this).empty(); }
    typename T::const_iterator begin() const     { return (**this).begin(); }
    typename T::const_iterator end() const       { return (**this).end(); }
    template <class K> size_t count(const K& k) const                    { return (**this).count(k); }
    template <class K> typename T::const_iterator find(const K& k) const { return (**this).find(k); }
};
using NameSet  = SharedTable<std::set<std::string>>;
using NameList = SharedTable<std::vector<std::string>>;
using NameMap  = SharedTable<std::map<std::string, std::string>>;

struct NsCtx {
    std::string scope;        // mangle prefix: "Graphics" or "kF_<file>"
    // The file this context belongs to. Visibility is per FILE, not per module, so "may this reference
    // reach that declaration" is answered by comparing this against the symbol's `declFile`. It travels
    // in NsCtx rather than being read from `diagFile()` because every pass already installs the right
    // NsCtx per unit — including generic instantiation, which restores the TEMPLATE's context so the
    // template body's references are judged from the file that wrote them, not the one that used them.
    // Empty for the prelude, which is compiler-owned and exempt.
    std::string unitPath;
    // The module this file is in, UNMANGLED (`std::collections`), as the driver names it. `scope` holds the
    // mangled form and cannot be turned back: a kama identifier may contain `__` (`_Hidden` -> `kF_<file>___Hidden`),
    // so the join is not injective. Empty for a file in no module.
    std::string module;
    bool        isPublic = false;
    // Per-FILE privacy inside a module (SPEC § Modules: visibility is per file). `privScope` is the mangle
    // prefix a declaration this file does NOT export gets — `<module>__kF_<file>` — so two files of one
    // module may each declare a private `helper`, a private `static n`, a private `type T`, and neither
    // shadows the other. `exportedHere` is this file's own `export { … }` list, read in ctxOf before any
    // key is minted, which is what lets `qualify()` decide at the declaration. Both empty for a loose file
    // (its whole scope is already the private `kF_<file>`) and for the prelude.
    std::string privScope;
    NameSet exportedHere;
    NameList usings;                  // imported public namespaces (mangled)
    // The import roots this file's PACKAGE declares (KR-291): local name -> package identity (`nnet` ->
    // `@north/net`), its own name included. A root not here names itself. Read through `throughRoots`.
    NameMap importRoots;
    NameMap symbolAliases; // per-symbol import: local name -> mangled global symbol
    // The local names this file's imports REFUSED (KR-389), each under its `as` if it has one. The import said why,
    // so a use of the name says nothing more: one error per cause, as rustc's E0432 is.
    NameSet refusedImports;
};

// A resolved `friend` grant on the OWNING class. `accessor` is a resolved key:
// a class name (accessorIsClass) or a function/method C-name (matched vs _currentFunc).
// `members` empty => all private members.
struct FriendGrant {
    std::string            accessor;
    bool                   accessorIsClass = false;
    std::set<std::string>  members;
    // The accessor named a GENERIC type, so `accessor` is a template key and no instance will ever equal
    // it. The grant then reaches the CORRESPONDING instance — `Tree<A,B>` may touch `Node<A,B>`, a
    // sibling instance may not — which is the rule plain `private` already follows between siblings
    // (`Node<int32>` cannot read `Node<int64>`'s private field), and a grant must not be broader than the
    // rule it relaxes. `accessorMethod` is the member's kama name for the `Type::method` form, since the
    // template's `cName` is not the instance's. See canAccess.
    bool                   accessorIsTemplate = false;
    std::string            accessorMethod;
    // The accessor named a generic FREE FUNCTION, so `accessor` is its template cName and every instance
    // is mangled `tmpl__arg[__arg…]` — a different separator from a type instance's `Tmpl_arg`, and built
    // from the FUNCTION's own inferred type arguments rather than the owner's. That is why this is its own
    // flag and not `accessorIsTemplate`: the correspondence is computed from `_genericInsts[...].typeArgs`
    // (see canAccess), not by appending the owner's mangled suffix. Without it the grant resolved — a
    // generic template IS in `_funcs`, so nothing reported it unknown — and then matched nothing, which is
    // the worst of the three states a grant can be in (KR-80).
    bool                   accessorIsFnTemplate = false;
    // Explicit type arguments written ON the accessor — `friend Peek<int64>[v];` (KR-80). They used to be
    // PARSED and then dropped, so `friend Peek<int64>` also admitted `Peek<int32>`: ignored is neither of
    // the two honest answers, and the 0.9.300 ruling already said which one to pick — "kama reads the bare
    // spelling as the stricter of the two meanings, which keeps an explicit `friend Tree<K,A>` ADDITIVE
    // later rather than a source break". This is that later.
    //
    // One entry per argument, in order: `first >= 0` names the OWNER's type parameter at that index (so
    // `friend Tree<K,V>` inside `Node<K,V>` is the corresponding instance — the same grant the bare name
    // makes, written out), and `first < 0` means `second` holds the argument's already-mangled concrete
    // name. Mixing them is meaningful and supported: `friend Tree<K, int64>` inside `Node<K,V>` reaches
    // `Tree<int32,int64>` from `Node<int32,float32>`. Empty => no arguments were written.
    std::vector<std::pair<int, std::string>> accessorArgs;
};
// Pre-resolution form captured at collection (accessor spelling + member names).
struct RawFriendGrant {
    SharedIdentifier       accessor;
    std::set<std::string>  members;
    int                    line = 0;
};

// A constructor of a type. Today there is exactly one per type — the *class-named* ctor, keyed in the
// `ClassInfo::ctors` map by the class name. The construction-model campaign (M2+) adds *named* ctors keyed
// by their own name and the dot-on-type call form. `isFallible`/`returnType` are populated in M2 (a `-> T`
// vs `-> Result<T,E>` return); in M1 the map is populated alongside the legacy single-ctor fields and read
// only via the accessors below (readers migrate to it in later milestones).
struct CtorInfo {
    ClassConstructorDeclarationNode* node = nullptr;
    std::vector<ParamSig>            params;
    Visibility                       visibility = Visibility::Private;
    bool                             isFallible = false;   // returns Result<T,E> (M2)
    SharedIdentifier                 returnType;           // explicit `-> …` (M2); null => infallible `T`
    bool                             isDefaultCtor = false; // `default ctor …()` — the canonical zero-arg ctor (M8b)
};

struct ClassInfo {
    std::string                       name;       // struct name (== kama class name)
    TypeKind                          kind = TypeKind::Neutral;   // set to value/resource for user types
    // `type view` — a non-escaping, stack-only borrow (C# `ref struct`): codegens like a `value`
    // (inline, owns nothing, no dtor) but the escape checker forbids it as a return/field/collection
    // element (like a `contract`). It borrows raw `UnsafePtr<T>` it does not own; see isNonEscapingBorrow.
    bool                              isBorrow = false;
    // KR-124: a `type view` that declares `~dtor` CLOSES ITS WINDOW — the `borrow` that minted it runs the destructor
    // when the window closes, on every path out. It stays non-destructible and owns nothing (so every owning and
    // collection rule is untouched), and it is pinned to its window: no local, by-value parameter, generic argument,
    // `give`, or mint outside a `borrow` host. A transaction that rolls back unless `commit()` ran is the shape.
    bool                              closesWindow = false;
    std::vector<FieldInfo>            fields;      // declaration order
    std::set<std::string>            fieldNames;
    std::set<std::string>            constFields;   // `const` data members — write-once in the ctor
    // `@generate(Serializable|Deserializable)` opt-in (pay-for-what-you-use): only set for a marked type; drives
    // emission of the reflective `__serialize`/`__deserialize` helpers (see emitSerialize/DeserializeDefinition).
    bool                              genSerialize = false;
    bool                              genDeserialize = false;
    // `@generate(of|zero)` — bag-only opt-in ctors on a TRANSPARENT value (all public fields, see
    // isTransparentValue). `of` = a synthesized memberwise ctor `V.of(f1: …, …)`; `default` = the bag's elected default,
    // `V.default()`, each field its own default else its type's (KR-416/KR-418); `zero` = a C struct's zero, `V.zero()`,
    // which elects nothing (a `type extern value` only). Each synthesizes a ctor (registered in `ctors`/`methods`) whose
    // body is emitted by emitBagCtorBody. See the construction-model campaign (M6).
    bool                              genOf = false;
    bool                              genDefault = false;
    bool                              genZero = false;
    // `@generate(Formattable)` — opt-in synthesized field-dump `Formattable` impl (`Type { f: v, … }`), infallible;
    // the display analog of genSerialize. Body emitted by emitFormatDefinition.
    bool                              genFormat = false;
    // `@generate(Equatable|Hashable)` — opt-in memberwise `equals` / field-walked `hash`, plus the nominal
    // conformance (so `==` lowers to it and a `<K: Hashable + Equatable>` bound is satisfied). Structural
    // equality stays a deliberate NON-default: you ask for it. Bodies: emitEqualsDefinition/emitHashDefinition.
    bool                              genEquatable = false;
    bool                              genHashable = false;
    // `@generate(Comparable)` — a lexicographic `compareTo` (fields in declaration order; an enum's variants
    // in declaration order, then the live payload's fields) plus the conformance, so `<` and a sorted
    // container work. Body: emitCompareDefinition / emitEnumCompareDefinition.
    bool                              genComparable = false;
    // `@generate(BytesViewable|Blittable)` (KR-127) — a byte view of a plain `value`: `bytes()`, and with Blittable
    // `bytesMut()`, verified to have no padding and (Blittable) only numbers. Registered late, once
    // `std::collections::View` is known (registerByteViewMembers); `byteViewsDone` once it has been.
    bool                              genBytesViewable = false;
    bool                              genBlittable = false;
    bool                              byteViewsDone = false;
    // For a generic INSTANCE: the derives its own fields disqualified it from, bound name -> the field
    // that did it ("field `v` (`Handle`)"). `@generate(Equatable)` on `Box<T>` holds for `Box<int32>`
    // and not for `Box<Handle>`, and the difference is not an error at the template — it is the
    // conditional conformance Rust and Haskell write as `impl<T: PartialEq>`. Read at the USE site, so
    // the refusal names the field rather than leaving the reader to work out why the derive did nothing.
    std::map<std::string, std::string> derivedUnmet;
    // `@align(N)` / `@packed` — LAYOUT CONTROL, passed through to the C compiler as
    // `__attribute__((aligned(N)))` / `((packed))` on the emitted struct. The C compiler owns layout; kama's
    // compile-time `sizeof`/`alignof` predict it (classLayout applies both as GCC and clang do) and assert each
    // prediction in the emitted C, so the model can never silently disagree. 0 / false = say nothing.
    int                               alignN = 0;
    bool                              packed = false;
    bool                              globalAllocator = false;   // `@globalAllocator` — see checkGlobalAllocator
    bool                              monotonicClock = false;    // `@monotonicClock` — see checkBoardHooks (KR-341)
    bool                              wallClock = false;         // `@wallClock` — see checkBoardHooks (KR-341)
    bool                              bootClock = false;         // `@bootClock` — see checkBoardHooks (KR-373)
    std::map<std::string, MethodInfo> methods;    // by kama method name
    bool                              preludeStatic = false;  // a non-generic prelude type (e.g. Chars) whose
                                                              // method bodies must be emitted static-inline in
                                                              // the header (the prelude is otherwise collect-only)
    // Named ctors, keyed by their own name (`make`, `of`, `zero`, …) — the ONLY way a type is constructed.
    // Empty => the type cannot be built at all (see rejectNamelessConstruction).
    std::map<std::string, CtorInfo>   ctors;
    CtorInfo*       ctorByName(const std::string& n)       { auto it = ctors.find(n); return it == ctors.end() ? nullptr : &it->second; }
    const CtorInfo* ctorByName(const std::string& n) const { auto it = ctors.find(n); return it == ctors.end() ? nullptr : &it->second; }
    ClassDeclarationNode*             node    = nullptr;
    // An enum's ClassInfo has NO `ClassDeclarationNode` — its declaration site is an
    // `EnumDeclarationNode`. Anything reaching for a line number or a member list must consult this when
    // `node` is null, or it dereferences null (which `emitClassInterfaceVtables` did for an unknown
    // contract on an enum).
    EnumDeclarationNode*              enumNode = nullptr;
    int  declLine() const;   // out-of-line: both node types are only forward-declared here
    // The `extends`/`implements` clause of whichever declaration this is — a class's or an enum's.
    ClassBaseDeclarationNode* baseTypesDecl() const;

    // RAII
    bool                              hasDtor = false;   // declares its own ~dtor
    ClassDestructorDeclarationNode*   dtorNode = nullptr;
    bool                              destructible = false; // own dtor OR a destructible field (transitive)
    bool                              moveOnly = false;     // holds a move-only payload that owns nothing (a dtor-less resource) — see computeDestructible
    // Serialization mode gate (the tighter sibling of `destructible`): transitively reaches a
    // Shared/Weak pointer field. false => by-value/tree serialization; true => object-graph.
    // Recurses through collection elements, by-value fields AND `Owned` pointees (an `Owned` is a unique
    // subtree and serializes inline), but STOPS at a Shared/Weak (doesn't recurse through it).
    // Populated by computeReachesPointer(). Consumed by the serialization lowering (Phase C+).
    bool                              reachesPointer = false;
    // (Sendability is not a computed flag here: a type DECLARES `implements Sendable`, which lands in
    // `interfaces` like any conformance, and checkSendableDeclarations verifies the claim over its fields.)
    // `immutable value|resource T` — the greppable qualifier opting into cross-isolate sharing (M6.2). The
    // emitter VERIFIES deep/transitive immutability (computeDeeplyImmutable); a qualified type with a mutable
    // field is a compile error. Distinct from a `const` binding (which permits a mutable alias elsewhere).
    bool                              isImmutableQualified = false;
    // Written by its type's constructors alone: a `const` field, and every field of an `immutable` type.
    bool fieldIsConst(const std::string& f) const { return isImmutableQualified || constFields.count(f) != 0; }
    // Deeply/transitively immutable (computed): `isImmutableQualified` AND every field/base/variant-payload/
    // element is itself deeply immutable, with no raw `UnsafePtr`/mutable-`Owned`/mutable collection. Populated by
    // computeDeeplyImmutable(). A `Shared<T>`/`Weak<T>` over such a `T` is sendable across isolates (its
    // control block uses the ATOMIC refcount flavor; see useAtomicRefcount) — `when [T: Immutable]` in std::memory.
    bool                              deeplyImmutable = false;
    // Refcount flavor (M6.2): a `Shared<T>`/`Weak<T>` instance whose element is deeplyImmutable uses the
    // Arc-correct ATOMIC control-block ops (race-free clone/drop across isolates); every other Shared/Weak
    // keeps the cheap non-atomic `Rc` ops. Set at monomorphization from deeplyImmutable(elem). Selected at
    // emit time (zero runtime branch) by the kama_ctrl.h seam — the CollectionInfo sibling carries it too.
    bool                              useAtomicRefcount = false;
    // A node in a serializable object graph: a `@generate` type that reaches a Shared/Weak field, OR a
    // pointee reached via some node's Shared/Weak field. Populated by computeGraphNodeTypes() (a closure
    // over the edge fields). Such a type keeps exactly the `serialize`/`deserialize` pair a by-value type
    // has — the walk is emitted as INTERNAL C helpers (`K__kama_visitEdges`/`K__kama_writeNode`/`K__kama_wireEdges`/
    // `K____readInto`), so a node carries no extra public surface.
    bool                              isGraphNode = false;
    // Stable per-graph-node index (into `_graphNodeOrder`), assigned by computeGraphNodeTypes(): the node's
    // wire type tag — what an index backend writes where a named one writes the type's name. -1 = not a node.
    int                               graphTypeId = -1;
    // This node's synthesized `deserialize` returns `Result<Shared<This>, Owned<Error>>` rather than
    // `Result<This, …>`: a graph comes back as a HANDLE, since a cycle cannot be returned by value.
    bool                              graphDeserialize = false;
    // This is an `Owned<X>` box carrying a compiler-registered `deserialize` that reads the POINTEE by value
    // and adopts the block — see registerOwnedDeserialize / pruneOwnedDeserialize. Nothing else on the triad.
    bool                              ownedBoxDe = false;
    bool                              mergeByKey = false;   // a `MergeByKey` map: its merge is per key (KR-136)
    // Opted into the `Copyable` contract — declares a public nullary `copy` returning
    // `implements Copyable(bare: give|copy)`: this resource opts into copy (a public nullary `copy()`),
    // and its `bareDefault` says what a BARE hand-off means (give=move, copy=`copy()`/retain). Movable +
    // Droppable are universal (every value/resource); there is no `!Movable`/"copy-only". A value is
    // implicitly copyable (bitwise) and its bare-default is copy.
    bool                              copyable = false;
    int                               bareDefault = 0;   // GIVE or COPY token (the mandatory param on a Copyable resource); 0=none
    // `implements Copyable(bare: …) when <param>: <bound>` on a generic type — the capability is
    // CONDITIONAL: each instance is Copyable only when its `<param>` satisfies `<bound>` (evaluated in
    // registerGenericTypeInst; the gated `copy()` is dropped from instances where it doesn't hold).
    // `implements Copyable(bare: …) when [P1: B1, …]` — the gated type-params + contracts (index-aligned,
    // AND) that make this instance Copyable. Empty = unconditional.
    std::vector<std::string>          copyableWhenParams;
    std::vector<std::string>          copyableWhenBounds;
    std::vector<SharedIdentifier>     copyableWhenBoundNodes;
    // `type resource Pair<T> value when [T: value]` — the KIND CLAUSE's gated type-params (KR-191). An instance whose
    // every gated argument is a value (isPlainType) is itself a `value`: registerGenericTypeInst flips its kind and
    // takes away the destructor and the copy ctor a value cannot have. Empty = the declared kind, for every instance.
    std::vector<std::string>          valueWhenParams;

    // Inheritance + virtual dispatch
    int                               maxDepth = 0;    // `virtual(maxDepth: N)`: levels that may still be added BELOW this type (0 = sealed, i.e. `final`)
    std::string                       baseName;        // "" if no base
    ClassInfo*                        base = nullptr;  // resolved by linkBases()
    bool                              isAbstractClass = false;
    // `virtual`/`abstract`/`final` are extensibility qualifiers on a `resource`.
    bool                              isVirtualClass = false; // `virtual resource` — extensible base
    bool                              isFinalClass = false;   // `final class` — sealed leaf
    std::vector<RawFriendGrant>       friendGrantsRaw;        // captured at collection
    std::vector<FriendGrant>          friendGrants;           // resolved (resolveFriends)
    bool                              hasVtable = false;     // this or an ancestor has a virtual
    std::string                       vtableRoot;            // class owning the __vptr member
    std::map<std::string,std::string> slotImpl;             // virtual slot name -> impl cName (most-derived here)
    // A root that derives a field-walking contract and is extended (KR-408): each class of the hierarchy answers the
    // derive with a body of its own, its ancestors' fields then its own, reached through the class vtable.
    bool                              leavesDerive = false;

    // Contracts
    std::vector<std::string>          interfaces;            // implemented contract names
    // Contracts supplied to a BUILT-IN by a `type adapter <…> implements C { … }` block (a subset of `interfaces`).
    // They get no `T__kama_as_C` vtable in the class sweep: a primitive widens through an on-demand one
    // (intrinsicContractVtbl). A declared target's adapter gets the ordinary vtable. Either way the adapter's members
    // are kept under the contract's key in `methods` (`C::m`), never under the bare name (KR-370).
    std::vector<std::string>          staticOnlyInterfaces;

    // Collections: a monomorphized Coll<T> is a synthetic ClassInfo whose
    // method bodies come from a C-template macro (not kama AST).
    bool                              isIntrinsicColl = false;
    CollKind                          collKind = CollKind::String;   // arbitrary: only read when isIntrinsicColl
    std::string                       collElemClass;         // element class name ("" if primitive)
    bool                              isGenericInst = false; // a specialized generic-type instance (Box_int32)
    // An OPAQUE TYPE PARAMETER: the synthetic type that stands in for a template's `T` while
    // `checkTemplatesAsWritten` walks a body nobody instantiated. Its methods are exactly what the
    // parameter's declared bounds promise, which is what makes `x.compareTo(…)` resolvable — and what
    // makes a call the bounds do NOT promise a diagnosable error at the declaration instead of a surprise
    // at every consumer's use site. Never emitted: the probe erases it before anything can read it as a
    // real type (see probeSandboxEnd).
    bool                              isOpaqueParam = false;
    // A synthetic ClassInfo for a PRIMITIVE target of `type adapter <int32> implements C` — it carries
    // only the injected contract methods, whose receiver `this` is the SCALAR itself (by value), not a
    // `T* self`. So `k.hash()` under a bound -> `int32__hash(k)` (value), and the method emits `int32_t self`.
    bool                              isScalarRecv = false;
    // The kama node a BUILT-IN adapter target was written as (`int8`, `string`): what `This` names in a conformance's
    // signature. The entry's `name` is the C spelling (`int8_t`), and `Optional<This>` bound to that minted
    // `Optional<int8_t>`, which no source declares (see implSigOf).
    SharedIdentifier                  builtinTargetNode;
    // A payload-less enum that declares members, a contract or `@generate`: this ClassInfo holds those, and
    // the enum itself stays a C integer (`_enums`) — `this` is its value, as a primitive's is (KR-59).
    bool isScalarEnum() const { return isScalarRecv && enumNode != nullptr; }
    // Any `@generate(...)` flag at all: what decides whether registerDerives has work to do.
    bool anyGenerate() const {
        return genSerialize || genDeserialize || genFormat || genEquatable || genHashable || genComparable
            || genOf || genDefault || genZero || genBytesViewable;
    }

    // Tagged unions: a payload/generic `enum` is backed by a ClassInfo whose layout is a
    // discriminant tag + a union of per-variant payloads (not the flat `fields`). `variants` drives
    // struct + per-variant dtor emission; `tagCType` pins the tag width (`: IntType`), "" = Name__kama_tag.
    bool                              isVariant = false;
    std::vector<VariantCase>          variants;
    std::string                       tagCType;              // "" -> the synthesized `Name__kama_tag` enum

    // Namespaces: the declaring file's scope/usings/symbol-aliases, for resolving this
    // type's field/base/method references during header emission (a field typed with an
    // imported generic — `import std::memory::{Shared}` then a `Shared<T>` field — needs the
    // per-symbol alias, not just scope+usings).
    std::string                       scope;                 // mangle prefix ("" for collections)
    NameList          usings;
    NameMap symbolAliases;        // per-symbol import alias -> mangled global
    // The declaring file, for a diagnostic raised about this type OUTSIDE per-module emission — where
    // `_sourcePath` is whatever module is being written and, in a multi-file build, is still "" (the
    // driver constructs that emitter with no path; the real ones arrive per module inside emitProgram).
    // Collection knows the unit; a late whole-program check does not, so it is recorded here.
    std::string                       declFile;

    // FFI: an `extern class` is an external C struct — kama uses its
    // fields for access but never emits it (a header/linked code provides it),
    // keeps its literal C name, and never manages its lifetime.
    bool                              isExternStruct = false;
    // KR-52: `type expose value` — a C layout kama OWNS and the generated host header publishes. Emitted like any
    // value type (under kama's own C name; struct tags never reach the linker), but its layout is a promise:
    // fields in declared order, all public, each C-representable. `hostName` is its `@linkName`, or "".
    bool                              isExposeStruct = false;
    std::string                       hostName;
};

// A monomorphized collection instantiation (e.g. Array<int32> -> Array_int32).
struct CollectionInfo {
    CollKind     kind;
    std::string  cName;            // mangled struct/func prefix: "Array_int32"
    std::string  elemCType;        // "int32_t" / "Point" (C spelling of the element)
    std::string  elemClass;        // element class name ("" if primitive)
    std::string  elemMangle;       // "int32" / "Point" (mangling suffix)
    bool         elemDestructible = false;
    bool         elemCopyable = false;   // element is a `Copyable` resource -> deep-copy each
    bool         elemIsInterface = false;   // owned-contract smart ptr (fat {obj, vtbl} element)
    int64_t      constValue = 0;         // Fixed<T,N> only: the compile-time size N (the array length)
    // Fixed<T,N> only: the element TYPE NODE, kept because registerIntrinsicViews needs to build `View<T>`
    // later — after every unit is collected — and the C spellings above cannot be turned back into one.
    SharedIdentifier elem;
    // The paired smart-ptr INSTANCE name across the Shared<->Weak pair: for a Weak, the Shared it upgrades
    // to (the `SHARED_NAME` for __kama_upgrade + `Optional<that>`); for a Shared, the Weak it downgrades to.
    // Defaults to the conventional `Shared_`/`Weak_` prefix; set explicitly for a library `Rc`/`RcWeak` pair.
    std::string  ifacePartner;
    std::string  downgradeName;    // a Shared with a library weak partner: the `downgrade` method name to emit ("" = none)
    // The intrinsic INTERFACE box's allocator type arg (`Shared<Shape, BumpAllocator>` -> "..BumpAllocator");
    // "" or "GlobalAllocator" => the default libc path (existing macros, byte-identical). A stateful one selects
    // the `KAMA_*_IFACE_ALLOC_*` macros + threads `A alloc`/`objsize` through the handle (M11d). Set at the
    // interface divert (the intrinsic collection has no `alloc` FIELD, so it can't be read via boxAllocatorArg).
    std::string  allocType;
    // Refcount flavor (M6.2): true iff this Shared/Weak's element is deeplyImmutable -> the control block
    // uses the Arc-correct ATOMIC kama_ctrl ops (race-free across isolates). The ClassInfo sibling of the
    // same name carries it for the library (concrete-element) path; set at registerSmartPtr from the element.
    bool         useAtomicRefcount = false;
};

// A `contract`: a set of method prototypes, lowered to a vtable struct
// type + a fat-pointer value type. Implemented by classes via a C__kama_as_I vtable. The method's
// return type + params are stored directly (not a node pointer) so it can be built from a
// `type contract` (ClassMethodDeclarationNode).
struct InterfaceMethod { std::string name; SharedIdentifier returnType; SharedParameterList params;
                         bool isPlaceReturn = false;     // `fn ref T m()` — vtbl slot/cast spells `T*`
                         bool isCtor = false;            // a contract-required `ctor` (M8a) — compile-time guarantee, NOT a vtbl slot
                         // `const fn` on the member. Unlike `unsafe` — which marks a BODY, and so is
                         // rejected on a bodiless contract member — `const` constrains what a CALLER may
                         // pass as receiver, so it is signature-level and the contract may demand it: an
                         // implementation of a `const fn` member must itself be `const fn`.
                         bool isConst = false;
                         // `static fn` on the member — a contract CAN require one, and `Hasher` does:
                         // `static fn uint64 finish(uint64 raw)` is zero-state, so `H::finish(raw)`
                         // monomorphizes to a direct call with no receiver. It is therefore part of the
                         // signature in BOTH directions: an instance implementation of a static member has
                         // no `H::` form, and a static implementation of an instance member is handed a
                         // receiver it never declared, which shifts every argument by one.
                         bool isStatic = false;
                         // The declaration's NAME identifier, for the reference index (M6 B3c). Null for
                         // the operator arm, which has no name node — as MethodInfo::node already is.
                         SharedIdentifier nameId;
                         // `@noheap` on the member. Signature-level for the same reason `isConst` is, and
                         // for a sharper one: a contract call is dispatched through a vtbl slot, so the
                         // compiler cannot see which implementation runs. Inference stops at that slot.
                         // Declaring it is what lets the proof cross — the contract PROMISES the member
                         // allocates nothing, every implementation is checked against that promise, and a
                         // `@noheap` caller may then dispatch through it. Last in the struct so the two
                         // brace-initialised push_backs keep working; set explicitly beside them.
                         bool noHeap = false;
                         // `const ref T` on the member — the slot spells `T const*`. Same rule as noHeap:
                         // last in the struct, set explicitly beside the push_back.
                         bool isConstPlace = false;
                         // `give fn` on the member (KR-261): a conformance matches it exactly, as `static`. Last, set
                         // beside the push_back, as the two above.
                         bool isConsuming = false;
                         // `shared fn` on the member (KR-395): matched exactly too.
                         bool isShared = false; };
// The kinds that may `implements` a contract — its `for` clause (`type contract C for value, view`).
// A BITMASK, not a set<string>: the gate is a test in the inner loop of a `_classes × interfaces`
// sweep, the domain is CLOSED at five, and the clause has to render back into a diagnostic in a
// FIXED order — a set would print it alphabetically and silently reorder under any widening.
//
// `contract` is deliberately absent. A contract implementing a contract is REFINEMENT — a different
// axis, spelled by `implements` on the contract itself and handled by linkContracts().
enum ImplKind : unsigned {
    IK_Value     = 1u << 0,
    IK_Resource  = 1u << 1,
    IK_View      = 1u << 2,
    IK_Enum      = 1u << 3,
    IK_Intrinsic = 1u << 4,
};
// The ONE word<->bit table, read forward by the name gate (word -> bit, 0 for a non-kind word) and
// backward by the diagnostics (mask -> "value, view"), both in declaration order. A single-bit mask
// therefore renders as the bare kind noun, and a clause renders exactly as it should be written.
// Defined in kama.cemit.cpp.
unsigned    kamaImplKindBit(const std::string& word);
std::string kamaImplKindListText(unsigned mask);
// A text and a `char` as the kama literals that read back as them (kama.query.cpp).
std::string kamaTextLiteral(const std::string& s);
std::string kamaCharLiteral(uint32_t c);

// `comptime T NAME;` in a contract (KR-599): a constant every implementer states as a `public comptime` member of type
// `T`, read `T::NAME` through a bound. It takes no vtbl slot — a contract value has no type to read it from — and has
// no default, since a contract states no value.
struct InterfaceConst { std::string name; SharedIdentifier type; SharedIdentifier nameId; int line = 0; };

struct InterfaceInfo {
    std::string                  name;
    std::vector<InterfaceMethod> methods;
    std::vector<InterfaceConst>  consts;   // its required constants, a refined parent's merged in by linkContracts()
    std::string                  scope;
    std::string                  privScope;      // the declaring file's private scope + export set — the file
    NameSet        exportedHere;   // rung's key material, restored with `scope` (ScopedContractNs)
    NameList     usings;
    // Per-symbol imports (`import a::b::{X,Y as Z}`) of the declaring unit — needed so a contract method
    // signature that names an imported/library-generic type (`List<uint8>`, `Result<usize, IoError>`)
    // resolves to its fully-qualified, monomorphized C name in the vtbl slot + the `C__kama_as_I` cast.
    // (Generic contracts stash the whole NsCtx via _genericContractCtx; non-generic ones carry it here.)
    NameMap symbolAliases;
    // Kind gate (`for value, resource, view, enum, intrinsic`): which kinds may `implements` this
    // contract, as ImplKind bits. 0 means the clause was missing or malformed — ALREADY DIAGNOSED at
    // the declaration, so every enforcement site reads 0 as "say nothing". That one convention is what
    // stops a single bad contract from making each of its implementers report a second, invented reason.
    unsigned                     implKinds = 0;
    // Refined parent contracts (`type contract Animated implements Drawable`) — resolved names. Their methods
    // are merged into `methods` by linkContracts() so vtable/conformance/dispatch see the full slot set.
    std::vector<std::string>     refines;
    // ...and each parent as WRITTEN, the type node `refines` is resolved from. A parent spelled with arguments
    // (`implements Additive<T>`, `implements Iterator<int32>`) names an INSTANCE, which a bare name cannot: a generic
    // contract's instance substitutes its own arguments into it (`Arithmetic<int32>` refines `Additive<int32>`).
    std::vector<SharedIdentifier> refineNodes;
    // `type contract Job implements Sendable` — every implementor must declare `Sendable` (and is verified),
    // which is what lets the type-erased box `Owned<Job>` cross an isolate boundary. Not a parent in
    // `refines`: the marker has no members to merge, only a requirement to pass on.
    bool                         requiresSendable = false;
    // A specialized generic-contract instance (`Iterator<int32>`) — emitted under a bound _typeSubst so
    // its `T`-typed method sigs resolve; the template itself lives in _genericContracts, not here.
    bool                         isGenericInst = false;
    // `type contract C<T is This>` — the parameter PINNED to the implementing type, or -1 for none. It is
    // what lets a self-typed contract be a contract VALUE at all: `This` is a substitution with nothing to
    // substitute into under erasure, while a pinned parameter is a real type argument that resolves the
    // same way in the vtbl slot and in the concrete function. At most one, and it must come first.
    int                          pinnedParam = -1;
    std::string                  templateKey;   // the generic contract this specializes (e.g. "Iterator")
    std::vector<SharedIdentifier> typeArgs;      // the concrete args (e.g. [int32])
    // `@viewable type contract C { … }` — the MINT GRANT. A `type view`'s constructor is private, because
    // a view is a bidirectional relationship: it does not exist without a type to view, so it may be born
    // only inside the view itself or inside the type it views. This flag is how a type DECLARES that it
    // views something — implementing a member of a marked contract lets that member's body mint the view
    // it returns. Copied into every specialization by the _genericContracts template path, so marking
    // `Iterable<T>` marks `Iterable<int32>` too.
    bool                         isViewable = false;
    std::string                  declFile;   // the unit that declared it — a late whole-program check scopes diagFile() from it
    ClassDeclarationNode*        node = nullptr;  // decl site (`type contract` node; LSP def-site table, unused by emission)
};

// An enum: lowered to a C `enum` with members mangled `Enum_Member`.
// A member's value is a compile-time integer expression, FOLDED (foldEnumMembers) rather than emitted:
// handing `value` to the runtime expression emitter produced `KAMA_ADD(...)` — a `_Generic` function call
// in a debug build, so not a C constant expression — and ran the value-side enum-arithmetic rule against
// an initializer that is defining an integer. `folded` is what `emitEnum` writes; `value` stays for the
// fold and for `emitTryCast`'s contiguity probe, which only asks whether one was written.
struct EnumMember {
    std::string      name;
    SharedExpression value;          // the initializer as written; null for an implicit member
    int              line = 0;
    int64_t          folded = 0;     // the value (an implicit member is one more than its predecessor)
    bool             hasFolded = false;
    bool             folding = false;   // the cycle guard — set while this member's initializer evaluates
};
struct EnumInfo   {
    std::string name;
    std::vector<EnumMember> members;
    std::string scope;
    NameList usings;
    NameMap symbolAliases;   // per-symbol imports, so a member initializer resolves one
    std::string underlyingCType;                // `enum E : IntType` -> fixed-width int C type; "" = plain `enum`
    std::string declFile;                       // the unit that declared it — the file rung's key (see `checkReach`)
    // KR-55. `type extern enum` binds a C enum: `name` is its literal C type, each member IS a C constant's name,
    // and kama writes no values — the header's are used (emitEnum aliases kama's constant spelling to them).
    // `type expose enum` is one kama owns and the host header publishes: every value spelled, `hostName` its
    // `@linkName` or "". A plain enum is neither, and is refused at the C boundary.
    bool        isExtern = false;
    bool        isExpose = false;
    std::string hostName;
    int         line = 0;
};

// The emitted-C capture: every byte the emitter writes to a FINAL output stream goes to that stream and into
// `copy`, which is what the call graph is read from (CEmitter::buildCallGraph). Installed only over the streams
// a build keeps — a probe or scratch buffer that is thrown away never reaches one, so code nobody emits makes
// no edge. `#line` is always in the copy, because a call site's line is read from it; under `--no-line` the
// directive is dropped from the real stream on the way through, which is why `line()` no longer asks.
class EmitCapture : public std::streambuf {
public:
    EmitCapture(std::ostream& dst, std::string& copy, bool keepLineDirectives)
        : _dst(*dst.rdbuf()), _copy(copy), _keepLines(keepLineDirectives) {}
    ~EmitCapture() override { flushHeld(); }
protected:
    int_type overflow(int_type c) override { if (c != traits_type::eof()) put((char)c); return c; }
    std::streamsize xsputn(const char* s, std::streamsize n) override { for (std::streamsize i = 0; i < n; ++i) put(s[i]); return n; }
    int sync() override { flushHeld(); return _dst.pubsync(); }
private:
    void put(char c);
    void flushHeld();
    std::streambuf& _dst;
    std::string&    _copy;
    bool _keepLines;
    bool _atLineStart = true;   // a directive is recognised only at the start of a line
    bool _dropping = false;     // inside a `#line` being withheld from the real stream
    int  _held = 0;             // how many chars of "#line " are held back, undecided
};

// True for a name the BUILD CONFIGURATION owns (DEBUG/RELEASE/NOHEAP, every fact derived from the target, and the
// C compiler's family) rather than a project's own `flags` entry. Shared by the emitter's
// strict `@compileFor` validation and the driver's manifest check, so the rule has one definition.
// Defined in kama.cemit.cpp. See docs/targets.md.
bool kamaIsBuildConfigFlag(const std::string& name);

// The names kama derives from the TARGET: the triple components below, and the facts read off the triple — `HOSTED`,
// `SIMD128`, `CHILD_PROCESSES`, `FILE_WATCH`, `LOCKED_MEMORY`, `CPU_TIME`, `DARWIN`, the pointer width and the byte order
// (kamaLayoutFamilies).
// derivedTargetFlags (kama.driver.cpp) produces them, and this is the ONE list of their names: kamaIsBuildConfigFlag
// reads it, and so does the covering check when it decides that a gate varies the target (coverGates). Two copies of
// it had to agree before; a name added to one and not the other would be a fact the cover never varies.
bool kamaIsTargetFact(const std::string& name);

// The three RESERVED namespaces alone — the triple components. Split out of kamaIsBuildConfigFlag
// (which still answers true for them) because they are the names validated against the targets kama
// knows, while the other build-configuration names are always available. Defined in kama.cemit.cpp.
bool kamaIsTripleNamespacedFlag(const std::string& name);

// What kama knows of a target's bytes (KR-94): a pointer's and a C `long`'s size, the cap on a vector's alignment, the
// widest lock-free atomic, and the byte order. The `sizeof` walk reads it (CEmitter::targetLayoutModel), and so do the
// derived pointer-width and byte-order flags (derivedTargetFlags), so a gate and a `sizeof` cannot disagree.
struct LayoutModel { int ptr = 8; int clong = 8; int vecCap = 0; int atomicMax = 8; bool bigEndian = false; };
// The model of `arch` (as a triple spells it, lowercase), or false for an arch kama does not model. Defined in
// kama.cemit.cpp, beside the measurements it rests on.
bool kamaLayoutModel(const std::string& arch, bool macos, bool windows, LayoutModel& m);

// The families of derived flags of which a modelled target has exactly one member each (KR-385): its pointer width
// (`PTR16`, `PTR32`, `PTR64`) and its byte order (`LITTLE_ENDIAN`, `BIG_ENDIAN`). Every value is named, so the arm for
// "the rest" is never `!PTR64`, which a 16-bit target would fall into. An arch the layout model does not know derives
// no member of either, and a gate naming one there is refused (kamaGateLitActive). `what` names the family in a
// diagnostic. Defined in kama.cemit.cpp.
struct LayoutFamily { const char* what; std::vector<std::string> members; };
const std::vector<LayoutFamily>& kamaLayoutFamilies();
// The members of each family `m` derives: its pointer width and its byte order, in kamaLayoutFamilies' order.
std::vector<std::string> kamaLayoutFlags(const LayoutModel& m);

// The `CC_` namespace: the C compiler's family (`CC_CLANG`, `CC_GCC`; KR-483). Reserved like the triple components,
// and testable only by a manifest flag entry's `compileFor`, which the driver judges per command; every other gate
// refuses it by name. Defined in kama.cemit.cpp.
bool kamaIsCcFamilyFlag(const std::string& name);

// Does a `@compileFor(...)` attribute list hold for this flag set? The whole gate rule — bare `FLAG`,
// `!FLAG`, comma = AND, validation of every name — in one place, because it has two callers
// on two diagnostic channels: the emitter gating a DECLARATION (CEmitter::compileForActive), and the
// driver gating a whole FILE (`file @compileFor(FLAG);`, fileGateActive in kama.driver.cpp), which runs
// before any emitter exists. `report` receives a rejection (a triple component no known target has, an
// undeclared flag under strict mode, or an argument that is neither `FLAG` nor `!FLAG`); the caller
// turns it into its own kind of diagnostic. Defined in kama.cemit.cpp.
//
// `knownTriple` is every OS_/ARCH_/ABI_ flag some target kama knows can produce — the host-independent
// catalog, every manifest-declared target, and this build's own triple (KR-69). It is a parameter of
// every entry point here rather than a setting anyone could forget, for the reason configureEmitter
// records about the rest of the build configuration.
//
// The names ONE package's gates may read (KR-390): its own manifest's `flags`, `select` values and `select.TARGET`
// names, beside kama's build-configuration names. Per package, not per build, so a library's `kama check` and its
// consumer's build judge the library's gates alike — and a library cannot gate on a name only its consumer declares.
// `manifest` is where a missing name is added, as a diagnostic says it: `kama.json` for the program being built,
// "the kama.json of `audio`" for a dependency.
struct FlagUniverse {
    std::set<std::string> declared;
    std::string           manifest = "kama.json";
    bool                  underTest = true;   // the program's own: `KAMA_TEST` is off in a dependency (KR-747)
};
// On in `kama test`'s build, for the project under test: what gates a file or a helper that only its tests use (KR-747).
constexpr const char* kTestFlag = "KAMA_TEST";
bool kamaCompileForActive(const SharedAttributeList& attrs,
                          const std::set<std::string>& active,
                          const FlagUniverse& universe,
                          const std::set<std::string>& knownTriple,
                          bool strict,
                          const std::function<void(const std::string&)>& report);
// One literal of that rule, for a gate that is not an attribute list: a manifest `csources`/`cincludes`
// entry's `compileFor` (kama.driver.cpp). Defined in kama.cemit.cpp.
bool kamaGateLitActive(const std::string& name, bool neg,
                       const std::set<std::string>& active,
                       const FlagUniverse& universe,
                       const std::set<std::string>& knownTriple,
                       bool strict,
                       const std::function<void(const std::string&)>& report);

// A table a walk may add to and leaves nothing in (CEmitter::probeSandboxBegin). Between `open` and `close` it keeps the
// entries it was given, so `close` takes out exactly those: the cost is what the walk added, not the size of the program,
// which a copy of the keys was, for each constant of it. `operator[]` is the only way in, so no entry can be missed, and
// there is no way out but `close`. Windows nest.
template <class K, class V> class SandboxTable {
    using Map = std::map<K, V>;
    Map                                 _map;
    std::vector<typename Map::iterator> _added;   // since the outermost `open`; a map's iterators outlive every insert
    std::vector<size_t>                 _open;    // where each open window starts in it
public:
    using iterator = typename Map::iterator;
    using const_iterator = typename Map::const_iterator;
    SandboxTable() = default;
    SandboxTable(const SandboxTable&) = delete;
    operator const Map&() const               { return _map; }
    iterator       begin()                    { return _map.begin(); }
    iterator       end()                      { return _map.end(); }
    iterator       find(const K& key)         { return _map.find(key); }
    V&             at(const K& key)           { return _map.at(key); }
    const_iterator begin() const              { return _map.begin(); }
    const_iterator end() const                { return _map.end(); }
    const_iterator find(const K& key) const   { return _map.find(key); }
    const V&       at(const K& key) const     { return _map.at(key); }
    size_t         count(const K& key) const  { return _map.count(key); }
    size_t         size() const               { return _map.size(); }
    bool           empty() const              { return _map.empty(); }
    V& operator[](const K& key)
    {
        auto it = _map.lower_bound(key);
        if (it == _map.end() || _map.key_comp()(key, it->first)) {
            it = _map.emplace_hint(it, std::piecewise_construct, std::forward_as_tuple(key), std::tuple<>());
            if (!_open.empty()) _added.push_back(it);
        }
        return it->second;
    }
    void open() { _open.push_back(_added.size()); }
    bool close()   // whether the walk had added anything
    {
        const size_t from = _open.back(); _open.pop_back();
        const bool any = _added.size() > from;
        for (; _added.size() > from; _added.pop_back()) _map.erase(_added.back());
        return any;
    }
};

// The same for a table whose entries a walk also changes and takes out, and whose values are small: what a key held is kept
// each time it is about to be written, and `close` puts it back. `operator[]` is for writing; `find` reads.
template <class K, class V> class UndoTable {
    struct Was { K key; bool there; V value; };
    std::map<K, V>      _map;
    std::vector<Was>    _was;
    std::vector<size_t> _open;
    void keep(const K& key)
    {
        if (_open.empty()) return;
        auto it = _map.find(key);
        if (it == _map.end()) _was.push_back({ key, false, V() }); else _was.push_back({ key, true, it->second });
    }
public:
    using const_iterator = typename std::map<K, V>::const_iterator;
    UndoTable() = default;
    UndoTable(const UndoTable&) = delete;
    const_iterator end() const                { return _map.end(); }
    const_iterator find(const K& key) const   { return _map.find(key); }
    size_t         count(const K& key) const  { return _map.count(key); }
    bool           empty() const              { return _map.empty(); }
    V& operator[](const K& key) { keep(key); return _map[key]; }
    V take(const K& key)   // the entry of a key that has one, which has none after
    {
        keep(key);
        auto it = _map.find(key);
        V v = std::move(it->second);
        _map.erase(it);
        return v;
    }
    void open() { _open.push_back(_was.size()); }
    void close()
    {
        const size_t from = _open.back(); _open.pop_back();
        for (; _was.size() > from; _was.pop_back()) {
            Was& w = _was.back();
            if (w.there) _map[w.key] = std::move(w.value); else _map.erase(w.key);
        }
    }
};

class CEmitter {
    // Called as each field's value lands (KR-502): the owner class, the field and its C place. A caller whose frame holds
    // the fields one by one arms each entry here, so a fault in a later field's default drops the ones already built.
    using FillHook = std::function<void(const std::string&, const FieldInfo&, const std::string&)>;
public:
    CEmitter(std::ostream& out, const std::string& sourcePath, bool emitLineDirectives);

    // The implicit prelude (library sum types Optional/Result). Collected before user code
    // with a global namespace, so its templates register but emit nothing unless instantiated.
    // `srcPath` is where that source ACTUALLY lives on disk (the driver resolves it; "" when there is no
    // such file, as in a `--no-std` install). It travels ALONGSIDE the unit's synthetic `<prelude>` name
    // rather than replacing it — see DefSite::file and builtinSourcePath for the four passes that read
    // the `<` sentinel and would change behaviour if the name became a path. Its one reader is
    // go-to-definition.
    void setPrelude(SharedCompilationUnit u, const std::string& srcPath = std::string())
    {
        _preludeUnit = u;
        if (u && !srcPath.empty()) noteBuiltinFile(u.get(), srcPath);
    }

    // `--no-heap` (MCU step 5): reject every emitter-visible heap allocation program-wide (the no-heap
    // subset — also serves game-engine hot paths / real-time audio, not just bare metal). Composes with
    // `--target embedded`. Per-region `@noheap` on a fn is handled per-body; both funnel through
    // `rejectIfNoHeap`. Set from the driver before emission.
    void setNoHeap(bool on) { _noHeapProgram = on; }
    // The SHIPPED runtime headers, as paths (the driver globs `resolveRuntimeDir()/*.h` — the same directory
    // it passes as `-I`, and it owns the directory listing, so no platform code lands here). The no-heap call
    // graph READS them (KR-74): what kama's own C does with the heap is derived from that text rather than
    // declared by a `@heap` mark placed against it by hand. The list is globbed, never hardcoded — a header
    // added later must join the scan by existing, because a scan that silently misses one fails OPEN.
    // Empty disables the header scan: an embedder with no install tree gets the pre-KR-74 verdict, which is
    // weaker but never wrong in the unsafe direction, since every fact the headers add is a REFUSAL.
    void setRuntimeHeaders(std::vector<std::string> paths) { _runtimeHeaders = std::move(paths); }
    // M5a: measure the strict-numeric migration. Hidden, off by default, deleted when that rule
    // lands — its whole job is to answer "how big is the corpus change" with a count instead of a
    // guess. See `noteNumericHandoff`.
    void setStrictNumeric(bool on) { _strictNumericScan = on; }
    // Measure what `checkTemplatesAsWritten` reaches. Hidden, off by default, same shape and same
    // reason as `--strict-numeric`: one TSV row per probed template on stdout, reporting the diagnostics
    // DEFERRED because a type was unknown rather than wrong. That is the point — it is the half of an
    // uninstantiated body this pass cannot see, and a measurement that hid its own blind spot would be
    // worse than no measurement.
    //
    // Row: `probe` (a generic FUNCTION) or `probe-type` (a generic TYPE or `enum`), then key file line
    // #params errors deferred resolved, then one column per DeferKind in enum order.
    //
    // ⚠️ It said here that it would be DELETED when the work it sized landed. That work has landed —
    // deferrals went 87 -> 0 for functions, and the type half walks 35 templates and resolves 265 sites —
    // and it is staying, for the reason it was built: **a pass that reports "checked" while meaning
    // "checked except two sites" is the failure mode this instrument exists to prevent.** The two sites that
    // deferred as `opaque-scalar` (`cast<T>` inside `Atomic<T>`) are gone: `Atomic` moves `sizeof(T)` bytes, and
    // since KR-504 a cast through `T` is judged against `Castable<T>`. Reach can still regress silently in a way no
    // fixture would catch. Same standing as `--strict-numeric`,
    // which was kept for the same reason and sized this campaign.
    void setProbeReport(bool on) { _probeReport = on; }


    // `--release`: strips `debugAssert(...)` (dev-only checks) at emit time, mirroring C's `NDEBUG` /
    // Rust's `debug_assert!`. `assert(...)` stays always-on. Set from the driver before emission.
    void setRelease(bool on) { _release = on; _logCompileMin = on ? 3 /*Debug*/ : 99 /*no strip*/; }
    // `"release": { "locations": false }` (KR-548): no trap, `panic` or `assert` names its `file:line`, and a
    // `@trackCaller` function takes no hidden location. Set from the driver, for a release build only.
    void setLocations(bool on) { _locations = on; }
    // `OUTPUT=SHARED` or `OBJECT` with no `main`: a self-contained dynamic module, or one object a host links whole,
    // so the runtime slots the entry TU would define are defined in its first unit instead
    // (emitRuntimeSlotDefinitions). Not for STATIC, whose slots are a member of their own (runtimeSlotsUnit): an
    // archive member is linked only when needed, so a kama program linking the archive does not collide with them.
    void setSlotsInFirstUnit(bool on) { _slotsInFirstUnit = on; }
    // `OUTPUT=STATIC` with no `main` (KR-381): the same slots as a translation unit of their own, `#include`-ing the
    // program's shared header (`headerName`), which the driver archives as one more member. A linker pulls a member
    // only for a symbol still undefined, so a C host linking the library gets them, and a kama program whose entry
    // TU already defines them never pulls it. Empty when the program has a `main`. Call after `emitProgram`.
    std::string runtimeSlotsUnit(const std::string& headerName);
    // The modules' C is folded into ONE translation unit (a native `--release` build, `kama transpile`), so a
    // file-scope helper one module defines — an isolate trampoline, an intrinsic target's contract vtbl — is
    // already defined for every module after it. They are deduped per module so that each separate TU has its
    // own `static` copy; folded, a second copy is a redefinition. See emitModuleContent.
    void setOneTranslationUnit(bool on) { _oneTranslationUnit = on; }
    // KR-130: a build compiles only the functions its program reaches. `transpile` keeps the whole translation.
    void setPruneUnreached(bool on) { _pruneUnreached = on; }
    std::string pruneUnreached(const std::string& text);   // the C `text` without the unreached functions'
                                                           // definitions; unchanged when nothing was computed
    // KR-211: the C `text` with each call access whose callee cannot reach the value another way reduced to the
    // check its beginning makes — Swift's access-enforcement optimization, over the finished call graph.
    std::string elideCallAccesses(const std::string& text);

    // `@compileFor(FLAG)` conditional compilation: the active build-flag set (built-ins from
    // `--target`/`--release` + `--define`), the names each unit's PACKAGE declared (`universeOf`, from its own
    // `kama.json`; KR-390), every triple component some target kama knows can produce (KR-69), and whether strict
    // validation is on (a manifest was loaded). Set from the driver before emission; consumed by
    // `pruneInactiveDecls` at the top of `collectProgram` — inactive decls are dropped, and the `@compileFor`
    // attribute is stripped from kept decls so no downstream pass ever sees it.
    void setBuildFlags(const std::set<std::string>& active,
                       std::function<const FlagUniverse&(const std::string& unitPath)> universeOf,
                       const std::set<std::string>& knownTriple,
                       bool strict)
    { _activeFlags = active; _flagUniverseOf = universeOf; _knownTripleFlags = knownTriple; _strictFlags = strict; }

    // `@test` functions (KR-747). `drop` for a build, which has none; `underTest` says whether a unit is the program's
    // own, since a dependency's tests are its own project's to run.
    void setTests(bool drop, std::function<bool(const std::string& unitPath)> underTest)
    { _dropTests = drop; _underTest = underTest; }
    // This program is `kama test`'s: its `main` runs the tests, and the project's own is left out. `parse` turns kama
    // text into a unit, for the function that calls each test.
    void setTestProgram(std::function<SharedCompilationUnit(const std::string& text, const std::string& path)> parse)
    { _testParse = std::move(parse); }
    // The project's `kind` is "tests", so a `main` in it would never run.
    void setTestsProject(bool on) { _testsProject = on; }
    // `std::test::program(name:)`: why no program of that name can be built for the tests, or "" when one can.
    void setTestPrograms(std::function<std::string(const std::string& name)> refusal) { _programRefusal = std::move(refusal); }
    const std::set<std::string>& testPrograms() const { return _testPrograms; }   // ...and the ones the program names
    // This analysis is of the `@test(refused:)` functions in `decls`, which every other leaves out.
    void judgeRefused(std::set<const ASTNode*> decls) { _judging = std::move(decls); _testParse = nullptr; }
    // The tests of the program just emitted. What was written to run them leaves the units with this, so that another
    // emitter may read those.
    std::vector<TestCase> takeTests();

    // Why a gate can NEVER be active under any configuration, or "" when some configuration could activate
    // it. A callback because the answer needs the manifest's single-select groups, which are the driver's
    // (kama.driver.cpp, gateContradiction) — the emitter knows only which flags are on right now. Called
    // once per gate as it is pruned, so build, check and the language server all refuse the same dead gate.
    void setGateContradiction(std::function<std::string(const SharedAttributeList&)> f)
    { _gateContradiction = std::move(f); }

    // The baked `KAMA_LOG` default (from the manifest `log` section). When non-empty and the program imports
    // std::log, `main` seeds it into the process env (overwrite=0), so a shipped binary carries its project
    // default log filter while `--log`/`KAMA_LOG` still override it (M5).
    void setLogDefault(const std::string& spec) { _logDefault = spec; }
    // The compiler's version, which the hosted `main` writes into the program's build mark (KR-472, emitFunction's entry
    // arm). Handed over by the driver, not read from `KAMA_VERSION` here: only kama.driver.o rebuilds when the version
    // changes (the Makefile's stamp), so this TU would carry whichever version last compiled it.
    void setCompilerVersion(const std::string& v) { _compilerVersion = v; }
    void setAssetNames(const std::vector<std::string>& names) { _assetNames = names; }   // std::asset's record
    // Whose a source file is. The driver says, by its real path: a fetched package's unit is named through the deps view
    // (`.kama/deps/<name>/…`) as a `path` dependency's is, and only the store tells them apart. A diagnostic raised while
    // emitting a generic instance whose template the author cannot edit names the INSTANTIATION site instead (KR-38): see
    // attributeToInstSite.
    enum class FileOwner : char { Author, Std, Package };
    void setFileOwner(std::function<FileOwner(const std::string&)> f) { _fileOwner = std::move(f); }
    // What the C calls the header a unit names with `extern "h";` (KR-807): `"kama-pkg/window/shim.h"` for a package's own, and
    // empty where the C says it as the kama does. `refused` is why the unit may not name it.
    void setExternHeader(std::function<std::string(const std::string& unit, const std::string& header, std::string& refused)> f)
        { _externHeader = std::move(f); }
    // Whether the code of std and of fetched packages is judged whole, as the author's own always is. A program is given what
    // it reaches of theirs: an ordinary body nothing names is not written (writtenWhenNamed), and std's generics are not
    // checked as written (checkTemplatesAsWritten). Whole is for whoever checks std or a package itself, `kama check
    // lib/kama.json` and `kama publish`, and for an index, which answers about every line.
    void setForeignWhole(bool on) { _foreignWhole = on; }
    // Maps a unit's source path to the manifest of the package that owns it ("" when nothing does, and
    // for the synthetic prelude units). Supplied by the driver — resolving it is filesystem work, and it
    // is consulted only when a diagnostic has to say which package a conformance came from.
    // Maps a unit's source path to the MODULE that owns it — `std::collections`, or a bare project name
    // for a file in the project root module, and "" for a loose file with no `kama.json` above it. This is
    // where a file's identity comes from (SPEC.md § Modules): the path plus the project's
    // `modules` map, never the `namespace` line the file happens to declare. Supplied by the driver
    // because the answer is filesystem work — walking to the owning manifest and reading its module tree.
    // §2c's rung, answered by the driver: may a file of `importer` see `imported`'s surface? Both are full
    // module names; "" is a file in no module. Absent (or unset) means allow, so a unit tree built without
    // a driver — a test harness, a future front end — is not silently locked down.
    void setModuleReach(std::function<ModuleReach(const std::string&, const std::string&, const std::string&)> f) { _moduleReach = std::move(f); }
    // Does `module` (a full module name) declare `name` in a file this build left out? A module loads in part — only
    // the files an import needs — so a `friend` grant can name a declaration that is real and simply not compiled.
    // Absent (or unset) means no: a grant that does not resolve stays an error.
    void setLeftOutOfBuild(std::function<bool(const std::string&, const std::string&, std::string*, bool*)> f) { _leftOutOfBuild = std::move(f); }
    void setGatedOutOfBuild(std::function<std::string(const std::string&, const std::string&)> f) { _gatedOutOfBuild = std::move(f); }
    void setModuleResolver(std::function<std::string(const std::string&)> r) { _moduleResolver = r; }
    // The import roots of the package a file belongs to (KR-291): each local name its manifest gives a dependency,
    // and its own name, mapped to the package identity they name. Manifest work, so the driver answers. Absent,
    // every root names itself.
    void setImportRoots(std::function<std::map<std::string, std::string>(const std::string&)> f) { _importRoots = std::move(f); }
    // "a.b" -> "a__b", and a scoped package's head `@s/n` -> `kS_s__n` (KR-291). Public because the driver names a
    // unit's generated file and a package's C objects by the same prefix.
    static std::string mangleNs(const std::string& ns);
    // A file's name in C, for its private scope and the `.c` it emits to (KR-473): the name itself when C can join it
    // (`app`), else `kU_` and its bytes escaped (`café` -> `kU_cafZC3ZA9`). Public for the same reason as mangleNs.
    static std::string fileSegment(const std::string& stem);
    // A dotted module path as a file spells it, its root read through that file's package (KR-291): `nnet.wire` is
    // `@north/net.wire` when `roots` (NsCtx::importRoots) maps `nnet`. Dotted out, for mangleNs.
    static std::string throughRoots(const std::map<std::string, std::string>& roots, const std::string& dotted);
    // The PACKAGE a file belongs to (KR-176): the boundary `@nonExhaustive` draws. Manifest work, so the driver answers.
    void setPackageResolver(std::function<std::string(const std::string&)> r) { _packageResolver = r; }
    // How a source file is spelled where a location is written INTO the program — a `panic`/`assert` site's
    // `file:line` — package-relative, so no build machine's path reaches a binary (KR-121). Supplied by the
    // driver, which owns the manifests; absent, the location is the unit's path unchanged.
    void setLocationResolver(std::function<std::string(const std::string&)> r) { _locationResolver = std::move(r); }

    // A namespaced built-in module (the smart-pointer triad, std::memory) — collected before user
    // code under its own `namespace`/`export`, plus an implicit `using` so its names are always in
    // scope. Like the prelude, its generic templates emit nothing unless instantiated.
    // The built-in documentation file (prelude/builtin.kama) and where each registered name is written in
    // it. `int32`/`string`/`isize` are reserved words rather than declarations, so unlike the prelude
    // there is no source to resolve — this is a written PLACE for them, the shape Go's `builtin.go` and
    // Rust's `primitive_docs.rs` use. The driver scans the file (it owns filesystem work); the emitter
    // only turns the table into def-sites. Empty path = no such file, and then a built-in keeps answering
    // "no definition", which stays the honest answer.
    void setBuiltinDoc(const std::string& path, const std::map<std::string, SrcRange>& index)
    {
        _builtinDocFile = path;
        _builtinDocIndex = &index;
    }

    void addPreludeModule(SharedCompilationUnit u, const std::string& srcPath = std::string())
    {
        if (!u) return;
        _preludeModuleUnits.push_back(u);
        if (!srcPath.empty()) noteBuiltinFile(u.get(), srcPath);     // see setPrelude
    }

    // Emit a single self-contained translation unit (transpile / single-file
    // build). Returns the number of unsupported nodes (0 == fully lowered).
    int emit(SharedCompilationUnit unit);

    // Emit a multi-file program: one shared header (all decls) + one .c of
    // definitions per source file. `headerName` is the #include spelling the
    // modules use; `moduleStreams` is parallel to `units`.
    int emitProgram(const std::vector<SharedCompilationUnit>& units,
                    const std::string& headerName, std::ostream& header,
                    const std::vector<std::ostream*>& moduleStreams,
                    const std::vector<std::string>& sourcePaths);  // per-module #line paths

    // KR-52: write the host header — every `expose fn` prototype and every type it names, re-spelled for a
    // host. `wrote` is false when the program exposes nothing (nothing is written). Returns an error, or "".
    // With `package` (an identity, `cb` or `@kama/window`), only that package's own `expose fn`s and the types they
    // name: the header its own C includes.
    std::string writeHostHeader(std::ostream& out, const std::string& fileName, bool& wrote,
                                const std::string& package = std::string());

    // FFI link hint: was this C header `extern "<…>";`'d anywhere? (pay-for-what-you-use — the driver
    // appends `-lm` only when `<math.h>` is used, `-lws2_32` only for sockets, etc.)
    bool externsHeader(const std::string& h) const { return _externedHeaders.count(h) > 0; }
    bool spawnsThreads() const { return _spawnsThreads; }   // lowered a `spawn`/`isolate`/`parallel_for` — see noteThreadSpawn

    // ---- Semantic query surface (LSP / front-end-as-library) --------------------------------------
    // `collectProgram()` — the parse-time name resolution + type-checking + ownership analysis — is
    // already a self-contained pass that writes NO C (emission is a separate walk over the same tables).
    // `analyze()` runs exactly that pass with `_out` pointed at a discarded sink, so a caller can build
    // the semantic index WITHOUT emitting a byte of C, then read it via the accessors/queries. The
    // ordinary `emit()`/`emitProgram()` path is untouched. Returns the count of un-analyzable nodes
    // (0 == fully understood); structured diagnostics land in T2.
    explicit CEmitter(const std::string& sourcePath = "<analysis>");   // analysis-mode ctor (no real stream)
    // `emitted`, when given, receives the C the analysis wrote into its sink: `kama demangle --table` reads every name the
    // program emits from it (KR-472). Not kept otherwise, since the language server holds an analysis resident.
    int analyze(const std::vector<SharedCompilationUnit>& units, std::string* emitted = nullptr);

    // The semantic diagnostics collected during the last emit()/analyze() run, in encounter order. Every
    // `unsupported()` call (the emitter's single error channel) also lands here as a structured Diagnostic,
    // so a non-emitting analyze() can hand them back without scraping stderr. Parse diagnostics live on
    // CodeGenContext (a syntax error stops the parse before emission); the LSP merges both streams.
    const std::vector<Diagnostic>& diagnostics() const { return _diagnostics; }

    // What the ANALYSIS knows and no line counter can: how many generic templates the program declares
    // against how many monomorphs it actually produced, and how many conformance edges exist. Read off the
    // tables analyze() built, for `kama stats` (KR-60). Counting from the emitter is the whole point —
    // `_classes` holds an entry per INSTANCE, so the second number exists nowhere in the source text.
    struct ProgramStats {
        size_t genericTemplates = 0;   // `_genericTypes`: a shape awaiting specialization
        size_t genericInstances = 0;   // `_classes` entries that came from one (a monomorph)
        size_t plainTypes       = 0;   // `_classes` entries that did not
        size_t contracts        = 0;   // `_interfaces`
        size_t conformances     = 0;   // `implements` edges, over instances and plain types alike
    };
    // `ownFiles` (unit paths as the emitter knows them) scopes it to a project; empty = the whole program.
    ProgramStats programStats(const std::set<std::string>& ownFiles = {}) const;

    // ---- Query facade (T5) — read off the index built by analyze() ---------------------------------------
    // All framework-free (kama.query.h types); the driver / `kama lsp` server maps them to protocol JSON.
    // `uri` is a source path matching a unit passed to analyze() (== *unit->name).
    std::vector<SymbolInfo> documentSymbols(const std::string& uri) const;         // outline (user decls only)
    Location    definitionAt(const std::string& uri, int line, int col) const;     // go-to-definition
    std::string typeAtPosition(const std::string& uri, int line, int col) const;   // hover: kind + name at a decl/type ref
    std::vector<Diagnostic> diagnosticsFor(const std::string& uri) const;          // diagnostics for one file
    // Where an auto-import's edit goes in `uri` — the first `import` entry's start when the file has a
    // block, else column 0 of the line a new block belongs on. `hasBlock` (out) says which. An empty
    // range means the index holds no unit for this path. See LspImportInsertion (kama.lsp.h) for the two
    // texts a server writes at it, and why one position is enough.
    SrcRange importInsertionAt(const std::string& uri, bool& hasBlock) const;
    // find-references (M3): every USE of the symbol at the cursor, across every unit passed to analyze().
    // `includeDecl` adds the declaration's own name range (LSP's context.includeDeclaration).
    // `group`: the rename's view — a contract member together with every implementation of it (M6 B3c). A
    // find-references asks without it and gets the symbol's own uses (KR-134): what implements a contract member
    // is go-to-implementation's answer, not a use of it.
    std::vector<Location> referencesAt(const std::string& uri, int line, int col, bool includeDecl,
                                       bool group = false) const;
    // KR-134 — go-to-implementation: on a contract member, every member implementing it; on a contract, every type
    // implementing it (refinement included); on a call through a bound, the member it calls.
    std::vector<Location> implementationsAt(const std::string& uri, int line, int col) const;
    // prepareRename (M3): the identifier range at the cursor IF it names a renameable user symbol
    // (a DefSite in a user unit), else an empty range. Never matches prelude/std/builtins.
    SrcRange renameRangeAt(const std::string& uri, int line, int col) const;
    // Every DECLARATION a rename here would rewrite — the symbol plus its rename group (M6 B3c). The
    // rename path's ownership guard needs all of them, not just the one under the cursor.
    std::vector<Location> declarationsAt(const std::string& uri, int line, int col) const;
    // workspace/symbol (M3.5): every user symbol in the index whose name contains `query`
    // (case-insensitive; "" matches all), each carrying its declaring file in SymbolInfo::uri. Spans every
    // unit, including std — restricting to one project is the driver seam's job (it needs real-path
    // resolution), as is capping the result.
    std::vector<SymbolInfo> workspaceSymbols(const std::string& query) const;
    // semanticTokens (M6 B2): every indexed position in one file that resolves to a known declaration,
    // classified by that declaration's kind — the layer that corrects what a regex cannot compute. Sorted
    // ascending and guaranteed NON-OVERLAPPING (the protocol forbids overlap), in kama coordinates with a
    // length; the server owns the legend mapping and the delta encoding. Unlike the rename/reference paths
    // this does NOT exclude prelude/std targets: not owning a symbol is a reason to refuse to rename it,
    // not a reason to refuse to colour it.
    std::vector<SemanticToken> semanticTokensFor(const std::string& uri) const;
    // coverage oracle (M6 B3): what the index knows at one position, as a stable token — `decl:<kind>`,
    // `ref:<kind>`, `unresolved` (indexed but naming no def-site: a builtin, a type parameter), or `-` for
    // nothing at all. Paired with sourceIdentifiers() (kama.query.h) by `kama query --coverage`, it turns
    // "which spellings does the reference index still miss" from a thing someone has to think of into a
    // diffable table. `-` on a user symbol is a gap; see tests/query/coverage/.
    std::string coverageAt(const std::string& uri, int line, int col) const;
    // completion (M4). `ctx` is the LEXICAL context recovered from the LIVE buffer (completionContextAt) —
    // NOT a cursor position: at completion time the buffer does not parse, so the receiver the user just
    // typed exists in no AST. NOT const, unlike the rest of the facade: resolving a type spelling means
    // swapping `_nsCtx` (and, inside a generic instance, `_typeSubst`) to the querying context and back,
    // exactly as buildPositions' resolve-fill sweep does. Nothing is recorded — every resolve passes
    // site=nullptr — and `cType` is never called, since its unsupported() side effect would inject phantom
    // diagnostics into the file the editor is showing.
    std::vector<CompletionItem> completionsAt(const std::string& uri, const CompletionContext& ctx);
    // signature help (M4.4). Same lexical context, same non-const reasoning as completionsAt.
    SignatureHelp signatureAt(const std::string& uri, const CompletionContext& ctx);

private:
    const CompilationUnit* unitForUri(const std::string& uri) const;   // *unit->name == uri, else nullptr
    std::string declKeyAt(const CompilationUnit* unit, int line, int col) const;  // cursor -> resolved DefSite key
    // ---- LSP query index (T4/T5) — built at the tail of analyze(), read by the query facade -------------
    // Populated from the symbol tables' existing decl-node pointers AFTER analysis, so it never perturbs
    // resolution/emission (the whole facade runs read-only on stable tables). See kama.query.cpp.
    std::vector<SharedCompilationUnit> _units;   // the USER units passed to analyze() (URI->unit, outline filter)
    std::map<std::string, DefSite>     _defSites;  // resolved mangled name -> declaration site
    std::map<const ASTNode*, const CompilationUnit*> _declUnit;  // top-level decl node -> owning unit
    // Its compiler-owned sibling: a prelude/built-in-module decl -> the file it was embedded from. A
    // SEPARATE map on purpose — see buildDeclUnits for why these must not make `DefSite::unit` non-null.
    std::map<const ASTNode*, std::string> _declBuiltinFile;
    std::map<const CompilationUnit*, std::vector<PosEntry>> _positions;  // per-unit sorted decl/sig/body positions
    // ---- M3 reference index -----------------------------------------------------------------------------
    // A body use-site as the REAL resolver produced it (recordRef), pending merge into _positions. Held only
    // between the analysis walk and buildPositions(), then cleared.
    // `priority` (KR-134): a generic's own `T`/`N` spelled in its body, recorded by the as-written probe — merged
    // ahead of what any instance recorded for the same spelling (see RecordedNodeRef::priority).
    struct RecordedRef { const CompilationUnit* unit; const IdentifierNode* id; std::string key; bool priority = false; };
    void recordTypeParamRef(const IdentifierNode* site);   // KR-134: `site` names a parameter of `_indexGeneric`
    std::vector<RecordedRef> _bodyRefs;
    // M3.4: a DECLARATION discovered during the walk. Locals, params and match bindings have no symbol-table
    // entry to key on, so — unlike types/functions — their def-sites can only be captured where the walk
    // knows the enclosing scope. Same lifetime as _bodyRefs: merged by buildDefSites(), then cleared.
    // KR-521: `type` and `words` are what its hover reads (`ref Looker into`); `priority`, a record by the as-written
    // probe, whose spelling of a generic body's binding wins over any one instance's.
    struct RecordedDef { const CompilationUnit* unit; const IdentifierNode* id; std::string key;
                         SymKind kind; std::string container;
                         SharedIdentifier type; std::string words; bool priority = false; };
    std::vector<RecordedDef> _localDefs;
    // A use-site recorded by the DECLARATION NODE it refers to, rather than by a key — the inversion M6 A2
    // paid for and M6 B3 generalized. It exists because a key built at record time embeds AMBIENT CONTEXT
    // that is wrong for the symbol being named. Two independent proofs of that:
    //
    //   - a named-argument LABEL (A2): `bindingKey` reads `_refUnit` for its file component, and at a call
    //     site `_refUnit` is the CALLER's unit while the parameter's DefSite was keyed under the DECLARING
    //     unit. Every cross-unit call would mismatch — while same-file calls kept working, which is the
    //     worst possible failure mode for a test suite to face.
    //   - a generic MEMBER (B3): `b.v` on a `Box<int32>` resolves through the INSTANCE, so the key spells
    //     `field:Box_int32::v` while the only def-site is the template's. Canonicalizing the key would be
    //     string surgery over two shapes that a third would outgrow.
    //
    // Recording the node dissolves both, because every instantiation walks the SAME template AST nodes
    // (an instance ClassInfo is a copy of the template shape — see the `_genericTypes[tmpl]` copy in
    // registerGenericTypeInst). `Box<int32>` and `Box<string>` therefore arrive at one node and collapse
    // onto one key with no mapping table, and the answer cannot drift when a new key shape appears.
    // buildPositions resolves node -> key after buildDefSites, so it is also independent of walk order.
    // `priority` (KR-134): a call through a generic's BOUND, recorded by the as-written probe, which runs after every
    // instance has recorded the same spelling as the concrete method it reached. The bound's member is the one answer
    // the source names, whatever instances exist, so its record is merged first.
    struct RecordedNodeRef { const CompilationUnit* unit; const IdentifierNode* site;
                             const ASTNode* declNode; bool priority = false; };
    std::vector<RecordedNodeRef> _nodeRefs;
    std::map<std::string, std::vector<Location>> _refIndex;   // DefSite key -> every USE site of that symbol
    // What a `module:` position points at (M6 B3f). Deliberately NOT a DefSite: a module is a directory on
    // disk, so it is a NAVIGATION target and never a rename target. Keeping it out of _defSites is what
    // makes rename, find-references and semantic tokens ignore these positions with no new flag. `unit` is
    // null for a path PREFIX no file declares (`std` in `std::collections`) — clangd answers a partial
    // include path the same way.
    struct ModuleSite { std::string display; const CompilationUnit* unit = nullptr; SrcRange range; };
    std::map<std::string, ModuleSite> _modules;
    const CompilationUnit* _refUnit = nullptr;   // unit whose bodies are being walked (set in emitModuleContent)
    // The file that owns the body being emitted, when it is NOT the module currently being written: a
    // generic INSTANCE is emitted from the header pass, before any module's path is current. Scoped by
    // emitGenericInst / emitGenericTypeInst; read by diagFile(). `_refUnit` cannot serve — it is null for
    // a prelude/std template on purpose (that is how reference recording is disabled for them), and those
    // are exactly the templates a user program instantiates most.
    std::string _emitDeclFile;
    bool _analysis = false;                      // analysis-mode ctor => record references; a build records none
    void recordRef(const std::string& key, const IdentifierNode* site);  // pure append; no diagnostics, no cType
    // ...for the built-in spellings `cType` short-circuits before the resolver sees them (usize/isize/
    // UnsafePtr). A no-op when there is no doc file, so nothing indexes a location that does not exist.
    void recordBuiltinRef(const std::string& name, const IdentifierNode* site);
    // pure append, keyed later off the referent's DECLARATION node (see RecordedNodeRef above). `declNode`
    // is whatever buildDefSites keyed that symbol's DefSite on: a parameter's identifier, a field's
    // `nameId`, a method's ClassMethodDeclarationNode.
    void recordNodeRef(const IdentifierNode* site, const ASTNode* declNode);
    // A FIELD use-site, by node. `owner` is the DECLARING class (findFieldOwner), which for a generic
    // instance still carries the template's own `nameId` — that is what makes one field one symbol.
    void recordFieldRef(const ClassInfo* owner, const std::string& name, const IdentifierNode* site);
    // M3.4 keys. These name symbols the resolvers never produce a mangled name for, so they are PREFIXED —
    // an index-only namespace that cannot collide with a resolveUserName/resolveFunc result. A binding is
    // keyed by its DECLARATION SITE, which is what makes two same-named locals in sibling scopes (or in two
    // different functions) distinct symbols without threading a function key through every call.
    std::string bindingKey(const IdentifierNode* declSite) const;        // "local:<file>:<line>:<col>:<name>"
    static std::string fieldKey(const std::string& ownerKey, const std::string& name);       // "field:Owner::name"
    static std::string enumMemberKey(const std::string& enumKey, const std::string& name);   // "enum:Enum::name"
    // "contract:Contract::name" — a contract method declares a vtbl slot, so it has no cName to key on.
    static std::string contractMethodKey(const std::string& contractKey, const std::string& name);
    // KR-134: a generic's type or comptime parameter, keyed UNDER its generic — a `T` in one is never another's.
    static std::string typeParamKey(const std::string& genericKey, const std::string& name);
    // The parameter a spelling inside generic `genericKey` names, or "" — kama has no shadowing, so inside a
    // generic an unqualified `T` can only ever be its own parameter.
    std::string typeParamRef(const std::string& genericKey, const IdentifierNode* id) const;
    std::string _indexGeneric;   // the generic whose body the as-written probe is walking (KR-134), else ""
    // KR-134: contract key -> the def-site keys of the types implementing it; contract-member key -> of the members.
    std::map<std::string, std::vector<std::string>> _implementers;
    // A `type adapter` block and its members, keyed by position (they have no symbol-table name of their own).
    std::string adapterKey(const CompilationUnit* unit, const ASTNode* n, const std::string& name) const;
    // KR-97: a type's `comptime` constant and `comptime fn`. Neither is a name a resolver returns — the
    // constant's `Owner__K` is only its C spelling, and would share a key with a method's cName.
    static std::string typeConstKey(const std::string& ownerKey, const std::string& name);       // "const:Owner::name"
    static std::string comptimeMethodKey(const std::string& ownerKey, const std::string& name);  // "ctfn:Owner::name"
    // The def-site key of the compile-time constant `id` names — `Type::K`, or a module `static`/`comptime` —
    // resolved in the current scope; "" when it names neither. For a position only a constant can fill: a size,
    // a fill count, a comptime argument.
    std::string constRefKey(const IdentifierNode& id);
    // Nodes the index points at that the program no longer holds: `bakeConstSizes` swaps a field type's named
    // size for its value, and `recordRef` keeps only a raw pointer. Filled in analysis mode only.
    std::vector<SharedIdentifier> _indexKeepAlive;
    // Walk code into a throwaway sink with every instance it registers erased after. `indexOnly` is for the
    // index ALONE — analysis mode only, every diagnostic channel silent (KR-97). `ctCheckOnly` REPORTS, in a
    // build as in a check: it is how compile-time code meets the run-time rules on every path (KR-102).
    void sandboxWalk(const std::function<void()>& walk, bool report);
    void indexOnly(const std::function<void()>& walk)   { sandboxWalk(walk, false); }
    void ctCheckOnly(const std::function<void()>& walk) { sandboxWalk(walk, true); }
    int  _indexWalk = 0;      // >0 inside indexOnly: `unsupported` and `ctFail` say nothing
    int  _ctCheck = 0;        // >0 inside ctCheckOnly: compile-time code, so a `comptime fn` call is a call
    bool _ctFnBody = false;   // ...inside a `comptime fn` BODY, or an initializer's `match` arm blocks (KR-417): compile-time
                              // statements, whose `comptime` locals are their own locals
    std::set<std::string> _ctCheckedAt;   // "file:line" a check walk reported: the interpreter's twin is dropped
    int _kindDestParam = 0;   // what rejectValueKindMismatch judges into: 0 no parameter, 1 a by-value one, 2 a `ref` one
    bool _ctJudgeInit = false;   // a constant's initializer judged against its declared type: its lines mark _ctCheckedAt too
    // Compile-time code is checked by the SAME rules as run-time code, on every path (KR-102, a maintainer
    // ruling). The interpreter reads only the branches it takes and nothing of a `comptime fn` no constant
    // calls, so this walk — after every other pass, in a build and a check alike — is what reaches the rest.
    void walkComptimeCode(const std::vector<SharedCompilationUnit>& units);
    void checkComptimeMembersIn(const SharedClassMemberDeclarationList& members, ClassInfo* owner);
    void checkComptimeInit(ClassInfo* owner, const SharedIdentifier& type, const SharedExpression& init, bool typeRefused,
                           int line);
    void ctCheckInitializer(const std::string& ty, const SharedExpression& init);   // in a slot, typed by `ty` (KR-417)
    std::string checkComptimeCall(InvocationNode* call, const SharedParameterList& params, const NsCtx& ctx,
                                  const std::string& shown);
    void dropShadowedComptimeDiags();
    void dropUnlocatedTwins();   // a line-only diagnostic whose located twin says the same
    // THE COMPILE-TIME SUBSET, stated once (KR-102). The interpreter asks these before it evaluates a node and
    // the check walk asks them on every path, so a kind the interpreter learns is learned by both, and one it
    // lacks is refused by both in the same words.
    static bool ctExprKindSupported(const ASTNode* n);
    static bool ctStmtKindSupported(const ASTNode* n);
    static const char* const kCtUnsupportedExpr;
    // Compile-time text (KR-599): what a `comptime string`'s initializer may not do, in one wording for both.
    static const char* const kCtTextInFn;
    static const char* const kCtTextHole;
    static const char* const kCtTextSpec;
    static const char* const kCtTextTag;
    static const char* const kCtTextOperator;
    bool _ctTextOK = false;   // the check walk is in a constant's initializer, where text is built; never a `comptime fn`'s body
    static const char* const kCtUnsupportedStmt;
    static const char* const kCtPlainAssign;
    static const char* const kCtLocalType;
    static const char* const kCtConstLocalType;
    static const char* const kCtParamType;
    static const char* const kCtForeachRef;
    static const char* const kCtForeachArray;
    static std::string ctUnknownIdentifier(const std::string& name);
    static std::string ctNotComptimeCall(const std::string& name, bool inComptimeFn);
    static std::string ctNotCompileTimeCallee(const std::string& shown);
    static std::string ctNotValueMethod(const std::string& member);
    // A call's LABELS, worded once for every call — the named-argument matcher and the interpreter's binder —
    // naming the callee and the parameter (KR-103). `meant` names the fix when a mistyped label left exactly
    // one parameter unfilled.
    static std::string argNoParam(const std::string& callee, const std::string& nm, const std::string& meant);
    static std::string argTwice(const std::string& callee, const std::string& nm);
    static std::string argMissing(const std::string& callee, const std::string& nm);
    void checkComptimeParams(const SharedParameterList& params);
    void ctRefuse(const std::string& what, int line);   // a subset refusal: the first on its line (KR-102)
    std::set<std::string> _ctRefusedAt;
    // A `comptime fn` call's labels and arguments, which the run-time refusal stops short of (KR-97).
    void indexComptimeCallArgs(InvocationNode* call, const SharedParameterList& params);
    // Segment `i` of a `::`-separated name list, qualified by the segments to its left (M6 B3f).
    // `dotted` is that same prefix as a source spelling, for the module case.
    std::string listSegmentKey(const StringList& segs, size_t i, const std::string& dotted);
    std::string moduleKeyOf(const std::string& dotted) const;   // "module:<mangled>", or "" if not one
    // The binding key `name` currently resolves to: innermost enclosing scope first, then the parameters of
    // the function being emitted. Empty when `name` is neither (recordRef ignores an empty key).
    std::string bindingKeyOf(const std::string& name) const;
    // Give a binding declaration an index key, record the def-site, and make the name resolvable for the
    // rest of its scope (SymKind::Param goes to _paramDeclKeys, everything else to the innermost scope).
    // `type` and `words` are its declaration as written up to the name (`const ref`, `Ref`), for `--type` (KR-521).
    // A no-op outside analysis mode, so `kama build` pays nothing.
    void registerBinding(const IdentifierNode* declSite, SymKind kind, const SharedIdentifier& type,
                         const std::string& words = "");
    // Attribute every top-level decl to its owning USER unit (_declUnit). Split out of buildDefSites and
    // ALSO called from collectProgram, because generic-instance emission needs unitOfDecl while it runs —
    // long before buildDefSites. Depends on nothing but _units, and is idempotent.
    void buildDeclUnits(const std::vector<SharedCompilationUnit>& units);
    void buildDefSites();                        // fill _defSites/_declUnit from the tables (T4a)
    void addBuiltinDefSites();                   // ...plus the C++-registered names, from prelude/builtin.kama
    void buildRenameGroups();                    // contract method <-> its implementations (M6 B3c)
    // KR-482 — the contracts each type satisfies, ONE list per type key (contract key, as reported), which both a
    // type's `implements` (DefSite) and go-to-implementation (_implementers) read, so the two can never disagree.
    std::map<std::string, std::vector<std::pair<std::string, Conformance>>> _typeConformances;
    void buildConformances();
    void templateConformances(const std::string& key, const ClassInfo& ci,
                              std::vector<std::pair<std::string, Conformance>>& out);
    std::string templateSelfPath(const std::string& key, const ClassInfo& ci);   // `Cell<T>`: `This` in a template
    std::string contractPathOfKey(const std::string& key);   // `Comparable<app::Coin>` for `Comparable_app__Coin`
    Conformance conformanceAsWritten(const SharedIdentifier& itf, const std::map<std::string, std::string>* subst);
    std::vector<std::string> argPathsOf(const SharedIdentifier& t, const std::map<std::string, std::string>* subst);
    void addRefinedConformances(const std::string& contract, const std::vector<std::string>& argPaths,
                                const std::vector<ConformanceCond>& when,
                                std::vector<std::pair<std::string, Conformance>>& out);
    // Def-site keys that must be renamed TOGETHER: a contract's method declaration and every
    // implementation of it. Each member maps to the whole sorted group; singletons are absent, so a
    // symbol in no group costs the query paths one failed lookup. Read only by referencesAt /
    // declarationsAt — go-to-definition deliberately stays precise.
    std::map<std::string, std::vector<std::string>> _renameGroup;
    void buildPositions();                       // fill _positions + _refIndex (decls, sig refs, body refs)
    // Point the reference recorders at `unit` for a dynamic extent. Save/restore rather than assign, so a
    // nested emission (a generic instance emitted inside a module body walk) cannot strand the pointer.
    // Setting it to nullptr is meaningful: it DISABLES recording, which is what a prelude/std template's
    // body should do.
    struct RefUnitScope {
        CEmitter* e; const CompilationUnit* prev;
        RefUnitScope(CEmitter* em, const CompilationUnit* u) : e(em), prev(em->_refUnit) { e->_refUnit = u; }
        ~RefUnitScope() { e->_refUnit = prev; }
    };
    const PosEntry* posAt(const CompilationUnit* unit, int line, int col) const;  // smallest span at cursor
    void fillDeclSignature(ASTNode* node, DefSite& d);   // a declaration's head as written (DefSite::signature)
    void fillFieldSignature(DefSite& d, const SharedIdentifier& type, const std::string& name,
                            const std::string& words = "");   // KR-520: `Ref head`; KR-521: `ref Looker into`
    // KR-598: a constant's `type`, `path`, signature and the value its build bakes; a `static`'s first three.
    void fillConstant(DefSite& d, const SharedIdentifier& type, const std::string& name, SharedExpression init,
                      const std::string& owner, const std::string& words);
    void addDefSite(const std::string& key, SymKind kind, const CompilationUnit* unit,
                    ASTNode* declNode, const SharedIdentifier& nameId,
                    const std::string& display, const std::string& container,
                    // For a MEMBER of a compiler-owned type, whose node is not a top-level declaration and
                    // so is in no map: its type's file, already resolved by the caller. See DefSite::file.
                    const std::string& builtinFile = std::string());  // one _defSites entry
    const CompilationUnit* unitOfDecl(const ASTNode* topLevelDecl) const;  // _declUnit lookup (nullptr => prelude/std)
    // The file a compiler-owned top-level declaration was embedded from, or "" (a user decl, or no such
    // file on disk). The `unitOfDecl` sibling for the half `_declUnit` deliberately cannot express.
    std::string builtinFileOfDecl(const ASTNode* topLevelDecl) const;

    // ---- M4 completion helpers (kama.query.cpp) --------------------------------------------------------
    // Save/restore the two pieces of resolver state a query mutates. RAII rather than paired assignments
    // because the completion paths return early all over the place, and one leaked _nsCtx would corrupt
    // every subsequent query on this index.
    struct QueryScope {
        CEmitter* e; NsCtx ns; std::map<std::string, SharedIdentifier> subst;
        explicit QueryScope(CEmitter* e) : e(e), ns(e->_nsCtx), subst(e->_typeSubst) {}
        ~QueryScope() { e->_nsCtx = ns; e->_typeSubst = subst; }
    };
    // The user callable whose BODY contains (line,col), plus its enclosing type. Span containment over the
    // unit's top-level decls and class members — a flat loop, no scope stack (the emitter's `_scopes` is
    // long dead by index time, and rebuilding it is not needed: see collectBindings).
    struct QueryCtx { const CompilationUnit* unit = nullptr;   // the file the cursor is in
                      std::string typeKey;                 // enclosing type's _classes/_genericTypes key ("" at file scope)
                      std::string funcName;                // enclosing callable's kama name
                      // ...and its C name, which is the key a `friend` grant on a function or a
                      // `Type::method` is recorded under (resolveFriends keeps `cName`, and the emitter's
                      // `_currentFunc` holds the same). The kama name used to stand in for this and
                      // matched none of them, so every non-class grant read as invisible here.
                      std::string funcKey;
                      SharedParameterList params;
                      SharedBlock body;
                      // `<T: Drawable>` in scope here. A receiver typed by a bare type-param has no concrete
                      // class to look at, so its BOUND contract is the only thing that can answer `x.`.
                      std::map<std::string, SharedIdentifierList> typeParamBounds; };
    QueryCtx enclosingCallable(const CompilationUnit* unit, int line, int col);
    std::string classKeyOfName(const SharedIdentifier& name);   // a decl's name node -> its table key ("" if none)
    // One binding a body declares. No scope extent and no index key: kama FORBIDS shadowing
    // (kama.cemit.cpp, emitDeclarator), so within a callable a name is unique except across sibling scopes,
    // and two sibling bindings collapse to one completion LABEL with identical insert text. Rename needed
    // per-declaration identity; completion does not.
    struct QueryBinding { std::string name; SharedIdentifier type; int line = 0; bool isParam = false;
                          // The class whose generic substitution `type` must be read under. Non-empty only
                          // for a match-arm payload binding, whose type node is the VARIANT TEMPLATE's `T`.
                          std::string ownerKey; };
    // Every binding in `s`, in source order. MUST cover every block-bearing statement — Block, Unsafe,
    // Scope, If/Else, While, DoWhile, For, ForEach, ParallelFor and match arms. (scanStmtForCollections
    // omits Unsafe and Scope and has silently under-scanned ever since; do not copy that bug.)
    std::vector<QueryBinding> bindingsAt(const QueryCtx& qc, int line) const;
    // `stmtOnly` walks the DECLARATION statements alone, skipping the `match`-arm half: a payload binding
    // carries a derived type rather than a source spelling, and its resolution replay does not belong in a
    // check pass. `checkDeclaredTypes` is that caller.
    void collectBindings(SharedStatement s, std::vector<QueryBinding>& out, bool stmtOnly = false) const;
    void collectBindingsExpr(SharedExpression e, std::vector<QueryBinding>& out) const;  // finds match arms only
    // A type NODE -> its _classes / _genericTypes / _interfaces key, "" for a primitive or unknown. The
    // cType-FREE stand-in for exprClass, which is unusable here twice over: it calls cType on six paths,
    // and it reads _localTypes, which is cleared at every function entry and after analyze() holds the LAST
    // emitted function's locals. `ownerKey` supplies the generic-instance substitution for a member's type
    // (a field of `DynamicArray_Cell` is declared `T` on the template).
    std::string classOfTypeNodeIn(const std::string& ownerKey, SharedIdentifier t);
    std::string spellTypeIn(const std::string& ownerKey, const SharedIdentifier& t);   // source spelling, for `detail`
    std::string comptimeFnDetail(const std::string& ownerKey, const SharedIdentifier& ret,
                                 const SharedParameterList& params, const std::string& name);   // KR-97
    void installOwnerScope(const std::string& ownerKey);   // _nsCtx + _typeSubst for reading ownerKey's members
    // A canonicalized receiver path (`h.cell`, `makeHolder()`, `cells[]`, `this`, `Point`) -> the class key
    // it names. `isType` distinguishes `Point.` (offer ctors + statics) from `p.` (offer instance members);
    // a live binding of the same spelling WINS, mirroring isTypeReceiver's precedence.
    std::string classOfPath(const QueryCtx& qc, const std::vector<QueryBinding>& binds,
                            const std::string& path, bool& isType);
    // A bare type-param receiver resolves through its contract BOUND — the only thing that can answer.
    std::string boundOfTypeParam(const QueryCtx& qc, const SharedIdentifier& t, const std::string& fallback);
    // One path segment: `cls`'s member `name` plus the `()` / `[]` suffixes that segment carried.
    std::string stepMemberType(const QueryCtx& qc, const std::string& cls, const std::string& name, const std::string& suffix);
    std::string memberTypeOf(const QueryCtx& qc, const std::string& cls, const std::string& name, bool preferMethod);
    std::string elementTypeOf(const std::string& cls);   // `coll[i]`
    // The pointee of a smart pointer or a user `Deref<T>` — derefTarget's cType-free counterpart.
    std::string derefTargetForQuery(const std::string& cls);
    bool queryFurtherHas(const std::string& cls, const std::string& name, bool method);   // further down the chain (KR-664)
    // Visibility as a PURE predicate. canAccess is unusable from a query: it calls unsupported() on denial
    // and decides from _currentClass/_currentFunc, both dead after analysis.
    bool visibleFrom(const ClassInfo* owner, Visibility vis, const std::string& member,
                     const QueryCtx& qc) const;
    void addMembers(const std::string& clsKey, bool wantStatic, const QueryCtx& qc,
                    std::vector<CompletionItem>& out);
    // `Enum::` / `Variant::` cases and type-associated `comptime` constants (M4.2).
    void addScopeMembers(const std::string& key, const QueryCtx& qc, std::vector<CompletionItem>& out);
    // Everything declared in the namespace `path` names, one level deep (M4.2).
    // A `::`-qualified path -> the table key it names, "" if it names a namespace or nothing (M4.2).
    std::string resolvePathAsType(const std::string& path);
    // Everything spellable as a BARE name at the cursor (M4.3): bindings, the enclosing type's members,
    // and the file-visible top-level decls. The last of those is the flooding risk — `_classes`/`_funcs`
    // span the whole import closure — so `bareNameOf` is the exact INVERSE of resolveUserNameImpl's
    // lookup order, and a key it cannot spell is a key that must not appear.
    std::string bareNameOf(const std::string& key) const;
    void addNamesInScope(const QueryCtx& qc, const std::vector<QueryBinding>& binds,
                         std::vector<CompletionItem>& out);
    // The callable a CANONICALIZED callee path names (M4.4). One resolution serves both signature help
    // and argument-LABEL completion — kama has no positional arguments, so the two ask the same question.
    struct CalleeSig { bool found = false; std::string display, ret; std::vector<SignatureParam> params; };
    CalleeSig resolveCallee(const QueryCtx& qc, const std::vector<QueryBinding>& binds,
                            const std::string& callee);


    // Discards any stray write during analysis mode (collectProgram writes no C, but `unsupported()` still
    // appends its `/* TODO */` marker to `*_out`; in analysis mode that marker goes here and is dropped).
    std::ostringstream _analysisSink;
    std::vector<Diagnostic> _diagnostics;   // structured semantic diagnostics (populated by unsupported())
    // (file, line, message) already reported. A generic type's member body is emitted ONCE PER
    // INSTANTIATION, so one mistake in it was counted and printed once per instantiation. Per-emitter,
    // and every program gets its own CEmitter, so this never reaches across programs.
    std::set<std::string> _reportedDiags;
    std::set<std::string> _externedHeaders;   // every `extern "<h>";` seen (populated by emitIncludes)
    // `isolate` lowering: per-module file-scope helper definitions (thread trampolines) to emit BEFORE a
    // module's bodies (a body takes the address of a trampoline, which C requires defined earlier in the
    // TU). Drained per module in emitModuleContent; deduped per module by _moduleHelperKeys (one trampoline per
    // distinct entry fn in each module that spawns it, however many sites do).
    // `key` names what the text defines, "" for a layout check: the header may turn out to define it too (KR-767), and a
    // module then leaves its copy out.
    struct FileHelper { std::string key, text; };
    std::vector<FileHelper> _fileScopeHelpers;
    // What `_fileScopeHelpers` already holds for THIS module — an isolate trampoline (`iso:<entry>`), a bindable
    // release thunk (`bind:<owner>`). Every helper is `static`, so it is deduped PER MODULE and goes with the
    // drain: a program-wide set once left the second module that spawned a worker without its trampoline.
    std::set<std::string>    _moduleHelperKeys;
    std::set<std::string>    _foldedHelpers;   // the helpers written so far, where every module folds into one TU
    // The helpers a GENERIC's body needs, which live in the shared header with that body (addFileScopeHelper).
    std::set<std::string>    _headerHelperKeys;
    std::string              _headerHelpersAhead, _headerHelpersAfter;
    void addFileScopeHelper(const std::string& key, const std::string& ahead, const std::string& def);
    std::map<std::string, std::string> _exposedNames;   // exported C symbol -> "module::name (file:line)" — collision check
    std::ostream* _out;
    SharedCompilationUnit _preludeUnit;   // implicit prelude (Optional/Result), collect-only
    std::vector<SharedCompilationUnit> _preludeModuleUnits;  // namespaced built-ins (the triad), collect-only
    // Compiler-owned unit -> the file it was embedded FROM. Filled by setPrelude / addPreludeModule; read
    // by buildDeclUnits, to give those declarations' DefSites a `file` they can be opened at.
    std::map<const CompilationUnit*, std::string> _builtinUnitFile;
    // The same answer keyed by the unit's synthetic NAME, which is what diagFile() deals in — a
    // diagnostic knows the file it belongs to as a string, never as a unit pointer. See reportPath().
    std::map<std::string, std::string> _builtinFileByName;
    // Record both keyings at once. Out of line because `CompilationUnit` is incomplete here and the
    // unit's NAME has to be read off it.
    void noteBuiltinFile(const CompilationUnit* u, const std::string& srcPath);
    // A USER unit's name -> the path the driver resolved for it, where the two differ: a file named on the
    // command line is parsed under the name as typed (`main.kama`) and handed to the emitter with its absolute
    // path. A diagnostic reported through the unit's name (a collect pass, a field default) printed the first
    // and one reported through `_sourcePath` the second, so one build named one file two ways (KR-274).
    std::map<std::string, std::string> _userFileByName;
    void noteUserFile(const CompilationUnit* u, const std::string& srcPath);

public:
    // The file name to SHOW for a unit: a compiler-owned unit's real source when the install has it and
    // the driver has verified it is still the text this binary compiled (builtinSourcePath), a user unit's
    // resolved path (noteUserFile), else the name unchanged. Applied only where a position leaves the
    // compiler — a diagnostic's `file`, an instrument's row — never to `_collectingUnitPath` or `declFile`,
    // which the `<` sentinel is read out of by checkReach, CEmitter::line, setPackageResolver and moduleOfUnit.
    std::string reportPath(const std::string& unit) const
    {
        if (unit.empty()) return unit;
        const std::map<std::string, std::string>& byName = unit[0] == '<' ? _builtinFileByName : _userFileByName;
        auto it = byName.find(unit);
        return it == byName.end() ? unit : it->second;
    }

    // Render a line of EMITTED C — a debugger's frame label, a local's name, a clang error — back to the
    // kama that produced it. `kama demangle` (KR-32) is the only caller.
    //
    // The difference from the compiler's own message rendering is one rule: this one also strips the USER
    // REGISTER, the `k_` that `kName()` adds on the way into C. A diagnostic must NOT do that — every
    // analysis map is keyed by the kama spelling, so a message that names `k_near` is naming a binding the
    // author really did spell `k_near`. In emitted C that same token is a binding called `near`. Only the
    // caller knows which register the text is in, so only the caller may ask.
    std::string demangleEmitted(const std::string& text) const { return demangleForDisplay(text, 0, true); }
private:
    // prelude/builtin.kama and its name -> span table, both owned by the driver (the table is a process
    // -wide static, scanned once). See setBuiltinDoc.
    std::string                            _builtinDocFile;
    const std::map<std::string, SrcRange>* _builtinDocIndex = nullptr;
    // Does the program use serde at all? Set in collectProgram from a `@generate` type or a Serializer/
    // Deserializer backend — the only ways to (de)serialize anything. When false we emit NONE of the serde
    // machinery: the prelude's primitive Serializable/Deserializable conformances are skipped, and a collection's
    // conditional `when [T: Serializable]` serde (serialize/serKey/…) is dropped via whenConditionsHold. Purely a
    // compile-time saving — all of it is static-inline / dead-strippable.
    bool                             _usesSerde = false;
    // Does any unit outside the prelude name `Castable` or `Truncatable`? A number's cast never calls their members, so
    // the prelude's conformances of the numbers are reached only through the contract's name; unnamed, they are
    // skipped as serde's are (preludeAdapterGatedOff).
    bool                             _namesConversion = false;
    std::string   _sourcePath;       // absolute path, used in #line directives
    bool          _lines;            // whether to emit #line directives
    int           _unsupported;      // count of nodes we could not lower
    long          _diagAttempts = 0; // every `unsupported` call, a deduplicated repeat included — "did this say anything?"

    std::map<std::string, FuncSig> _funcs;   // kama function name -> signature
    std::map<std::string, SigInfo> _sigs;    // function-pointer signature types
    std::map<std::string, SharedIdentifier> _moduleStatics;   // qualified C symbol -> type node of each
                                             // module-level `static` (MCU step 1). A bare ref resolves to the
                                             // symbol (name) and its type (element access / method dispatch)
                                             // when the name is not a local/param/field/func.
    bool isSigType(const std::string& name) const { return _sigs.count(name) != 0; }
    std::set<std::string> _refParams;        // by-ref params of the function being emitted
    std::set<std::string> _outParams;        // ...and its `out` params: holes until filled, the one param an `out` argument may name (KR-495)
    // The holes definite assignment already refused a use of, per body (`<body>\x01<name>`): the emitter's own bookkeeping
    // then treats the hole as filled, and an `out` fill of it says nothing more — one mistake, one message.
    std::set<std::string> _holesMisused;
    // An `out` parameter this body gave away (`<body>\x01<name>` -> the line of its first move), and the ones whose being
    // empty at an exit was said already, by definite assignment, a loop's re-arm or the exit check: once each (KR-711).
    std::map<std::string, int> _outGiven;
    std::set<std::string> _outEmptySaid;
    void checkOutsRefilled();   // on every exit of a body: each `out` parameter given away is filled again
    void seedSlot(const std::string& nm);   // a `slot` declared: a hole, unless definite assignment refused its use
    // A `foreach (ref …)` or borrowing-`match` binding is in `_refParams` too, so its reads go through the
    // alias — but it is no PARAMETER: it borrows its OPERAND. This maps each such binding to that operand, so
    // the `fn ref` return check judges what the alias points into (KR-180: `foreach (ref e in local) { return
    // e; }` passed as if `e` were a `ref` parameter, and handed back a place inside a dead local).
    std::map<std::string, SharedExpression> _refBindingOperand;
    // A view binding of a `match` arm that holds its subject's roots still (KR-234) -> that subject: it is as returnable
    // as the subject, which `return s.find(k: 1)` already is for a `ref` parameter `s` (isSafeViewRoot).
    std::map<std::string, SharedExpression> _viewBindingOperand;
    // A binding whose declaration was refused with its own sentence (a `borrow` alias over a host that is no place):
    // a use of it in the body is not a second mistake, so "cannot resolve" says nothing about it. Window-scoped.
    std::set<std::string> _refusedBindings;
    std::string           _fieldDefaultOf;      // the class whose field default is being emitted (emitAggregateFill)
    std::set<std::string> _fieldDefaultHidden;  // ...and the body's names it may not read
    std::set<std::string> _paramNames;       // parameter names of the function being emitted — a local
                                             // declaration shadowing one is a compile error (see emitDeclarator)
    std::map<std::string, std::string> _paramDeclKeys;   // LSP (M3.4), analysis mode: param name -> index key
                                             // for the function being emitted. Params outlive every scope, so
                                             // they sit here rather than in Scope::indexDecls; cleared with
                                             // _paramNames at each function/method entry.
    std::set<std::string> _viewParams;       // by-VALUE `type view` params of the fn being emitted — a valid
    std::set<std::string> _viewRefParams;    // `ref`/`const ref` params of a view that closes its window (reaching a helper only so): the
                                             // caller's view, so what is stored into one outlives the call (viewBindingDepth)
                                             // root for a view return (borrows caller memory that outlives the
                                             // call). (A `ref`-view param is already in _refParams.)
    // A `type view` cType (a non-escaping borrow that codegens as a value). Distinct from
    // isNonEscapingBorrow, which also includes contracts.
    bool isViewCType(const std::string& name) const {
        auto it = _classes.find(name);
        return it != _classes.end() && it->second.isBorrow;
    }

    SandboxTable<std::string, ClassInfo>   _classes;     // class name -> info
    std::map<std::string, std::string> _localTypes;  // local/param -> class name ("" if primitive)
    std::map<std::string, std::string> _localCTypes; // local -> full C type (incl. primitives) — the
                                                     // target type for a value-producing RHS at an assignment
    std::map<std::string, SharedIdentifier> _localTypeNodes; // local/param/foreach -> its KAMA type node; keeps the
                                                     // char-vs-uint32 distinction cType erases (for char interpolation holes)
    // Compile-time move analysis for `resource` (destructible) VALUES. Per-local
    // move-state, consulted by emitScopeCleanup (skip a moved local's dtor) and the hand-off
    // sites (reject use-after-move). A value moved on some-but-not-all paths that is live at
    // scope exit is *rejected* (conditional-drop) — zero runtime drop-flags by construction.
    enum class MoveState { NotMoved, MaybeMoved, Moved };
    std::map<std::string, MoveState> _moveState;   // move-only local/param cVar -> state
    // Locals declared `slot T x;` — a HOLE. Seeded MoveState::Moved at the declaration so no destructor
    // is emitted while they stay unassigned ("drop only if live", proven statically), which is what
    // retires the runtime `fd >= 0` / `handle != null` guards a raw-handle resource used to need. Kept
    // as its own set so `addr(of: x)` can distinguish vouching for a hole from resurrecting a moved value.
    std::set<std::string> _slotLocals;
    // Every local declared `slot` in this function, INCLUDING the ones since filled (unlike _slotLocals,
    // which is emptied as each hole is filled), so an `out` argument naming one already filled is refused
    // (outArgNamesHole). A slot is never filled on some paths only (rule 3), so it is no exception to the
    // "moved on some paths" error: through 0.9.1175 it was, on the strength of a field-default fill (KR-525).
    std::set<std::string> _slotDeclared;
    // Owning payload bindings of a BORROWING `match (x)` arm — each aliases the box the subject still
    // owns, so `give`ing one out double-frees. Non-giveable: a give of a name in here is a hard error
    // (the consuming `match (give x)` is the way to move a payload out). Scoped per-arm.
    std::set<std::string> _borrowedMatchBindings;
    // Why a borrowed-`match` alias reads as moved: the subject place written, and the line (KR-181).
    std::map<std::string, std::pair<std::string, int>> _staleAlias;
    // Why a view that stands somewhere inside its roots (a call made it, KR-704) reads as moved: the place written, and
    // the line.
    std::map<std::string, std::pair<std::string, int>> _staleView;
    // `method`: a non-`const fn` called on `target`, which may write its elements, where a store into a bare view
    // binding only reseats it.
    void noteSubjectWrite(SharedExpression target, int line, bool method = false, bool refused = false);
    bool loopWritesHost(SharedExpression host, int line);   // a loop that writes in place writes its operand (KR-713)
    // ends the payload aliases into `p`, and, where `frees`, the views a call made that may view storage inside it
    void notePlaceWritten(const std::vector<std::string>& p, int line, bool frees = true);
    // ONE name's entry in EVERY per-name local table above (and `_constLocals`/`_constLocalVals` below),
    // so a scoped binding can be undone at scope exit. Those tables are flat maps with no scope of their
    // own; until a `Scope` owned the bindings it introduced, a block-declared local lived to the end of its
    // function, and a later SIBLING block's `match`/`foreach` binding of the same name — which by design
    // does not write `_localCTypes` — was typed by the stale entry (and the same leak sat in
    // `_constLocals`, `_slotLocals` and `_refParams`). `saveLocalBinding` takes one BEFORE the binder
    // writes; `popScope` restores a scope's, in reverse, when it closes. Shared by the match emitter and
    // the classifier's arm binding, which may not diagnose and so pushes no scope of its own.
    struct SavedLocalType {
        std::string name;
        bool had = false, hadC = false, hadNode = false, hadConst = false, hadConstVal = false,
             hadSlot = false, hadSlotDecl = false, hadRef = false, hadMove = false,
             hadRefOperand = false, hadConstSource = false;
        std::string prev, prevC; SharedIdentifier prevNode; int64_t prevConstVal = 0;
        SharedExpression prevRefOperand, prevConstSource;
        MoveState prevMove = MoveState::NotMoved;
    };
    SavedLocalType saveLocalBinding(const std::string& name);
    void restoreLocalBindings(const std::vector<SavedLocalType>& saved);   // reverse order: first snapshot wins
    void noteScopedBinding(const std::string& name);   // save into the innermost scope (no scope: function-wide, as a param)
    // A `foreach`/`match` binding SHADOWS an enclosing local of its name (those binders sit outside the
    // shadowing ban) but deliberately writes neither `_localCTypes` nor the const/slot/ref/move tables —
    // so the enclosing entry answered for it. Hide the entry for the binding's extent instead; the scope's
    // snapshot (taken first) brings it back at the pop. `refBinder`: a `foreach (ref …)` re-inserts itself.
    void hideShadowedLocal(const std::string& name, bool refBinder);
    ClassInfo*                         _currentClass = nullptr;  // when emitting a method/ctor
    std::string                        _currentFunc;             // C-name of the function/method being emitted (friend match)
    // Set while the emitter dispatches a call IT synthesized (string interpolation lowering `${x}` to
    // `x.format(f:)`). The contract-scope gate is a rule about SOURCE — what a primitive'''s API looks
    // like to an author — so a compiler lowering is exempt from it.
    bool                               _inSynthDispatch = false;
    // The contract a synthesized call names (`Formattable` for `${x}`): an adapter's member is reached only where its
    // contract is named, and a compiler lowering names it by being one (KR-370).
    std::string                        _synthContract;
    // An adapter's members are kept under a contract-qualified key (`Hashable::hash`), so a bare lookup on the type never
    // finds one: the scope rule is where they live, not a gate (KR-370). Inside a generic instance, each bound type's
    // members of the bound contracts are laid over its bare names here — ClassInfo -> member name -> its key, "" when
    // two bounds' contracts both supply the name (ambiguous). Set per instance by overlayInstBounds.
    std::map<const ClassInfo*, std::map<std::string, std::string>> _boundOverlay;
    bool _concreteReceiver = false;   // the call's receiver is a concrete type, not a bound parameter: no overlay
    static std::string conformanceKey(const std::string& contract, const std::string& member) { return contract + "::" + member; }
    // A conformance's member: an adapter's under its contract's key, else the type's own (a type that declares
    // `implements C` itself, whose members are its own).
    MethodInfo* conformanceMember(ClassInfo* ci, const std::string& contract, const std::string& name,
                                  ClassInfo** owner = nullptr);
    // The contracts whose adapter supplies `name` on `ci`, for a refusal naming them.
    std::vector<std::string> adapterContractsSupplying(const ClassInfo* ci, const std::string& name) const;
    // The refusal of an adapter's member reached off the bare type or value, naming each contract supplying it and the
    // spelling that names one: a bound or a contract value for a method, `C::<X>.m(…)` for a member with no receiver.
    // `kind`: "method", "constructor" or "static function".
    std::string adapterScopeRefusal(const std::string& member, const std::string& owner,
                                    const std::vector<std::string>& contracts, const char* kind);
    // `C::<X>.m(…)` / `C::<X>::m(…)` — a member with no receiver named contract first (KR-370). True when `ma`'s receiver
    // names a contract; then `outType` is the implementer's table key and `outContract` the conformance's contract, or
    // empty when the call is refused (reported at `diagAt` when it is non-null).
    bool contractFirstHead(MemberAccessNode* ma, std::string& outType, std::string& outContract, ASTNode* diagAt);
    // The shared half: `t` the contract written, `idArgs` its arguments; `staticForm` for `C::<X>::f()`.
    bool contractFirstCore(const std::string& t, const SharedIdentifierList& idArgs, const std::string& method,
                           bool staticForm, std::string& outType, std::string& outContract, ASTNode* diagAt);
    // The receiver `ma` would have had written type first — the implementer — for the dot-on-type machinery.
    MemberAccessNode* contractFirstReceiver(MemberAccessNode* ma, const std::string& implType);
    // The expressions and statements the emitter makes, kept alive for the run: what it knows of a node is keyed by the
    // node's address, and the next node made takes a freed one's, and with it what was known of the other.
    std::vector<std::shared_ptr<ASTNode>> _synthNodes;
    template <class N, class... A> std::shared_ptr<N> synthNode(A&&... a)
    { auto n = std::make_shared<N>(std::forward<A>(a)...); _synthNodes.push_back(n); return n; }
    std::set<const void*> _adapterRefusedOnce;          // an adapter member already refused (a set adapter applies it per target)
    // The refusal of a bare call on a member two of a parameter's bounds declare (`T: A + B`, each with `code()`).
    std::string boundAmbiguity(const std::string& member, const std::string& param, const std::string& first,
                               const std::vector<std::string>& others, bool receiverless);
    // The ClassInfo a type argument's conformances hang on: its own, or a built-in's registry entry.
    ClassInfo* conformanceHolderOf(SharedIdentifier t);
    // Lay the members of `bounds` (as written, resolved under the active _typeSubst) over each bound argument.
    void overlayInstBounds(const std::vector<std::string>& params, const SharedBoundsList& bounds,
                           const std::vector<SharedIdentifier>& args);
    void overlayBound(ClassInfo* holder, const SharedIdentifier& bound);
    // An adapter method's registered member, found from its declaration node.
    MethodInfo* adapterMemberOf(ClassInfo& tci, ClassMethodDeclarationNode* md);
    std::string                        _thisType;                // C name `This` resolves to (the class being emitted, or the contract type inside its vtbl slot)
    bool                               _basesLinked = false;     // linkBases() has run, so an empty ClassInfo::baseName means "no base" rather than "not resolved yet"
    bool                               _inBaseInstall = false;   // emitting the RHS of `this.base = …`: the one place an `abstract` type's ctor may be CALLED
    // An install whose base constructor can fail, in a constructor that can. checkBaseInstall records, by the
    // install's call, what its `Err` path needs: the base's `Result` and error, this constructor's error, and the vtable
    // when that error is a handle the base's boxes into. emitAggregateFill lowers it.
    struct FallibleInstall { std::string resultC, baseErrC, errC, vtbl; };
    std::map<const ASTNode*, FallibleInstall> _fallibleInstalls;
    std::set<std::string>              _baseRefused;   // a class whose base was refused (KR-596, or unknown): its `override`s say no more
    // OBJECT-GRAPH THREADING. Non-empty while emitting the graph-carrying TWIN of a serde body
    // (`X__kama_serializeInto` / `X__kama_deserializeFrom`) — it holds the C name of that body's graph parameter,
    // which every nested serde call inside it appends as a trailing argument. Empty everywhere else, so an
    // ordinary by-value serialize is emitted exactly as before and pays nothing.
    //
    // ⚠️ It is a SEPARATE symbol rather than a widened `X__serialize` on purpose. The `Serializable` vtbl
    // slot is filled by CASTING `&X__serialize` to the slot's function-pointer type, so changing that
    // function's arity would compile silently and then read an argument nobody pushed. The 2-arg spelling
    // is the contract's, and it stays exactly that shape.
    std::string                        _serGraphArg;             // e.g. "g" inside `X__kama_serializeInto`
    std::string                        _deGraphArg;              // e.g. "g" inside `X__kama_deserializeFrom`
    // THE CALL GATE. The name of the enclosing graph copy's OWN serializer/deserializer parameter — the
    // table travels with that sink and with no other. A body that builds a fresh `Serializer` and hands it
    // to a delegate is writing a DIFFERENT document, so threading our object table into it would stamp our
    // ids onto someone else's stream; such a call routes to the delegate's plain body instead.
    std::string                        _serGraphSink;
    std::string                        _deGraphSink;

    // Virtual dispatch: per-root union of vtable slots, in introduction order.
    struct VSlot { std::string name; std::string owner; ClassMethodDeclarationNode* node; };
    std::map<std::string, std::vector<VSlot>> _rootVtables;   // root class name -> slots
    std::set<std::pair<std::string,std::string>> _overriddenSlots;  // (vtableRoot, slot) overridden somewhere -> keep dynamic

    // Contract conformances of a PRIMITIVE (`type adapter <int32> implements Hashable`). Kept OUT of
    // `_classes` (an entry there would make every "user type?" test treat the primitive as a struct).
    // Keyed by `primKey` — the KAMA type name (`int32`, `char`), NOT the cType: `cType` is not injective,
    // and `char` and `uint32` both emit `uint32_t`. The ClassInfo's `name` is still the C type, because it
    // is what `This` resolves to and how the `self` parameter is spelled; the key and the name differ, and
    // the two char/uint32 entries deliberately share a name while holding different method cNames.
    SandboxTable<std::string, ClassInfo>     _primConformances;
    // The ONE way in. Every read/write of `_primConformances` goes through these three, so the key's
    // identity lives in exactly one place.
    ClassInfo*       primConformance(const std::string& key)
                     { auto it = _primConformances.find(key); return it == _primConformances.end() ? nullptr : &it->second; }
    const ClassInfo* primConformance(const std::string& key) const
                     { auto it = _primConformances.find(key); return it == _primConformances.end() ? nullptr : &it->second; }
    ClassInfo&       primConformanceFor(const std::string& key) { return _primConformances[key]; }   // creates
    SandboxTable<std::string, InterfaceInfo> _interfaces;        // contract name -> info
    std::string _probeFnTemplate;       // the generic FUNCTION whose uninstantiated body is being probed, or ""
    std::string _collectingUnitPath;    // the unit whose declarations are being collected right now
    // The view type the CURRENT method body is allowed to mint (its C name), or empty. Set on entry to
    // every method body when the owner implements a `@viewable` contract declaring a member of that name
    // and the method returns a view — see emitMethodOrCtorBody and emitDotOnTypeCtorCall.
    std::string _mintGrant;
    std::function<std::string(const std::string&)> _moduleResolver;
    std::function<std::map<std::string, std::string>(const std::string&)> _importRoots;
    std::function<std::string(const std::string&)> _packageResolver;
    // `@nonExhaustive` enums (KR-176), by registry key (a generic one by its template's), to the package that declared
    // them: outside that package a `match` on one must carry `case _:`, because the package may add a case later.
    std::map<std::string, std::string> _nonExhaustiveEnums;
    // KR-459: every `@disjoint` enum, by its key (a generic one by its template's): building a variant of one checks its
    // `View` payloads pairwise when it runs, and a `match` hands each `View` payload its own part of the storage.
    std::set<std::string> _disjointEnums;
    // ...and where each said so, with the file's names in force there, for checkDisjointEnums
    std::map<std::string, std::pair<const ASTNode*, NsCtx>> _disjointEnumDecls;
    void checkDisjointEnums();   // `@disjoint` on an enum no case of which holds two `View`s claims nothing, refused
    bool isDisjointEnum(const std::string& cls) const;
    bool carriesMutView(const std::string& ct);   // a `View`, or an enum one of whose payloads carries one
    bool rejectClosedMatchOutside(const std::string& enumKey, ASTNode* at);
    std::function<std::string(const std::string&)> _locationResolver;
    std::map<std::string, std::string> _programLocations;   // diagFile() -> its package-relative spelling
    std::string programLocation();                           // the file a location in the program names
    std::string trapLoc(int line);                           // `"file", line` — the location a trap reports
    bool messageIsBuilt(const SharedExpression& m);         // a panic's/assert's message built for it, the runtime's to drop
    bool emitAssertStatement(InvocationNode* call, int depth);   // `assert(…);` builds its message only when it fails
    // What a failed `assert` of a test says of one side of its comparison (KR-747), and what reads that side again.
    struct AssertSide {
        enum Show { Nothing, Scalar, Char, Text, Formatted } show = Nothing;
        std::string      text;   // as it is written
        SharedExpression read;
        std::string      own;    // the local a fresh value was put in, if it was
    };
    struct AssertSides { BinaryExpressionNode* cmp = nullptr; AssertSide side[2]; };
    bool readAssertSides(const SharedExpression& cond, AssertSides& out);
    void showAssertSides(const AssertSides& sides);
    // `@trackCaller` (KR-179): the C names of every function and method that takes its caller's location as two
    // hidden trailing arguments, and whether the body being emitted is one — where `trapLoc` then answers
    // `kama_cf, kama_cl`, the location it was handed, so a trap or `panic` in it names the caller's line.
    std::set<std::string> _trackCallerCNames;
    // ...of them, the `extern fn`s: their C takes the two arguments whatever the build, so `release.locations: false`
    // hands them `""` and 0 where a kama body takes none (KR-548).
    std::set<std::string> _trackCallerForeign;
    bool _trackCallerBody = false;
    std::function<ModuleReach(const std::string&, const std::string&, const std::string&)> _moduleReach;   // (importer, imported, as spelled) -> §2c
    // (module, name) -> declared in a file this build did not load; and, asked for, which file and whether that file offers it
    std::function<bool(const std::string&, const std::string&, std::string* file, bool* offered)> _leftOutOfBuild;
    std::vector<std::pair<SharedIdentifier, std::string>> _bakedSizeNames;   // a name bakeConstSizes folded away, and its file
    std::function<std::string(const std::string&, const std::string&)> _gatedOutOfBuild;  // (module, name) -> its file's gate, or ""
    // Pre-scanned conformances: target `primKey` -> the contracts a `type adapter` block grants it.
    // Populated before the collection pass so a generic-type-arg bound check that fires during
    // collection (e.g. `Map<string, V>` needing `string: Hashable`) isn't a false negative — the methods
    // themselves are injected later in applyAdapter, which also validates completeness/coherence.
    std::map<std::string, std::set<std::string>> _intrinsicConformances;
    std::map<std::string, EnumInfo>      _enums;             // enum name -> info
    // Every enum's decl node, keyed by qualified name. Its remaining consumer is the LSP/query def-site
    // table (kama.query.cpp), which is the ONLY place either kind of enum gets a def-site: a tagged enum
    // is lowered to a variant ClassInfo and never reaches `_enums`, and the `_classes` loop skips variant
    // backings. (It also fed the lazy Model-C promotion, which is gone — an enum now declares its
    // conformance at its declaration and needs no rebuild.)
    std::map<std::string, EnumDeclarationNode*> _enumDeclNodes;
    std::set<std::string>                       _preludeEnums;   // enums declared in the prelude (one with members has a header-static vtbl/serde, no home module)
    SandboxTable<std::string, CollectionInfo> _collections;      // cName -> info
    std::vector<std::string>              _collectionOrder;  // registration order (inner-first; a
                                                             // collection's dtor calls its element's,
                                                             // so the element must emit first)

    // Generic functions (monomorphization). A generic template is registered by its
    // mangled cName; each reachable (template, concrete-type-args) pair is a synthetic
    // instantiation emitted as a `static` C function. Call-site inference runs once at
    // discovery and records the target per call node, so emission is a lookup, not re-inference.
    struct GenericInst { std::string templateKey; std::string mangledName; std::vector<SharedIdentifier> typeArgs; };
    std::map<std::string, FunctionDeclarationNode*> _generics;      // template cName -> node
    std::map<std::string, std::string> _genericDeclFile;            // template cName -> declaring file (diagFile)
    std::map<std::string, NsCtx>                    _genericCtx;    // template cName -> home namespace ctx
    SandboxTable<std::string, GenericInst>              _genericInsts;  // mangled name -> instantiation (dedup)
    // The type params of the template `checkTemplatesAsWritten` is currently probing. A generic
    // FUNCTION's params live nowhere else: `_genericTypeParams` holds generic classes'/enums' only, and
    // `_typeSubst` is deliberately empty during a probe (that is what keeps `T` symbolic). Without this
    // every probed `T` would reach `checkTypeResolves` as an unknown type. Read by `isTypeParamName`.
    std::set<std::string>                           _probeTypeParams;
    // The same params' declared contract bounds (`<T: Comparable<T>, C: Order<T>>` -> T:[Comparable], …),
    // resolved names, empty vector = unbounded. Only the CLASSIFIER reads it: a deferred call on a bare
    // `T` receiver means something different when `T` carries a bound (a future opaque parameter will
    // resolve it from the bound) than when it does not (the body is calling something `T` never promised,
    // and closing that needs a bound ADDED at the declaration — a source change, not a compiler one).
    std::map<std::string, std::vector<std::string>>  _probeParamBounds;
    bool                                            _probingTemplate = false;  // inside the probe walk
    long                                            _probeDeferred   = 0;      // the blind-spot tally
    long                                            _probeResolved   = 0;      // its denominator: sites fully checked
    bool                                            _probeReport     = false;  // `--probe-templates`

    // A diagnostic that fires because a type is UNKNOWN, not because something is concretely wrong.
    //
    // The four that exist ("method call on unresolved receiver", the turbofish and scope-qualified-call
    // rejections, and "cannot tell which `X` to construct") are all sound at an INSTANTIATION, where every
    // type is bound — and all four are unsound during a probe, where `T` is symbolic on purpose. Measured
    // before this existed: they rejected 81 of 640 corpus fixtures, every one of them valid generic code.
    //
    // So a probe DEFERS them, to the instantiation that will resolve the type and re-raise them properly,
    // and counts what it deferred. The tally is the point: it is precisely the half of an uninstantiated
    // body this pass cannot see, and reporting it is what keeps the pass from reading as "checked" when it
    // means "checked the concrete half" (`--probe-templates` prints it per template).
    //
    // Note what does NOT come through here: a receiver whose class IS resolved and lacks the method, an
    // `int32` initialized with a string, a call to a name that exists nowhere. Those are wrong at every
    // instantiation, so the probe reports them, which is the whole reason the pass exists.
    //
    // WHY THE TALLY IS BUCKETED. One number says how much the pass gave up on; it does not say who can
    // close it, and those are different projects. A receiver spelled `View<T>` waits on a compiler change
    // (bind the parameter to a synthetic type and the instance is ordinary); a receiver spelled `T` with
    // no bound waits on a SOURCE change in every generic that does it. Sizing the second from the first
    // is how the 5 %-reach estimate went wrong the last time — so the instrument reports the split.
    enum DeferKind {
        DK_RecvGeneric = 0,  // receiver's type is `Foo<T>` — a generic type mentioning a probed param
        DK_RecvBound,        // receiver's type IS a probed param, and that param declares a bound
        DK_RecvUnbound,      // receiver's type IS a probed param with NO bound  <- the source-migration cost
        DK_RecvUnknown,      // receiver's type node is unrecoverable (a collection element, an index)
        DK_ScopeQual,        // `Natural<T>::compare(…)` — qualifier names a generic instance that has none
        DK_DotCtor,          // `DynamicArray<T>.empty()` — no instance to construct until `T` is bound
        DK_OpaqueScalar,     // a derived member over a field of type `T` (fmt, serde, `==`, hash, order): judged per instance
        DK_ConstParam,       // `return N;` — a `comptime` param read while unbound; both probe halves bind one (KR-137)
        DK_Count
    };
    static const char* deferKindName(int k);
    // Mint one opaque type per type parameter of `templateKey` and bind it into `_typeSubst`, so a probe
    // walk resolves `T` instead of stepping around it. Returns the synthetic names, index-parallel to
    // `typeParams` — empty for a const param, which stands for a VALUE and has no type to synthesize.
    // Two passes internally: every parameter is registered bare before any bound is projected, because a
    // bound may name a sibling parameter (`<T, C: Order<T>>`) and `Order<T>` cannot mangle until `T` is
    // a type. A generic function's opaques are its own (`__opq_<template>_<param>`); a generic type's are its
    // canonical signature's (`__opq_s<id>_<position>`, with `_opaqueShareKey` set), shared by every template that
    // has that signature, and their display name is rebound for each template walked (KR-451).
    std::vector<std::string> buildOpaqueParams(const std::string& templateKey,
                                               SharedStringList typeParams,
                                               SharedBoundsList typeBounds,
                                               SharedIdentifierList constTypes);
    // Everything a probe registers is an artifact of a body that was never instantiated, and must not
    // outlive the walk: `analyze()` builds the query index AFTER the probe, so a `View___opq_f_T` left in
    // `_classes` becomes a type the LSP offers. Begin opens a window on every table registration writes; End takes
    // out what each was given in it (SandboxTable). Erasing from a `std::map` keeps references to the surviving
    // elements valid, which is what lets resolved `ClassInfo::base` pointers stay good across the cleanup. They nest.
    void probeSandboxBegin();
    void probeSandboxEnd();
    std::vector<std::pair<size_t, size_t>> _sandboxOrders;   // per open window: how long the two registration logs were
    // opaque class name -> the parameter's SOURCE name (`__opq_..._T` -> `T`). A user must never read
    // `__opq` in a diagnostic: the mistake is in their generic, and the type they wrote there is `T`.
    // Consulted by `demangleForDisplay`, which is the one place every message passes through.
    std::map<std::string, std::string> _opaqueDisplay;
    long _probeDeferBy[DK_Count] = {0};
    // Counted only at a BODY site, the column's meaning: a decision made while registering an instance (a derive over an
    // opaque field) is a fact about the instance, made once per registration, so counted it measured the probe's
    // registration volume rather than its reach (KR-451, where sharing opaques changed one and not the other).
    bool deferUnknownWhileProbing(DeferKind k)
    {
        if (!_probingTemplate) return false;
        if (_registeringInst.empty()) { ++_probeDeferred; ++_probeDeferBy[k]; }
        return true;
    }
    // Which bucket a deferred call on `recv` belongs to — the DK_Recv* split above. Reads the receiver's
    // declared kama type NODE (`receiverTypeNode`), never its C type: `Foo<T>` and `T` lower to nothing
    // distinguishable once the parameter is unbound, and the distinction is the whole measurement.
    DeferKind classifyDeferredReceiver(SharedExpression recv);
    bool typeMentionsProbedParam(const SharedIdentifier& t) const;
    bool typeMentionsBoundParam(const SharedIdentifier& t) const;   // ...a parameter of the instantiation being emitted
    // A member missing from an OPAQUE PARAMETER is a different claim from a member missing from a real
    // type, and it deserves a different message. "`DynamicArray<T>` has no `get`" names a type that does
    // not have a method. "`T` has no bound providing `parse`" names a PROMISE that was never made — the
    // fix is a bound, not a method — so this says so, and lists the bounds `T` does carry. Reports and
    // returns true when it applies; false leaves the caller's own diagnostic to fire.
    bool rejectUnprovenBound(const std::string& cls, const std::string& member, int line);
    // True when `cls` is an opaque parameter, so a rule that needs to know whether it is a SCALAR cannot
    // decide: a derived member writing a field of type `T` (`Formattable`, serde, `==`, hash, order) is lowered
    // per instance, where `T` is known. Deferred and counted, not waved through. A cast through `T` is not one
    // of these since KR-504: it is judged against `Castable<T>` where it is written (judgeBoundConversion).
    bool opaqueScalarUnknown(const std::string& cls)
    {
        if (!_probingTemplate) return false;
        auto it = _classes.find(cls);
        if (it == _classes.end() || !it->second.isOpaqueParam) return false;
        return deferUnknownWhileProbing(DK_OpaqueScalar);
    }
    // generic call site -> (enclosing type-substitution signature -> instantiation mangled name). A call
    // inside a generic TYPE's member is ONE AST node serving every instantiation of that type, so the node
    // alone cannot identify the callee: `Pair<int32>.first()` and `Pair<int64>.first()` route to different
    // specializations of the same generic function. The signature is empty everywhere else.
    SandboxTable<const InvocationNode*, std::map<std::string, std::string>> _callInst;
    // Call sites discovery LOOKED AT and could not resolve — it diagnosed them itself (inferGenericInst /
    // explicitGenericInst report before returning false). The emit-side fail-closed rule below reads this
    // to tell "discovery said no" from "discovery never came here", and stays silent about the first, so
    // one mistake keeps producing one diagnostic.
    std::set<const InvocationNode*>                 _genericInferFailed;
    std::set<const ASTNode*>                        _untypedByInference;   // see noteUntypedByInference
    // What registerInstGenerics has walked, kept across calls: the instances a late pass mints are walked once more, alone.
    std::set<std::string> _instGenericsWalked, _instGenericFnsWalked;
    std::string substSig();      // the active _typeSubst as a stable key ("" outside a generic instance)
    std::string callInstOf(const InvocationNode* call);   // the instantiation for `call` here, or ""
    std::map<std::string, SharedIdentifier>         _typeSubst;     // type-param name -> concrete (only while emitting an instantiation)
    // A bound comptime param: its folded value AND the integral type it was DECLARED with. The two
    // travel together in one map on purpose — the value alone was enough while a const param could only
    // be a size, but reading it as a value needs the width, and a second parallel map would be one
    // missed `clear()` away from a stale binding silently retyping an unrelated name.
    // kind = the declared type's builtInVal. `probe`: a placeholder the as-written walk binds so a size folds and a type
    // resolves; its VALUE is nobody's, so nothing may judge by it (a `comptime assert`, a constant index's bounds).
    struct ConstBinding { int64_t value = 0; int kind = 0; bool probe = false; };
    std::map<std::string, ConstBinding>             _comptimeSubst;    // const-param name (`const N: int`) -> binding (parallel to _typeSubst)
    std::map<int, SharedIdentifier>                 _primTypeCache; // synthesized primitive type nodes (for inference)
    std::shared_ptr<CodeGenContext>                 _synthCtx;      // context for synthesizing those nodes
    // Build a type node the PARSER never saw (`Chars`, `Split`, a fallible ctor's `Optional<T>`), tagged
    // `synthesized` so the reference index skips it — see ASTNode::synthesized for why that matters.
    // Every emitter-built IdentifierNode should come from here; a hand-made clone sets the flag itself.
    SharedIdentifier synthId(const std::string& name, int builtInVal = 0 /* IDENTIFIER_NONE_VAL */);
    SharedIdentifier constRawPtrTo(SharedIdentifier elem);   // `UnsafePtr<const elem>` (KR-532)
    SharedIdentifier synthClone(const IdentifierNode& src);   // a copy of a real node is still not source text

    // Generic TYPES (`type value Box<T>`). The TEMPLATE is kept OUT of _classes (so the normal
    // class loops never see it); each reachable `Box<Arg>` becomes a synthetic specialized ClassInfo
    // (`Box<int32>`, isGenericInst=true) registered in _classes and emitted under _typeSubst.
    struct GenericTypeInst { std::string templateKey; std::string mangledName; std::vector<SharedIdentifier> typeArgs; };
    // A generic type instance's overlay: its type's bounds and each member's `when` bounds, over its arguments (KR-370).
    // Emission lays it for the instance's bodies, and the interpreter for a member it runs (CtOwnerScope).
    void overlayTypeInst(const GenericTypeInst& gi, const ClassInfo& ci);
    SandboxTable<std::string, ClassInfo>          _genericTypes;        // template name -> ClassInfo shape (NOT in _classes); no walk adds one, and a loop over both takes one type
    std::map<std::string, std::vector<std::string>> _genericTypeParams;  // template name -> type-param names [A, B]
    std::map<std::string, SharedBoundsList>   _genericTypeBounds;   // template name -> per-param contract bounds
    std::map<std::string, std::vector<SharedIdentifier>> _genericTypeDefaults; // template name -> per-param default type (null entry = required, no default)
    // template name -> per-param DECLARED integral type for a `const N: int32` param (null entry = a
    // type param). The first reader of ClassDeclarationNode/EnumDeclarationNode::comptimeParams' data:
    // both nodes carried const-param info that nothing consumed, which is why a const param on a TYPE
    // was parse-only plumbing while the same spelling on a function worked.
    std::map<std::string, std::vector<SharedIdentifier>> _genericTypeConstTypes;
    std::map<std::string, NsCtx>              _genericTypeCtx;      // template name -> home namespace ctx
    SandboxTable<std::string, NsCtx>              _genericTypeInstCtx;  // instance -> registration (use-site) ctx, so a
                                                                    // prelude template's user-type args resolve at emit time
    SandboxTable<std::string, GenericTypeInst>    _genericTypeInsts;    // mangled name -> instantiation (dedup)
    std::map<std::string, std::vector<std::string>> _enumsHolding;  // an enum -> the instances with it for a payload, not yet views
    SandboxTable<std::string, std::string>        _genericTypeInstOf;   // mangled name -> template name (construction)
    std::vector<std::string>                  _genericTypeInstOrder;// registration order (inner-first; struct-typedef emit)
    // Instances (a generic type's, or a generic function's) whose type argument was REFUSED by a bound.
    // Their shape still registers — an unregistered instance turns one rejection into a second, unrelated
    // "unknown type" cascade — but their member BODIES are never emitted, so a template cannot go on to
    // report the consequences of an argument it already refused. Rust's `ty::Error` poisoning, and what
    // C++20 concepts do; walking the body anyway is the pre-concepts C++ template-error vomit.
    std::set<std::string>                     _boundFailedInsts;
    bool                                      _emitStaticClass = false;  // prefix `static` on specialized class fns (header ODR)
    // Inside emitHeaderContent: the text being written belongs to no module, so `#line` reads only
    // `_emitDeclFile` (a generic instance's template) and stays silent for everything else. See line().
    bool                                      _inHeaderPass = false;
    bool                                      _emitStaticInlineFn = false;// prefix `static inline` on a free fn (prelude helper body emitted in the header)
    // One address for a function the shared header would give every unit its own copy of (KR-420 decision 2). A
    // function named as a VALUE anywhere (discovery's over-approximation: a wrongly marked one only loses inlining) is,
    // in a build of several C units, prototyped with external linkage in the header and defined once, in the home
    // unit. A release build is one unit already, and a one-unit build too, so neither changes.
    std::set<const FunctionDeclarationNode*>  _addrTakenFns;
    bool                                      _homeUnits = false;           // several C units: emitProgram, not one TU
    const CompilationUnit*                    _homeUnit = nullptr;          // the unit that defines what is homed
    bool                                      _emitHomed = false;           // external linkage for this prototype/body
    bool isHomed(const FunctionDeclarationNode* fn) const { return _homeUnits && _addrTakenFns.count(fn); }
    void emitHomedBodies();
    // KR-420: a generic function's INSTANCE named as a value (`twice::<int32>`, `idN#(3)`), recorded by discovery per
    // enclosing substitution as a call's is (`_callInst`); "" when discovery refused it and said why.
    std::map<const IdentifierNode*, std::map<std::string, std::string>> _valueInst;
    std::set<std::string>                     _addrTakenInsts;              // instances some value names: one home
    bool isHomedInst(const std::string& mangled) const { return _homeUnits && _addrTakenInsts.count(mangled); }
    // ...and a class the header copies into every unit (a generic type's instance, a prelude type) whose member some
    // value names (`Through::<int32>::twice`): homed WHOLE, so every prototype and vtable agrees with its one body.
    std::set<std::string>                     _addrTakenClasses;
    bool isHomedClass(const std::string& c) const { return _homeUnits && _addrTakenClasses.count(c); }
    bool                                      _emittingHome = false;        // emitHomedBodies is writing a homed class
    void noteMemberValue(IdentifierNode* id);
    void noteInstanceValue(IdentifierNode* id, std::map<std::string, SharedIdentifier>& localTys);
    bool resolveInstanceFn(IdentifierNode* id, FnPtrTarget& out);
    const FuncSig& instanceFuncSig(const GenericInst& gi);
    bool                                      _strictNumericScan = false;  // `--strict-numeric`: TALLY numeric hand-offs, reject nothing
    std::set<std::string>                     _strictNumericSeen;          // dedupe: a template body is emitted once per instantiation
    bool                                      _noHeapProgram = false;    // `--no-heap`: reject every heap allocation program-wide
    std::vector<std::string>                  _runtimeHeaders;           // the shipped `include/*.h`, read by the no-heap call graph (KR-74)
    bool                                      _release = false;          // `--release`: strip `debugAssert`
    bool                                      _locations = true;         // traps name their `file:line` (KR-548)
    bool                                      _noHeapActive  = false;    // inside a `@noheap` fn: reject heap allocation in this body

    // --- `@noheap` transitivity -------------------------------------------------------------------
    // `@noheap` used to gate ONE body and stop, so an `@noheap` fn calling an un-annotated kama helper
    // that did `new` compiled clean and SPEC's "a real-time audio callback allocates nothing" was false
    // after one level of indirection. The proof is now transitive, and these three maps are how.
    //
    // They are filled DURING emission, on purpose. The detector is `rejectIfNoHeap` itself — the same
    // gate that rejects a direct allocation also records one — so detection can never drift from the
    // gate, because it IS the gate. A separate AST walker was the obvious alternative and is the wrong
    // shape twice over: two of the seven allocation sites (boxing a primitive / an error into an owning
    // contract handle) are TYPE-directed, not syntactic, so no walker over the source can see them; and
    // a second walker obliged to know every allocating node kind is exactly how `scanExprForGenerics`
    // drifted by three node kinds and started failing open.
    //
    // Everything is keyed by the mangled C name, which is what makes the analysis precise for free:
    // a generic instance is its own node, so `DynamicArray<int32, BumpAllocator>.add` and the
    // `GlobalAllocator` one are different functions, and an arena-backed container stays legal inside a
    // `@noheap` region while a heap-backed one does not. Monomorphization is doing the work a
    // whole-program analysis would otherwise have to approximate.
    // `reported`: the gate already refused this site where it was written (only a `@noheap` body does), so the
    // walk must not say it again. Every other fact is the walk's to report — if a root reaches it.
    struct AllocSite { std::string what; int line = 0; std::string file; bool indirect = false; bool reported = false; };
    // `via`: the slot a dispatched hop went through (KR-39); `named`: the body names the function too.
    struct CallEdge  { int line = 0; std::string via; bool named = false; };
    // KR-39: every vtable instance the emitted C defines, read back — V -> slot -> the functions installed there.
    struct SlotTarget { std::string fn; std::string via; };   // `via` renders the hop: `Shape.area [Sq]`
    std::map<std::string, std::map<std::string, std::vector<SlotTarget>>> _vtblSlots;
    std::map<std::string, std::vector<SlotTarget>> _slotsByField;   // a slot's targets across EVERY vtable type
    void readVtableInstances(const std::string& text);
    // `fromFlag` distinguishes a body the AUTHOR annotated from one `--no-heap` seeded. Both are roots of
    // the same walk, but they are two different claims and must not borrow each other's sentence: telling
    // an author their function "is `@noheap`" when they wrote no attribute names a cause that is not there.
    struct NoHeapFn  { std::string display; int line = 0; std::string file; bool fromFlag = false; };
    std::map<std::string, AllocSite> _allocSites;   // C name -> why it allocates DIRECTLY
    // `@globalAllocator` (SPEC *Global allocator*): the one declared pool's class, "" when the program declares none.
    // With one, the funnel is no longer the system heap, so every fact that says "draws from the funnel" becomes an
    // EDGE to the pool's entry (`kama__global_allocate`) instead of an allocation, and the pool's body decides.
    // `_funnelCallers` holds those edges for the sites whose C does not spell `kama_alloc` itself (a string concat
    // calls a runtime helper that does): C name -> the first site's line.
    std::string                _globalAllocator;
    // A bare-metal board's hooks (KR-341 R2, KR-373): the classes declared `@monotonicClock`, `@wallClock` and
    // `@bootClock` (one class may be several), and the C name of the function declared `@panicHandler` (with its line),
    // "" for each the program declares none of.
    std::string                _monotonicClock, _wallClock, _bootClock, _panicHandler;
    int                        _panicHandlerLine = 0;
    std::map<std::string, int> _funnelCallers;
    bool unitsDeclareGlobalAllocator(const std::vector<SharedCompilationUnit>& units);
    void checkGlobalAllocator();   // the declaration's rules, and a pool that reaches the funnel, after emission
    // caller -> callee -> the FIRST call site. A map rather than a list so a body that calls the same
    // helper fifty times contributes one edge, and so iteration order is the callee name — the walk below
    // reports a chain, and a chain that changed between builds would be a diagnostic nobody could pin.
    std::map<std::string, std::map<std::string, CallEdge>> _callEdges;
    // Every byte of C this build keeps (see EmitCapture), and the call graph read out of it once emission is
    // done. The graph is NOT recorded where calls are emitted: it was, and 1,354 edges that changed a verdict
    // were missing across the corpus (synthesized destructors, serde and graph helpers, bound fn pointers),
    // because a call the emitter spells by hand records nothing. Reading the C the build actually produced
    // makes an edge exist exactly when a call does.
    std::string _emittedC;
    void buildCallGraph();
    // One C-body parser, used twice: by `buildCallGraph` over the whole emitted program, and by
    // `resolvePendingFacts` over a single module buffer before it is flushed. `entryBodies` is filled only
    // for the whole-program call (a buffer is a fragment, and `main` is found once).
    // `start`: where the definition's text begins (just past the `;`/`}` before it). `entry`: its header says the
    // host reaches it by symbol or the toolchain does (`KAMA_EXPORT`, `__attribute__`) — a root no call shows.
    struct CBody { std::string name; size_t open = 0, close = 0, start = 0; std::string params; bool entry = false; int line = 0; };   // `line`: a header's, of `open`
    std::vector<CBody> parseCBodies(const std::string& s, bool entryBodies);
    const std::vector<CBody>& emittedBodies();     // `_emittedC`'s, parsed once for the walks that share the finished text
    std::vector<CBody> _emittedBodies;
    size_t             _emittedBodiesOf = (size_t)-1;   // the length of the text they were read from
    // KR-74: one runtime header, ready to scan — its text, and the name a body in it is attributed to.
    // One shipped header as the scans read it. `raw` is the file, `text` the same with the funnel blanked (ensureRuntimeHeaders).
    struct CHeader { std::string file, raw, text; std::vector<CBody> bodies; std::vector<std::string> defines; };
    // Read and parse `_runtimeHeaders` ONCE per emitter, with the ALLOCATION FUNNEL's own block blanked out of
    // `kama_runtime.h`. See the .cpp for why blanking beats skipping (line numbers survive) and why the block
    // must go at all (both arms of its `#if` are read, so `kama__impl_alloc` appears to call the pool AND
    // `malloc`). Two callers want this and at different times — `collectSignatures`, to refuse a `@heap` mark
    // on a symbol the headers define, and `buildCallGraph`, to scan them — so it is cached rather than done
    // twice. The cost is paid only when one of them asks.
    void ensureRuntimeHeaders();
    CHeader readHeader(const std::string& path, std::string raw);
    bool                              _headersLoaded = false;
    std::vector<std::shared_ptr<const CHeader>> _headerTexts;
    // The per-body scan: edges into `_callEdges`, allocation facts into `_allocSites`. Run once per segment —
    // the emitted C, then each header. `fixedFile` empty means the emitted C's line policy (`#line`
    // directives); otherwise it names the header and lines are COUNTED, since a header carries no directives.
    void scanCBodies(const std::string& s, const std::vector<CBody>& bodies,
                     const std::unordered_set<std::string>& defined, const std::string& fixedFile);
    // Bodies read out of a shipped header. They have no kama name: the C name IS the name, so a chain must
    // render them verbatim — `demangleForDisplay` would strip `kama__utf8` to `utf8` (presenting an OS-seam
    // helper as a prelude symbol) and rewrite `kama_string__concat` into a `::` path nobody can spell.
    std::set<std::string> _headerBodies;
    std::string displayBody(const std::string& cName) const;
    // A fact recorded WHILE a body is being emitted belongs to THAT body, and `_currentFunc` is not a
    // reliable name for it: the ~30 SYNTHESIZED body emitters (`__serialize`, `__deserialize`, `__format`,
    // `__hash`, `__equals`, the graph trio, the bag ctors) never set it, so their facts landed on whichever
    // body happened to be emitted last (KR-75: a pool declared above a `@generate` type was refused as
    // reaching itself, and the same program built when it was moved below). The owner is DERIVED instead —
    // the position is recorded, and the body containing it says who wrote it — so a new emitter needs no
    // discipline to be counted right.
    //
    // `sink` is the stream the position belongs to: `emitModuleContent` buffers every body into an
    // `ostringstream` and flushes it at the end, so a position is meaningful only against its own buffer.
    // A fact recorded straight onto the captured stream (the header pass) carries `sink == nullptr` and an
    // absolute position into `_emittedC`.
    // `owner` is the name emission believed it was in (`_currentFunc`) — the FALLBACK, not the answer. Some
    // statements are built as strings and written later (`_hoisted`, the foreach protocol), so their recorded
    // position lands in no body at all; there the old name is still the best thing known, and dropping the fact
    // instead would lose a rejection the corpus pins (`xfail/noheap_foreach_copy`). The position wins wherever
    // it resolves, which is what fixes the synthesized bodies.
    //
    // A buffer is named by a SERIAL, never by its address. The buffers are locals, and every module's (and the
    // emitter's scratch buffers, such as a header instance's) land at the same stack addresses, so a fact recorded
    // against a scratch buffer that is never resolved was matched by a later module's buffer at the same address,
    // and its position read against that text: `Optional<string>`'s destructor was filed under whatever user body
    // spanned the offset, a false `@noheap` refusal under one spelling of the manifest's path and a misfiled fact
    // under every other, since `#line` carries the path and shifts every offset. `FactSink` registers a buffer that
    // is resolved; a fact recorded against any other stream is filed under its recorded owner on the last pass.
    static constexpr uint64_t kEmittedCSink = 1;   // the captured stream, resolved against `_emittedC`
    struct PendingFact { uint64_t sink = 0; size_t at = 0; int line = 0; bool funnel = false;
                         std::string owner; AllocSite site; };
    std::vector<PendingFact> _pendingFacts;
    std::map<const void*, uint64_t> _factSinks;    // the live buffers a fact is resolved against, by serial
    uint64_t _factSinkSerial = kEmittedCSink;
    struct FactSink {
        CEmitter& e; const void* key;
        FactSink(CEmitter& em, const void* k) : e(em), key(k) { e._factSinks[k] = ++e._factSinkSerial; }
        ~FactSink() { e._factSinks.erase(key); }
    };
    void recordAllocFact(bool funnel, int line, const AllocSite& site);
    void resolvePendingFacts(const void* sink, const std::string& text, bool last);
    // C symbols of every `@heap extern fn` (see collectSignatures) — USER externs only, into C the compiler
    // cannot read. It is no longer seeded: the runtime's own symbols were 55 hand-placed marks, and they are
    // now DERIVED by reading the shipped headers (KR-74), which is why `@heap` on a symbol those headers
    // define is refused outright rather than merged — a mark wins over a derived fact, so a stale one would
    // silently reinstate exactly the wrong verdict this row removed.
    std::set<std::string> _heapSymbols;
    // THE FUNNEL. The two ways a kama program's C obtains and releases heap memory, plus the zeroing helper.
    // Never an EDGE into its own body — the walk must stop here, not descend into `malloc` — so these names
    // are removed from the `defined` set. With a declared `@globalAllocator` a use is an edge into the pool
    // instead; without one it is a fact.
    static bool isFunnelName(const std::string& id)
    { return id == "kama_alloc" || id == "kama_alloc_zeroed" || id == "kama_realloc" || id == "kama_free"; }
    // A FOREIGN allocator: memory kama's funnel did not hand out and a declared pool therefore cannot serve,
    // so reaching one is a fact ALWAYS, pool or not. Outside the funnel's own block, kama's headers reach one
    // through exactly these names (measured over `include/` 2026-09-17, re-measured 2026-09-18). This list is
    // the one piece of residual judgement left in the analysis, which is why it is in ONE place and why
    // `tools/check-alloc-funnel.sh` fails when a header names a foreign allocator missing from it.
    static const std::set<std::string>& foreignAllocators();
    std::set<std::string> _entryBodies;   // `main` and every `KAMA_EXPORT` body, read off the C — `--no-heap`'s roots
    // C name -> every root of the transitive walk: every `@noheap` body, and under `--no-heap` every USER body
    // as a CANDIDATE, judged only if an entry point reaches it (`isUserBody` — the prelude and the stdlib are
    // never candidates, or the flag would report a defect against code the author cannot change).
    std::map<std::string, NoHeapFn>  _noHeapFns;
    // `@parks` bodies by C name (KR-226): the waits a lock window may not reach, read off the emitted call graph as
    // `_noHeapFns` is — keyed by C name, so each generic instance is its own.
    std::map<std::string, NoHeapFn>  _parksFns;
    // The lock-window walk (KR-226). A `borrow` that makes a closing view marks its body in the C (`openLockRegion`);
    // `scanCBodies` reads what the marked text calls into `_lockRegionEdges`, and `checkLockWindows` judges each region
    // whose mint reaches the runtime's acquire: it may reach no `@parks` body, no other lock, and no call whose target
    // the compiler cannot see. Read off the same graph `--no-heap` reads, so a contract call reaches every implementer.
    // One region per scope carries both facts: the closing mints of a `borrow` (a lock window when one reaches the
    // acquire) and the lasting accesses to `Shared` storage opened in it (the park rule, KR-3 step 4). A call that
    // holds an access is a region of its own, around the call alone.
    struct RegionAccess { std::string shown; std::string callee; int line = 0; std::string file; bool held = false;   // callee: a call's
                          bool split = false;   // what a `parallel_…` splits, which its own close joins
                          std::string lend;     // the `spawn` that lends it, as the sentence names it (KR-753)
                          std::string derive, fix;   // what wrote it, when no author did, and what to do instead (KR-773)
                          int hand = 0; };      // what a call handed back: no access at all when it hands nothing (resolveHands)
    // `lock` and `other`, as written (KR-569): the first window of its `borrow` that holds a lock, and the first that does
    // not — a plain view, a place, a view that closes its window but holds no lock (a transaction).
    struct LockRegion { int line = 0; std::string file; std::vector<std::string> mints; std::string lock, other;
                        std::vector<RegionAccess> accesses; };
    std::map<int, LockRegion> _lockRegions;
    int _lockRegionCounter = 0;
    int scopeRegion(int line, int depth);                                // the innermost scope's region, made on first use
    std::map<int, std::map<std::string, CallEdge>> _lockRegionEdges;     // region -> what its text calls
    std::map<int, int> _lockRegionBlind;                                 // region -> a blind call's line
    std::map<int, std::string> _lockRegionBody;                          // region -> the C body its text is in
    std::set<int> _lockRefused;                                          // regions `checkLockWindows` already refused
    int _blindCallee = 0;   // the line of a call through a `fnptr` local or static: its call region is blind
    std::string _windowShown;   // the host a window names as written (`this.xs`), for the park rule's sentence
    std::map<std::string, int> _parksBlind;                              // body -> a call with no seen target
    std::map<std::string, std::map<std::string, CallEdge>> _parksSlotEdges;   // proven `@noheap` slots, which park
    void openLockRegion(const std::string& mintC, int line, int depth);
    // Several closing mints in one `borrow` (C8): the receivers are evaluated first, the mints run between group
    // markers, and only then are the places computed. When every mint locks, the markers become a lock GROUP
    // (`kama_lockgroup_begin/end`): the mints only record their cells, and the group's end takes them in address order
    // — deadlock-free whatever order two `borrow`s name them in. `_lockGroups` is decided after the graph is read.
    std::set<int> _lockGroups;
    std::set<std::string> _preMintedAliases;   // a mint-path alias the group pass already declared
    bool _lockGroupPending = false;            // the region's begin marker waits for the group's end
    void noteParksBlind(int line, bool noParks);
    void checkLockWindows();
    // KR-564: a module `static` a `scope` child is lent stays the child's until the scope joins it, and the body rule
    // (emitScope's `childBorrows` loop, rejectFrozenPlaces' `fromChild`) sees only what the body itself writes. So each lend
    // is a window of the C, `/*kama:sl+N*/` once the `spawn`'s C is written to `/*kama:sl-N*/` just before the scope's isolate
    // joins (its fibers' wait and its jobs' joins run while the child does), paused around a jump's cleanups past the join.
    // `scanCBodies` reads what its text calls, and `checkStaticLends` walks that over the graph, beside every fiber that may
    // be live on the lending isolate: a fiber runs while the child holds the static, at the scope's join at the latest.
    // A `scope`'s fibers are live within its span (`/*kama:fs±N*/`) and in what is called from inside it; a held `Fiber`
    // may be moved anywhere, so it is live wherever its isolate's code reaches.
    struct StaticLend { std::vector<std::string> place; std::string shown, who, file; bool reads = false; int line = 0;
                        bool loop = false; };                 // the chunks of a `parallel_for`, done where the loop ends
    std::vector<StaticLend> _staticLends;                         // window N is _staticLends[N - 1]
    std::vector<int> _pendingLends;                               // lent by the `spawn` being written, opened after it
    std::vector<int> _lendOpen;                                   // the windows open where the emitter is writing
    std::map<int, std::map<std::string, CallEdge>> _lendEdges;    // window -> what its text calls
    std::map<int, std::map<std::string, int>> _lendSigs;          // window -> the `fnptr` signatures it calls through
    std::map<int, std::string> _lendBody;                         // window -> the C body its text is in
    std::map<int, std::vector<int>> _lendSpans;                   // window -> the fiber spans open around it
    int _fiberSpanCount = 0;
    std::vector<int> _fiberSpanOpen;                              // the fiber spans open where the emitter is writing
    std::map<int, std::set<std::string>> _fiberSpanEntries;       // span -> the entries of the fibers its scope starts
    std::map<int, std::set<std::string>> _fiberSpanMulti;         // ...of which it may run two at once (two spawns, a loop)
    std::map<int, std::string> _fiberSpanOwner;                   // span -> the body whose text it is
    // A span's text runs beside its fibers, so what the text reads and writes directly is kept as a body's facts are.
    static std::string spanFacts(int k) { return "\x01" + std::to_string(k); }
    std::map<std::string, std::map<std::string, std::set<int>>> _spanEdges;   // body -> callee -> the spans open at a call
    std::map<std::string, std::map<std::string, std::set<int>>> _spanSigs;    // body -> `fnptr` signature -> the same
    void noteStaticLend(const std::vector<std::string>& place, bool reads, int line, const std::string& who,
                        const std::set<std::string>* captured = nullptr);   // a `parallel_for`'s lend: what its body captures
    struct Scope;
    void openPendingLends(int depth, Scope& until);   // closed where `until` ends
    int openFiberSpan(int depth);   // a new span, open from here: its id
    // A span of the C a graph check reads (`/*kama:<tag>±N*/`): closed where its scope's text ends it, and opened again
    // after a jump's cleanups, which more of the span's text follows.
    void closeSpans(std::vector<int>& open, const char* tag, const std::vector<int>& ids, int depth);
    void reopenSpans(std::vector<int>& open, const char* tag, const std::vector<int>& ids, int depth);
    void checkStaticLends();
    std::vector<std::string> programRoots() const;
    std::vector<std::string> isolateRoots() const;   // ...and the thread entries
    bool isolateEntry(const std::string& body) const;
    std::set<std::string> fiberedCode();
    // KR-3 decisions 5 and 7, the job walk: a `parallel_for` chunk, a `spawn job`'s entry, and every function bound to a
    // `@noparks` signature, may wait on no other task, call through no `fnptr` that is not `@noparks`, and read or write no module `static`.
    // KR-3 decision 4: the job pool starts before `main` when the program's `@noheap` code reaches a hand-out
    // (notePoolBeforeMain), in the call `main` makes (`_entryPending` until the entry unit's stream is known, `_entryOut`).
    bool _poolBeforeMain = false;
    bool _entryPending = false;
    std::ostream* _entryOut = nullptr;
    void notePoolBeforeMain(const std::map<std::string, std::vector<std::string>>& callers);
    void emitPoolBeforeMain();
    struct JobRoot { std::string subject; int line = 0; std::string file; };   // `subject` opens the sentence
    std::map<std::string, JobRoot> _jobRoots;                                  // C entry -> what it is
    std::map<std::string, int> _jobBlind;                                      // body -> a call through an unmarked `fnptr`
    std::string _chunkBody;   // the chunk body being synthesized, which owns its facts (`_currentFunc` is its spawner)
    std::string _factBody;    // a constructor building in place: its `__into` body owns its facts (`_currentFunc` is its name)
    // By the name its C has: a read-only form's member is its plain instance's function (KR-532).
    std::string factOwner() const { return eraseConstMark(!_chunkBody.empty() ? _chunkBody : !_factBody.empty() ? _factBody : _currentFunc); }
    void noteNoParksBind(const std::string& sigCName, const std::string& cName, const std::string& shown, int line);
    void checkJobChunks();
    // KR-3 step 4: on an isolate that runs fibers, a lasting access to `Shared` storage may reach no fiber switch.
    void checkParkWindows();
    bool _spawnsThreads = false;
    void noteThreadSpawn();
    // The ONE spelling of a deep copy (`copyFn(T)(&(x))`), so the intrinsic copy's fact is recorded in one place.
    std::string copyCall(const std::string& cls, const std::string& lvalue);
    std::string copyFn(const std::string& cls);   // a resource's `ctor copy`, else kama's `T__kama_copy`
    std::string copiedThrough(const std::string& ty, SharedExpression v, int handoff);
    bool handoffCopies(SharedExpression v, int handoff);   // it duplicates `v`, by its marker or its type's bare default
    bool isVariantCtorExpr(ASTNode* e);
    bool declaredCopyable(const SharedIdentifier& ty);
    // Is this type a VALUE — owns nothing, copied as its bytes? The one answer for the `value` bound (`when [T: value]`,
    // `<T: value>`), a kind clause (KR-191) and the kind an `InlineArray`/`InlineStorage` takes from its element.
    // From declared facts only: a type node not registered yet is judged by its template.
    bool isPlainType(const SharedIdentifier& ty);
    bool isPlainCType(const std::string& ct);          // …a registered C type
    std::set<std::string> _plainVisiting;              // enums being judged (coinductive: a mention mid-answer holds)
    void noteUntypedByInference(ASTNode* e);
    bool reportUntypedVariant(ASTNode* at, const std::string& tmpl, const std::string& shown,
                              const std::string& variant, int line);
    // The fixpoint + the report. Runs after ALL emission on both entry points — see the .cpp.
    void checkNoHeapTransitive();
    // Is this body one the AUTHOR wrote, as opposed to the prelude or the stdlib? Asked only by
    // `--no-heap`, which seeds the transitive walk with every user body — see the block comment on the
    // definition for why neither half of the test is sufficient alone.
    bool isUserBody(const std::string& declFile, const std::string& display) const;
    // ROADMAP row 1 — the check `@foreignEntry` exists for. A body that may run on a thread kama did not
    // create sees FRESH module statics (`KAMA_ISOLATE_LOCAL` is `_Thread_local`): the declared initialiser,
    // never a value another isolate assigned. So inside a foreign-entry REGION — the root and everything it
    // reaches over `_callEdges` — reading a static that is assigned anywhere OUTSIDE the region is an
    // error: that read can only ever see the initialiser. Same shape as the no-heap proof: facts at the
    // two funnels (the identifier arm for reads, checkConstWrite for writes), roots from the attribute and
    // from every bind to a `@foreignEntry` signature (checkFnPtrBind), the walk after emission.
    struct ForeignEntryFn { std::string display; int line = 0; std::string file; std::string via; };   // `via`: the signature it was bound to, or ""
    struct StaticRead     { std::string name; int line = 0; std::string file; };
    std::map<std::string, ForeignEntryFn>                    _foreignEntryFns;   // C name -> root of the walk
    // Which `fnptr` types C can SEE, and the field that made them visible ("WGPURequestAdapterCallbackInfo
    // .callback"). A `type extern value` exists only to match a C header's layout, so a callback field on
    // one is a slot C calls through — the same crossing `checkForeignCrossing` judges on a parameter, one
    // indirection further out. Filled by mapCVisibleSigs() and read by checkFnPtrBind, which is where
    // EVERY bind position funnels; see the block comment there for why the threading contract is demanded
    // at the bind rather than at the extern struct's declaration.
    std::map<std::string, std::string>                       _cVisibleSigs;     // sig cName -> "Struct.field"
    void mapCVisibleSigs();
    // Checks every `type extern value` field against the C header it binds — size and arithmetic class,
    // one `_Static_assert` each (see KAMA_C_KIND in kama_runtime.h for why that and not signedness).
    void emitExternLayoutChecks();
    // Does `cty` reach a `fnptr` type that states no threading contract, and through which chain of
    // fields? The other two crossings — a composite handed to an `extern fn` and an `expose fn`'s return
    // — carry the callback one or more fields down, where `_cVisibleSigs` cannot answer because the
    // type is kama's own rather than a C-layout one. Sees through a raw pointer, whose pointee IS named.
    bool reachesUnannotatedSig(const std::string& cty, std::string& chainOut, std::set<std::string>& seen);
    std::map<std::string, std::map<std::string, StaticRead>> _staticReads;      // fn -> static key -> first read
    std::map<std::string, std::set<std::string>>             _staticWriters;    // static key -> every fn that assigns it
    std::map<std::string, std::map<std::string, StaticRead>> _staticWrites;     // fn -> static key -> first assignment
    std::string                                              _staticWriteLhs;   // the static a plain `=` is storing to: its LHS mention is not a read
    std::vector<std::string>                                 _staticReadPath;   // KR-564: the field path a member read of a static names
    // KR-564: the PLACE each of those touches, rooted at the static's key (`g.a` for a write of `g.a`; the whole static where
    // one names no field), each first site once: what a lend of part of a static is judged against. Beside the two above,
    // which the job walk, D11 and the foreign-entry walk read by static alone.
    struct StaticPlace { std::vector<std::string> place; StaticRead at; };
    std::map<std::string, std::vector<StaticPlace>>          _staticWritePlaces, _staticReadPlaces;   // fn -> places
    static void noteStaticPlace(std::vector<StaticPlace>& facts, const std::vector<std::string>& place, const StaticRead& at);
    std::string staticKeyOf(const std::string& root);   // the module static a place's root names here, or ""
    void noteStaticFact(bool write, const std::vector<std::string>& place, const StaticRead& at);   // the body's, and its open spans'
    void recordStaticRead(const std::string& key, const std::string& name, int line);
    void recordStaticWrite(SharedExpression target, int atLine = 0);
    // A place reached through a call: the callee, and the fields named past what it hands back. A path that ends in "[]"
    // is somewhere inside what the rest names (past an index, or a handle's own `Deref`).
    using PlaceCall = std::pair<std::string, std::vector<std::string>>;
    // A `fn ref` that hands out places into statics -> each place, rooted at its key, and the static's name; one that
    // returns another's call -> those calls; a body, a fiber span (spanFacts) or a lend's window -> each call it writes a
    // place of (first site), and a lend's window -> each call an alias opened before it is reached through. See
    // resolvePlaceWrites.
    std::map<std::string, std::map<std::vector<std::string>, std::string>> _staticPlaceFns;
    std::map<std::string, std::set<PlaceCall>>                  _placeFnChain;
    std::map<std::string, std::map<PlaceCall, StaticRead>>      _placeCallWrites;
    std::map<int, std::map<PlaceCall, StaticRead>>              _lendPlaceWrites, _lendAliases;
    // What a binding stands in past its operand (`_refBindingOperand`), by that operand's node: what a program iterator's
    // `next()` hands a `foreach (ref …)`, and a handle's `Deref` a `match` through it.
    std::map<const ASTNode*, std::set<PlaceCall>>               _operandCallees;
    void resolvePlaceWrites();
    std::vector<std::vector<std::string>> staticPlacesOf(SharedExpression target, const std::string& root, const std::string& key);
    std::map<std::vector<std::string>, std::string> staticsHandedOut(const PlaceCall& call);
    void placeCallees(SharedExpression place, std::set<PlaceCall>& out);
    void methodCallee(const std::string& holder, const std::string& method, const std::vector<std::string>& past, std::set<PlaceCall>& out);
    void derefCallees(const std::vector<std::string>& chain, const std::vector<std::string>& past, std::set<PlaceCall>& out);
    void recordPlaceCalls(const std::set<PlaceCall>& calls, int line);
    void recordDerefWrite(const std::vector<std::string>& chain, int line);
    static SharedExpression placeBase(SharedExpression e);
    MethodInfo* staticMethodCalled(InvocationNode* ci, std::string* home = nullptr);   // `home`: the type that declares it
    void checkForeignEntryStatics();
    // ROADMAP row 2 — `@onPanic(recover: <literal>)`: a `@noheap` body whose panics (bounds, arithmetic,
    // `panic`, `assert`, …) longjmp back to its prologue and return the literal, instead of aborting the
    // process from a thread the player cannot see. Gated so the longjmp skips no destructor: the region —
    // the root plus everything it reaches over `_callEdges` — may own no destructible local (facts recorded
    // at recordDestructibleLocal and the two parameter sites, walked after emission like the no-heap proof).
    // `inputs`: a function's D11 input refusals, said once the program is known (checkOnPanicRegions), since a spawned
    // entry is its isolate's boundary and not held to them (KR-502 step 2, S2); a method's are said where it is written.
    struct OnPanicFn        { std::string display; int line = 0; std::string file; std::vector<std::pair<std::string, int>> inputs; };
    // `borrow`: not a destructor but a borrow into a `Shared` value whose end a recovered panic would skip (KR-211).
    std::map<std::string, OnPanicFn>        _onPanicFns;          // C name -> root of the walk
    std::map<std::string, std::map<std::string, int>> _dropSiteLines;  // fn -> `T__kama_dtor` -> the owner's declaration line
    bool        _usesOnPanic   = false;   // any unit declares a region: the TU includes <setjmp.h> and defines KAMA_ONPANIC
    bool        _onPanicArmed  = false;   // the body being emitted is a region (prologue + disarm on every exit)
    std::string _onPanicRecover;          // the literal the landing pad returns ("" for a `void` region)
    bool        unitsUseOnPanic(const std::vector<SharedCompilationUnit>& units);
    void        emitOnPanicPrologue(int depth);
    void        checkRecoverValue(const std::string& retCType, bool returnsPlace, SharedExpression value, int line);
    std::string recoverValue(const std::string& retCType, bool returnsPlace, SharedExpression value, int line);
    // KR-502 D11: what a region takes in. A writable `ref` or view and a receiver written in place are refused, and so is
    // an input that carries a writable `Shared`/`Weak` or hides what it carries (D11e); `regionInputReason` says which
    // part of `ct`, reached as `path`, does ("" for none).
    void        checkRegionInputs(const std::string& display, SharedParameterList params, ClassInfo* receiver,
                                  bool receiverConst, bool receiverGiven, int line,
                                  std::vector<std::pair<std::string, int>>* defer = nullptr);
    // KR-502 step 2: an `@onPanic` function `spawn`ed as an isolate's entry is that isolate's boundary (C name -> its first
    // spawn), and S1 holds it to that one use. `_entryUses` keeps every function's first use as a value that may be
    // called (a `fnptr` bind) and every `@onPanic` function's first start as a fiber's or a job's entry, which S1 reads
    // for a boundary; a direct call is read off the graph, and a body C can enter off its own sets.
    struct BoundaryUse { int line = 0; std::string file; std::string how; };
    std::map<std::string, BoundaryUse> _boundaryEntries;
    std::map<std::string, BoundaryUse> _entryUses;
    // Read off the C with the call edges: the file each first call into an `@onPanic` body is written in (a body's own
    // first directive is not it: an outlined `parallel_spawn` worker opens in the stdlib's iteration), and a body that
    // calls itself, which the graph keeps no edge for.
    std::map<std::pair<std::string, std::string>, std::string> _onPanicCallFiles;
    std::map<std::string, BoundaryUse> _selfCalls;
    // `definite` (KR-531): only what the type itself shows — a contract value, a class that may be extended and a bindable
    // hide what they hold, and pass.
    std::string regionInputReason(const std::string& ct, const std::string& path, std::set<std::string>& seen,
                                  bool definite = false);
    // KR-494 O1: recovery crosses only kama frames a region's gate proved, never a drop in progress or a C frame. In a
    // program that declares a region, each destructor, free function and method body opens with a DISARM guarded by
    // `kama__dg_<body>`: a tentative `static unsigned char` written before the body, defined 1 at the end of its unit
    // once the call graph says the body is a destructor a region reaches or a body C can call (emitDisarmGuards). A
    // guard never set is a constant 0 the C compiler folds away, so every other body pays nothing in a release build.
    std::set<std::string>        _disarmGuards;     // the bodies that carry a guard
    // A call through a `fnptr` value is no edge in any graph: the no-heap proof trusts the signature instead. A region
    // reaches whatever such a call can run, which is every function bound to that signature anywhere (each bind passes
    // noteNoParksBind), so the region walks follow these two maps as edges.
    std::map<std::string, std::set<std::string>> _sigTargets;   // `fnptr` signature (C name) -> the functions bound to it
    std::map<std::string, std::set<std::string>> _sigCalls;     // body -> the signatures it calls through
    std::map<std::string, std::set<std::string>> _frameDropEdges;   // body -> the callees only its frame drop adds (F5)
    void        noteSigCall(const std::string& sigC, int line);
    template <class F> void forEachRegionCallee(const std::string& f, F visit);   // _callEdges, slot edges, `fnptr` calls
    std::set<std::string>        _disarmDtors;      // ...of those, the destructors
    std::set<std::string>        _cCallableFns;     // bodies C can enter: `expose`, `@interrupt`, `@foreignEntry`, a crossing bind
    std::string                  _disarmGuard;      // the guard of the free fn or method being emitted ("" for none)
    bool        openDisarm(const std::string& bodyC, bool isDtor);   // the tentative guard; true when a body takes one
    void        emitDisarmPrologue(const std::string& bodyC, int depth);
    void        emitDisarmEpilogue(const std::string& bodyC, int depth);
    std::set<std::string> disarmedBodies();                          // the guards the graph sets
    void        emitDisarmGuards(const std::set<std::string>& on);   // their definitions, at a unit's end
    // KR-734: a type's own body (a method, constructor or static method, or a function its `friend` grant names) that
    // writes through synchronized cells in two steps or more turns recovery off for its extent, as a `Locked` write
    // window does: a fault between the steps would leave a value the region does not own half-written. A write is any:
    // what it reaches is not followed, since a place of the value travels through copies of a handle, `fnptr`s,
    // contract values and views. The call graph's scan of the C gives each body's calls (buildCallGraph), and the
    // emitter the rest as it writes each body; cellWriteBodies decides, once every body is. The base cases are how an
    // `unsafe` body writes what its `const` promised to keep: a pointer made from a read-only place (`cast<UnsafePtr>(
    // addr(of: this.value))`, a cell's own operation), or read out of one (`this.handle`, a channel's), stored through or
    // handed to a writable pointer parameter; and an exclusive lock's mint, by the window it opens.
    // Where a pointer, or an object that keeps one, came from: this body's parameter `param` (`this`: what its receiver
    // keeps; `*`: a read-only place), what the local `obj` keeps, or what `call` gave back (`args`: its argument list,
    // which is all the emitter has of a call where it matches arguments to parameters). `aimed`: what the call stored in the
    // object it was lent as that parameter (`this`: its receiver) instead. `field`: the object's field it was read out of,
    // `Type.name`, and a `*` for each pointer followed from there. `moved`: `give` of a local, whose one drop goes with it.
    struct CellPtrSource {
        std::string param; const void* from = nullptr; std::string obj; const void* call = nullptr; const void* args = nullptr;
        std::string aimed, field; bool moved = false;
        bool any() const { return !param.empty() || !obj.empty() || call || args; }
    };
    // One step of a body: a launder (`base`), or a call of `callees` (one, a slot's every target, or a `fnptr`
    // signature's). `loop`: it may happen many times.
    // `ptrCallee`/`ptrParam`: a pointer read out of a read-only place handed to that parameter, a step as many times as
    // the callee writes through it (once for C).
    // `exit`: the innermost early exit it is on (a block of the C that ends in `return`), 0 for the body's own path.
    // `from`: the `addr(of:)` the pointer it writes through was cast from; `cast`: it is that cast. A cast is a step of its
    // own only on a path that writes nothing through its pointer (dropFollowedCasts). `self`: a mutable method called on a
    // place through the pointer, one step, and the call's own where that method writes a cell itself.
    // `src`: whose place it is, empty for a read-only one's. A step through this body's own pointer (a parameter, what
    // its receiver keeps) is a step of whoever handed it that. `drop`: a local of class `cls` built here, whose
    // destructor runs whatever follows. `gives`: a value of class `cls` handed away. `at`: where it is done, in the calls the
    // body makes (_cellCalls); `plain`: a store whose statement ends with it, so a panic in that statement came first;
    // `called`: a call's step, `at` where it returned; `made`: the call that built a temporary, whose drop this is.
    struct CellSite { std::vector<std::string> callees; int line = 0; bool loop = false; bool base = false;
                      std::string ptrCallee, ptrParam; int exit = 0;
                      const void* from = nullptr; bool cast = false, readOnly = false; std::string self;
                      CellPtrSource src; bool obj = false, drop = false, gives = false, plain = false, called = false, moved = false;
                      std::string cls, made; size_t at = 0;
                      int id = 0; };   // a step noted as its expression is emitted: `/*kama:cs<id>*/` marks its place in the C
    // An early exit of a C body: its id, the exit it lies inside (0: none), and the index of the first step past it.
    struct CellExit { int id = 0, parent = 0; size_t end = 0; };
    std::map<std::string, std::vector<CellExit>> _cellExits;      // C body -> its early exits
    struct CellWrite { const CellSite* first = nullptr; const CellSite* second = nullptr; };
    std::map<std::string, std::vector<CellSite>> _cellSites;      // C body -> its steps, in order
    std::set<std::string>                        _cellMints;      // the exclusive locks' mints: writers, no step of their own
    std::set<std::string>                        _cellFriends;    // the functions a `friend` grant lets reach a type's privates
    bool noteCellFriend() { if (_usesOnPanic && !_probingTemplate) _cellFriends.insert(cellBodyKey(factOwner())); return true; }
    std::map<std::string, std::string>           _bodyClass;      // a type's own body -> its type
    std::set<std::string>                        _cellIntoBodies; // a constructor's in-place body (`<factory>__into`)
    std::set<std::string>                        _cellGivenBack;  // std's copies and hand-outs: a count a drop gives back
    std::map<std::string, std::set<std::string>> _guardReaders;   // a disarm guard -> the C bodies whose prologue reads it
    std::map<std::string, std::string> _disarmWhy;   // a guard set other than a destructor's -> what a panic it kept from recovery says
    bool cellGivenBack() const { const std::string o = factOwner(); return _cellGivenBack.count(o) || _cellGivenBack.count(cellBodyKey(o)); }
    // (body, local): a pointer into a read-only place, and the `addr(of:)` it was cast from; null: read out of a field
    std::map<std::pair<std::string, std::string>, const void*> _cellPtrLocals;
    std::map<std::pair<std::string, const void*>, int> _cellSiteId;   // (body, node) -> its step's id, the same
    int         _cellSiteIds = 0;
    void        noteCellSite(const void* node, CellSite site);
    // A body's pointer parameters and its parameters of a class, which may keep a pointer.
    std::set<std::pair<std::string, std::string>> _cellPtrParams, _cellObjParams;
    std::map<std::pair<std::string, std::string>, CellPtrSource> _cellPtrLocalParam;   // (body, local) -> what a pointer local copies
    // KR-763: an object that keeps a pointer it was built over writes through it, in its methods and its destructor.
    // (body, local) -> what gave it its value; (body, call) -> what each parameter was handed; a body -> what its value
    // keeps (what it returns, or a constructor's stores into `this`); (body, `this` or a parameter lent to it) -> what it
    // stores there.
    // `readOnly`: a receiver this body may only read, so what it hands back is a read-only place's.
    struct CellPass { std::string callee, param; CellPtrSource src; bool readOnly = false; };
    std::map<std::pair<std::string, std::string>, std::vector<CellPtrSource>> _cellObjs;
    std::map<std::pair<std::string, const void*>, std::vector<CellPass>> _cellPasses;
    std::map<std::string, std::vector<std::pair<std::string, CellPtrSource>>> _cellFields;   // a field -> what is stored in it, and by which body
    std::map<std::string, std::vector<CellPtrSource>> _cellResults;
    std::map<std::pair<std::string, std::string>, std::vector<CellPtrSource>> _cellStores;
    std::map<std::pair<std::string, std::string>, CellSite> _cellDrops;   // (body, C local) -> its drop, placed where it is built
    std::map<std::string, std::vector<std::string>> _cellCalls;           // body -> every call its C makes, in order
    const ASTNode* _cellStoring = nullptr;                                // the target of the assignment being written
    std::set<const void*> _cellPlain;                                     // the targets a built-in store writes
    std::set<std::string> _cellBlind;                                     // the bodies with a call nothing here can name
    CellPtrSource cellPtrParamOf(ASTNode* n, int depth = 0, bool value = false, bool through = false);
    std::vector<std::vector<CellPtrSource>*> cellKeepers(const CellPtrSource& into);
    void        noteCellFields(ASTNode* place, const CellPtrSource& s);
    std::string cellFieldOf(const std::string& cls, const std::string& name);
    std::string cellMadeType(const SharedExpression& e);
    bool        cellAddress(const std::string& cType, ASTNode* e, int depth = 0);
    void        cellSources(const SharedExpression& e, std::vector<CellPtrSource>& out, int depth = 0);
    void        noteCellParam(const std::string& name, const std::string& cType, bool byRef, int line);
    void        noteCellDrop(const std::string& name, const std::string& cls, int line, bool moved);
    void        noteCellGiven(const SharedExpression& e, const std::vector<CellPtrSource>& from, const std::string& cls,
                              const std::string& callee, const std::string& param);
    bool        cellReceiversOwn(SharedExpression e);
    void        noteCellResult(const SharedExpression& value);
    void        noteCellKept(const SharedExpression& target, const SharedExpression& value);
    void        noteCellCall(InvocationNode* call, const std::string& callee, const SharedExpression& receiver, bool writes);
    void        noteCellArgs(const std::vector<ParamSig>& params, const std::map<std::string, ArgumentNode*>& byName,
                             const void* args, const std::string& callee, int line);
    void        noteCellPtrLocal(const std::string& name, const std::string& cType, const SharedExpression& init);
    bool        noteCellStore(const SharedExpression& target, int line, const std::string& self = "");
    std::string cellBodyKey(std::string n) const;
    static std::string cellFactsOf(std::string n);
    void        noteCellBase(const void* node, int line, const void* from, bool cast, const std::string& self, const CellPtrSource& src);
    static bool cellPtr(const std::string& cType) { return !cType.empty() && cType.back() == '*'; }
    ASTNode*    cellAddrOf(ASTNode* n) const;
    const std::string kCellSig = "kama__cellsig__";   // a step's callee that names a `fnptr` signature
    bool        cellReadOnlyPlace(ASTNode* n, int depth, bool statics = true, const void** from = nullptr);
    bool        cellInLoop() const;
    void        noteCellLaunder(const SharedExpression& operand);
    std::map<std::string, CellWrite> cellWriteBodies();   // a type's body that writes in two steps -> its first two
    std::set<std::string> regionReach();                             // every body some region's call graph reaches
    // KR-502 step 1: recovery runs the destructors of the frames it leaves. In a program that declares a region, each
    // free function and method body records the owners it holds in one FRAME: `void* kama__fe[N]` (an entry per owner:
    // its place while it is live, 0 before it is built and after it is dropped or moved) and `kama_frame kama__fr`, which
    // links onto this thread's chain at entry when `kama__fg_<body>` is set and unlinks at every exit. `kama__fd_<body>`,
    // generated after the body, drops each live entry newest first, through a typed call. The guard is the disarm
    // guard's shape: tentative before the body, defined 1 at the unit's end for each body a region reaches
    // (emitFrameGuards). N is known only once the body is written, so the body's text after its prologues is held in
    // `text` and the frame's declaration is written ahead of it (closeFrame). A body with no owner writes nothing.
    struct FrameState {
        std::string body;                  // the C function the frame belongs to
        std::vector<std::string> classes;  // entry i's class: its drop is `<class>__kama_dtor`
        std::vector<bool> ranges;          // ...entry i is a run of them (copyElements), not one value
        SharedParameterList outs;          // the body's parameters, whose `out`s take entries (adoptOutParams)
        std::vector<std::string> frees;    // ...entry i is a `new`'s raw block, freed by this code (`%P`, `%A`), not a value
        std::vector<int> depth;            // ...the block entry i was made in (_scopes' size then)
        std::vector<char> named;           // ...entry i is a named local, which its block drops at its brace
        size_t own = 0;                    // entries [0, own) the body holds from its start (its parameters, receiver,
                                           // `out`s, a constructor's fields): dropped after its root block's locals
        std::map<int, std::pair<int, int>> waits;   // a `scope`'s wait (its fibers, 0; an isolate child, 1) -> its body's block
        std::vector<std::pair<std::string, std::string>> pending;  // sets owed at the end of the statement (line, local)
        std::map<std::string, std::pair<int, std::string>> fields;  // a constructor's `this.f` -> its entry and place
        int whole = -1;                    // ...and `this` whole, once complete, when its type has a destructor body
        int sp = 0;                        // the land checks it has written: `kama__sp_<body>[sp]` (KR-502 step 2, F5)
        std::ostringstream text;           // the body after its prologues
        std::ostream* outer = nullptr;
        FrameState* prev = nullptr;
    };
    FrameState*            _frame = nullptr;   // the frame of the body being written, or null (no region, a destructor, …)
    FrameState*            _rootFrame = nullptr;   // handed by a free function to the root block that begins it
    std::set<std::string>  _frameBodies;       // every body that took a tentative frame guard
    bool        openFrame(const std::string& bodyC);   // before the body's signature: the tentative guard + drop fn decl
    void        beginFrame(FrameState& fs, const std::string& bodyC);   // after its prologues: hold the rest
    void        closeFrame(FrameState& fs, int depth);   // write the frame declaration, then the held text
    void        emitFrameDrop(const FrameState& fs);      // after the body: `kama__fd_<body>`
    std::string frameEntryDrop(const FrameState& fs, size_t i);   // ...one entry's line of it
    void        settleFrame(FrameState& fs);              // what every frame's end does, lent or not
    // A synthesized body's frame is its wrapper's array (emitSynthFrame), whose first `held` entries the body sets by hand:
    // the owners its fill builds, and what its initializers hold in flight, take the entries past them.
    void        lendFrame(FrameState& fs, const std::string& bodyC, int held);
    std::string lentFrameDrops(const FrameState& fs, size_t from);   // the drop of entries [from, …), newest first
    void        emitFrameGuards(const std::set<std::string>& reach, const std::set<std::string>& disarmed);
    int         addFrameEntry(const std::string& className);   // a new owner's entry index, or -1 (no frame / no drop)
    // KR-502 step 2 item 3, F5: a fiber whose wait in a destructor outlived its isolate's landing ends at the end of the
    // statement, in safe code, whose drop the wait returned in. Each statement of a safe body with a frame, in a program
    // that runs fibers under a boundary, is a SPAN of the C (`/*kama:sp±N*/`, read by scanCBodies), and is followed by
    // `if (kama__sp_<body>[k]) kama_land_check();`, as is each loop body's end and `continue`. A compound statement's HEAD
    // (an `if`'s or a loop's condition, a `for`'s update, a `foreach`'s operand and step, a `match`'s subject, a `borrow`'s
    // hosts) is a span of its own, checked once it has run and before the body it guards: what it dropped ends there,
    // never in a body that may run pass after pass. So is each field a constructor's fill builds. The byte is the disarm
    // guard's shape: an array declared ahead of the body once its size is known (closeFrame, as a file-scope helper),
    // whose bytes are defined at the unit's end for each span that may run a destructor that waits (landChecksOn). So a
    // statement that cannot wait carries nothing once the C compiler folds the byte.
    struct LandSpan { std::string body; int k = 0; };
    std::vector<LandSpan>                  _landSpans;   // span id -> its body and its byte
    void        declareLandBytes(const std::string& body, int sp);
    std::vector<int>                       _landOpen;    // the spans open where the emitter is writing
    std::map<int, std::set<std::string>>   _landEdges;   // span id -> what its text calls (scanCBodies)
    std::map<int, std::set<std::string>>   _landSigs;    // span id -> the `fnptr` signatures it calls through
    std::set<int>                          _landBlind;   // spans with a call whose target the compiler cannot see
    std::map<std::string, int>             _landSize;    // body -> its bytes
    int         openLandSpan();                             // -1 where no check is written
    void        closeLandSpan(int id, int depth, bool check);
    void        emitLandCheck(int id, int depth);
    std::string landHeadCheck(int id, const std::string& cond);   // a head's condition, then its check: one C expression
    std::string landHeadEnd(int id);                              // ...and the head's closing marker
    int         _matchHead = -1;                                  // the `match` being written's head, closed at its `switch`
    void        closeMatchHead(int depth);
    std::map<std::string, std::set<int>> landChecksOn(const std::set<std::string>& reach, const std::set<std::string>& disarmed);
    void        emitLandGuards(const std::map<std::string, std::set<int>>& on);
    int         holdTaskChild(const std::string& handle, const std::string& count, int depth);   // a scope child's entry
    int         addFrameRange(const std::string& elemClass);   // ...for a run of placed elements
    int         addFrameBlock(const std::string& freeCode);     // ...for a `new`'s block until it is adopted
    std::string holdNewBlock(const std::string& raw, const std::string& ap, const std::string& allocType,
                             const std::string& layout, std::string& clear);
    void        setFrameEntryHoisted(int ix, const std::string& cVar);   // set right after its hoisted build line
    void        setFrameEntryAfter(int ix, const std::string& place, const std::string& key);   // ...or at the statement's end
    void        flushFrameSets(int depth, size_t from);
    void        noteFrameFill(const std::string& cVar);
    void        setFrameEntryNow(const std::string& cVar, int depth);
    bool        frameOwnsParam(const ParamSig& p);
    std::string holdInFlight(const std::string& t, const std::string& cls, bool addr = false);
    struct InFlightMark { size_t scope = 0, size = 0; };
    void         noteInFlight(const std::string& t, const std::string& cls, int ix);   // an owner a construct will take
    std::string  moveReadInPlace(const std::string& cVar, const std::string& val, const std::string& cls);
    InFlightMark inFlightMark() const;
    void         inFlightTaken(InFlightMark m);   // ...taken: the construct's text consumes what was noted since `m`
    bool        _inFlightLead = false;   // the call being emitted consumes its receiver (KR-502: sequence its arguments)
    bool _consumeLead = false;          // ...and it is a named local, whose entry the call clears where it takes it
    // A move markMoved recorded whose clear is still to be placed by the site that recorded it (KR-502).
    struct MoveClear { std::string cVar; int line = 0; std::vector<int> ixs; };
    std::vector<MoveClear> _moveClears;
    std::string takeMoveClear(const std::string& cVar);
    void        emitMoveClear(const std::string& cVar, int depth);
    void        hoistMoveClear(const std::string& cVar);
    std::string wrapMoveClear(const std::string& cVar, const std::string& val);
    void        emitFrameClear(int ix, int depth, const char* what, const std::string& guard);
    std::string wholeThisSet(const FrameState& fs) const;
    void        emitSynthFrame(const std::string& resC, const std::string& fn, const std::string& params,
                               const std::string& args, int entries, const std::string& drops,
                               const char* link = nullptr);   // a synthesized body's frame
    std::string keyEntryDrop(int ix);
    int         emitMergeRegion(const ClassInfo& ci);   // the park-rule region a merge opens, or 0 (KR-773)
    void        emitMergeLogFrame(bool open);
    void        emitGraphRootOpen(const std::string& resC, const std::string& fn);
    int         emitGraphWriteOpen(const std::string& resC, const std::string& T);   // its park-rule region, or 0 (KR-773)
    void        emitGraphWriteClose(const std::string& resC, const std::string& T);
    void        emitGraphFailNamed(int depth, const std::string& kind, const std::string& variant);
    void        emitGraphRootClose(const std::string& resC, const std::string& fn, const std::string& valueC);
    void        emitGraphReadTable();   // the `objects` table, read (KR-559: before the root)
    void        emitGraphWireTable();   // pass 2 over the table: each held node's `Weak` edges
    void        emitGraphFailureReturn(const std::string& resC, const std::string& cond);   // a failed read's walker error (KR-558)
    std::string _synthKeyClear;   // a framed synthesized body's clear of its key's entry, ahead of each drop of the key
    std::string _synthTnEntry;    // ...the entry a class frame's name takes (emitClassFrameReadOpen)
    std::string _synthKeyEntry;   // ...and the one a class frame's closing key takes (emitClassFrameReadClose)
    struct SynthFrameSet;         // a class-frame reader's frame (kama.cemit.cpp)
    std::string frameClearText(int ix, const char* what, const std::string& guard);
    void        adoptRootOwners(int depth);
    void        adoptOutParams();
    static bool declaresTemp(const std::string& line, const std::string& t);
    void        recordDestructibleOwner(const std::string& cVar, const std::string& className);
    void        checkOnPanicRegions();
    std::function<std::string(const SharedAttributeList&)> _gateContradiction;   // see setGateContradiction
    std::set<std::string>                     _activeFlags;              // `@compileFor`: active build flags (membership gate)
    std::function<const FlagUniverse&(const std::string&)> _flagUniverseOf;   // a unit's package's declared names (strict validation)
    std::set<std::string>                     _knownTripleFlags;         // every OS_/ARCH_/ABI_ flag a target kama knows produces
    std::set<std::string>                     _prunedNames;              // decls `@compileFor` dropped in THIS build — so an
    std::set<std::string>                     _prunedHostedNames;        // ...of them, gated `@compileFor(HOSTED)` alone: on bare metal, "needs an OS" (KR-341)
                                                                         // export manifest / import naming one says "not in this
                                                                         // configuration" instead of "no such declaration".
    std::set<std::string>                     _prunedFixtures;           // the `@testFixture` functions this build has not got
    bool                                      _dropTests = false;        // setTests
    bool                                      _keepTests = true;         // ...and what this program's collection decided
    std::function<bool(const std::string&)>   _underTest;
    std::function<SharedCompilationUnit(const std::string&, const std::string&)> _testParse;   // setTestProgram
    bool                                      _testsProject = false;
    std::set<const ASTNode*>                  _judging;                  // judgeRefused
    std::function<std::string(const std::string&)> _programRefusal;      // setTestPrograms
    std::set<std::string>                     _testPrograms;
    // A fixture as `kama test`'s program uses it: `kama_test_make_<n>` makes the value, in the fixture's own file, and
    // `kama_test_lend_<n>` hands it to the tests, which may be in any (emitTestLend).
    struct TestFixture {
        FunctionDeclarationNode* node = nullptr;
        bool                     shared = false;
        std::vector<size_t>      tests;      // the ones that borrow what it makes
    };
    std::vector<TestCase>                     _tests;                    // addTestEntries', and the unit each is in
    std::vector<const CompilationUnit*>       _testUnits;
    std::set<const ASTNode*>                  _testDecls;                // ...and the `@test` functions they run
    std::vector<TestFixture>                  _testFixtures;             // ...the fixtures that lend them a value
    // What each process of a test run calls: by the function it starts at or, under `kama check`, by a name for it.
    std::map<std::string, std::set<std::string>> _testRuns;
    std::set<const ASTNode*>                  _testEntries;              // ...and the functions it wrote, held here for as
    std::vector<std::pair<SharedCompilationUnit, SharedCompilationUnit>> _testTexts;   // long: a unit, and what was added to it
    bool                                      _strictFlags   = false;    // a manifest was loaded -> validate `@compileFor`/`--define` names
    std::string                               _logDefault;               // baked `KAMA_LOG` project default (M5), seeded in main
    std::string                               _compilerVersion;          // the build mark's version (setCompilerVersion)
    std::vector<std::string>                  _assetNames;               // the `assets` record (KR-283), defined beside main
    // std::log v2 (M7): the compile-time strip floor — the lowest level ORDINAL physically dropped at emit
    // time (like `debugAssert`). A recognized facade call is stripped iff `_release && level >= _logCompileMin`.
    // Derived from `_release` in `setRelease` — release => 3 (Debug), so Debug(3)/Trace(4) strip while
    // Error(0)/Warn(1)/Info(2) are kept; 99 = no strip. A single field so a future `kama.json log.compileMin`
    // override is a one-line change, not a refactor.
    int                                       _logCompileMin = 99;

    // Generic CONTRACTS (`type contract Iterator<T>`) — the exact parallel of generic TYPES above. The
    // TEMPLATE is kept OUT of _interfaces (so the eager vtable-emit loop never sees its unbound `T`);
    // each reachable `Iterator<Arg>` becomes a specialized InterfaceInfo (`Iterator<int32>`,
    // isGenericInst=true) registered in _interfaces and emitted under _typeSubst. Bound-checking is by
    // method NAME (T-independent), so it reads the template's methods directly (no instance needed).
    SandboxTable<std::string, InterfaceInfo>            _genericContracts;      // template name -> InterfaceInfo shape (NOT in _interfaces)
    std::map<std::string, std::vector<std::string>> _genericContractParams; // template name -> type-param names [T]
    std::map<std::string, std::vector<SharedIdentifier>> _genericContractDefaults; // template name -> per-param default type (null entry = required)
    std::map<std::string, NsCtx>                    _genericContractCtx;    // template name -> home namespace ctx
    SandboxTable<std::string, NsCtx>                    _genericContractInstCtx;// instance -> use-site ctx (its type args, e.g. a user `Point`, resolve here — like _genericTypeInstCtx)
    SandboxTable<std::string, bool>                 _genericContractInsts;  // mangled instance names already registered (dedup)
    // A type-intrinsic target (a primitive, `string`) bound to a contract needs a `<key>__kama_as_<C>` vtbl no class
    // sweep emits. Demanded at the use site (intrinsicContractVtbl), and only for pairs a program actually
    // binds — the alternative is ~100 vtables in every binary. The header's are written ahead of its buffered
    // body region; a module's are queued as file-scope helpers, and the set is cleared per module.
    std::set<std::string>                           _intrinsicVtblsHeader;
    std::string                                     _intrinsicVtblsHeaderText;
    std::set<std::string>                           _intrinsicVtblsModule;
    // A file-private module `comptime` read by a body the HEADER holds (a generic instance) — defined in the
    // header, ahead of its body region, instead of in its unit. Demanded by resolveModuleVar; the unit pass
    // skips a declaration listed here. See noteHeaderConst.
    std::set<ModuleVariableDeclaration*>            _headerConstDecls;
    std::set<ModuleVariableDeclaration*>            _staticTypeRefused;   // a static's or comptime's declared type was refused
    std::set<const void*>                           _staticInitRefused;   // a declarator whose initializer was: it is not evaluated
    std::set<const void*>                           _refusedValues;       // a value its destination refused: its `give`/`copy` says no more
    std::set<ClassConstDeclarationNode*>            _constTypeRefused;    // ...and a type's or an enum's constant's (KR-427)
    std::string                                     _headerConstsText;
    std::string                                     _derefContract;        // resolved name of the prelude `Deref` contract ("" if none in scope) — gates auto-deref
    std::string                                     _derefMutContract;      // …and `DerefMut`, the writable half (`derefMut()`), chosen for a non-const receiver
    std::string                                     _heapOwnerContract;     // resolved name of the prelude `HeapOwner` contract — `new` placement-constructs into a type implementing it
    std::string                                     _heapHeaderContract;    // resolved name of the prelude `HeapHeader` contract — `new` draws one block, header then object (KR-399)
    std::string                                     _movableContract;       // resolved name of the prelude `Movable` marker (implicit on every resource; `!Movable` subtracts it)
    std::string                                     _copyableContract;      // resolved name of the prelude `Copyable` marker
    std::string                                     _sendableContract;      // resolved name of the prelude `Sendable` marker (declared, verified, required at a crossing)
    int                                             _silentBounds = 0;      // >0 while a bound-refused instance registers its shape: nested bound failures are consequences, not reported

    // Namespaces: current-file scope + the helpers that mangle/resolve names.
    NsCtx _nsCtx;
    std::set<std::string> _namespaces;
    // The file-private scopes this compilation minted (`kF_<file>`, one per unit no module owns). A private
    // scope names nothing a user could write, so `demangleForDisplay` strips it from a message — and since
    // §2e.26 made the spelling name-derived rather than `_F<digits>`, there is no PATTERN left to recognise
    // one by. This registry is what it consults instead. Filled from the same loop that builds `_unitCtx`.
    std::set<std::string> _privateScopes;
    std::set<std::string> _exported;     // mangled names of `export`ed top-level decls (module public surface)
    // A module file's private scope (`<module>__kF_<file>`) -> its module scope. Kept apart from
    // `_privateScopes` because it renders differently: the FILE segment is what no user can spell, the
    // module still is, so `nhflag__kF_app__grow` displays as `nhflag::grow`, not `grow`.
    std::map<std::string, std::string> _privateFileScopes;
    std::set<std::string> _externNames;  // FFI: literal C names of extern structs
    // THE FILE RUNG, FFI SIDE. Every other symbol is judged by the ONE file that declares it
    // (`declFileOf`), but an extern keeps its literal C spelling and so collapses onto a single table
    // entry no matter how many files declare it — 39 declare `malloc`. Repeating the declaration is the
    // idiom SPEC prescribes, so the answer is a SET of declaring files per C name rather than one
    // `declFile`, and `checkReach` asks whether the referencing file is in it.
    std::map<std::string, std::set<std::string>> _externDeclSites;   // literal C name -> files declaring it
    std::map<std::string, std::set<std::string>> _externCSpellings;  // file -> bare type names its extern signatures spell
    std::map<std::string, std::set<std::string>> _externExportedBy;   // extern key -> files whose `export` lists it
    bool externExportedFrom(const std::string& name, const std::string& modScope) const;
    std::string importedExtern(const std::string& target) const;
    std::map<std::string, std::string> _externSymbolOwner;           // C symbol -> the kama name bound to it (one per program)
    // `extern const T NAME;` (KR-56), keyed by the kama name, which is also the literal C name unless `@linkName`.
    struct ExternConst { SharedIdentifier type; std::string cType; std::string symbol; std::string declFile; int line = 0;
                         ExternConstNode* node = nullptr; };
    std::map<std::string, ExternConst> _externConsts;
    void collectExternConst(ExternConstNode* xc);
    // The `_externConsts` key a name reaches — declared here, imported, or qualified through an export — or "".
    // The extern ladder `resolveFuncImpl` already climbs; an extern constant is reached exactly as an extern fn is.
    std::string resolveExternConst(const std::string& name, SharedStringList qualifier) {
        const std::string k = resolveFuncImpl(name, qualifier);
        return _externConsts.count(k) ? k : std::string();
    }
    bool _slotsInFirstUnit = false;                                      // OUTPUT=SHARED/OBJECT — see setSlotsInFirstUnit
    bool _oneTranslationUnit = false;                                // every module folds into one C unit — see setOneTranslationUnit
    bool _pruneUnreached = false;                                    // KR-130 — see setPruneUnreached
    std::set<std::string> _unreached;                                // emitted functions no root reaches
    void computeUnreached();
    // Every table in the C, a contract's and a class's own, by name: what its slots hold and which tables it points at
    // (readVtableInstances). A build follows one from the bodies that name it.
    struct CTable { size_t start = 0, close = 0; };                  // its first character, and one past its `};`
    std::vector<std::pair<std::string, CTable>> _tablesInC;          // in the order they stand; a unit may repeat one
    static bool tableAt(const std::string& text, size_t lineStart, size_t lineEnd, std::string& type, std::string& name, size_t& close);
    // KR-211: the functions that may reach a `Shared` value by a path they were not handed — a mutable handle's
    // dereference, an indirect call, a foreign function — directly or through a call. Read by elideCallAccesses.
    std::set<std::string> _mayReenter;
    std::set<std::string> _indirectCallers;   // bodies calling through a `fnptr` or a bound function (rejectNoHeapIndirect)
    bool _reentryKnown = false;
    void computeReentry();
    // Emitting a destructor's own body: a `return` there leaves the BODY, not the drop of the fields that
    // follows it, so it unwinds and jumps to `kama_dtor_fields` (emitDtorDefinition), which places the label
    // only when a `return` used it.
    bool _inDtorBody = false;
    bool _dtorReturned = false;
    // KR-120 — construction in place. A named ctor that returns its own type is emitted as `T__name__into(T* self,
    // …)`, which builds the value in storage its caller hands it, plus `T__name(…)`, a wrapper for an expression
    // with no storage to offer. `_ctorInto` is set while the into body is emitted (its `return`s write `*self`).
    // A construction site OFFERS its storage to the ctor call its own expression is (offerCtorInto/takeCtorInto).
    std::map<std::string, std::pair<NsCtx, std::string>> _adapterMethodCtx;   // adapter method cName -> (context, file) it was written in
    bool _ctorInto = false;
    // A STACK, because sites nest: the arguments of a ctor that is building into a local can hold a `match` whose
    // arms are sites of their own. Each offer names its node and records whether its call took it; a nested
    // offer pushes and pops its own entry and never clobbers the one around it.
    struct CtorIntoOffer { const ASTNode* node; std::string dst, type; bool used; };
    std::vector<CtorIntoOffer> _ctorIntoOffers;
    bool ctorBuildsInto(const ClassInfo& owner, const MethodInfo& mi, const std::string& name);
    const std::string& ctorReturnCType(const ClassInfo& owner, const MethodInfo& mi);
    std::map<std::string, std::string> _ctorReturnCTypes;   // ctor cName -> its return C type, in its own context
    std::string _ctorIntoErrCType;   // a fallible into ctor's `E`: its `Err` is written into `*kama_out` field by field
    void offerCtorInto(SharedExpression value, const std::string& dstPtr, const std::string& dstCType);
    bool takeCtorInto();
    void emitDropBuiltFields(int depth, const ASTNode* ret);   // a ctor leaving without the value it built drops what it built
    // Where the ctor being emitted has a COMPLETE `this` — every field holding a value — so an abandoning return there
    // drops it whole, through its destructor (checkNamedCtorComplete's definite-assignment walk decides it).
    bool _ctorCompleteFromStart = false;            // every field is filled by the prologue
    std::set<const ASTNode*> _ctorCompleteReturns;  // ...or the `return`s where the walk found every one assigned
    std::set<const ASTNode*> _ctorCompletes;        // ...and the field stores after which it is whole (KR-502's frame)
    void emitRuntimeSlotDefinitions();                               // the one-definition-per-program runtime slots
    std::string linkNameOf(FunctionDeclarationNode* fn);             // `@linkName("sym")`, validated; "" when absent
    std::string linkNameOf(const SharedAttributeList& attrs, int line);   // ...for any declaration that carries one
    void checkExposeValues();
    static bool enumHasModifier(const EnumDeclarationNode* ed, const char* mod);   // `type extern|expose enum`   // KR-52: every `type expose value` field is public and C-representable
    // FFI `#include` directives. `perUnitScoped` (the multi-TU path) emits into the SHARED header only what
    // shared declarations can need, and leaves the rest to each module's own `.c` — see the .cpp for why the
    // split is where it is, and `emitUnitIncludes` for the deriving half (KR-77).
    void emitIncludes(const std::vector<SharedCompilationUnit>& units, bool perUnitScoped = false);
    // The headers a single module's emitted C needs, written into that module's `.c` just before its body is
    // flushed. Derived from the TEXT, because an `extern fn` crosses units: a file may call one it never
    // declared, so the `extern "<h>"` lines written in a file do not describe what its TU needs.
    void emitUnitIncludes(const std::string& moduleText, bool recordAsShared = false);
    std::map<std::string, std::set<std::string>> _externHeaderOf;  // extern C name -> headers that may declare it
    std::set<std::string> _sharedExternHeaders;                    // what the shared header itself needs
    std::set<std::string> _perUnitHeaders;                         // everything else, offered per module
    // Every name a SHIPPED runtime header defines -> that header. Lets the per-TU scan resolve a reference
    // the emitter wrote itself (`kama_isolate_t` in a spawn trampoline), which no kama declaration names.
    std::map<std::string, std::string> _runtimeHeaderDefines;
    bool _featureOnPanic = false, _featureGlobalAlloc = false;   // repeated per TU ahead of its FFI headers
    // The program runs fibers: one of its units holds a `spawn fiber` (CompilationUnit::spawnsFiber). Importing
    // `std::concurrent` loads fiber.kama, which externs kama_sched.h, into every program that uses a channel or an
    // isolate, so the extern alone said nothing; this is what defines KAMA_FIBERS and puts the scheduler's bodies in
    // the call graph (KR-3 step 6).
    bool _runsFibers = false;
    // KR-68: every header the PROGRAM names is kama's own or standard C, so its `<windows.h>` may be trimmed
    // (`KAMA_OWN_HEADERS_ONLY`, written ahead of each TU's headers). Set by emitIncludes.
    bool _ownHeadersOnly = false;
    std::string _moduleHeaderName;   // the shared `<name>.gen.h`, included by each module AFTER its own FFI headers
    std::map<const CompilationUnit*, NsCtx> _unitCtx;   // each file's context (for emit)
    NsCtx ctxOf(SharedCompilationUnit unit);                     // build a file's NsCtx
    static std::string qualifiedName(SharedIdentifier id);       // dotted "a.b.c" from value+qualifier
    std::string qualify(const std::string& name) const;          // scope-prefix a declared name (the file-private scope for a name this file does not export)
    // KR-67. A name kama OWNS reaches C as `k_<name>`, so no header macro can rewrite it. See the
    // definition in kama.cemit.cpp for the rule and why the C preprocessor leaves no alternative.
    static std::string kName(const std::string& name);           // a kama-owned C identifier: `near` -> `k_near`
    // The prelude's own scope (KR-67 stage 4a). Its declarations are keyed `kama__<name>`, so a
    // comparison against a RESOLVED prelude type must spell it this way, not bare.
    static std::string preludeName(const std::string& name) { return std::string(kamaPreludeScope()) + name; }
    // An enum's value or variant in C (KR-306): `<Enum>__<Value>`, joined as the enum's methods are, so SPEC § C
    // names' one-to-one rule covers it. A `_` join was not one-to-one: `E_A`'s `B` and `E`'s `A_B` met.
    // Every enum constant the emitter writes is spelled here; the declared C surface keeps its own spelling.
    // Public, because the file-scope helpers in kama.cemit.cpp that write a constant, or read an operator, are not members.
public:
    static bool isComparisonToken(int token);   // `==`/`!=`/`<`/`>`/`<=`/`>=` — the contract-driven six
    static std::string enumConst(const std::string& enumC, const std::string& v) { return enumC + "__" + v; }
    static std::string preludeConst(const std::string& e, const std::string& v) { return enumConst(preludeName(e), v); }
    // A name kama chooses on a type (KR-318): `<Type>__kama_<what>` — a destructor, a generated copy, a vtable, a
    // contract's table for an implementor (`kamaMember(T, "as_" + C)`), a graph-serde helper, an operator's method
    // (`kama_op_add`), an enum's tag type. A name a user declares joins as `<Type>__<name>` and may not begin `kama_`,
    // so the two lanes never meet: `dtor` is free to be a variant, and `~T()` is `T__kama_dtor`. Every name kama
    // chooses is spelled here, and tools/check-kama-lane.sh refuses one joined by hand.
    static std::string kamaMember(const std::string& typeC, const std::string& what) { return typeC + "__kama_" + what; }
    static std::string preludeMember(const std::string& t, const std::string& what) { return kamaMember(preludeName(t), what); }
    // A generic instance's C name and table key (KR-319): `<template>__kama_of__<arg>__kama_and__<arg>…__kama_end`, so
    // `Pair<int32>` is `Pair__kama_of__int32__kama_end`. A `_` join (`Pair_int32`) met what a user can spell: a plain
    // `Pair_int32`, a template `P_int32<bool>`, a plain type's method. No user name holds a `kama_` leaf, and with three
    // distinct markers a name reads one way with no table — `A<B<C>, D>` and `A<B<C, D>>` differ in where `and` and
    // `end` fall. Every instance is spelled here: a type, an enum, a contract, a function, an intrinsic.
    // tools/check-kama-lane.sh refuses a marker written by hand.
    static std::string instanceName(const std::string& tmpl, const std::vector<std::string>& args) {
        if (args.empty()) return tmpl;
        std::string n = tmpl + "__kama_of__";
        for (size_t i = 0; i < args.size(); ++i) { if (i) n += "__kama_and__"; n += args[i]; }
        return n + "__kama_end";
    }
    static std::string preludeInstance(const std::string& t, const std::vector<std::string>& args) { return instanceName(preludeName(t), args); }
    // The inverse: the template an instance's name was built from (`Pair` for `Pair__kama_of__int32__kama_end`), or the
    // name itself when it is no instance. The first open marker is the outermost, since a template's name holds none.
    static std::string instanceTemplate(const std::string& n)
    { size_t at = n.find("__kama_of__"); return at == std::string::npos ? n : n.substr(0, at); }
    // ...and the whole of it, read by the markers alone: the template, each argument (itself an instance when it is
    // one), and what follows the close (`__make`, for a member). False for a name that is no instance.
    static bool splitInstance(const std::string& n, std::string& tmpl, std::vector<std::string>& args, std::string& rest)
    {
        static const std::string open = "__kama_of__", sep = "__kama_and__", close = "__kama_end";
        const size_t at = n.find(open);
        if (at == std::string::npos) return false;
        tmpl = n.substr(0, at);
        args.clear();
        size_t i = at + open.size(), from = i;
        int depth = 0;   // instances opened inside the current argument
        while (i < n.size()) {
            if (n.compare(i, open.size(), open) == 0) { ++depth; i += open.size(); continue; }
            if (n.compare(i, close.size(), close) == 0) {
                if (depth-- == 0) { args.push_back(n.substr(from, i - from)); rest = n.substr(i + close.size()); return true; }
                i += close.size(); continue;
            }
            if (depth == 0 && n.compare(i, sep.size(), sep) == 0) { args.push_back(n.substr(from, i - from)); i += sep.size(); from = i; continue; }
            ++i;
        }
        return false;   // never closed: no name kama wrote
    }
private:
    // The inverse, for a CONTRACT-name comparison. A bound reaches the predicates either as a
    // compiler-written literal (`satisfiesBound(t, "Copyable")`) or as a name the resolver already
    // qualified (`kama__Copyable`) — the two were the same string until stage 4a. Comparing on the
    // leaf accepts both, and nothing outside the prelude can be spelled `kama__<leaf>`.
    static std::string preludeLeaf(const std::string& n)
    { return n.compare(0, 6, kamaPreludeScope()) == 0 ? n.substr(6) : n; }
    // The spelling a prelude declaration is RECORDED under. A compiler-written literal names it by its
    // leaf (`"Optional"`, `"Deserializable"`); since stage 4a the tables key it in the prelude's scope.
    // Returns the name unchanged when it is already a recorded key, so a USER type of the same leaf wins.
    std::string preludeKey(const std::string& n) const;
    // A MEMBER of `owner`: raw when the owner DECLARES C (`type extern value` must match the header,
    // `type expose value` is a published layout), prefixed otherwise.
    static std::string kMember(const ClassInfo& owner, const std::string& name);
    // A sibling file's PRIVATE key for `name`, if some other file of this module declares it unexported —
    // handed back so `checkReach` refuses it by name ("not exported by a.kama") instead of the resolver
    // reporting an unknown symbol. `known` is the table test the caller was already using.
    std::string siblingPrivateKey(const std::string& name, const std::function<bool(const std::string&)>& known,
                                  const std::string& scope = std::string()) const;   // scope "" = this file's module; else that module's files
    // Every prefix each name is declared under: `name -> P` for each key `P__name` in the tables a `known` reads, frozen
    // once every declaration is collected (indexDeclaredNames). A resolver's rung asks it before it builds `P__name` and
    // looks that up in six tables, and siblingPrivateKey walks only the files that declare the name. Name resolution was
    // most of analyzing a program that imports `SortedMap`: 600,628 resolutions, 81% of them walking every sibling
    // file to find a private key 122 times (KR-448). clang's identifier table answers the same question.
    std::unordered_map<std::string, std::vector<std::string>> _declPrefixes;
    bool _declFrozen = false;
    void indexDeclaredNames();
    bool declaredUnder(const std::string& name, const std::string& prefix) const;   // may `prefix__name` be a key?
    // The class-scoped emission passes rebuild `_nsCtx` from a type's stored scope/usings/aliases — and
    // deliberately NOT its unitPath (a header pass names no reference site). The file rung's key material
    // must come back too, or `qualify()` there mints the MODULE key for a file-private type and the
    // prototype disagrees with the definition. Derived from the declaring file, which every info records.
    void restoreFileRung(NsCtx& ns, const std::string& declFile) const;
    // `site`, when non-null, is the source identifier this name was spelled at: in analysis mode the
    // resolved key is recorded against it for the M3 reference index (recordRef). Defaulted, so the ~68
    // call sites that have no identifier in hand (or don't want the use recorded) are unaffected.
    std::string resolveUserName(const std::string& value, SharedStringList qualifier,
                                const IdentifierNode* site = nullptr);                  // class/enum/iface ref
    std::string resolveFunc(const std::string& name, SharedStringList qualifier,
                            const IdentifierNode* site = nullptr);                      // function ref
    std::string resolveUserNameImpl(const std::string& value, SharedStringList qualifier);  // the search itself
    const std::string& thisTypeHere() const;   // the type `This` names where a name is read now (KR-597)
    std::string resolveFuncImpl(const std::string& name, SharedStringList qualifier);       // the search itself
    std::string resolveModuleVar(const std::string& name, SharedStringList qualifier);      // module `static`/`comptime`
    std::string resolveModuleVarImpl(const std::string& name, SharedStringList qualifier);
    void noteHeaderConst(const std::string& key);            // a private `comptime` a header body reads
    bool moduleVarExported(ModuleVariableDeclaration* mv);   // does it publish any name? (header vs unit)
    bool isNamespace(const std::string& name) const;             // a known public namespace (or alias)

    // RAII scope stack: live destructible locals per lexical scope.
    // `cVar` is the KAMA spelling: it is a `_moveState` key and it is interpolated into a
    // diagnostic, so it must stay what the author wrote. `userName` says whether the C write
    // needs the KR-67 `k_` prefix — true for a user local/binding/parameter, false for an
    // emitter temp (`__strtmp0`, `__msubj1`, …), which is already in the emitter's own namespace.
    struct LiveLocal { std::string cVar; std::string className; bool userName = false;
                       std::string guard;      // a C flag: built only on some paths, dropped only if it was (guardHoisted)
                       // A consuming method's receiver and its fields (KR-261): `dropExpr` is the C place dropped
                       // (`&self->k_f`, `self`) in place of `&cVar`; a `trackOnly` entry is move-tracked and never
                       // dropped itself (`this` of a type dropped field by field).
                       std::string dropExpr; bool trackOnly = false;
                       int frameIx = -1; };   // its entry in the body's frame (KR-502), or -1
    struct Scope { std::vector<LiveLocal> locals; std::vector<std::string> declaredNames;
                   // The drop of each owner a construct under way in this block holds in flight (a call's argument, a
                   // variant's payload, a consumed receiver), newest last: a jump out of a later operand drops them.
                   std::vector<std::string> inFlight;
                   // KR-534: what each contract local declared here borrows (bindContractLocal).
                   std::map<std::string, std::vector<SharedExpression>> contractPlaces;
                   // A scalar a contract local declared here was bound to, widened by a copy in this frame, or a constant,
                   // borrowed through one (unlentObject).
                   std::map<std::string, SharedExpression> contractWidened;
                   // KR-686: what a `ref` or `out` contract parameter was handed in this loop from a contract variable,
                   // judged again once a pass is over (settleContractFlow), since a rebind later in the pass runs first
                   // on the loop's next pass; and each binding of a contract variable the loop made, made again then, so
                   // that what the variable stands for, on that pass and after the loop, counts every binding a pass
                   // made. Then handed to the loop around it, whose next pass runs this one anew.
                   struct ContractRejudge { SharedExpression x; std::string itf; std::function<void(const std::string&)> say; };
                   struct ContractRebind { std::string name; SharedExpression from; int line; };
                   struct ContractFlow {
                       std::vector<ContractRejudge> rejudge; std::vector<ContractRebind> rebinds;
                       bool empty() const { return rejudge.empty() && rebinds.empty(); }
                   };
                   ContractFlow contractFlow;
                   bool sawContinue = false;   // a `continue` reaches this loop's next pass
                   // What each contract variable declared here was bound from (bindContractLocal): what it stands for in
                   // a loop's record once this scope is gone (lowerContractFlow).
                   std::map<std::string, std::vector<SharedExpression>> contractFroms;
                   bool isLoopBoundary = false; bool isFunctionRoot = false;
                   // A loop's condition or a `for`'s update is being emitted here, and this is what it is: a `break` or
                   // `continue` there landing on a loop at or below this scope is refused (LoopHead, KR-628).
                   const char* loopHead = nullptr;
                   const StatementNode* loopHeadNode = nullptr;   // ...and the loop it is of
                   SharedExpression loopTest;   // ...and the test itself, where it runs before the body (a `while`'s, a `for`'s)
                   bool frameRoot = false;   // the root its body's frame unlinks at (KR-502), not an inner root a fill opens
                   int landSpan = -1;        // a loop body's land span, which its end and each `continue` check (F5)
                   // A loop body's `break` lands just past the C loop — unless a `match` arm's C `switch`
                   // sits between them, which would catch it. `switchDepth` is `_switchDepth` when
                   // the loop opened, so a deeper one at the `break` means a switch is in the way; the
                   // `break` then jumps to `exitLabel`, which the loop site places right after the C loop
                   // closes (placeLoopExit) — exactly where a C `break` would have landed.
                   int switchDepth = 0; std::string exitLabel;
                   // The root of the function a `parallel_for` body is outlined into. Its elements run on
                   // several workers at once, so `break` (whose meaning would depend on how the work was
                   // split) and `return` (which would leave the worker, not the enclosing function) are
                   // refused there; `continue` ends one element's pass and keeps its meaning.
                   bool isParallelForRoot = false;
                   // Re-arming: an outer local given away inside this loop body, by name, with the line of the
                   // `give`. Every path back to the loop's start (the end of the body, each `continue`) must
                   // find it assigned again, or the next pass would move it twice; `breakStates` records its
                   // state at each `break`, which with the loop's own exit (`exitsNormally` — false for a
                   // `while (true)`) decides its state after the loop. `bodyDiverges`: the body's end is
                   // unreachable, so it is no back edge.
                   std::map<std::string, int> rearm;
                   // Re-filling, rearm's mirror (KR-495): an outer HOLE (a `slot`, an `out` parameter, a local given away) filled inside this
                   // loop body, by an `out` argument or an assignment, by name, with the line of the fill. Every path back to
                   // the loop's start must find it a hole again, or the next pass would write over a live value without
                   // dropping it: kama keeps no drop flag, so a fill's drop is decided once, where it is written.
                   std::map<std::string, int> refill;
                   // ...of those, the ones whose FIRST event in the pass is the fill: a hole when the pass starts, so the
                   // back edge must find it a hole again even when the pass then gives it away (`fill`, then `give`).
                   std::set<std::string> fillFirst;
                   std::set<std::string> condMoved;   // rearm keys the loop's CONDITION moves: its normal exit, a failed test, leaves them moved
                   std::vector<std::map<std::string, MoveState>> breakStates;
                   // Names that own nothing and whose storage was gone at a `break` or a `continue` of this loop
                   // (endsWithItsPlace): each is over after the loop, on some paths at least.
                   std::set<std::string> loopEnds;
                   bool exitsNormally = true, bodyDiverges = false;
                   const ASTNode* loopNode = nullptr;   // the `while`/`do`/`for`/`foreach` this body belongs to (see _loopsBroken)
                   // A `for` whose update clause is lowered as statements after the body (emitForUpdate): a `continue`
                   // jumps to `continueLabel` there, carrying its move state for the update to merge.
                   const ForNode* forTail = nullptr; std::string continueLabel;
                   std::vector<std::map<std::string, MoveState>> continueStates;
                   // Structured concurrency (M4): a `scope { }` is a task scope. `taskChildren` are the C
                   // names of the `kama_isolate_t` handles `spawn`ed inside it; emitScopeCleanup joins them
                   // ALL before dropping any local (join-before-drop), on every exit path. `borrowedPlaces`
                   // are the places its children `ref`-borrow (M4.2) — a second child borrowing an
                   // OVERLAPPING place is rejected (no two tasks share a cell). A place, not a root, so
                   // two children may take two disjoint fields of one local; overlap is the same prefix
                   // test the view model uses (`placesConflict`), which is why this is a vector and not a
                   // set — membership is not the question, conflict is.
                   // A child is either ONE handle (a bare `spawn`) or a GROUP — a `kama_isolate_t[]`
                   // plus the count actually spawned into it (`parallel_spawn`, whose K is a runtime
                   // `length()`). `count` empty means the single-handle form.
                   // `bound`: the child's entry is its isolate's boundary (KR-502 step 2), joined through `firstPanic`,
                   // the record its brace raises again at `raiseAt` once every child has joined.
                   // `frameIx`: its entry in the body's frame (KR-502 step 2), which joins it if a boundary lands first.
                   struct TaskChild { std::string handle; std::string count; bool bound = false; int frameIx = -1; };
                   bool isTaskScope = false; std::vector<TaskChild> taskChildren;
                   std::string firstPanic, raiseAt;
                   // KR-3 step 3: the C statement that joins each of its `spawn job`s (`jobJoin` on its `JobChild`, or, for a
                   // stated stack where the target has no switch, its thread's join), in spawn order; its brace runs them
                   // newest first, after its fibers and before its isolates.
                   std::vector<std::string> jobChildren;
                   // KR-3: the C name of a task scope's `kama_fiber_scope`, its live fiber children, when its
                   // body spawns any (`spawn fiber`, anywhere in it); its closing brace waits for the list to empty.
                   std::string fiberScope;
                   // KR-502 step 2 item 3: its entry in the body's frame, whose drop waits for those fibers at a landing
                   // (-1: no frame); the brace clears it once it has waited itself.
                   int fiberScopeEntry = -1;
                   // KR-211: the borrows into `Shared` values this scope holds — each a `kama_ctrl_borrow_leave(…)`,
                   // run by emitScopeCleanup on every exit, after the locals.
                   std::vector<std::string> borrowLeaves;
                   // KR-753: ...and what its children on other threads were lent, held until they are joined: before the
                   // locals, whose drops may read it.
                   std::vector<std::string> joinLeaves;
                   // `reads`: the child takes it `const ref`, so it may share the place with other readers (KR-288).
                   struct BorrowedPlace { std::vector<std::string> place; bool reads; };
                   std::vector<BorrowedPlace> borrowedPlaces;
                   // `borrow h.mint() as v { … }` — the host PLACE, frozen for the extent of the block.
                   // A view is live over that storage, so growing or reseating it would leave the alias
                   // dangling. Conflict is the same prefix test the rest of the model uses, which is what
                   // leaves a DISJOINT sibling field fully mutable inside the window. Scope-shaped rather
                   // than emitter-shaped so nesting, loops and a `return` out of the block all unwind for
                   // free, and so a frozen place can never leak past the function (`_scopes` is cleared
                   // per function).
                   // `fromBorrow` separates a `borrow` window from a `foreach` one. Only a `borrow`
                   // introduces an ALIAS that names the view, so only it can be reseated; a `foreach`
                   // binding names an ELEMENT, and writing through it is the point of `ref` iteration.
                   struct FrozenPlace { std::vector<std::string> place; std::string alias; int line = 0;
                                        bool fromBorrow = true;
                                        // A `spawn`ed child's `const ref` borrow, frozen against WRITES only —
                                        // the child reads it while the scope body may too (emitScope).
                                        bool fromChild = false;
                                        // A `match` arm reading a value payload IN PLACE (KR-131): its subject,
                                        // which the arm was proven not to write, frozen so a write that proof
                                        // missed is a compile error rather than a changed binding.
                                        bool fromMatch = false;
                                        // A `match` arm binding a view of a subject nothing else bounds (KR-234):
                                        // the subject's roots, held still for that arm only — an arm binding none
                                        // may change them (`case None: { s.put(…) }`). Not a `borrow` window, so a
                                        // caller-bounded view declared in the arm stays returnable.
                                        bool fromMatchWindow = false;
                                        // A `borrow` of a PLACE (KR-123): the alias points at that place, it is no
                                        // view, so assigning to it writes through it rather than reseating it.
                                        bool placeAlias = false;
                                        // Its holder only reads the place — a `const ref` child, a window over a
                                        // `View<const T>`, a `foreach` that writes nothing — so a child that only reads
                                        // it too shares it (KR-288).
                                        bool reads = false;
                                        // The storage itself. False: a call's roots, or what a binding over them
                                        // stands at (payloadSubjects), which stand for anything inside them, so any
                                        // write that overlaps the place hits it, an element written in place too.
                                        bool exact = true;
                                        // A `match` window's over a `@disjoint` value: the arm's view bindings, its
                                        // parts, apart and none inside another, so a write of data that owns nothing
                                        // through one frees nothing anything views (frozenWriteConflict).
                                        std::set<std::string> parts;
                                        std::string who = "the child `spawn`ed";   // whose hold it is, when `fromChild`
                                        std::string split; };   // the `parallel_…` whose operand it is, while its clauses run
                   std::vector<FrozenPlace> frozen;
                   // A contract local declared here -> the places it borrows, `const` or not, and the line it was bound
                   // on: a move of one leaves the local moved, so a later use of it is refused (KR-622).
                   std::map<std::string, std::vector<std::pair<std::vector<std::string>, int>>> contractHeld;
                   // ...and which of those a loop binds it to further down than the text emitted so far, counted from the
                   // loop's top because its next pass runs that binding first (bindContractsAhead); a place leaves when
                   // the binding itself is met.
                   std::map<std::string, std::set<std::vector<std::string>>> contractAhead;
                   // A `borrow` whose host makes a view that closes its window (KR-226): the region its body is in the
                   // emitted C, between `/*kama:lw+N*/` and `/*kama:lw-N*/`. 0 for any other scope.
                   int lockRegion = 0;
                   // An owning payload of a BORROWING `match` arm, bound as an alias of the subject's slot, with
                   // the subject's place. A write to an overlapping place replaces the payload the alias points
                   // into, so it marks the alias moved for the rest of the arm (KR-181).
                   // `exact`: the subject is that place itself, not a call's roots (KR-657).
                   struct PayloadAlias { std::vector<std::string> subject; std::string alias; bool exact = true;
                                         std::set<std::string> loops;   // the `foreach (ref …)` bindings it is reached through
                                         std::string field;       // `Case.field`, where the subject itself is that place
                                         bool reached = false;    // ...or it is one that such a place leads to in turn
                                         int match = 0; };        // which `match` read the subject
                   std::vector<PayloadAlias> payloadAliases;
                   // The places this task scope's children borrow by `ref`, with the line of the `spawn`. The
                   // scope body may not USE an overlapping place after it — read or write — until the scope
                   // joins the child (emitScope scans the statements that follow). A `const ref` borrow is a
                   // write-freeze in `frozen` instead.
                   struct ChildBorrow { std::vector<std::string> place; int line = 0;
                                        std::string who = "the child `spawn`ed";
                                        std::string how = "by `ref`";   // or "as a `View`" (decision 17)
                                        // a fiber spawned inside a block of the scope's statement: the rest of
                                        // that statement, after it, runs beside the child too (emitScope)
                                        const ASTNode* nestedSpawn = nullptr; };
                   std::vector<ChildBorrow> childBorrows;
                   // KR-564: the windows its children's lends of a module `static` opened (`/*kama:sl±N*/`), closed just
                   // before its isolates' joins; and the span of its fibers (`/*kama:fs±N*/`), from its brace, since a
                   // fiber a loop starts runs beside the loop's next pass, to their wait.
                   std::vector<int> staticLends;
                   int fiberSpan = 0;
                   // View locals whose root is already lifetime-bounded, so a DERIVE off one is bounded
                   // too (`View<T> mid = whole.slice(…)` where `whole` came from a window) — each with its
                   // DEPTH, the innermost window open where it was declared (`kViewCaller` when none was), which
                   // is what every later store into it is judged against (viewDepthOf, checkViewStore).
                   std::map<std::string, int> viewDepths;
                   // A view payload bound by this arm from a call on places, or from a `@disjoint` parameter -> the
                   // places it stands for: the call's storage (each place its receiver and `ref` arguments cover), and
                   // for a `@disjoint` enum's `View` payload the split step naming this match and the payload after
                   // each (childViewPlaces). What lets two parts of one split go to two children (decision 17, KR-459).
                   std::map<std::string, std::vector<std::vector<std::string>>> viewPlaces;
                   // A part bound this way whose split is not std's over a view exactViewPlace names (a split of a view a
                   // call made, a payload of what a program's call hands back): somewhere inside its places, not at them.
                   std::set<std::string> viewPlacesInside;
                   // A view LOCAL -> the storage it may cover (KR-487): what its declaration and every store into it so
                   // far were views of (viewStoragePlaces). `known` false: one of them named no storage. What tells two
                   // views handed to one call apart when neither is a name childViewPlace roots.
                   // `exact`: every view stored into it is one exactViewPlace names, `exactAt` (`d` for `d.viewMut()`, a
                   // window's host), so its elements are that place's; else they are somewhere in `places`.
                   struct ViewStorage { std::vector<std::vector<std::string>> places; bool known = true; bool exact = true;
                                        std::vector<std::vector<std::string>> exactAt;
                                        bool refused = false; };   // its declaration or a store into it was refused
                   std::map<std::string, ViewStorage> viewStorage;
                   // LSP (M3.4), analysis mode only: the bindings this scope declares, with the index key
                   // each was given. Deliberately PARALLEL to `declaredNames` rather than folded into it —
                   // that vector drives the shadowing rules, and it also (by design) excludes `foreach` and
                   // `match` bindings, which the index does want. Popping the scope is what makes two
                   // same-named locals in sibling scopes resolve to their own declaration.
                   struct IndexDecl { std::string name, key; };
                   std::vector<IndexDecl> indexDecls;
                   // The per-name table entries this scope's binders displaced (declared locals, `for`
                   // counters, `foreach`/`match`/`borrow` bindings), restored in reverse when it pops.
                   std::vector<SavedLocalType> bindings; };
    // Erase move-state for the closing scope's locals, restore the table entries its bindings displaced,
    // then pop it. A name going out of scope is lexically dead: a sibling scope reusing it must start
    // NotMoved (not inherit a stale Moved) and must not see the dead binding's type either.
    void popScope();
    std::vector<Scope> _scopes;
    void emitInFlightDrops(const Scope& s, int depth);   // a jump leaves `s` with its owners still in flight
    // By-value smart-ptr params the callee owns — dropped at fn-end. emitFunction
    // records them here (its function-root scope is created later, in emitBlockScoped,
    // which drains this); emitMethodOrCtorBody records them in its root scope directly.
    std::vector<LiveLocal> _pendingParamDtors;
    std::string        _currentReturnCType = "void";  // for return-temp
    bool               _returnsVoid = false;          // DECLARED `void` — `cType`'s error fallback is "void" too (KR-435)
    bool               _returnIsPlace = false;         // emitting a `ref T operator[]` body: `return e` -> `return &(place)`
    bool               _returnIsConstPlace = false;    // …and that place is `const ref T`: a read-only root may be returned
    std::string        _placeRetCType, _placeElemCType;  // …its C result `T*`/`T const*`, and the `T` it points at (KR-584)
    bool               _operatorReadsThisBody = false; // an operator's body that reads `this` as `const` (KR-579)
    bool               _formIndexBody = false;   // ...a `ref T operator[]` in a handle's read-only form, which R5 makes that
    std::string        _matchTargetCType;              // result C type of a value-producing `match` (set by the liftable site)
    std::unordered_map<const ASTNode*, std::string> _operandMatch;   // ...of one that is an operand (typeOperandMatch)
    void typeOperandMatch(const SharedExpression& operand, const std::string& literalType = std::string());
    void typeOperandMatches(int token, const SharedExpression& lhs, const SharedExpression& rhs);
    bool               _matchTargetConst = false;      // ...a `const` contract parameter, which its arms borrow to read (KR-590)
    std::string        _variantTargetType;             // target union instance for a generic-variant construction (Optional<int32>)
    // A1 — a value-producing variant ctor as a `match` SUBJECT (`match (Optional::Some(x))`). The instance
    // must be inferred + registered at DISCOVERY (so its struct emits), but that pass has no local types;
    // `_scanLocalTys` is a discovery-time name->type map (params + local decls of the fn being scanned) that
    // feeds the inference. The resolved instance's mangled name is stashed per-match for reuse at emit.
    std::map<std::string, SharedIdentifier> _scanLocalTys;
    std::map<MatchNode*, std::string>       _matchSubjInst;
    int                _tempCounter = 0;
    int                _matchCount = 0;   // Scope::PayloadAlias::match
    int                _parforSeq  = 0;   // monotonic id for parallel_for worker/arg/trampoline helper names (M6.3)
    // Temp-hoist buffer. An inline constructor in argument position materializes into an
    // ordinary local ("Cls __tmp; Cls__ctor(&__tmp, …);") pushed here and flushed by the enclosing
    // leaf statement BEFORE its own line — pure ISO C, no GNU statement-expression. `_hoistOK` gates
    // hoisting to the wired statement sites (expression-stmt / return / local-init); elsewhere an
    // inline ctor cleanly falls back to the existing rejection rather than emit a dangling temp.
    std::vector<std::string> _hoisted;
    bool                     _hoistOK = false;
    // `_scopes.size()` where a statement head that C makes a block of its own is emitted: a condition, an enum `match`
    // subject, a `foreach` operand.
    int                      _condScope = -1;
    void flushHoisted(int depth);
    void guardHoisted(const std::vector<std::string>& stmts, size_t l0, size_t l1, const std::string& runIf);
    size_t scopeLocalCount() const;
    // Emit an if/while/do/for condition with value-producing constructs allowed (they hoist a temp);
    // any hoisted temps are left in `_hoisted` for the caller to flush (empty => the fast path). A refusal points at
    // `line` when given, else at the condition's own.
    std::string emitCondition(SharedExpression cond, const char* what, int line = 0);
    int                _curLine = 0;                   // last source line seen (conditional-drop diagnostics)
    bool               _inUnsafe = false;             // the ENCLOSING FUNCTION is an `unsafe fn`
    // The body being emitted is a generic INSTANCE whose type arguments include a raw pointer
    // (`DynamicArray<UnsafePtr>`). Its raw-ness is the instantiator's — see rejectRawOutsideUnsafe.
    bool               _rawInstanceBody = false;
    // Templates an INSTANCE already reported a diagnostic for. The as-written probe skips them: their author
    // has errors in hand at those lines, and walking the template again would say each one twice. Once the
    // instances are clean, the probe reports what only it can see (checkTemplatesAsWritten).
    std::set<std::string> _templatesFaultedInInstance;
    static bool instArgsNameRaw(const std::vector<SharedIdentifier>& args);
    bool               _inNamedCtorBody = false;       // emitting a named `ctor` factory body (const fields of the built local are writable)
    bool               _ctorReturnsThis = false;       // emitting a ctor's `return` of what it built, the one place `give this` may be (KR-624)
    bool               _loweringBundle = false;        // lowering a `spawn`'s `ref` bundle: its window is the scope's, not a call's
    // KR-261. `_consumingThis`: emitting a `give fn`'s body, whose receiver is the method's to move (`give this`,
    // `give this.f`). `_consumeCall`/`_consumeClaimed`: the call `give` was written before, and whether the method
    // call path took it as a consuming call; an unclaimed one is refused where the call was emitted.
    bool               _consumingThis = false;
    const InvocationNode* _consumeCall = nullptr;
    bool               _consumeClaimed = false;
    bool isConsumingMethod(const MethodInfo* mi) const;
    bool               _inStaticMethod = false;        // emitting a `static` method body (no `self`/`this`)
    // A `ctor` names the value it is building with `this`, but a ctor is a static factory with no `self`
    // PARAMETER — so the storage is synthesized at ctor entry and `self` points at it. Set the moment the
    // body first mentions `this` (explicitly, or implicitly through a bare field name), which is what
    // decides whether that prologue is emitted at all: the field-default fill can CALL a field's `default`
    // ctor, so emitting it for a ctor that never names `this` would construct a whole object for nothing.
    bool               _ctorSelfUsed = false;

    void line(int srcLine);                          // emit a #line directive
    void indent(int depth);

    // Pre-pass
    // `@compileFor(FLAG)` conditional compilation: drop every top-level decl whose flag gate is
    // inactive (as if never written), and strip the `@compileFor` attribute from kept decls so no
    // downstream pass sees it. Runs at the top of `collectProgram`, before any collect pass.
    void pruneInactiveDecls(SharedCompilationUnit unit);
    bool compileForActive(const SharedAttributeList& attrs, int line);   // eval the gate (true = keep)
    void collectModuleVars(SharedCompilationUnit unit);
    void foldModuleConsts();
    void collectSignatures(SharedCompilationUnit unit);
    void collectInterfaces(SharedCompilationUnit unit);
    // `<T is This>` pins a parameter to the IMPLEMENTING type, so it means something only where an
    // implementer exists — a `type contract`. This is SEMANTIC, not syntactic: a grammar cannot see which
    // kind it is attached to, and making it a parse error would put tree-sitter permanently out of step
    // with the compiler (tools/check-treesitter.sh partitions on exactly that split).
    void rejectPinOutsideContract(SharedIdentifierList pins, SharedStringList params,
                                  const char* what, int line);
    void collectEnums(SharedCompilationUnit unit);
    ClassInfo buildVariantClassInfo(EnumDeclarationNode* ed, const std::string& name);   // tagged-union ClassInfo
    // Everything `@generate(...)` registers, for every subject that can carry it: a plain type, and a
    // generic INSTANCE (where the derive is conditional on the substituted fields). See its definition.
    // THE `@generate(...)` accept-list, and the "does it carry one at all?" question its callers ask
    // before any parsing has happened. See parseGenerateAttr for why there is exactly one of each.
    void parseGenerateAttr(const SharedAttribute& at, ClassInfo& ci, int line);
    bool hasGenerateAttr(const SharedAttributeList& attrs);
    void registerDerives(ClassInfo& ci, SharedIdentifier selfNode, int line);
    // Why an INSTANCE of a `@generate`d generic does not carry `bound`, as a clause to append to
    // whatever refused it (" — `@generate(Equatable)` on `Box<T>` holds for an instance whose every
    // field conforms, and field `v` (`Handle`) does not"). Empty when that is not the reason, so every
    // call site is one `+`. It exists because the derive is conditional and the condition is invisible
    // at the use site: without it the author is told to add the attribute they already wrote.
    std::string derivedUnmetNote(const std::string& cty, const std::string& bound);
    // KR-408: a derive on an extended root answers for every class of the hierarchy. The fields a class's body reads,
    // its ancestors' first, each with its C path from that class's `self` and its wire id (a default id is the field's
    // place in this list, so a leaf's ids follow its root's); the derived members that dispatch through the class
    // vtable; a slot's C return type and parameter list; a class's body for one; and the root's public member, which
    // calls the slot. emitDerivedDispatch answers whether it wrote the root's member.
    struct DerivedField { const FieldInfo* f; const ClassInfo* owner; std::string path; uint32_t id; };
    std::vector<DerivedField> derivedChainFields(const ClassInfo& ci) const;
    void checkDerivedLeafFields();
    std::vector<std::string> derivedSlotsOf(const ClassInfo& root) const;
    std::pair<std::string, std::string> derivedSlotSig(const ClassInfo& root, const std::string& member);
    void emitDerivedSlotBody(ClassInfo& ci, const ClassInfo& root, const std::string& member);
    void emitSerializeFields(ClassInfo& ci, const std::string& resC);   // a body's frame, fields and boundary
    bool emitDerivedDispatch(ClassInfo& ci, const std::string& member);
    bool derivedForLeaves(const ClassInfo& root, const std::string& itf) const;
    // A class's serde derive, its own or, for a leaf, its root's (the flags record the class that ASKED for a derive).
    bool serDerives(const ClassInfo& ci, bool write) const;
    // KR-408's one rule, for a class: under an extended root that derives serialization, a value's declared class does
    // not fix its concrete one, so each object is written with its class, `{"type":"Circle","value":{…}}`. The classes
    // a place of `x` may hold that read (`x` and each concrete class extending it); the frame's two ends, written and
    // read; a leaf's own reader and merge, registered once bases link; and the merge step of an `Owned<X>` box.
    bool serFramed(const ClassInfo& ci) const;
    bool serExtended(const ClassInfo& ci) const;   // the same, a graph's included: its inline nests carry the frame
    void emitGraphNestByClass(const std::string& X, const std::string& ptr, int depth,
                              const std::function<void(const std::string& K, const std::string& kp)>& each);
    std::vector<ClassInfo*> framedClassesUnder(const ClassInfo& x);
    void emitClassFrameWriteOpen(const ClassInfo& ci, int depth);
    void emitClassFrameReadOpen(const std::string& nameVar, int depth);
    void emitClassFrameReadClose(int depth, const std::string& resC, const std::string& cleanup);   // resC "": a graph's read
    void emitFramedDeserialize(ClassInfo& ci, const std::string& resC);
    void emitFramedMergeStep(ClassInfo& ci, const std::string& resC);
    void emitFramedOwnedDeserialize(ClassInfo& box, const std::string& pc, const std::string& resC);
    bool ownedBoxMerges(const ClassInfo& box);
    const ClassInfo* framedMergeRoot(const ClassInfo& k) const;   // the root whose derived merge answers for `k`
    void emitMergeWalk(ClassInfo& ci, const std::string& resC, const std::string& fname);
    void emitOwnedMergeStep(ClassInfo& box);
    void registerLeafReader(ClassInfo& leaf, const ClassInfo& root);
    // ...and the contract form: an `Owned<C>` over a contract (the runtime's `{obj, vtbl}`) is written with the class it
    // holds, chosen by its vtable, and read back by the class the frame names, over the program's implementors of `C`.
    std::vector<ClassInfo*> contractBoxImplementors(const std::string& c);
    void registerContractBoxSerde();
    void emitContractBoxSerde(bool protos);
    // The classes a handle of `x` may hold that a graph writes: `x` and each class extending it, concrete graph nodes
    // only; and the C test that a read type id is NOT one of them.
    std::vector<std::string> graphClassesUnder(const ClassInfo& x) const;
    std::string graphTidOutside(const ClassInfo& x, const std::string& tid) const;
    // A node's type id as a C expression over a pointer to it: the class's own, or, for a class extended by nodes, the
    // object's class read off its vptr (`X__kama_graphClassOf`). The resolver itself, per such class.
    std::string graphTidOf(const ClassInfo& x, const std::string& ptr) const;
    void emitGraphClassResolvers();
    void emitEnum(EnumInfo& ei);
    std::string enumKey(EnumDeclarationNode* ed);
    EnumInfo scalarEnumInfo(EnumDeclarationNode* ed, const std::string& name, const std::string& declFile);
    bool isEnum(const std::string& name) const { return _enums.count(name) != 0; }
    // A payload-less enum's member list and values, or nullptr. Members or not, it is always in `_enums`.
    EnumInfo* enumInfo(const std::string& name) {
        auto it = _enums.find(name);
        return it == _enums.end() ? nullptr : &it->second;
    }
    void collectClasses(SharedCompilationUnit unit);

    // Contract-conformance plumbing, shared by every path that grants a type a contract —
    // `type enum X implements C` and `type adapter <…> implements C`. That sharing is the whole reason
    // they are functions rather than an inline loop in `collectProgram`.
    //
    // A recorded conformance dispatches STATICALLY (it lands in `staticOnlyInterfaces`, so no fat-pointer
    // vtable is emitted for it). `isPrimitive` gates the serde-return collection scan: a primitive's
    // `Result<scalar, Owned<Error>>` monomorph only matters when serde is used.
    // `type enum E implements C { A, B; …members… }` — member ClassInfo, inject, record, check. Between
    // linkContracts() (needs contractMethods) and buildVtables().
    void collectEnumConformances(const std::vector<SharedCompilationUnit>& units);

    // `type adapter <…> implements C { … }` — contract conformance for a PRIMITIVE.
    SharedIdentifier intrinsicContract(AdapterNode* n) const;   // the one declared contract, or null
    // The members that serve ONE target: the block's shared bodies, with any `<…> { … }` section that
    // names this target overriding them method-for-method.
    SharedClassMemberDeclarationList intrinsicMembersFor(AdapterNode* n, SharedIdentifier target);
    void applyAdapter(AdapterNode* n);   // validate + inject, once per target
    // Every unit's adapters whose targets are all built-in scalars (`scalars`), or all the others.
    void applyAdapters(const std::vector<SharedCompilationUnit>& units, bool scalars);
    std::string implMethodCName(ClassInfo& tci, ClassMethodDeclarationNode* md);   // the minted symbol, not a re-derivation
    // An adapter operator's registered member, found from its declaration (the synthetic name is per target), and its
    // prototype / body — the operator half of the three implEmitsOf loops.
    MethodInfo* adapterOperatorOf(ClassInfo& tci, ClassOperatorDeclarationNode* od);
    // A template adapter's `when [T: C]` laid over its instance's argument, for the duration of its bodies.
    void overlayAdapterWhen(const SharedIdentifier& contractNode, const std::map<std::string, SharedIdentifier>& subst);
    // An adapter body applied to an instance over a raw pointer (`Optional<UnsafePtr<T>>`, which the prelude itself
    // instantiates) is exempt from the containment rule as a generic body over one is: the pointer is the instantiator's.
    bool implEmitIsRaw(const std::map<std::string, SharedIdentifier>& subst);
    std::string adapterOperatorProto(ClassInfo& tci, ClassOperatorDeclarationNode* od);
    void emitAdapterOperatorBody(ClassInfo& tci, ClassOperatorDeclarationNode* od);
    // The "…and package B claims it too" clause on a duplicate conformance; "" unless the two claims
    // genuinely come from different packages.
    // One (target, members) pair per thing an impl block contributes — a `type adapter` set gives one
    // per target. The three emission passes (prototypes, prelude bodies,
    // module bodies) all walk exactly this set, so they share it instead of re-deriving it three times.
    // One target's share of an adapter block: the ClassInfo its methods hang on, the members it gets, and —
    // for an instance of a generic TEMPLATE target (`type adapter <Optional> …`) — the substitution that binds
    // the template's parameters to that instance's arguments while its bodies are emitted.
    struct ImplEmit {
        ClassInfo* target;
        SharedClassMemberDeclarationList members;
        std::map<std::string, SharedIdentifier> subst;
        // A BUILT-IN target as written (`char`): its ClassInfo carries only the C type, which `char` shares with
        // `uint32`, so the body binds `This` to this node and `this` reads its kama type from it.
        SharedIdentifier targetNode;
        // A template adapter's contract as written, whose `when [T: C]` names C in its bodies (KR-370).
        SharedIdentifier contractNode;
        bool checkOnly = false;   // for a read-only form: its plain instance's share is its C (KR-532)
    };
    // A `type adapter` over a generic type, applied to each instance as it is registered: `exactArgs` set for
    // one instance (`DynamicArray<uint8>`), empty for every instance (`Optional`, narrowed by `when`).
    struct TemplateAdapter {
        AdapterNode* node = nullptr;
        SharedIdentifier   target;
        std::string        templateKey;
        std::string        exactInstance;   // the mangled instance an exact target names, "" for a template
        std::string        unitPath;
        NsCtx              ctx;
    };
    std::map<std::string, std::vector<TemplateAdapter>> _templateAdapters;   // template key -> adapters over it
    std::map<std::string, std::vector<ImplEmit>>        _adapterInstEmits;   // adapter unit -> instance shares
    void applyTemplateAdapter(const TemplateAdapter& ta, const std::string& inst, bool instanceWalked = false);
    void applyTemplateAdapters(const std::string& inst);
    std::string homeOfFile(const std::string& file);
    std::string homeDisplay(const std::string& home) const;
    bool adapterHomeOk(const std::string& contract, SharedIdentifier contractNode, int line);
    bool adapterTargetHomeOk(SharedIdentifier tgt, const std::string& targetFile, int line);
    void injectAdapterMethods(ClassInfo& tci, AdapterNode* n, SharedIdentifier tgt,
                              const std::string& contract, const std::string& shown);
    std::vector<ImplEmit> implEmitsOf(SharedCompilationUnit u);
    bool preludeAdapterGatedOff(const std::string& contractLeaf) const;   // a primitive conformance no program reaches
    void emitEnumMemberBodies(ClassInfo& eci, EnumDeclarationNode* ed);   // bodies of a `type enum`'s own methods
    void injectImplMethods(ClassInfo& tci, SharedClassMemberDeclarationList members,
                           const std::string& contract, const std::string& tkey, bool isPrimitive,
                           bool adapted = false);
    void applyBuiltinAdapterTarget(AdapterNode* n, SharedIdentifier tgt);
    std::string receiverObject(const std::string& emitted) const;
    std::string conformanceGateReason(const std::string& inst, const std::string& contract);
    void emitReaderVptr(ClassInfo& ci, const std::string& place, int depth);   // a reader builds without a ctor
    void emitReaderOptionalNone(ClassInfo& ci, const std::string& place, const std::set<const FieldInfo*>& filled);
    std::set<const FieldInfo*> serDeclaredValueFields(const ClassInfo& ci) const;
    void emitSerDeclaredValueFill(ClassInfo& ci, const std::string& place, const std::string& retC,
                                  const FillHook* filledHook = nullptr);
    void emitSerFieldReadPrologue(const DerivedField& df, size_t slot, const std::string& dst,
                                  const std::set<const FieldInfo*>& filled, int depth);
    std::string serMissingFieldTest(const std::vector<DerivedField>& rf);
    std::vector<size_t> serRequiredFields(const std::vector<DerivedField>& rf);
    // What a derived reader that FAILED drops: the fields that hold something — a declared value, or a key read in full —
    // field by field, never through the type's destructor body. `except` is the slot whose own read failed.
    std::string serDropHeld(const ClassInfo& ci, const std::vector<DerivedField>& rf,
                            const std::set<const FieldInfo*>& filled, int except, const std::string& reading = std::string());
    // The path a reader's failure names, picked at run time: the wire name of the first slot whose `cond` holds
    // (`kama_at == 2`, `!kama_seen[2]`), else "" — a C `string` expression over literals.
    std::string serPathChoice(const std::vector<std::pair<std::string, std::string>>& condAndName);
    // A reader's failure as an `Owned<Error>` holding `DeError.at(kind:, field:)` — an expression.
    std::string deUnknownCaseReturn(const ClassInfo& ci, const std::string& resC);
    std::string deUnknownCaseBox(const ClassInfo& ci);   // ...the error itself, which a graph's enum node keeps (KR-558)
    std::string deErrorBox(const std::string& kindExpr, const std::string& pathExpr);
    // `boxExpr` one level out (`DeError::inField`): a nested read's path gains this field's wire name.
    std::string deErrorInField(const std::string& boxExpr, const std::string& name);
    std::string contractBorrowOf(const std::string& iface, SharedExpression e, std::string val, bool hoisted,
                                 const std::string& what, int line, bool readOnly);
    // KR-534. A contract value borrows its object, and is judged as the borrow it is: made from a place and not
    // `const`, it writes that place, under every rule a `ref` argument answers to (checkConstWrite). A contract local
    // stands for the places it was made from, so a write through it is judged against them where it happens.
    void judgeContractBorrow(SharedExpression e, const std::string& iface, const std::string& via, int line, bool constantInPlace = false);
    void holdContractLocal(const std::string& name, SharedExpression from, bool rebind, int line, bool replace = false,
                           bool mayNotRun = false);
    void noteContractMoved(const std::vector<std::string>& place, const std::string& what, int line);
    const std::vector<std::pair<std::vector<std::string>, int>>* contractHeldOf(const std::string& name) const;
    mutable std::map<std::string, std::vector<std::pair<std::vector<std::string>, int>>> _contractLent;   // ...for a parameter, by its name
    std::vector<std::vector<std::string>> lentTo(SharedExpression e) const;
    std::vector<std::pair<std::vector<std::string>, std::string>> heldBeside(SharedExpression e,
        const std::vector<std::vector<std::string>>& ps, size_t own, bool byRef, bool contractArg) const;
    void writeLent(SharedExpression e, int line);
    void endContractsOf(const std::string& name, const std::string& what, int line);
    void bindContractsAhead(const StatementNode* loop);
    void bindContractsAgain(const std::vector<Scope::ContractRebind>& rebinds);
    std::string aheadNote(SharedExpression through, const std::vector<std::string>& p) const;
    std::string aheadNote(const std::string& local, const std::vector<std::string>& p) const;
    bool _bindingAhead = false;   // bindContractsAhead at work: what is bound is a binding the loop makes further down
    // A contract local a move left pointing at nothing, or a write that ended what it was bound from -> what, and the line
    // (checkNotMoved says so).
    struct ContractGone { std::string what; int line; bool written; };
    std::map<std::string, ContractGone> _contractGone;
    const ASTNode* _contractObjectRefused = nullptr;   // the object checkContractObject last refused a contract local
    void bindContractLocal(const std::string& name, SharedExpression from, bool rebind, bool replace = false);
    const std::vector<SharedExpression>* contractLocalPlaces(SharedExpression e);
    void contractBorrowPlaces(SharedExpression e, std::vector<SharedExpression>& out, bool constantInPlace = false);
    std::string _writeVia;   // ends a refusal made while a contract borrow is judged: what borrows, and the remedy
    bool methodTrackCaller(ClassMethodDeclarationNode* md, const std::string& cName);   // KR-179, every member kind
    MethodInfo enumMethodInfo(ClassMethodDeclarationNode* md, const std::string& tkey, const std::string& contract);
    std::vector<std::string> instanceInterfaces(const std::string& tmpl, const ClassInfo& ci, const std::string& mangled,
                                                const std::vector<std::string>& params,
                                                const std::vector<SharedIdentifier>& concrete);
    void checkEnumInstanceConformances(ClassInfo& inst, const std::string& tmpl);
    std::string missingContractMethod(const ClassInfo& ci, const std::string& contract, const InterfaceMethod& m);
    std::string missingMemberText(const ClassInfo& ci, const InterfaceMethod& m);
    bool isDerefHandle(const std::string& cls);
    bool operatorOperand(const std::string& cls);   // a user type, a contract value or a handle
    int _compoundToken = 0;                            // the compound being emitted through a user operator, else 0
    const ExpressionNode* _compoundTarget = nullptr;   // ...and its target   // implements `Deref<T>`/`DerefMut<T>`, a contract `T` included
    void rejectHandleOperand(const std::string& op, SharedExpression handle, const std::string& cls, bool unary, int line);
    static std::string operatorSpelling(const std::string& key);   // `kama_op_add__int32` -> `operator+`; "" otherwise
    static bool operatorReadsThis(const ClassOperatorDeclaratorNode* d, const MethodInfo* mi);   // KR-579
    std::string constRootNote(const std::string& root);   // why a root is const there, for a refusal (KR-579, KR-677)
    void rejectPlainCrossing(const SharedIdentifier& t, const char* where, const std::string& fname,
                             bool isExternFn, int line);
    void rejectPlainCrossingC(const std::string& cty, const char* where, const std::string& fname,
                              bool isExternFn, int line);   // ...once the C type is known
    std::string whenGateReason(const std::string& inst, const std::string& method);
    static const char* const kCompileForOnMember;
    bool _inferSawOpenArg = false;   // an inference argument is an inner generic call that failed (genericCallReturnNode)
    // file:line of a type argument refused at registration — its instance never exists, so a construction on the
    // same line has nothing to build and must not report that as a second, unrelated mistake.
    std::set<std::string> _refusedTypeArgSites;
    std::function<FileOwner(const std::string&)> _fileOwner;
    std::function<std::string(const std::string&, const std::string&, std::string&)> _externHeader;
    mutable std::unordered_map<std::string, FileOwner> _fileOwners;   // ...asked once a file
    FileOwner ownerOf(const std::string& path) const;
    bool isForeignFile(const std::string& path) const;
    struct InstSite { std::string file; int line = 0; std::string label; };
    std::map<std::string, InstSite> _instSites;   // instance mangled name -> the user site that instantiated it
    InstSite _attrSite;                           // active while a foreign template's instance is emitted
    std::string _registeringInst;                 // the generic type instance whose members are being scanned
    // A generic type instance is judged ONCE, when it is built: its conditional members and conformances, its
    // derives and its bound checks. So none is built before every fact those read is filed — the adapter table,
    // class `implements` (linkBases) and enum `implements` plus the generic-enum templates
    // (collectEnumConformances). collectProgram closes the gate at entry; a request made while it is closed is
    // queued with the caller's context and replayed, in order, by openInstances.
    struct PendingTypeInst {
        std::string tmpl; SharedIdentifierList args; NsCtx ctx; std::string unitPath, thisType; InstSite attrSite;
        std::map<std::string, SharedIdentifier> subst; std::map<std::string, ConstBinding> comptime;
    };
    bool _instancesOpen = true;
    std::vector<PendingTypeInst> _pendingTypeInsts;
    void openInstances();
    std::set<std::string> _boxingTemplates;       // templates that box a contract argument — see boxingTemplates
    bool _boxingTemplatesBuilt = false;           // read once the gate is open; collectProgram resets it
    const std::set<std::string>& boxingTemplates();
    void recordInstSite(const std::string& mangled, const std::string& templateKey,
                        const std::vector<SharedIdentifier>& args, int line);
    void attributeToInstSite(std::string& file, int& line, std::string& message) const;
    struct ScopedAttrSite {
        InstSite& slot; InstSite saved;
        ScopedAttrSite(CEmitter& e, const std::string& mangled, const std::string& templateFile)
            : slot(e._attrSite), saved(e._attrSite) {
            auto it = e._instSites.find(mangled);
            if (it != e._instSites.end() && e.isForeignFile(templateFile)) slot = it->second;
        }
        ~ScopedAttrSite() { slot = saved; }
    };
    void checkWhenParams(const SharedIdentifierList& whenParams, const SharedIdentifierList& whenBounds,
                         const SharedStringList& typeParams,
                         const std::string& owner, int line);
    // The impl must supply every method the contract requires.
    // `adapter`: the conformance is a `type adapter` block's, so each member must be one it wrote (under the contract's
    // key) — the target's own member of the same name is not the contract's (KR-370).
    void checkImplCompleteness(ClassInfo& tci, const std::string& contract,
                               const std::string& tkey, int line, bool adapter = false);
    // Resolve a parallel (names, AST nodes) interface list in place: qualify each name against the
    // current ns context, and mangle a generic contract to its specialized instance (Iterator ->
    // Iterator_int32) using the generic args that only survive on the node.
    void resolveInterfaceNames(std::vector<std::string>& names, SharedIdentifierList nodes);

    // Collections: discover used Coll<T> instantiations, register a synthetic
    // ClassInfo + CollectionInfo for each, and emit the C-template macro lines.
    void collectCollections(SharedCompilationUnit unit);
    void scanStmtForCollections(SharedStatement s);
    // The scopes a bare `spawn fiber` belongs to, found by that walk because it reaches every statement, one in a `match`
    // EXPRESSION's arm included: emitScope declares their fiber list before the body. The walk's enclosing scopes,
    // innermost last; null for a `parallel_for` body, whose spawns no outer scope owns.
    std::set<const ScopeNode*> _fiberScopes;
    std::vector<const ScopeNode*> _scanTaskScopes;
    void scanExprForCollections(SharedExpression e);
    void scanTypeForCollections(SharedIdentifier t);
    bool isCollectionType(SharedIdentifier t) const;
    std::string mangleElem(SharedIdentifier elem);
    void registerCollection(SharedIdentifier collType);
    void registerFixed(SharedIdentifier fixedType);   // InlineArray<T,N> — the comptime-sized value array
    void registerPlainTwin(const std::string& cName, SharedIdentifier type);
    void registerStorage(SharedIdentifier storageType);   // InlineStorage<T,N> — places for T, never constructed
    bool isStorageColl(const std::string& cls) const;
    std::string storageCopyRefusal(const std::string& cls);
    void registerSimd(SharedIdentifier simdType);     // Simd<T,N> — the lane batch (a `vector_size` typedef)
    // `v.shuffle(pattern: […])` / `a.blend(rhs:, pattern: […])` — folds the pattern to literal lane
    // indices and emits `__builtin_shufflevector`. Not an ordinary call: the indices must be integer
    // CONSTANT expressions, because the CPU encodes the permutation in the instruction.
    std::string emitSimdShuffle(const std::string& cls, const std::string& method,
                                const std::string& recvPtr, SharedArgumentList args, int srcLine);
    // Const generics: the compile-time integer value of a const argument/param expression (an
    // integer literal, or a const-param identifier bound in the current instantiation via _comptimeSubst).
    // false if not a resolvable const int; `foldType`, when asked, gets constFoldCType's answer for `e`, carried up the
    // recursion so a chain of N operations is typed in N steps (asking constFoldCType at each was quadratic).
    bool constValue(SharedExpression e, int64_t& out, std::string* foldType = nullptr);
    std::string constFoldCType(const SharedExpression& e);   // a leaf's C type for `constValue`'s fold, "lit", or "" (KR-357)
    // Bake a named compile-time size into a declared type, at COLLECT time, so a reader never has to
    // import the constant. See the definition for why it is not done at the read site.
    void bakeConstSizes(SharedIdentifier t, const SharedStringList& shadowed);
    bool constArgN(SharedIdentifier arg, int64_t& out);  // same, for a type-arg node (literal or bound param)
    bool scalarByteSize(SharedIdentifier type, int64_t& out);  // `sizeof(T)` for a fixed-width scalar T
    // The inclusive value range of a FIXED-WIDTH integral type. False for anything whose range this
    // compiler has no business asserting — a float, a class, and deliberately `usize`/`isize`, whose
    // width is the target's, not ours. Drives both the constant-cast check and `constValue`'s fold.
    bool primIntRange(SharedIdentifier type, int64_t& lo, int64_t& hi);
    // The same table, reached from a LOWERED C type — the four hand-off positions that hold no type node.
    // `primIntRange` routes through it, so the numbers live in one place.
    bool primIntRangeC(const std::string& cType, int64_t& lo, int64_t& hi);
    // The one message for a constant that provably does not fit its cast target. Two paths reach it:
    // the emit walk, and the const folder — a `comptime` constant is resolved only in the folder.
    void rejectConstCastOverflow(SharedIdentifier target, int64_t v, int64_t lo, int64_t hi, const ASTNode* at);
    void rejectConstSurrogate(int64_t v, const ASTNode* at);   // `cast<char>` of a constant surrogate (KR-441)
    // Their words, shared with the interpreter, which reports through ctFail (KR-506); and a float's.
    static std::string constCastOverflowText(const std::string& nm, const std::string& v, const std::string& lo,
                                             const std::string& hi);
    static std::string constSurrogateText(int64_t v);
    static std::string constFloatCastText(const std::string& nm, double v, const std::string& lo, const std::string& hi);
    bool rejectConstCastByValue(CastNode* v, const std::string& target);   // a float, or a 64-bit target (KR-506)
    bool constShapedOperand(ExpressionNode* e);
    // The RUNTIME half of the same rule: the checked C expression for a `cast<T>(x)` whose value is only
    // knowable at runtime, or "" when the conversion provably cannot fail. Gated on a numeric target, so
    // `cast<UnsafePtr<T>>` never reaches the check.
    std::string narrowCheck(const std::string& dstCType, SharedExpression value);
    // 5b-A. Is a folded constant PROVABLY outside its destination? The only answer that diagnoses; every
    // uncertainty is "no". `srcCType` is the SOURCE's lowered type and may be "" — it is what tells a
    // genuinely negative value apart from `constValue`'s int64 reinterpretation of a magnitude above
    // INT64_MAX, and "" means neither can be ruled out, so nothing is reported.
    bool constOutOfRange(const std::string& dstCType, int64_t v, const std::string& srcCType);
    void rejectUnrelatedTypes(const std::string& dstCType, SharedExpression value, const char* what, bool isInit, int line);
    // True when it refused, which is the value's one refusal: the conversion rule then says nothing (KR-757). The first
    // judges a value that folds, the second a `?:`'s arms and literal arithmetic too.
    bool refuseConstOutOfRange(const std::string& dstCType, SharedExpression value,
                               const char* what, bool isInit, int line);
    bool rejectConstOutOfRange(const std::string& dstCType, SharedExpression value,
                               const char* what, bool isInit, int line);
    // 5b-B. A hand-off position has a destination, so every `wideUnsuffixed` literal reachable from the
    // value it is about to emit is CLAIMED — the fits-check above judges whether it actually fits. One
    // that no hand-off ever claims is reported by `emitExpression`, which is what stops a literal's type
    // from following its magnitude. Recorded on the SIDE rather than on the node: the emit walk runs once
    // per instantiation and again for a build after an analyze, and mutating shared AST across those
    // passes would make the second one silent.
    void governWideLiterals(SharedExpression e);
    std::string moduleStaticCTypeRaw(SharedExpression e);   // a module static's type, NOT filtered by isClass
    std::set<const void*> _litGoverned;
    // An unsuffixed float literal is typed by its destination and by an operator's other operand, so next to
    // a `float32` it IS one — and must be spelled as a C `float`, or C's usual arithmetic conversions do the
    // operation in `double` (`x == 0.319` was always false). Each position that types a literal CLAIMS the float
    // literals of its literal subtree for the type it gives them, at that position and before the value is
    // emitted; a claim for any other type withdraws an earlier one, since a generic body's one node is emitted
    // once per instantiation. On the side, not on the node, for `_litGoverned`'s reason above.
    void claimFloatLiterals(SharedExpression e, const std::string& ctype, const char* what, bool isInit, int line);
    std::set<const void*> _float32Lits;
    // Arithmetic over literals that C's `int` would get wrong for its destination (KR-769): each node of it, to the type
    // it computes in. A part the folder answers is emitted as its value. On the side, and set again each time the
    // position is judged, for the reasons above; a `std::map`, since an emission in progress may add to it. Keyed by the
    // `ASTNode`, a virtual base: another pointer to the same node is another address.
    struct LiteralArith { std::string type; bool leaf = false, folded = false; int64_t value = 0; };
    std::map<const ASTNode*, LiteralArith> _literalArith;
    bool typeLiteralArith(SharedExpression e, std::string ctype, const char* what, bool isInit, int line);
    // M7 `comptime assert(cond:, msg:)` — one surface, two lowerings (see the block above its definition).
    void emitComptimeAssert(ComptimeAssertNode* a);
    void emitComptimeAssertsIn(const SharedClassMemberDeclarationList& members);   // the type-member form, under the live binding
    bool ctaNeedsCLowering(SharedExpression e);                // predicate turns on a layout fact kama can't fold
    bool ctaRenderC(SharedExpression e, std::string& out);     // -> a C constant expression for _Static_assert
    std::set<std::string> _staticAsserts;                      // emitted-text dedupe (a monomorph is re-walked)
    void rejectUnfoldableConstArg(const std::string& param, SharedIdentifier arg);  // a VALUE arg that won't fold
    std::set<const void*> _badConstArgs;   // arg nodes already reported — binding is re-run per discovery pass
    // Bind one instantiation's parameters: a const param binds a VALUE (+ its declared width) in
    // _comptimeSubst, every other param binds a type in _typeSubst. Clears both first — this IS the
    // binding, not an addition to one. `constTypes` is parallel to `params` (null = a type param).
    void bindInstParams(const SharedStringList& params, const SharedIdentifierList& constTypes,
                        const std::vector<SharedIdentifier>& args);
    // ADD a generic TYPE/enum instantiation's const params to _comptimeSubst. Additive on purpose: a
    // generic type keeps EVERY param in _typeSubst, which mangleElem hops through and deepSubstType /
    // argCarriesUnboundParam walk — moving const params out of it would break all three.
    void bindInstConstParams(const std::string& tmplKey, const std::vector<SharedIdentifier>& args);
    // The same values, folded and returned rather than bound: registerGenericTypeInst folds them at the USE site and
    // binds them for its own scans (KR-137). `report` refuses an argument that will not fold.
    std::map<std::string, ConstBinding> foldInstConstParams(const std::string& tmplKey,
                                                            const std::vector<SharedIdentifier>& args, bool report);
    // A bound const param spelled as a C VALUE — the integer cast to its declared type. The cast is
    // load-bearing: a bare `8` is a C `int`, so a `const F: uint32`/`int8` would promote and compare
    // differently from a real local of the type the author wrote. "" if `name` is not bound.
    std::string constParamCValue(const std::string& name);
    // A `Fixed<T,N>` intrinsic instance (a value-semantics collection). Its indexing/foreach reuse the
    // collection machinery, but it is carved out of ownership (never destructible, copies freely).
    bool isFixedColl(const std::string& cls) const;
    // An `InlineArray`'s kind follows its element. A PLAIN one holds values (copied bitwise, nothing to drop); an
    // OWNING one holds elements that own something, and owns them: it drops each, moves, and copies deeply.
    bool isPlainFixed(const std::string& cls) const;
    bool isOwningFixed(const std::string& cls) const;
    bool fixedCopyAllocates(const std::string& cls) const;   // does a deep copy of this owning InlineArray allocate
    void emitOwningFixedFuncs(const CollectionInfo& info, bool protosOnly);   // its __kama_dtor/__kama_copy/__kama_fillCopy(Into)
    bool ensureFixedEquals(const std::string& cName);                        // KR-215: `equals` when the element is Equatable
    void emitFixedEquals(const CollectionInfo& info, bool protosOnly);
    bool ensureFixedFormat(const std::string& cName);                        // KR-216: `format` when the element is Formattable
    void emitFixedFormat(const CollectionInfo& info, bool protosOnly);
    // One element copied as a statement: a handle retains, an owning value deep-copies, a plain value blits. At a use
    // site `atUseSite` routes through copyCall (which records the no-heap fact); in an emitted body it spells the call.
    std::string elemCopyStmt(const std::string& elemCls, const std::string& dst, const std::string& src, bool atUseSite);
    std::string arrayElemHandoff(const SharedExpression& el, const std::string& cls, int line);   // one `[…]` element of an owning array
    bool isSimdColl(const std::string& cls) const;
    bool isMaskColl(const std::string& cls) const;
    std::string emitArrayLiteral(ArrayLiteralNode* al, const std::string* into = nullptr);   // `[a,b,c]` / `[v; N]` -> a Fixed value
    static bool isFillLiteral(const ASTNode* n);           // `[v; N]` — the form `emitArrayLiteral(…, into)` writes in place
    void registerSmartPtr(CollKind kind, SharedIdentifier elem, const std::string& customName = "");   // Owned/Shared/Weak (customName: a library `Box<Contract>` routed here)
    void registerOptionalOfShared(SharedIdentifier elem);          // Optional<Shared<elem>> for Weak.tryUpgrade
    void registerOptionalOfName(const std::string& sharedName);    // Optional<sharedName> — a library `Rc_<elem>` partner
    void emitWeakTryUpgrade(const CollectionInfo& info);           // the tryUpgrade wrapper (builds the Optional)
    void emitStringFind(const CollectionInfo& info);
    void emitStringBytes(const CollectionInfo& info);              // string.bytes() -> View<const uint8>
    void emitStringIntoBytes(const CollectionInfo& info);          // give string.intoBytes() -> DynamicArray<uint8> (KR-273)
    void emitFixedView(const CollectionInfo& info);                // InlineArray<T,N>.view() -> View<T>               // `.find()` wrapper: kama_string__find_raw -> Optional<usize>
    static std::string ctrlRetain(const std::string& ctl, CollKind k);
    void emitSharedToWeakDowngrade(const CollectionInfo& info);    // a library `Rc<Shape>`'s downgrade() (Shared IFACE -> Weak partner)
    void registerBindable(SharedIdentifier elem);                  // BindableFunctionPtr<Sig>
    // The KAMA_*_DEFINE macros, split: typesOnly emits the struct typedefs (`_TYPE`,
    // before class struct bodies so a class may hold one BY VALUE); else the funcs
    // (`_FUNCS`, after class prototypes where element dtors are declared).
    void emitCollectionDefs(bool typesOnly);
    bool isIfaceAllocColl(const CollectionInfo& info) const;   // M11d: fat handle embeds `A alloc` by value
    void emitIfaceAllocType(const CollectionInfo& info);       // its TYPE, laid out after the allocator struct
    void emitIfaceAllocFuncs(CollectionInfo& info);            // its FUNCS, deferred past the allocator's protos
    // The drop + handle ops for a smart pointer over a CONTRACT, written as C rather than left to a runtime
    // macro so the no-heap call graph can read the slot call and the free inside them — see the definition.
    void emitIfaceHandleFuncs(CollectionInfo& info, bool alloc);
    // Can a `NAME` handle's drop dispatch anything? A `for value` contract admits only kinds that own
    // nothing, so its `kama_dtor` slot is NULL everywhere and the call is not emitted at all.
    bool ifaceDropCanDispatch(const std::string& iface) const;
    // If `ea` indexes a collection, fill coll/recvExpr/idx and return true. `pre`: statements the access must run first
    // where no statement may precede it (a loop condition): the collection reached, and held, before an index that acts.
    // The caller wraps its access in them (withPre). `preStmts`, when given, gets the same statements one by one, for a
    // store that hoists them ahead of its value.
    bool collectionElemAccess(ElementAccessNode* ea, std::string& coll, std::string& recvExpr, std::string& idx,
                              std::string& pre, std::vector<std::string>* preStmts = nullptr);
    // A C lvalue (a PLACE) for `e`. An indexed element is lowered through the bounds-checked
    // `NAME__at(self,i) -> T*` intrinsic (`(*NAME__at(&recv, i))`, recursing so `a[i][j]` chains),
    // or a user place-`operator[]` (`(*Class__op_index(&recv, i))`), so it can be a write target / a
    // `.field` receiver / a nested-index receiver. Anything else (a name, a member access, `this`) is
    // already an lvalue and falls through to emitExpression.
    std::string emitPlace(SharedExpression e);
    // Does `e` lower to a C rvalue, a value with no address (a by-value call, an operator result, a member
    // of one)? And the receiver of an index as a place: `e` itself, or the temporary holding its value.
    bool isCRvalue(SharedExpression e);
    std::string indexReceiverPlace(SharedExpression recv, const std::string& cls, int line, const std::string& field = "",
                                   bool call = false);   // `call`: `field` names a method called on a smart pointer
    // The user-defined place-returning `operator[]` on `cls` (or a base), else null.
    MethodInfo* userIndexOp(const std::string& cls);                 // either `operator[]`: the writable one first
    MethodInfo* indexOpOf(const std::string& cls, bool constTwin);   // `ref T operator[]`, or its `const ref` twin
    void refuseIndexPairMismatch(const ClassOperatorDeclaratorNode* d, const MethodInfo* twin, const std::string& where,
                                 int line);   // the two `operator[]`s agree (KR-579)
    bool indexParamIsInteger(const MethodInfo* op) const;   // an `operator[]` whose index is an integer (KR-674)
    bool indexValueC(SharedExpression ix, const std::string& dst, int line, std::string& c);   // an index's C (KR-674)
    bool intFits(const std::string& dst, const std::string& src) const;   // every `src` value is a `dst` one, here
    MethodInfo* pickIndexOp(ElementAccessNode* ea, bool written);    // the one `ea` calls (KR-579)
    // One outermost query of a place's constness (chainThroughConstPlace, pickIndexOp) answers each node of it once:
    // they ask each other down a chain of `[]`s, and a chain `n.kids[0].kids[0]…` grew tenfold a level. Nothing a query
    // reads changes while it runs, and the answers go when the outermost one returns.
    struct ConstQuery {
        CEmitter& e;
        explicit ConstQuery(CEmitter& e) : e(e) { ++e._constQueryDepth; }
        ~ConstQuery() { if (!--e._constQueryDepth) { e._pickMemo.clear(); e._constPlaceMemo.clear(); } }
    };
    int _constQueryDepth = 0;
    std::map<std::pair<const ElementAccessNode*, bool>, MethodInfo*> _pickMemo;
    std::map<const ASTNode*, bool> _constPlaceMemo;
    bool elementHoldsWritableHandle(ElementAccessNode* ea);          // ...the writable one on a writable receiver
    bool holdsTypedMutRawPtr(const std::string& ct, std::set<std::string>& seen);   // ...as R3 reads one
    std::map<std::string, bool> _elemHoldsHandle;                     // its answer, per element type
    MethodInfo* selectIndexOp(ElementAccessNode* ea);                // ...with `written` read off `_indexWrites`
    bool indexOnlyReads(ElementAccessNode* ea, const std::string& cls);   // one of std's buffers, and nothing is written there
    bool paramWrites(const ParamSig& p);                             // a `ref`/`out`/contract parameter not `const`   // a writable one, on a type std does not vouch for
    void markIndexWrite(SharedExpression e, bool reached = false);   // every `[]` on a written place's spine
    std::set<const ASTNode*> _indexWrites;                           // the `[]`s written where they stand (KR-579)
    std::set<const ASTNode*> _indexReached;                          // ...those of them on the way to an element only read
    // `foreach` over a user type via the iterator protocol (structural — direct monomorphized calls):
    // value = `iterator()`/`next() -> Optional<T>`; mutable (`ref`) = `iterMut()`/`hasNext()` + a
    // place-returning `next()`. A type that IS an iterator (has `next()`) is iterated directly.
    void emitForeachIterator(ForEachNode* fe, const std::string& container, int depth);
    // cType(typeNode) resolved in the type-substitution context of generic instance `inCls` (binds its
    // type args, like computeDestructible); plain cType for a non-generic class.
    std::string cTypeInInstance(const std::string& inCls, SharedIdentifier typeNode);
    std::string adapterMemberCType(const std::string& thisName, const MethodInfo& mi, SharedIdentifier t);
    // The scope a class's members were written in, entered for the lifetime of the object (cTypeInInstance).
    struct ScopedClassHome {
        CEmitter& e; NsCtx savedCtx; std::map<std::string, SharedIdentifier> savedSubst; std::string savedUnit;
        std::string savedThis;   // `This` at a type's home is that type, whether or not its scope is entered (KR-505)
        bool entered = false;
        ScopedClassHome(CEmitter& em, const std::string& cls);
        ~ScopedClassHome();
    };
    // An inherited field's type reads in the scope of the class that declares it, which may be another module's (KR-408);
    // a class's own field reads where the class's body already is, generic instance or not.
    struct FieldHome {
        std::unique_ptr<ScopedClassHome> h;
        FieldHome(CEmitter& e, const ClassInfo& ci, const DerivedField& df)
        { if (df.owner != &ci) h.reset(new ScopedClassHome(e, df.owner->name)); }
    };
    // The twin for what no type declares (a free function): the scope of the file that declared it. Not entered for the
    // prelude or a file not loaded.
    struct ScopedFileHome {
        CEmitter& e; NsCtx savedCtx; std::string savedUnit;
        bool entered = false;
        ScopedFileHome(CEmitter& em, const std::string& declFile);
        ~ScopedFileHome();
    };
    // The node-returning twin: deepSubstType(typeNode) under `inCls`'s type args, so a caller can scope
    // the binding to one resolution rather than hold it open across a construct.
    SharedIdentifier deepSubstInInstance(const std::string& inCls, SharedIdentifier typeNode);
    // A type `cls` declares (a field's, a method's return, a ctor's), substituted under its instance's arguments and made
    // absolute in the file that wrote it, so a caller in any file reads the same type (KR-477). `This` is `cls`.
    SharedIdentifier declaredTypeAtHome(const std::string& cls, SharedIdentifier typeNode);
    // `ea` indexes a value whose class defines a place-returning `operator[]` (not a built-in collection).
    bool indexesProgramOp(ElementAccessNode* ea);   // a program's own `operator[]`, not std's
    bool indexesUserOp(ElementAccessNode* ea);
    // `[]` on a declared type with no `operator[]`, or on a primitive: refused by name (true) rather than
    // taken for a raw pointer.
    bool refuseUnindexable(SharedExpression recv, ElementAccessNode* ea);
    // `[]` through a BARE raw pointer (`UnsafePtr`, `UnsafePtr<const void>`), which names no element: refused (true).
    bool refuseOpaqueElement(SharedExpression recv, ElementAccessNode* ea);

    // Deep-substitute a type node under the active _typeSubst: a bare param `T` -> its (already concrete)
    // binding; a nested generic `Rc<T>` -> `Rc<Counter>` (recurse into args). Keeps a generic arg that
    // carries a type-param from being stored raw in _typeSubst (a self-referential binding that loops
    // mangleElem) — the case a mutually-recursive generic type (`Rc`↔`RcWeak`→`Optional<Rc<T>>`) hits.
    SharedIdentifier deepSubstType(SharedIdentifier t);
    // What `This` names where `_typeSubst` does not bind it: the type whose declarations are being walked
    // (`_thisType`), else null. A type argument (`Optional<This>`) resolves to it as a bare `This` does (KR-505).
    SharedIdentifier selfInScope(const SharedIdentifier& t);
    // Rebind a (deep-substituted) type node so it resolves to the SAME C name in any namespace ctx:
    // a user class/enum/contract name is replaced by its use-site-resolved mangled name (qualifier
    // cleared), recursively for generic args. This lets a cross-module generic instance
    // (`std::memory::Owned<Counter>` used in another file) carry its concrete args through the
    // template's ctx without the arg's home mangle being stripped. Primitives/`UnsafePtr`/`This` pass through.
    SharedIdentifier absolutizeType(SharedIdentifier t);
    SharedIdentifier genericCallReturnNode(InvocationNode* iv, const std::string& k);   // a generic call's return type
    // Generic TYPES: discover `Box<Arg>` uses, build one specialized ClassInfo each, emit under subst.
    void scanTypeForGenericTypes(SharedIdentifier t);
    void registerGenericTypeInst(const std::string& tmpl, SharedIdentifierList args);
    // True iff EVERY type-param of a generic template carries a default — so it may be named BARE
    // (zero type args), like an all-defaulted `BitSet<A = GlobalAllocator>` written just `BitSet`.
    // Its defaults then fill in at genericTypeMangle / registerGenericTypeInst (empty args).
    bool allTypeParamsDefaulted(const std::string& tmpl) const;
    void registerIntrinsicViews();                  // late pass: InlineArray<T,N> gains view() + the Viewable grant; string gains bytes(), intoBytes()
    SharedIdentifier viewQualifiedNode(const std::string& tmplKey);   // "a__b__View" -> `a::b::View` node
    SharedIdentifier findMethodReturn(ClassInfo& ci, const std::string& member);   // one method's return type
    const std::string& viewTemplateKey();       // the stdlib `type view View<T>` template key (cached)
    // Why an intrinsic's stdlib-typed accessor is missing, when it is: "" unless `method` on `cls` is one that
    // registerIntrinsicViews would have added, had the program the `std::collections` type it returns.
    std::string missingStdTypeCause(const std::string& cls, const std::string& method);
    bool contractInstOf(const std::string& key, GenericTypeInst& out) const;   // `kama__Comparable_string` -> Comparable<string>
    std::map<std::string, GenericTypeInst> _contractInstSpelling;   // a conformance's instance, as resolveInterfaceNames minted it
    const std::string& viewTemplateKeyFor(const std::string& tail);   // identified by bare tail + `type view` shape
    std::map<std::string, std::string> _viewTmplKeys;   // tail -> key; present-and-"" once looked up and absent
    // True iff a (post-substitution) type arg still carries an UNBOUND type-parameter — a bare name resolving
    // to no known type (nor a primitive / UnsafePtr / usize / isize), recursing into nested generic args.
    // Guards registerGenericTypeInst and registerGenericContractInst against a generic FUNCTION's signature scanned
    // before instantiation. `contractArg` (the contract's guard): `This` is bound there, as a contract instance keeps it
    // standing until the implementer's vtable resolves it, and so is the generic instance whose registration mints it.
    bool argCarriesUnboundParam(const SharedIdentifier& a, bool contractArg = false);
    std::string genericTypeMangle(const std::string& tmpl, SharedIdentifierList args);  // `Pair<int32, string>`'s instanceName
    // instanceName over argument NODES, each spelled by mangleElem — the form most builders hold.
    std::string instanceOf(const std::string& tmpl, const std::vector<SharedIdentifier>& args);
    // Expand use-site type args into the full positional binding for a generic template: leading POSITIONAL
    // args in order, NAMED overrides (`A: T`) placed by param name, trailing gaps filled from `defaults`.
    // `full[i]`/`isDefault[i]` are index-aligned with `params` (a null `full[i]` = a required param left
    // unbound). Silent + best-effort — the registration path re-validates and reports precise errors.
    // The concrete binding of a generic TYPE's parameters at one use, after positionalizeGenericArgs: use-site
    // arguments resolved here, defaults under the template's home context, a comptime argument named by its number.
    // registerGenericTypeInst registers an instance under it and the layout walk measures one (genericInstBinding).
    std::vector<SharedIdentifier> concretizeGenericArgs(const std::string& tmpl, const std::vector<SharedIdentifier>& bound,
                                                        const std::vector<bool>& isDefault);
    bool genericInstBinding(const std::string& tmpl, SharedIdentifierList args, std::map<std::string, SharedIdentifier>& bind);
    void positionalizeGenericArgs(const std::vector<std::string>& params,
                                  const std::vector<SharedIdentifier>& defaults,
                                  SharedIdentifierList args,
                                  std::vector<SharedIdentifier>& full,
                                  std::vector<bool>& isDefault);
    // Reports a precise error (returns false) for a malformed use-site type-arg list; true when well-formed.
    bool validateGenericArgs(const std::string& tmpl, const char* kind,
                             const std::vector<std::string>& params, SharedIdentifierList args,
                             const std::vector<SharedIdentifier>& bound, int line);
    void emitGenericTypeInst(const GenericTypeInst& gi, int phase);   // 0=struct typedef, 1=protos, 2=vtables + bodies, 3=bodies

    // KR-767 — a generic instance's body, any type's table for a contract, and every body of a unit of std's or of a fetched
    // package's, is written once something names it. An
    // instance is declared whole and its bodies wait (holdInst) while the program's own are written. Each finished text is
    // then read for the names still waiting (readNames), and what it names is written and read in turn (writeReachedBodies).
    // Reading the C misses no way of naming a function, where a hook at each call site could. A body goes to a text of its
    // own and comes out in the place it always had (withHeldBodies).
    struct HeldInst {
        const GenericInst*       fn = nullptr;     // a generic function's instance, or
        const GenericTypeInst*   type = nullptr;   // a generic type's, or
        ClassInfo*               tables = nullptr; // a type that is no instance, whose tables alone wait, or
        std::function<void()>    bodies;           // one declaration's bodies in `source`, a unit writtenWhenNamed takes
        const CompilationUnit*   source = nullptr;
        std::string              sourcePath;       // ...and what `#line` calls it
        bool                     homed = false;    // the home unit holds it (KR-420), not the header
        bool                     inHeader = false; // `static`, as what the header copies into every unit is
        int                      unit = -1;        // the unit whose text it stands in, -1 the header
        size_t                   at = 0;           // where in that text its bodies go
        bool                     due = false;      // a body of it was named since it was last walked
        std::vector<std::string> texts;            // of its bodies, in the order they are walked
    };
    enum class BodyState : char { Waiting, Named, Written };
    struct HeldBodyInfo { size_t inst = 0; BodyState state = BodyState::Waiting; };
    std::vector<HeldInst>                         _heldInsts;
    std::unordered_map<std::string, HeldBodyInfo> _heldBodies;     // every body that waits or waited, by C name
    std::vector<size_t>                           _dueInsts;
    std::unordered_map<std::string, std::vector<std::string>> _heldForms;   // a plain body -> its read-only forms' (KR-532)
    std::string                                   _droppedC;       // what was checked and dropped (DiscardC): read for names too
    HeldInst*                                     _held = nullptr;  // the instance being walked; null: a body is written where it stands
    size_t                                        _heldAt = 0;      // the next body's place in it
    // May the body `cName` be written now? Always, outside a held instance. In one, once: when a finished text has named it.
    // `root`: no text will, so it is named as it is met.
    bool bodyReached(const std::string& cName, bool root = false);
    void noteNamed(const std::string& cName);
    void readNames(const std::string& text, size_t from = 0);
    // One body of an instance. False where the body is not to be written now; else, in a held instance, its text's own
    // stream for this scope, read for names at its end.
    struct HeldBody {
        CEmitter& e; HeldInst* inst; size_t slot = 0; bool write; std::ostream* savedOut = nullptr;
        std::unique_ptr<std::ostringstream> text;
        std::unique_ptr<FactSink> sink;   // an allocation is filed under the function of this text it stands in
        size_t facts = 0;                 // ...where one was recorded since
        HeldBody(CEmitter& em, const std::string& cName, bool root = false);
        ~HeldBody();
        explicit operator bool() const { return write; }
    };
    bool isRootBody(const SharedAttributeList& attrs) const;   // reached by something no C text shows
    void holdInst(const GenericInst* fn, const GenericTypeInst* type, ClassInfo* tables = nullptr);
    void hold(HeldInst h);
    struct ModuleText;
    void walkHeld(HeldInst& h, std::vector<ModuleText>& mods);
    // Is a body declared in `declFile` written only once something names it, though it is no generic's?
    bool writtenWhenNamed(const std::string& declFile) const;
    void writeReachedBodies(const std::string& headerAhead, const std::string& headerBodies, std::vector<ModuleText>& mods);
    std::string withHeldBodies(const std::string& text, int unit) const;
    int _heldUnit = -1, _unitsHeld = 0;                            // the unit being written, -1 the header; how many so far
    // Each table's declaration ahead of the header's bodies, and where they go: only a table that was written is declared.
    // A `static const V T;` nothing completes is a table of zeros, so a use this missed would crash instead of not building.
    std::vector<std::pair<std::string, std::string>> _tableDecls;
    size_t _tableDeclsAt = 0;
    std::string finishedHeader(const std::ostringstream& text);

    // Generic CONTRACTS: discover `Iterator<int32>` uses, build one specialized InterfaceInfo each
    // (registered in _interfaces so the vtable-emit loop picks it up), emit under subst.
    void scanTypeForGenericContracts(SharedIdentifier t);
    // The emit-time authority: the conformance key when `e` is a primitive declaring contract `ct`, else "".
    std::string primWidenKey(SharedExpression e, const std::string& ct);
    std::string intrinsicContractVtbl(const std::string& key, const std::string& cn);
    std::string contractVtblOf(const std::string& concrete, const std::string& iface);
    std::string renderIntrinsicContractVtbl(const std::string& key, const std::string& cn);
    std::string selfArg(const std::string& ct, const std::string& place);
    // `Fn(self` for contract method `meth` on the value at `place`: the owner's body when a leaf inherits it (KR-406).
    std::string fieldMethodCall(const std::string& ct, const std::string& meth, const std::string& place);
    const ClassInfo* _deriveHost = nullptr;   // the type whose derived body is being written
    int deriveRegion(const std::string& derive, const std::string& callee, const std::string& shown, const std::string& fix);
    std::string deriveHold(const std::string& derive, const std::string& ct, const std::string& meth, const std::string& access,
                           const std::string& call);
    std::string fieldMethodPeerCast(const std::string& ct, const std::string& meth);
    std::string constantTempCType(SharedExpression e);
    std::string scalarSlotThunk(const std::string& key, const std::string& cn, const std::string& m);
    void        emitScalarSlotThunks(ClassInfo& ci, InterfaceInfo& ii, const std::string& key);
    void registerGenericContractInst(const std::string& tmpl, SharedIdentifierList args);
    // A contract's method-prototype list, from _interfaces (concrete/instance) or _genericContracts
    // (a template). Bound-checking matches by method NAME, which is type-parameter-independent, so it
    // reads either table through this one accessor. Returns nullptr for an unknown name.
    const std::vector<InterfaceMethod>* contractMethods(const std::string& name);
    // A resolved contract's `for`-clause mask. Same two-table shape as contractMethods(), and for the
    // same reason: a generic contract's INSTANCE is minted lazily, so a lookup can run before the mint
    // and has to reach the template. A MANGLED instance name (`Real_double`) is a key in neither table
    // until then, hence `tmplHint` — the pre-mangle base the caller already has. 0 = not kind-gated.
    unsigned implKindsOf(const std::string& contract, const std::string& tmplHint = std::string());
    // If `cls` implements the prelude `Deref<T>` contract, the pointee class `T` (auto-deref target);
    // "" otherwise. Nominal — the `implements Deref<T>` is the opt-in gate. Inert when no Deref is in scope.
    std::string derefTarget(const std::string& cls);
    // Placement `new(allocator: a) T(...)`: the allocator arg's {C expression, allocator class}, or {"",""}
    // for a bare `new`. Diagnoses a missing/ill-typed `allocator:` slot. `emit` gates side-effecting emission
    // of the expression (false = just resolve the class, for a pre-flight check).
    std::pair<std::string,std::string> placementAllocator(ObjectCreationNode* oc, int line, bool emit);
    // Does this `new` reach the system heap, or storage the program already owns? The no-heap gate asks
    // before refusing the verb — see the definition for why the verb was the wrong question.
    bool newDrawsFromHeap(ObjectCreationNode* oc) const;
    std::string bareNewRefusal(const std::string& boxAlloc, const std::string& verb, const std::string& what);
    // The allocator type-arg of an `Owned<T, A>` box instance (its last generic arg); "" if `ty` is not an
    // `Owned` instance. Used to reject a bare `new` into a STATEFUL-allocator box (which would leak — the
    // block is malloc'd but the box's no-op `deallocate` never frees it).
    std::string boxAllocatorArg(const std::string& ty);
    // Validate a `new [(allocator: a)]` into an intrinsic INTERFACE box `ty` (M11d) and report whether the
    // allocator-aware emission path applies (the box's `allocType` is a stateful, non-Global allocator).
    // Rejects a stateful box built with a bare `new`, or a placement whose handle type != the box's declared
    // `A`. Pre-flight only (placementAllocator with emit=false) — the caller re-runs it with emit=true.
    bool ifaceNewAllocator(const std::string& ty, ObjectCreationNode* oc, int line,
                           const char* verb = "new");   // `try new` wants its own spelling in the advice
    // If `cls` implements the prelude `HeapOwner<T>` contract, the owned element `T` (so `new T(args)` can
    // placement-construct into `cls` via its `adopt(UnsafePtr<T>)`); "" otherwise. Inert when no HeapOwner in scope.
    std::string heapOwnerTarget(const std::string& cls);
    std::string newBoxed(const std::string& cls, const std::string& built);   // ...as a `new` builds it: never a read-only form
    std::string builtType(const std::string& c) const;
    // KR-399, the one-block layout (kama_head_offset): the C type of the header a box keeps before its object — the
    // `H` of `HeapHeader<H>`, `kama_ctrl` for a runtime `Shared<I>` — or "" for a box whose block is the object alone.
    std::string boxHeaderC(const std::string& box);
    // What `new` asks the allocator for, `bytes, align`, to box a `C` into `box` (layoutOf(C) when it has no header);
    // and the object's address in the block `block` evaluates to (a failed draw stays NULL).
    std::string boxLayout(const std::string& box, const std::string& C);
    std::string boxPlace(const std::string& box, const std::string& C, const std::string& block);
    // RAII: while emitting a generic-contract instance's vtbl / a class's impl-vtable for it, bind
    // T->concrete (and its home ctx) so the `T`-typed method sigs resolve — a no-op for a plain
    // contract. Mirrors emitGenericTypeInst's subst bind; nested so it can touch CEmitter's privates.
    struct ContractSubst {
        CEmitter& e; NsCtx savedCtx; std::map<std::string, SharedIdentifier> savedSubst; bool active;
        ContractSubst(CEmitter& e_, const InterfaceInfo& ii);
        ~ContractSubst();
    };

    // Generics: discover reachable generic-function instantiations, infer their
    // type args from call-site arguments, and emit one specialized `static` C function each.
    void collectGenericInsts(SharedCompilationUnit unit);
    void scanStmtForGenerics(SharedStatement s, std::map<std::string, SharedIdentifier>& localTys);
    void scanExprForGenerics(SharedExpression e, std::map<std::string, SharedIdentifier>& localTys);
    // The concrete type node of an argument expression ("" cases return null): literals map to
    // their builtin kind; identifiers resolve through `localTys` (declared types in scope).
    SharedIdentifier exprTypeNode(SharedExpression e, std::map<std::string, SharedIdentifier>& localTys);
    SharedIdentifier exprTypeNodeImpl(SharedExpression e, std::map<std::string, SharedIdentifier>& localTys);
    bool scanPlaceIsConst(SharedExpression e, std::map<std::string, SharedIdentifier>& localTys);
    void bindScanName(std::map<std::string, SharedIdentifier>& tys, const std::string& name, SharedIdentifier type, bool isConst);
    void seedParamTypes(const SharedParameterList& params, std::map<std::string, SharedIdentifier>& lt);
    SharedIdentifier readOnlyOfTwo(const SharedIdentifier& a, const SharedIdentifier& b);
    bool _scanByValue = false;     // the expression typed for inference is handed over by value (exprTypeNode)
    bool _scanThisConst = false;   // the body discovery walks is a `const fn`'s (visitBody)
    // The type `this` is while discovery walks a member body (a class's `_classes` key, an instance's
    // mangled name); "" in a free function. `localTys` cannot carry it — `this` is not a name.
    std::string _scanThisCls;
    // A1: infer the concrete generic-variant instance of a value-producing variant ctor used as a `match`
    // subject (`Optional::Some(x)` -> the `Optional<int32>` instance node), binding each bare-type-param
    // payload field via `exprTypeNode(arg, localTys)`. `reg` registers the instance (discovery only). Returns
    // null when the callee isn't a `Type::Variant(args)` or a param can't be inferred (falls back to the error).
    SharedIdentifier inferInlineVariantInstance(InvocationNode* inv,
                                                std::map<std::string, SharedIdentifier>& localTys, bool reg);
    // The mangled tagged-union type of a value-producing `match` SUBJECT that is an inline variant ctor,
    // OR a variant-producing ternary / nested `match` over such ctors — resolved (and its instances
    // registered) at discovery so emitMatchSwitch, which can't re-infer it, has the subject's class. "" if none.
    std::string inferMatchSubjInst(SharedExpression subj);
    SharedIdentifier primTypeNode(int builtInVal);          // cached synthesized primitive type node
    bool isConcreteTypeArg(SharedIdentifier t);             // a primitive/class/enum/collection (not a bare type-param)
    // Unify a generic call's args against the template's params -> a deduped instantiation.
    // `seed` pre-binds the parameters a use site wrote explicitly, so the rest can still be inferred;
    // null means infer everything. See explicitGenericInst for who seeds and why.
    bool bindGenericArg(const std::string& pty, const std::string& pname, SharedExpression arg,
                        std::map<std::string, SharedIdentifier>& localTys,
                        std::map<std::string, SharedIdentifier>& bind, int line);
    bool inferGenericInst(FunctionDeclarationNode* tmpl, const std::string& key, SharedArgumentList args,
                          std::map<std::string, SharedIdentifier>& localTys, int line, GenericInst& out,
                          const std::map<std::string, SharedIdentifier>* seed = nullptr);
    // Turbofish and/or `#(…)`: bind a generic function's params from what the use site wrote explicitly
    // (bypassing argument inference — reaches return-only generics inference can't). Arity + bounds are
    // checked PER GROUP, and an omitted-but-inferable group falls through to inferGenericInst.
    // `nTypeArgs` is the callee name's group split (-1 = synthesized, i.e. every slot written).
    bool explicitGenericInst(FunctionDeclarationNode* tmpl, const std::string& key, SharedIdentifierList typeArgs,
                             int nTypeArgs, SharedArgumentList callArgs,
                             std::map<std::string, SharedIdentifier>* localTys, int line, GenericInst& out);
    void emitGenericInst(const GenericInst& gi, bool prototypeOnly);
    void registerInstColls();   // MCU 6b-1: register const-param-derived collection sizes (`InlineArray<T,(N+1)>`)
    void scanFnInst(FunctionDeclarationNode* tmpl);      // the generic calls in one generic function body, under the binding in force
    void scanTypeInst(const std::string& mangled);       // ...and in one generic type instance's member bodies
    void registerInstGenerics(); // discover generic-fn calls inside a generic TYPE's members (per instantiation)

    // Smart pointers (Owned, Shared). If `cls` is a smart-pointer type,
    // rewrite `cls` -> pointee T and `recvExpr` -> "(recv).ptr" (a T*) (auto-deref).
    bool derefSmartPtr(std::string& cls, std::string& recvExpr);
    bool isSmartPtrClass(const std::string& cls) const;  // Owned_T or Shared_T
    bool isBindableClass(const std::string& cls) const;  // BindableFunctionPtr_Sig
    CollKind smartKind(const std::string& cls) const;    // Owned/Shared (precond: isSmartPtrClass)
    std::string sharedPointeeClass(const std::string& cls);   // pointee C class of a `Shared<X>`, "" otherwise
    std::string ownedPointeeClass(const std::string& cls);    // pointee C class of an `Owned<X>`, "" otherwise
    bool isSmartPtrExpr(SharedExpression e);             // e's static class is a smart pointer
    bool isSmartPtrLValue(SharedExpression e);           // e is a bare identifier of smart-ptr type
    // A NAMED value you can hand off (variable / field / element / base member),
    // as opposed to a FRESH rvalue (a `new`/constructor/call result/literal). A marker
    // (`give`/`copy`) rides a named value; a fresh rvalue is consumed in place, never marked.
    bool isNamedValue(ASTNode* e);
    bool isTextConstant(IdentifierNode* id);   // a `comptime string`, read as its literal (KR-599)
    // The type a qualified name's head names, given what it resolved to in reach: a type parameter's (`T::NAME`) is
    // the type bound to it, as a static call's head is (KR-599).
    std::string boundHeadType(const IdentifierNode* id, const std::string& resolved);
    std::string qualifiedOwner(const IdentifierNode* id);   // boundHeadType of the head as resolved in reach
    // A ternary over a type that owns something (a `string`, a collection, a handle, a destructible
    // `resource` or enum) chooses between VALUES OTHERS OWN when an arm names one. Lowered as a C `?:` it was a
    // bitwise copy of the chosen value, which the copy's consumer then dropped as its own: a double free in
    // safe code (`string z = f ? x : y;`). So it is one of two things. In a by-value hand-off it is a
    // hand-off per arm (noteHandoffValue registers it; ternaryArmHandoff spells each arm). Anywhere else it
    // is a PLACE, `(*(c ? &a : &b))`, borrowed like a name: isNamedValue answers true for it.
    std::set<const ASTNode*> _handoffTernaries;
    void noteHandoffValue(const SharedExpression& e);
    bool ternaryOwns(const std::string& cls);
    std::string ternaryClass(TernaryExpressionNode* t);
    enum class ArmClash { None, Types, Literal, Range };      // why two arms are not one type (KR-724)
    ArmClash    armClash(TernaryExpressionNode* t, std::string& lt, std::string& rt);
    bool        refuseMixedArms(TernaryExpressionNode* t);
    bool        mixedArmsRefused(const std::string& dstCType, TernaryExpressionNode* t);
    std::string ternaryJoin(const std::string& c, const std::string& d);   // the one type two arms yield, or ""
    std::string ternaryArmHandoff(const SharedExpression& arm, const std::string& cls, int line);
    std::string ternaryArmPlace(const SharedExpression& arm, const std::string& cls, int line);
    // The address of a place; of a `?:`, the choice between its arms' addresses, each arm's statements on its own path
    // and each arm an `elemT` (or a class derived from it, cast to `ptrT`). `yields` ends the sentence a mismatch reads.
    bool refuseMatchReceiver(SharedExpression recv, const std::string& use, int line);   // KR-590
    std::string placeAddress(const SharedExpression& e, const std::string& elemT, const std::string& ptrT,
                             const std::string& yields, int line, bool inTernary = false);
    // A contract value BORROWS its object (a fat pointer), so it's second-class —
    // it can't be stored beyond the call that made it (it would dangle). Reject a bare
    // contract in a stored/returned position; own the object instead (`Shared<I>`).
    // `whereClause` completes "it can't be ___" (e.g. "stored in a field").
    // Reject a non-escaping borrow in a storage position. Contracts are always rejected; a `type view`
    // is rejected only when `alsoView` (the FIELD site) — a view MAY be returned (checked per-ReturnNode).
    void rejectStoredInterface(SharedIdentifier ty, const char* whereClause, int line, bool alsoView = false);
    void rejectMintProtocolValue(SharedIdentifier ty, const char* what, int line);   // a `@viewable` contract is not a value
    std::string noteHandleGive(SharedExpression e);   // a `give` of a runtime handle is a move (KR-625); its entry's clear
    std::string smartPtrInvalidate(const std::string& expr, CollKind kind, bool ifaceElem = false);  // null the dtor's guard field
    std::string moveNullStmt(const std::string& cls, const std::string& expr) const;   // the moved-FROM intrinsic's reset, by shape
    // THE conversion into a handle, asked by every by-value position a value meets a handle type at — a local, an
    // assignment, a `return`, a `match` arm, a field initializer, an argument, a variant payload. Three of them:
    //   Box             a value whose type implements the contract — a primitive, a `string`, an enum, a `value`, a
    //                   `resource` — into `Owned<C>`/`Shared<C>` (`Owned<Error> e = DeError.make(…)`): heap-copied in,
    //                   with its `__kama_as_C` vtable;
    //   ContractUpcast  a library `Owned<T>`/`Shared<T>` into the contract handle of the same kind (`Shared<Shape>
    //                   s = sq;`) — the Liskov "is a": the same pointee, fattened with `T__kama_as_C`;
    //   BaseUpcast      a library `Owned<Derived>`/`Shared<Derived>` into one over a base (`Owned<Shape> s = sq;`).
    // `Ternary`: a `?:` whose arm needs one of them; each arm converts on its own path.
    // Each position used to carry its own subset, so a `return`, an argument and an assignment reached clang for
    // most of them ("assigning to 'Owned_Error' from incompatible type"), and only a variant payload boxed an enum.
    //   RefineUpcast    a contract handle into the handle of a contract it refines (`Owned<Animated>` into
    //                   `Owned<Drawable>`, KR-133): the same object, the parent vtable read out of its own.
    enum class IntoHandle { None, Box, ContractUpcast, BaseUpcast, RefineUpcast, Ternary };
    IntoHandle intoHandleKind(const std::string& dstC, SharedExpression src);
    // The converted value — an expression of type `dstC` (an upcast hoists the statements that build it). Hand-offs
    // follow the by-value matrix: `give` moves, `copy` duplicates, bare follows the source type's own default.
    std::string emitIntoHandle(const std::string& dstC, SharedExpression src, int handoff, int line);
    std::string boxSourceClass(SharedExpression src);   // the user class a Box source is ("" if none)
    // One arm of a `?:` that lands in a handle, converted on its own path — refused where that would move a named
    // value on one path and leave it live on the other (ternaryArmHandoff's rule).
    std::string intoHandleArm(const std::string& dstC, const SharedExpression& arm, int line);
    // `(H){ .kama_obj = <a heap copy of val>, .kama_vtbl = &vtbl [, .kama_ctrl] }` — a value of C type `cty` boxed into
    // the handle `dstC`. An expression, so it needs no statement slot: a `?:` arm and a derived reader both use it.
    std::string boxValueExpr(const std::string& dstC, const std::string& cty, const std::string& vtbl,
                             const std::string& val, int line);
    std::string _intoHandleDst;   // the handle a `?:` being emitted lands in — its arms convert into it
    // The pointee class of an owning handle — a library `Shared`/`Owned`/`Weak` or an intrinsic
    // contract handle; "" if `cls` isn't an owning handle.
    std::string ownerElem(const std::string& cls);
    // Both sides are owning handles over DIFFERENT elements, but it isn't a valid upcast (the
    // element isn't an `is a`, or the kinds differ) — used to give a clean diagnostic instead of
    // the misleading collection-hand-off message.
    bool isSmartPtrHandoffMismatch(const std::string& dstTy, SharedExpression src);
    bool rejectHandleKindMismatch(const std::string& dstCType, SharedExpression value, const char* what, int line);
    void refuseHandleMismatch(const std::string& dstCType, SharedExpression value, const char* what, int line);
    void emitRefusedValue(SharedExpression value, const std::string& dstCType, int depth);
    // A move-only VALUE — a destructible class value that isn't a smart-ptr/collection/
    // extern struct. It MOVES on hand-off (its dtor is suppressed) and is never silently copied.
    bool isMoveOnlyValue(const std::string& cls) const;
    bool ownsByValue(const std::string& cls) const;   // move-only resource OR heap-owning collection/string (a by-value OWNING slot)
    // A move-only VALUE that opted into `Copyable` (a public nullary `copy` returning its
    // own type). Its presence makes the give/copy marker mandatory: bare hand-off = error, `copy`
    // deep-copies via copy(), `give` moves.
    bool isCopyable(const std::string& cls) const;
    std::string pinnedInstanceName(const std::string& bare, const std::string& t) const;
    // The name a COMPILER-SYNTHESIZED conformance must record — `pinnedInstanceName`, plus minting the
    // instance, since there is no `implements` clause to drive the usual path. See its definition.
    std::string synthConformanceName(const std::string& bare, const std::string& typeName);
    bool satisfiesBound(const std::string& t, const std::string& bound) const;   // does concrete C-type `t` satisfy contract `bound`? (Copyable: value/primitive yes, resource iff it implements it)
    void markMoved(const std::string& cVar);                // state -> Moved
    void checkNotMoved(const std::string& cVar, int line);  // reject a use of a moved local
    // Move-state KEY for a drop-before-assign LHS: an unqualified local -> its name; a single-level
    // `local.field` member access -> "local.field"; anything else -> "". Lets the field-first-write
    // "release the old value" skip a not-yet-live (freshly zero-inited) move-only-value field slot.
    std::string lvalueMoveKey(SharedExpression lhs) const;
    // The source of a move hand-off: a bare move-only local -> its name (caller marks it moved);
    // a field/element/base member -> reject (moving out would leave the owner moved-from).
    std::string moveOnlySource(SharedExpression e, int line);
    // Reject a `give` whose source is an owning binding of a BORROWING `match (x)` arm (it aliases the
    // still-owned subject → double free). Returns true (and emits a hard error) when it fires.
    bool giveOfBorrowedBinding(SharedExpression e, int line);
    // Dispatch `recv.method(args)` on a smart-pointer receiver: an intrinsic
    // (lock/expired/valid) on the pointer itself, else auto-deref to the pointee.
    std::string emitSmartPtrCall(const std::string& cls, const std::string& recvExpr,
                                 const std::string& method, SharedArgumentList args, int srcLine,
                                 const IdentifierNode* site = nullptr, SharedExpression recvAst = nullptr);

    void linkBases();
    // Merge each contract's refined-parent methods (`type contract A implements B`) into its own `methods`
    // (transitive, cycle-safe), so a refining contract's vtable/conformance/dispatch include the parent slots.
    void linkContracts();
    // A contract's refinement is part of what its implementers implement: `Sprite implements Animated`, where
    // `Animated implements Drawable`, implements `Drawable` too — a bound, a vtable, a contract value (KR-133).
    // Closes a conformance list in place, appending each refined parent, transitively, once.
    void closeUnderRefinement(std::vector<std::string>& ifaces);
    void resolveRefinements();
    std::vector<std::string> refinedTemplates(const std::string& contract);   // the parents' templates, transitively
    std::vector<std::string> refinedAncestors(const std::string& contract);   // every contract it refines, transitively
    // `kama_up_<P>`: the slot in a refining contract's vtable that holds the implementer's vtable for `P`, so an
    // `Animated` value becomes a `Drawable` as `{ obj, vtbl->kama_up_Drawable }` — the same object, no dispatch.
    static std::string upSlot(const std::string& parent) { return "kama_up_" + parent; }   // every non-generic contract's `refineNodes` into `refines`, generic parents minted
    void buildVtables();
    // Resolve every field's declared type in ITS OWN class's scope, once, before any body is walked.
    // Runs immediately before computeDestructible, whose context install it reuses. See the definition
    // for why a read site must not do this itself.
    SharedIdentifier unsizedFixedPlaceholder(const SharedIdentifier& t, const std::string& what, int line,
                                             int64_t placeholderSize = 1);
    void bakeFieldCTypes();
    // A field's C type: the baked answer, else resolve it now (an instance minted after the bake).
    std::string fieldCType(const std::string& ownerCls, const FieldInfo& f);
    void computeDestructible();
    void computeReachesPointer();   // serialization mode gate — sibling of computeDestructible
    void computeAtomicRefcount();      // M6.2: a `Shared`/`Weak` instance over a deeply-immutable T takes the atomic ctrl-block flavor
    // ...and the SAME gate on the other crossing: a `spawn`'s arguments. Recorded during emission (a `spawn`
    // lives in a body, which the collect-time channel pass cannot see) and checked after it.
    // `what` names the crossing for the diagnostic: the argument, or a `parallel_for` element / capture.
    struct SpawnBundle { std::string cls; int line = 0; std::string file; std::string what = "as an argument"; };
    std::vector<SpawnBundle> _spawnBundles;
    void checkSpawnBundleSendability();
    // Sendability is DECLARED (`implements Sendable`) and VERIFIED (checkSendableDeclarations); a crossing
    // requires the declaration. `unsendableReason` is the one predicate, asked "why not" — "" means Sendable.
    void        checkSendableDeclarations();
    bool        isSendableClass(const std::string& cls);
    std::string unsendableReason(const std::string& cls);
    // The layout walk (KR-94, KR-127): one walk for a compile-time `sizeof`/`alignof` (Size, under the target's
    // model) and a byte view's proof (BytesView/Blittable, natural alignment at one pointer width). "" when it has a
    // layout, else why not. `gap` names the first padding found ("3 bytes of padding after `live`"). See typeLayout.
    // vecCap: a vector's alignment cap, 0 = none. atomicMax: the widest lock-free atomic a hosted program may count on (KR-349).
    std::set<std::string> _atomicWidthChecked;    // `Atomic<T>` cell types refused for their width (KR-349), once each
    std::set<std::string> _atomicCellsAsserted;   // atomic cell C types whose lock-freedom the C is asked, once each
    void noteAtomicCell(const std::string& ct, const std::string& what);
    enum class LayoutUse { Size, BytesView, Blittable };
    bool        targetLayoutModel(LayoutModel& m, std::string& arch) const;
    int         targetIntBits(const std::string& t) const;   // usize/isize/clong/culong (or their C types) on this target, 0 if unknown (KR-357)
    std::string typeLayout(SharedIdentifier type, const LayoutModel& m, LayoutUse use, int64_t& size, int64_t& align);
    std::string classLayout(const ClassInfo& ci, const LayoutModel& m, LayoutUse use, int64_t& size, int64_t& align,
                              std::string* gap, const std::map<std::string, SharedIdentifier>* bind = nullptr);
    // `sizeof`/`alignof` as a compile-time value on this build's target, asserted in the C (noteBakedLayout); false
    // with `why` (when asked) if it does not fold.
    bool        foldLayout(SizeofNode* s, int64_t& out, std::string* why);
    void        noteBakedLayout(SharedIdentifier t, int64_t size, int64_t align, const std::string& arch, int srcLine);
    std::set<std::string> _bakedLayouts;   // C types whose layout is asserted already — once per type
    bool _layoutsReady = false;            // set after buildVtables: before it a class may have no fields yet
    std::set<std::string> _layoutInProgress;   // typeLayout's re-entry guard: a layout that reads itself
    std::string byteViewVerdict(const std::string& cls, bool writable);   // both pointer widths; "" when it holds
    void noteByteViewConformance(const std::string& cls);  // the bound-visible names, ahead of the members
    void registerByteViewMembers(const std::string& cls);  // `bytes()`/`bytesMut()` + the grants
    void registerByteViews(const std::string& cls);        // verify, then register (or refuse / record unmet)
    void emitBytesDefinition(ClassInfo& ci, const std::string& name);
    // KR-125 — merge the data into a value the program holds.
    void emitMergeDefinition(ClassInfo& ci);
    void emitMergeByKeyDefinition(ClassInfo& ci);   // a `MergeByKey` map's `mergeFrom` + per-key step (KR-136)
    void emitMergeFieldRead(SharedIdentifier ty, const std::string& dst, int depth, const std::string& resultCType);
    bool mergesInPlace(const std::string& cls);   // a derived record: its merge joins the caller's commit log
    bool byteViewElemOK(SharedIdentifier elem, bool writable);   // a run of `elem` is plain bytes, at both widths
    void registerViewByteViews(const std::string& inst);         // `bytes()`/`bytesMut()` on a `View`
    SharedIdentifier byteViewNode(bool readOnly, bool registerInst);   // `View<const uint8>`/`View<uint8>`
    SharedIdentifier stdViewOf(SharedIdentifier elem, bool readOnly, bool registerInst);   // `View<const X>`/`View<X>`
    std::string byteViewInstName(bool writable);           // `BytesViewable<View<const uint8>>` / `Blittable<…>`'s key
    // 0 before the adapter pre-scan; 1 once the bound-visible names are noted there (an instance minted now notes
    // its own); 2 once registerIntrinsicViews has registered the members (an instance minted now registers itself).
    int _byteViewPhase = 0;
    bool        contractRequiresSendable(const std::string& name) const;   // `type contract C implements Sendable`
    void        enterClassCtx(const ClassInfo& ci);   // resolve as the class's own body does; caller saves/restores _nsCtx/_typeSubst
    // A `type view` may not implement a contract whose `ctor` slot constructs the implementer out of
    // parameters that carry no borrow — such a view could only borrow a constructor local. Rejected at the
    // `implements`, because no body can satisfy it.
    void checkViewContractCtors();
    // An `implements` clause promises the contract's SIGNATURES — return type, parameter types, arity —
    // and until this check it promised nothing: a vtable slot is filled with a cast, so a mismatch
    // reached the C compiler at the use sites (or, on a direct call, ran and truncated silently).
    // Detected on the C spelling (ground truth after aliases/imports/substitution); reported in kama.
    struct ConfSig;
    ConfSig contractSigOf(InterfaceInfo& ii, const InterfaceMethod& m);
    ConfSig implSigOf(ClassInfo& tci, ClassInfo* owner, MethodInfo* mi);
    std::string kamaTypeText(SharedIdentifier t);
    // A type as the declaration it resolved to (KR-360). `subst` spells an unqualified, argument-less name as given —
    // a contract's parameter as the conformance's argument, `This` as the implementing type (KR-482).
    std::string typePathText(const SharedIdentifier& t, const std::map<std::string, std::string>* subst = nullptr);
    void checkConformanceSignature(ClassInfo& tci, const std::string& contract,
                                   const std::string& tkey, int line);
    void checkRequiredConsts(ClassInfo& tci, InterfaceInfo& ii, const std::string& tkey, int line);   // KR-599
    void checkConformanceSignatures();   // the `_classes` sweep; enums/intrinsics come via checkImplCompleteness
    void checkOverrideSignatures();      // the same promise one axis over: a derived `override` vs its base
    void reportSigMismatch(const ConfSig& want, const ConfSig& have, const std::string& lead,
                           const std::string& authority, const std::string& rule, int at);
    // One report per (type-or-template, contract, member): a generic type's conformance is checked on
    // its INSTANCES, so a template-level mismatch would otherwise repeat per instantiation.
    std::set<std::string> _conformanceSigChecked;
    // A by-value `const` the implementation dropped: a mismatch only when a copy of the type shares its object.
    struct DroppedConst { std::string cType, text, unit; int line; };
    std::vector<DroppedConst> _droppedConst;
    bool _droppedConstSwept = false;   // the forms are known: an instance made from here on is asked at once
    void reportDroppedConst();
    void checkViewableContracts();   // a `@viewable` contract must have a member that could mint
    bool paramCanCarryBorrow(FunctionParameterNode* p, const std::string& selfParam) const;
    // The `UnsafePtr` containment rule (the unsafe seam). `namesUnsafePtr` is TRUE when a type node IS
    // `UnsafePtr` or CONTAINS one in a generic argument — `Optional<UnsafePtr>` is the shape that made a
    // token-based rule leak, since `match (a.allocate(…)) { case Some(value: p): … }` binds an `UnsafePtr`
    // and never spells it.
    //
    // Keyed on the SOURCE spelling, deliberately, exactly as `paramCanCarryBorrow` and `namesViewType`
    // are: a rule that read the SUBSTITUTED type would make `DynamicArray<UnsafePtr<int32>>` force every
    // method of `DynamicArray` unsafe at that one instantiation and not at others — a diagnostic that
    // depends on monomorphization, reported at a declaration the author of the instantiation never wrote.
    // Holding a raw pointer is legal (an `UnsafePtr` FIELD is legal by design); it is naming one in a
    // signature, and producing or handling one in a body, that the marker exists to make greppable.
    static bool namesUnsafePtr(SharedIdentifier type);
    static bool containsBareCChar(SharedIdentifier type, bool underRawPtr = false);   // a `cchar` outside a raw pointer?
    bool rejectBareCChar(const SharedIdentifier& type, const char* what, int line);   // ...the one diagnostic for it
    bool rawElemIsCChar(SharedExpression access);                                     // a `p[i]` whose element is `cchar`?
    // The raw pointer. `UnsafePtr<T>` is `T*`; `UnsafePtr<const T>` is `T const*` — the read-only
    // capability, which is what lets a `const fn` hand a buffer to C without laundering deep const
    // (rejectConstPtrWiden / checkConstWrite). ONE predicate for each question, so a site that means "any raw
    // pointer" cannot know about one form and forget the other.
    // (Defined in the .cpp: the name is spelled THERE, which is what tools/check-builtin-doc.sh holds the
    // prelude's `type value UnsafePtr<T>` line against — and IdentifierNode is incomplete here.)
    static bool isRawPtrName(const std::string& v);
    static bool isRawPtrName(const SharedIdentifier& t);
    static bool typeHoldsParam(const SharedIdentifier& t, const std::string& p);   // holds a `p`, not behind a raw pointer
    static bool isConstRawPtrName(const SharedIdentifier& t);
    bool boundToConst(const SharedIdentifier& t) const;   // a bare `T` bound, here, to a `const` argument (R5)
    // The same two questions of a RESOLVED C type, for the sites where the source spelling is gone.
    static bool isConstRawCType(const std::string& ct);   // `T const*` — a read-only raw pointer
    bool        isMutRawCType(const std::string& ct);     // `T*` and not a struct/view — a writable one
    bool        exprIsConstRawPtr(SharedExpression e);    // the expression's type is a const raw pointer (a place goes through placeCType)
    std::string placeCType(SharedExpression e);           // a place's C type: lvalueCType, or typeOfExpr for an element it leaves
    bool        isTypedMutRawCType(const std::string& ct); // a writable `T*` with a nameable pointee, not the opaque `void*` (R3)
    bool        chainThroughConstRawPtr(SharedExpression e);   // some `[i]` step of the place derefs a const raw pointer
    bool        chainThroughConstPlace(SharedExpression e);    // some step of the place is a `const ref T` call / `operator[]` / a `?:`
    bool        chainThroughConstPlaceWalk(SharedExpression e);
    bool        ternaryIsPlace(TernaryExpressionNode* t);           // borrowed, and an arm is a place: one of two places
    bool        callIsFreshValue(SharedExpression e);               // a by-value call, read through nothing `const`
    TernaryExpressionNode* ternaryPlaceIn(SharedExpression e);   // KR-585: the borrowed `?:` a place goes through, or null
    bool        refuseValueTarget(SharedExpression target, int line);              // a write into a value, not a place
    bool        refuseStepKind(SharedExpression target, int token, int line);      // `++`/`--` on a string, a `bool` or a `Simd`
    bool        refuseCompoundRhsWrite(AssignmentNode* v);   // `a[0] += grow(b: ref a)`: the place is reached first
    // What a place stands in, and whether a write of that can move it (`box`: the path of the box it is in, when replacing
    // that box is the one way it moves; `boxAt`: that box).
    bool        placeCanMove(SharedExpression target, std::vector<std::vector<std::string>>& in, std::vector<std::string>& box,
                             bool pointee = false, size_t* own = nullptr, bool* strict = nullptr,
                             SharedExpression* boxAt = nullptr);
    // The first write in `later` of what `in` names: through each callee's signature, a scalar's write left out.
    bool        laterWriteMoves(const std::vector<std::vector<std::string>>& in, const std::vector<std::string>& box, bool viewed,
                                SharedExpression later, std::vector<std::string>& hit, int& hitLine, size_t own = 0,
                                bool strict = false);
    bool        refuseTernaryWrite(SharedExpression place, int line);   // KR-585: says why a write through a `?:` is refused
    bool        invocationIsConstPlace(InvocationNode* iv);    // the call resolves to a `const ref T` method / free fn
    static std::string placeRetSuffix(bool isPlace, bool isConstPlace);   // "" / "*" / " const*" — the C return of a place-returner
    static std::string placeKamaPrefix(bool isPlace, bool isConstPlace);  // "" / "ref " / "const ref " — its kama spelling
    void        rejectConstPtrWiden(const std::string& dstCType, SharedExpression src, const char* what, int line);
    void rejectConstPtrInside(const std::string& dstCType, SharedExpression src, const char* what, int line);
    std::string exprRawPtrCType(SharedExpression e);      // the C type of an expression whose kama type is a raw pointer, else ""
    bool        rejectRawPtrAsValue(const std::string& dstCType, SharedExpression src, const char* what, int line);   // KR-523
    bool        rejectValueAsRawPtr(const std::string& dstCType, SharedExpression src, const char* what, int line);   // KR-660
    std::string rawPointee(const std::string& ct, bool& ro);   // a raw pointer C type's pointee, and whether it is read-only
    std::string shownCType(const std::string& ct);             // a C type as a message spells it
    bool        knownPointee(const std::string& ct);           // a pointee KR-660's rule can compare
    std::string rawPtrText(const std::string& ct);             // a raw pointer C type as kama spells it
    // Diagnose an expression position whose type is a raw pointer outside an `unsafe fn`.
    // No-op inside one. Returns true if it rejected.
    bool grantedMint(const ClassInfo& ci, const std::string& member) const;  // `member` is a nullary member of a `@viewable` contract `ci` implements
    bool declaresViewable(const ClassInfo& ci) const;   // the host of a `parallel_for` declared it hands out a WRITABLE view — `grantedMint(ci, "viewMut")`
    // std's one window, told apart by its `const` argument (isViewCType cannot: every view is `isBorrow`). A `View<X>`
    // narrows to `View<const X>` at every sink by the rule every read-only form follows; the reverse is refused in
    // rejectClassIdentityMismatch, naming `viewMut()`.
    bool isConstViewCType(const std::string& ct);   // the read-only window: `View<const X>`
    bool isMutViewCType(const std::string& ct);     // the writable one: `View<X>`
    bool rejectRawOutsideUnsafe(const char* what, int line);
    // The signature half: a declaration NAMING a raw pointer (return type or any parameter) must be
    // `unsafe`. Applied only where a body exists — an `abstract` member and a `contract` member are
    // bodiless conduits, forced instead by the types their implementer and caller must handle.
    bool namesViewType(SharedIdentifier t) const;   // the SOURCE spelling names a `type view`
    void rejectViewByRef(FunctionParameterNode* p, const std::string& owner, int line);
    void checkViewRefParams();                      // the `ref`/`out` view ban — a late whole-program pass
    // By-`ref` parameters awaiting the view test, staged during `collectSignatures` (which runs before
    // `collectClasses`, so no view name is known yet) with the file that declared them.
    // `ctx` is the declaring file's scope: the type is resolved there, as the file wrote it (KR-449).
    struct PendingViewByRef { FunctionParameterNode* param; std::string owner; int line; std::string file; NsCtx ctx;
                              std::string thisCls; };   // thisCls: what `This` names in the member's signature
    std::string _sigThisCls;    // the class whose member signature checkSignatureRawPtr reads ("" for a free function)
    std::string _viewThisCls;   // what `This` names for typeNodeIsView, while a member's signature is read (KR-581)
    std::vector<PendingViewByRef> _pendingViewByRef;
    void checkSignatureRawPtr(bool isUnsafe, SharedIdentifier ret, SharedParameterList params,
                              const std::string& name, const ASTNode* at);
    // M6.2: greatest-fixpoint dual of computeReachesPointer — mark every deeply/transitively immutable type
    // (the `immutable` qualifier verified) and error on a qualified type with a mutable part. A `Shared`/`Weak`
    // over such a T is sendable across isolates and uses the atomic refcount flavor.
    void computeDeeplyImmutable();
    bool deeplyImmutable(const std::string& cls) const;        // predicate: `cls` is a deeply-immutable class
    bool fieldTypeDeeplyImmutable(const SharedIdentifier& type) const;  // is a field/payload type immutable?
    bool isSharedOrWeakClass(const std::string& cls) const;   // an intrinsic/triad Shared or Weak (not Owned)
    bool isAtomicClass(const std::string& cls) const;         // an `Atomic<T>` instance (std::concurrent, M6)
    bool isLockMint(const std::string& cls, const std::string& method);   // a `const fn` returning a lock guard (KR-726 D3)
    bool isLockMintCall(InvocationNode* inv);                              // `h.lock()` where that `lock` is one
    bool isLockGuard(const std::string& cls) const;           // a `LockGuard<T>` or `SharedLockGuard<T>`: a window holding a lock
    // KR-572: a method outside `unsafe` code that returns a lock guard only forwards one; called as it is emitted.
    void checkLockMint(BlockNode* body, const std::string& cName, int line);
    std::set<std::string> _lockMintsChecked;   // by C name, once: a checked twin is the same body
    // The fields a backend actually sees, in WIRE order — ascending `serId`, `@skip` dropped, and
    // `@deprecated` dropped too when writing (it is read when present, never written).
    //
    // A LOCAL VIEW on purpose: `ClassInfo::fields` must never be reordered. That vector IS the C struct
    // layout, the constructor's assignment order, the destructor's reverse-drop order, what
    // bakeFieldCTypes walks, the `of`/`zero` synth constructors, `@generate(Equatable/Hashable/Formattable)`
    // and the LSP's field order — sorting it in place would silently move all of them. The sort is STABLE,
    // so a type whose ids are all defaulted keeps exact declaration order and its generated C is unchanged.
    // A class of a hierarchy whose root derives sees its whole chain, ancestors' fields first (KR-408), each with its C
    // path from that class's `self` and the class that declares it, whose scope reads its type.
    std::vector<DerivedField> serWireFields(const ClassInfo& ci, bool forWrite) const;
    // The effective wire id of a field: its `@field(id:)` when given, else its index in `ci.fields`.
    uint32_t serWireId(const ClassInfo& ci, const FieldInfo& f) const;
    // Refuse a duplicate wire name or wire id within one type. Runs ONCE per type after every member is
    // registered — the attribute loop runs per DECLARATION and cannot see siblings, and the existing
    // duplicate check there is on the FIELD name, not the wire name.
    void validateSerFieldKeys(ClassInfo& ci, int line);
    // Emit `FieldKey __key = …; int32_t __slot = …;` — the two-arm resolution a derived `deserialize`
    // opens each iteration with. A named backend answers `Name`, a numbered or positional one answers
    // `Id`, and both land on the same slot number, so the caller emits ONE `switch (__slot)` carrying each
    // field's read body exactly once. (The obvious `match (r.field()) { case Name: … case Id: … }` shape
    // would emit every body twice, roughly doubling the generated function for no gain.)
    void emitFieldKeySlot(const std::vector<DerivedField>& fields, int depth);
    // The same two-arm resolution for a tagged enum's SELECTOR: emits `FieldKey __tag = …; int32_t
    // __vslot = …;`, where the slot is the variant's declaration index (also its C tag value).
    void emitVariantKeySlot(const ClassInfo& ci, int depth);
    void emitPayloadKeySlot(const VariantCase& v, int depth);
    std::string unknownKeyText();   // C: the text of `kama_key` — its name, or its id/rank in decimal
    void emitUnknownKey(int depth, const std::string& resC, const std::string& cleanup, const std::string& variant);   // KR-126
    void emitUnknownKeyGraph(int depth, const std::string& variant);   // a variant payload's key, matched by name/id/rank
    void emitDuplicateKey(int depth, const std::string& seen, const std::string& resC, const std::string& cleanup,
                          const std::string& variant);   // a key the object gave already: a strict reader refuses it (KR-359)
    void emitDuplicateKeyGraph(int depth, const std::string& seen, const std::string& variant);
    std::string scalarEnumIs(const ClassInfo& ci, size_t vi, const std::string& operand);
    // By-value (tree) serialization intrinsic — direct C emission for a `@generate` struct (Phase C).
    void emitSerializeDefinition(ClassInfo& ci);
    void emitDeserializeDefinition(ClassInfo& ci);
    // `@generate(Formattable)` — the synthesized infallible field-dump `void T__format(T* self, Formatter* f)` and
    // its per-field writer (scalar -> a Formatter writeX, composite -> its own `__format`).
    void emitFormatDefinition(ClassInfo& ci);
    void emitFmtFieldWrite(SharedIdentifier ty, const std::string& access, int line);
    // `@generate(Equatable|Hashable)` — the derived memberwise `equals` / field-walked `hash`.
    void emitEqualsDefinition(ClassInfo& ci);
    void emitHashDefinition(ClassInfo& ci);
    std::string eqFieldTest(SharedIdentifier ty, const std::string& a, const std::string& b, int line);
    std::string hashFieldExpr(SharedIdentifier ty, const std::string& access, int line);   // eqFieldTest's sibling
    void emitFmtLiteral(const std::string& s);   // write a literal chunk via a kama_string temp + Formatter__writeStr
    // `@generate(of|zero)` bag ctors (M6): the C signature (`V V__of(f1…)` / `V V__zero(void)`) shared by the
    // prototype and the definition, and the synthesized memberwise/zero-init body. `which` is "of" or "zero".
    std::string bagCtorSig(const ClassInfo& ci, const std::string& which);
    void        emitBagCtorBody(ClassInfo& ci, const std::string& which);
    // A "bag" = a `value` whose every field is public — the only shape `of`/`zero` may be generated for.
    bool        isTransparentValue(const ClassInfo& ci) const;
    void emitEnumSerializeDefinition(ClassInfo& ci);     // externally-tagged {"tag":…[,"value":{…}]}
    // The externally-tagged frame alone, each payload field written by `writeField(field, access, depth)` —
    // shared by the by-value derive and a graph node's `writeNode`, so the two wires cannot drift.
    void emitVariantWriteFrame(ClassInfo& ci,
                               const std::function<void(const FieldInfo&, const std::string&, int)>& writeField,
                               const std::string& scalarSelf = "self");
    // `switch (self->tag)` over every payload field (access `self->u.V.f`) — a graph pass's per-tag walk.
    void emitVariantPayloadWalk(ClassInfo& ci,
                                const std::function<void(const FieldInfo&, const std::string&, int)>& walkField);
    void emitEnumDeserializeDefinition(ClassInfo& ci);
    // The per-tag siblings of the three class-side derived bodies: a variant's data lives in
    // `variants[i].payload`, not in `fields`, so each switches on `self->tag` and reaches
    // `self->u.<Variant>.<field>`. The per-FIELD rules are shared with the class side, not copied.
    void emitEnumFormatDefinition(ClassInfo& ci);        // `Circle { r: 2 }` / a bare `Nil`
    void emitEnumEqualsDefinition(ClassInfo& ci);        // tag, then the payload field by field
    std::string cmpFieldExpr(SharedIdentifier ty, const std::string& a, const std::string& b, int line);
    void emitCompareDefinition(ClassInfo& ci);           // `@generate(Comparable)`: fields in order
    void emitEnumCompareDefinition(ClassInfo& ci);       // declaration order of the tag, then the payload
    void emitEnumHashDefinition(ClassInfo& ci);          // FNV over the tag, then the live payload
    // The one place a synth body picks its emitter (variant vs class), and the loop that runs it over
    // every synth method a variant carries. See emitVariantSynthBodies for why a CONCRETE enum reaches
    // this from two hand sites rather than from emitClassDefinitions.
    void emitSynthBody(ClassInfo& ci, const std::string& name, MethodInfo& mi);
    void emitSynthText(ClassInfo& ci, const std::string& name, MethodInfo& mi);
    bool guardSynthBody(const std::string& fn, const std::string& owner, const std::string& text);
    void emitVariantSynthBodies(ClassInfo& ci);
    // True (and diagnosed) for a PRIMITIVE serde field with no wire form — `isize`/`usize`, whose width
    // is platform-varying. Both directions funnel through it; see the definition for why.
    bool serdeRejectsPrimitive(SharedIdentifier ty, const std::string& access, bool writing, int line);
    // Its composite sibling: a field whose type has no `serialize`/`deserialize` symbol to call.
    bool serdeRejectsField(SharedIdentifier ty, const std::string& access, bool writing);
    // The kama name of the field a serde walk is emitting, for its diagnostics — set by each per-field loop.
    std::string _serdeField;
    // The step a nested read's failure gains on its way out (`DeError::inField`): the wire name of the record field
    // being read — `Variant.field` for an enum payload — or "" where nothing names one.
    std::string _serdeStep;
    std::string _serdeStepC;   // a step known only at run time: a C `kama_string` expression the wrap takes (a map key)
    std::string serdeFieldName(const std::string& access);
    // The pointee type node of a library `Owned<T, A>` field, else null. An `Owned` is a unique subtree,
    // so on the wire it IS a `T` — the serde field walk recognises it HERE, by identity, rather than
    // through a `serialize` on the handle. See the definition for why a method would be wrong.
    SharedIdentifier ownedPointeeOf(SharedIdentifier ty);
    void emitSerFieldWrite(SharedIdentifier ty, const std::string& access, int depth,
                           const std::string& resultCType);   // resultCType empty => graph-node/void context (sticky only)
    void emitDeFieldRead(SharedIdentifier ty, const std::string& dst, int depth,
                         const std::string& resultCType, const std::string& cleanup);
    std::string deReadExpr(SharedIdentifier ty);   // the `Deserializer` read expression for a field type
    bool isScalarDeType(SharedIdentifier ty);      // scalar/string field: bare sticky read (vs a fallible composite)
    // Object-graph WALKER — the algorithm lives in the compiler and drives the ordinary token protocol.
    // A node's per-type helpers are internal C functions over the kama_runtime.h substrate, never members.
    void computeGraphNodeTypes();                   // closure over edge fields; sets isGraphNode + graphTypeId
    void registerOwnedDeserialize();                // `Owned<X>.deserialize` for a by-value pointee (the box read)
    void registerMergeByKey(ClassInfo& ci);         // `mergeFrom` for a `MergeByKey` map, merged per key (KR-136)
    void pruneOwnedDeserialize();                   // …and take it back off a box whose pointee is a graph node
    void registerEdgeElementResults();              // `Result<Shared<X>, Owned<Error>>` — what an element read binds
    // A type that must carry the graph through its OWN serde body — it reaches a `Shared`/`Weak` and its
    // `serialize`/`deserialize` is HAND-WRITTEN (a library container, a user's own impl) rather than the
    // derive's. A `@generate` node is not one: it has the walker's four helpers instead.
    bool graphTwinNeeded(const ClassInfo& ci, bool write) const;
    bool graphNodeWrites(const ClassInfo& ci) const;   // a node's write half: the derive's, or its twin
    bool graphNodeReads (const ClassInfo& ci) const;   // …and its read half
    // WHICH ROLE a `@serializedGraphEdges` mark plays, read off the SIGNATURE it sits on. One attribute
    // covers both because both answer one question — "the graph routes through this member" — and the
    // shape says which way it routes. A container that writes its elements in its OWN body needs only the
    // accessor; one that hands the write to a helper (a B-tree recursing over nodes) marks the helper too.
    enum class GraphMark { None, EdgeAccessor, WriteDelegate, ReadDelegate };
    GraphMark graphMarkRole(const MethodInfo& mi) const;
    // A marked DELEGATE: the graph table is threaded into it, so it gets a second body beside its own.
    bool graphDelegateNeeded(const ClassInfo& ci, const MethodInfo& mi, bool write) const;
    bool graphSinkIsOurs(const MethodInfo& callee, SharedArgumentList args, bool write) const;
    // The delegate's graph-carrying C name. A distinct suffix on purpose: the twin of a method named
    // `serializeInto` would otherwise BE `X__serializeInto`, which is that method's own C name.
    static std::string graphDelegateTwinName(const MethodInfo& mi) { return mi.cName + "__graphTwin"; }
    void emitGraphTwinProtos(ClassInfo& ci);        // `X__kama_serializeInto` / `X__kama_deserializeFrom` prototypes
    void emitNullSerializer();                      // the discard sink discovery runs a body against
    void emitGraphEdgeHelpers();                    // per edge type: `Shared_X__kama_serializeEdge` (an expression)
    void emitGraphWorklistLoop(int depth, const std::string& resC);          // the discovery switch over the growing worklist
    void emitGraphObjectTable(int depth);           // `objects: [{id, type, value}]`
    void emitGraphDriverTail(const std::string& resC, int region);   // free the worklist, sticky flag -> fallible Result
    void emitGraphRootDriver(ClassInfo& ci);        // a participant's `X__serialize`: open the graph, frame it
    bool emitGraphParticipantCall(SharedIdentifier ty, const std::string& access, int depth, bool sink);
    // The `foreach (ref …)` protocol, resolved for a participant so pass 2 can revisit its elements.
    struct MutIter { std::string iterC; MethodInfo* iter = nullptr; MethodInfo* hasNext = nullptr;
                     MethodInfo* next = nullptr; ClassInfo* ic = nullptr; };
    MutIter mutIterOf(ClassInfo& ci);
    std::string graphEdgeElemType(ClassInfo& ci);   // the element type the marked accessor hands out, "" if unmarked
    bool graphWireElementsNeeded(ClassInfo& ci);
    bool graphPartIsEdge(SharedIdentifier ty);      // is this field/element something pass 2 must revisit?
    void emitGraphWireElements(ClassInfo& ci);      // `X__kama_wireParts`: stashed ids -> live handles
    std::set<std::string> _wirePartsInProgress;     // recursion guard for a self-referential instance
    void emitGraphReadRootDriver(ClassInfo& ci);    // a participant's `X__deserialize`: read the envelope
    bool _anyGraphTwin = false;                     // a null sink / edge helpers are emitted only if one exists
    void emitOwnedDeserializeDefinition(ClassInfo& ci);   // …its body: read the pointee, heap it, `adopt`
    void regateGenericInstances();                  // re-judge every generic instance's `when` gates
    void emitGraphNodeHelperProtos(ClassInfo& ci);  // visitEdges / writeNode / wireEdges / __readInto prototypes
    void emitGraphNodeHelpers(ClassInfo& ci);       // …their bodies
    void emitGraphReadInto(ClassInfo& ci);          // `K____readInto`: pass-1 field read into a shell
    std::string emitGraphReadIntoVariant(ClassInfo& ci);   // …its enum arm: the tagged frame, read in place; its frame's held drop
    std::string graphPartDropText(SharedIdentifier ty, const std::string& dst, int depth);
    std::string graphReadingBareText(SharedIdentifier ty, const std::string& dst, int depth);
    void emitGraphSerializeDefinition(ClassInfo& ci);     // the write driver, as the node's own `serialize`
    void emitGraphDeserializeDefinition(ClassInfo& ci);   // the read driver — returns `Shared<T>`
    std::string graphHandleRootType(ClassInfo& ci);       // `Result<Shared<K>, Owned<Error>>`, or ""
    void emitGraphHandleRootReader(ClassInfo& ci);        // …a hand-written node's `Shared<K>` root entry
    void emitGraphNodeReadBody(ClassInfo& ci, const std::string& fname,
                               const std::string& resC, const std::string& sharedT);
    void emitGraphFieldWrite(SharedIdentifier ty, const std::string& access, int depth);   // writeNode: one field
    void emitGraphFieldVisit(SharedIdentifier ty, const std::string& access, int depth);   // visitEdges: one field
    void emitGraphFieldRead(SharedIdentifier ty, const std::string& dst, int depth);       // readInto: one field
    void emitGraphFieldWire(SharedIdentifier ty, const std::string& dst, int depth);       // wireEdges: one field
    void emitGraphUnreadHelpers();                  // the program's shells, dropped after a failed read
    std::string graphHeldDrop(ClassInfo& ci, const std::vector<DerivedField>& rf,
                              const std::set<const FieldInfo*>& filled, const std::string& self, const std::string& reading);
    std::map<const FieldInfo*, int> graphHeldSlots(const ClassInfo& ci, const std::vector<DerivedField>& rf,
                                                   const std::set<const FieldInfo*>& filled) const;   // `kama_held`'s slots
    std::string _graphOk;     // inside a node's pass 1: the flag a read clears when it did not build the field's value
    std::string _graphBuilt;  // ...and what marks the slot held once a node read in place is whole (a frame's program)
    std::string graphFailed() const { return _graphOk.empty() ? std::string() : " " + _graphOk + " = 0;"; }
    // KR-558: the reader's own failure, outside every field of the node being read, recorded as the graph's (C text).
    std::string graphReaderFailedText() const {
        return "if (!g->failed && r.kama_vtbl->k_failed(r.kama_obj)) kama_de_graph_fail(g, (int)r.kama_vtbl->k_errorKind(r.kama_obj));";
    }
    bool typeHasGraphAdapters(const std::string& cls) const;   // a nested by-value / Owned pointee that is itself a node
    // One field's graph-edge classification (empty kind => not an edge: scalar/string/nested/collection/
    // Owned, which flow through the by-value helpers). kind: Shared/Weak. elemIsContract => the pointee is a
    // contract (fat {obj,vtbl,ctrl} edge, resolved to a concrete conformance vtable at both endpoints).
    struct GraphEdge { std::string kind; std::string elemC; bool optional = false; bool elemIsContract = false; };
    // KR-559: one edge's id resolved into its handle (pass 1 for a `Shared`, pass 2 for a `Weak`); `fail(kind)` is a refusal's C.
    void emitGraphEdgeResolve(const GraphEdge& e, const std::string& dst, const std::string& rid, int depth,
                              const std::function<std::string(const std::string&)>& fail);
    GraphEdge graphEdgeOf(SharedIdentifier ty);
    // Edge-handle class (`Shared_Leaf`) -> its edge, for every one that needs a `__kama_serializeEdge` helper.
    // Populated by planGraphTwins once the node set is final; empty when nothing needs a twin.
    std::map<std::string, GraphEdge> _graphEdgeHelperFor;
    void planGraphTwins();   // decide who needs a twin + which edge helpers to emit
    std::string graphInternExpr(const GraphEdge& e, const std::string& val, int depth);    // intern one edge -> the id temp
    // A field walked INLINE by every graph pass: {"node", cls} for a by-value field whose type is a node with
    // edges, {"owned", cls} for an `Owned<cls>` whose pointee is; {"", ""} for an ordinary value field.
    std::pair<std::string, std::string> graphNestOf(SharedIdentifier ty);
    std::string graphWireName(const ClassInfo& ci);   // source type name for the wire `type` tag
    void emitPolyContractResolvers();   // per graph-edge contract: C vtbl <-> Graph* vtbl resolvers + the shell reader chain
    SharedIdentifier sharedTypeNode(SharedIdentifier elem);   // synth a `Shared<elem>` type node (for return types)
    SharedIdentifier triadTypeNode(const char* kind, SharedIdentifier elem);  // …`Shared` or `Weak`, for an edge element
    SharedIdentifier ownedTypeNode(SharedIdentifier elem);    // synth an `Owned<elem>` type node (the box read's return)
    SharedIdentifier optionalTypeNode(SharedIdentifier elem); // synth an `Optional<elem>` node (the `.as<T>()` result)
    SharedIdentifier ownedErrorTypeNode();                    // synth `Owned<Error>` (the boxed-error payload)
    SharedIdentifier resultOwnedErrorTypeNode(SharedIdentifier inner); // synth `Result<inner, Owned<Error>>` (the fallible-deserialize return type)
    SharedIdentifier resultUnitOwnedErrorTypeNode();          // synth `Result<Unit, Owned<Error>>` (the fallible-serialize return type)
    // box a writer's sticky `SerError` drawn from `errExpr` into an Owned<Error> (raw C); an expression.
    std::string emitStickyErrBox(const std::string& enumType, const std::string& errExpr);
    std::string emitAsDowncast(AsDowncastNode* ad);           // Model C `expr.as<T>()` -> Optional<T> (vtbl compare)
    std::string emitBitcast(BitcastNode* v);                  // `bitcast<T>(expr)` -> no-UB same-width union type-pun
    std::vector<std::string> _graphNodeOrder;       // graph node types in a stable order (typeIndex; the shell reader chain)
    // Contracts used as a graph edge element (`Shared<Shape>`): each gets a runtime-dispatch resolver pair.
    std::set<std::string> _polyContracts;
    // Poly-DISPATCH contracts (Model C, base `Error`): a contract that must support DYNAMIC dispatch +
    // boxing even for a STATIC-ONLY conformance — the enum→interface capability. Set when a variant target
    // implements a contract, and (P2+) when a contract is a `Result` E-arg or an `Owned/Shared/Weak<C>`
    // element. Distinct from `_polyContracts` (serialization graph edges). For such a contract,
    // `emitClassInterfaceVtables` emits `<Impl>__kama_as_<C>` even for a static-only conformance (so an enum
    // gets a fat-pointer vtbl), and `rejectStoredInterface` treats a bare `C` in an owning slot as sugar.
    std::set<std::string> _polyDispatchContracts;
    bool isPolyDispatchContract(const std::string& c) const { return _polyDispatchContracts.count(c) != 0; }
    // The prelude triad's generic-TEMPLATE keys (`std::memory::{Shared,Owned,Weak}`), captured at collection.
    // A concrete-element triad instance (`Shared<Leaf>`) is an ordinary library generic instance (NOT
    // isIntrinsicColl), so pointer detection goes by template identity via `_genericTypeInstOf`.
    std::string _sharedTmpl, _ownedTmpl, _weakTmpl;
    // std::concurrent's channel-family generic-template keys, captured at collection (like the memory
    // triad above). Used by checkChannelSendability to find every `channel<T>` instantiation site.
    std::string _channelTmpl, _senderTmpl, _receiverTmpl;
    // std::collections' buffer containers (`DynamicArray`, `FixedArray`, `InlineDynamicArray`, `View`, and
    // `Deque`, a ring of the same slots), whose elements are siblings in one buffer: element `i` never owns element `j`, so
    // two elements handed to one call overlap exactly when their address ranges do (contiguousElemColl, the call-argument
    // alias check), and their writable `operator[]` hands out a slot and moves nothing (KR-579).
    std::set<std::string> _contiguousTmpls;
    std::set<std::string> _headerTmpls;   // those whose elements are behind a pointer, so a copy of the header indexes them (KR-796)
    bool contiguousElemColl(const std::string& cls) const;
    // std::concurrent's `Atomic<T>` generic-template key (M6). Captured at collection like the family above;
    // used to validate the element (integer/`UnsafePtr` scalar only) and to exempt an `Atomic` from the
    // disjoint-borrow rule (several isolates may `ref`-borrow the SAME atomic cell — the sanctioned case).
    std::string _atomicTmpl;
    std::vector<ParamSig> paramSigsOf(SharedParameterList params);
    void checkSigCycles();
    void refreshStaleParamTypes();   // re-mangle a className computed before a comptime const was folded
    // The same list for a generic function INSTANTIATION — the template's parameters with its type
    // arguments bound, so a call site sees `View_const_int32`, not the symbolic `View_const_T` the template's
    // own FuncSig carries. Cached per mangled name.
    const std::vector<ParamSig>& instParamSigs(const GenericInst& gi);
    std::map<std::string, std::vector<ParamSig>> _instParamSigs;
    static bool isExtern(FunctionDeclarationNode* fn);
    static bool isExposed(FunctionDeclarationNode* fn);   // `expose fn` — kama→host C-ABI boundary
    std::string exposedSymbol(const std::string& name) const;   // its host symbol: module path + name
    static std::string hostQualified(const std::string& module, const std::string& unitPath, const std::string& name);
    static std::string hostFilePrefix(const std::string& unitPath);   // a loose file's part of it: the stem, folded
    struct HostHeader;   // the host header under construction — see writeHostHeader
    std::string hostTypeName(HostHeader& h, const std::string& internal, const std::string& declFile);
    std::string hostCType(HostHeader& h, const std::string& ct);
    std::string hostBaseType(HostHeader& h, const std::string& base);

    // Inheritance/vtable resolution
    std::vector<ClassInfo*> topoOrderClasses();
    // All struct-body types (normal classes + generic instances + tagged unions) ordered so
    // every BY-VALUE dependency precedes its holder (base-before-derived AND held-value-before-holder).
    // A by-value cycle is an infinite-size type (reported). Collections/extern structs are excluded.
    std::vector<ClassInfo*> unifiedStructOrder();
    ClassInfo* findFieldOwner(ClassInfo* ci, const std::string& field);   // class declaring `field`
    // `this` and `base` (a BaseThisNode, KR-647): the class each reaches members in, the C a member of it is spelled
    // after, a member of it as a step of a place, and whether `base` names anything here (saying why not).
    ClassInfo* thisView(const ASTNode* recv) const;
    static std::string thisMemberHead(const ASTNode* recv);
    std::string thisStep(const MemberAccessNode* ma) const;
    bool baseReachable(const ASTNode* at);
    MethodInfo* findMethod(ClassInfo* ci, const std::string& name, ClassInfo** owner);
    // Does `ci` structurally satisfy contract `contract` (have all its methods, public)?
    // Deep immutability, as the derived `Immutable` bound asks — reads the qualifier too (ordering).
    bool isImmutableType(const ClassInfo& ci) const;
    bool classSatisfiesBound(ClassInfo* ci, const std::string& contract);
    bool grantsNarrower(ClassInfo* ci, const std::string& contract);
    bool stillWrites(const SharedIdentifier& x);
    void refuseWritableResult(const std::string& cls, const std::string& method, InvocationNode* call);
    ClassInfo* implTargetInfo(const std::string& tkey);   // collection/primitive impl-conformance ClassInfo
    // AND over a `when [P: B, …]` gate: every gated param's concrete arg must satisfy its bound. `params`
    // are the template `tmpl`'s type-param names, `concrete` the instance's args (index-aligned). `nonconst` asks
    // the template too: KR-544's rule is read off its own `Sendable` clause (readOnlyByClause).
    // The contract a `when [P: B]` gate names, RESOLVED — a conformance list holds resolved names.
    std::string resolveWhenBound(const SharedIdentifier& b);
    std::string exactBoundName(const std::string& base, const SharedIdentifier& b,
                               const std::map<std::string, SharedIdentifier>& bind);
    bool whenConditionsHold(const std::string& tmpl,
                            const std::vector<std::string>& whenParams,
                            const std::vector<std::string>& whenBounds,
                            const std::vector<SharedIdentifier>& whenBoundNodes,
                            const std::vector<std::string>& params,
                            const std::vector<SharedIdentifier>& concrete);
    // Does `ci` NOMINALLY `implements` a contract whose template is `tmpl` (any instantiation)? Checks the
    // recorded `interfaces` list (a plain name == tmpl, or a generic instance whose `templateKey` == tmpl).
    bool implementsContractTemplate(ClassInfo* ci, const std::string& tmpl);
    // KR-407: a generic contract whose one parameter is an INPUT only — named in its members' parameters and nowhere
    // else — and whether an instance a class's chain holds (`Equatable<Shape>`) answers `want` (`Equatable<Circle>`)
    // for that class, being an instance over a class it extends.
    bool contractParamIsInput(const std::string& templateKey) const;
    bool inheritedInstanceCovers(const std::string& itf, const std::string& want, const ClassInfo& cls) const;
    // Verify a concrete type arg satisfies each contract bound on a type parameter (else diagnose).
    // False means REFUSED — the caller poisons the instance so the template's body is never walked with
    // an argument the bound rejected. A deferral (a not-yet-concrete arg) answers true, not false.
    bool checkBounds(const std::string& paramName, SharedIdentifier concreteArg,
                     SharedIdentifierList bounds, int line, const std::string& templateKey,
                     const std::map<std::string, SharedIdentifier>& bind);
    // Resolve a generic's BOUNDS under the template's home namespace rather than the call site's, so a
    // bound need not be imported by every caller. RAII — restores `_nsCtx` on scope exit.
    struct BoundCtxScope {
        BoundCtxScope(CEmitter* e, const std::string& templateKey);
        ~BoundCtxScope();
        CEmitter* _e; NsCtx _saved;
    };
    std::string basePathTo(ClassInfo* from, ClassInfo* to);   // "__base." chain from `from` down to `to`
    std::string vptrPrefix(ClassInfo* ci);                    // "__base." * (hops to vtableRoot)
    void checkDerivedPublicSurface();                         // decision A: no widening, no `implements`
    void emitVtableType(ClassInfo& ci);                       // only when ci is its own vtableRoot
    void emitVtableInstance(ClassInfo& ci);                   // for every class with hasVtable
    std::string vtableSlotSig(const VSlot& s);                // "(Owner* self, T a, ...)"

    // Contracts
    bool isInterface(const std::string& name) const { return _interfaces.count(name) != 0; }
    // A non-escaping borrow: a contract (fat-ptr, borrows its object) OR a `type view` (borrows a raw
    // `UnsafePtr<T>`). Both are rejected as a FIELD or COLLECTION ELEMENT — they'd dangle. (A view may still be
    // RETURNED when it borrows `this`/a `ref` param; that is checked per-ReturnNode, not here.)
    bool isNonEscapingBorrow(const std::string& name) const {
        if (isInterface(name)) return true;
        auto it = _classes.find(name);
        return it != _classes.end() && it->second.isBorrow;
    }
    std::string ifaceSlotSig(SharedParameterList params);     // "(void* self, T a, ...)"
    bool slotConstPlace(const InterfaceInfo& ii, const InterfaceMethod& m) const;   // does the slot of `m` return a `T const*`
    void emitInterfaceTypes(InterfaceInfo& ii);               // vtbl struct + fat-pointer struct
    void emitClassInterfaceVtables(ClassInfo& ci);            // the C__kama_as_I instances, each once something names it
    void checkInterfaceConformance(ClassInfo& ci);            // ...and what every conformance owes its contract, named or not
    std::vector<std::string> interfaceTablesOf(const ClassInfo& ci);   // the contracts those are for, a parent's first
    // (I){ (void*)&<obj>, &<C>__as_I } — wrap a concrete lvalue as an interface value
    std::string fatPointer(const std::string& iface, const std::string& concrete, const std::string& addrExpr);
    // `site` is the method-NAME identifier at the call, for the reference index (M6 B3c) — the same
    // defaulted-trailing-parameter idiom emitDispatch/emitSmartPtrCall use.
    bool contractDeclares(const std::string& iface, const std::string& method);   // a member of the contract's own table
    std::string emitInterfaceDispatch(const std::string& fatExpr, const std::string& iface,
                                      const std::string& method, SharedArgumentList args, int srcLine,
                                      const std::string& recvCType = "",
                                      const IdentifierNode* site = nullptr, SharedExpression recvAst = nullptr);

    // Declarations / top level
    bool paramByRef(FunctionParameterNode* p);
    std::string paramReadC(FunctionParameterNode* p, const std::string& ct);   // the C type it is read as: a `const` opaque pointer is `const void*`
    bool paramIsOut(FunctionParameterNode* p);   // `out` — the write-only half of the by-pointer pair
    // `selfByValue` is the target's `ClassInfo::isScalarRecv` — a PRIMITIVE conformance takes `this` as the
    // scalar itself (`int32_t self`), not a pointer. It is passed in rather than derived from `selfType`
    // because the conformance registry is keyed by the KAMA type name while `selfType` is the C one.
    std::string paramListC(SharedParameterList params, const char* selfType, bool selfByValue = false,
                           bool trackCaller = false);
    // `nameOverride`: emit under a supplied mangled name instead of the declared one
    // (used for generic instantiations, whose C name carries the concrete type args).
    void emitFunctionPrototype(FunctionDeclarationNode* fn, const std::string* nameOverride = nullptr);
    void emitFunction(FunctionDeclarationNode* fn, const std::string* nameOverride = nullptr);

    // Classes
    bool isClass(const std::string& name) const { return _classes.count(name) != 0; }
    bool isBaseOf(const std::string& base, const std::string& derived) const;   // base in derived's chain
    // "not imported — add this import" / "not exported by that file" for a name another file declares; false if none does
    bool reportDeclaredElsewhere(const std::string& noun, const std::string& name,
                                 const std::function<bool(const std::string&)>& known, const char* what, int line);
    // Error recovery for TYPING only: the one function an unimported bare call would mean if it were imported
    // ("" when no module, or more than one, exports that name). Emission still refuses the call itself.
    std::string unimportedFuncKey(const std::string& name) const;
    bool isTypeParamName(const std::string& n) const;              // `n` is a generic type-param (any template's, or an active binding)
    // The VALUE-position twin of checkTypeResolves: a bare or `::`-qualified name that no binding table,
    // function, module static, enum, type constant or type resolved. Says what the name IS when it is a
    // type, a variant of some enum, a member reached with the wrong operator — and "cannot resolve" only
    // when it is nothing at all. Never called for a name a table bound.
    void rejectUnresolvedName(IdentifierNode* v, const std::string& nm);
    // `nm` is a `comptime` parameter of the function or type being emitted, read while nothing binds it — a
    // real instantiation whose argument did not fold, already reported at its call site. Not a defect of the
    // body, so the identifier arm stays silent (cascade) instead of rejecting. (The probe binds a placeholder.)
    bool isComptimeParamHere(const std::string& nm) const;
    bool readsProbeConst(const SharedExpression& e) const;   // names a comptime param the probe holds only a placeholder for
    void checkTypeResolves(SharedIdentifier type, const std::string& cTypeResult,
                           const char* what, int line, const char* noun = "type");  // unresolved type name -> missing-import / unknown-type diagnostic
    bool isTypeKey(const std::string& k) const;   // a class/enum/contract/generic table holds `k`
    void checkBodyType(const SharedIdentifier& t, const char* what, int line);   // a type written in a body, whole spelling
    static void forEachTypeArg(const SharedIdentifier& t, const std::function<void(const SharedIdentifier&)>& f);
    bool rejectConstTypeArgs(const SharedIdentifier& holder, bool isFunction);   // R1 (KR-532): `const` only as a raw pointer's argument
    // KR-532's step 2: `@handleFor(T)` marks the parameter a handle points at, read at pre-registration.
    std::map<std::string, std::set<size_t>> _handleParams;   // a template -> the parameter positions it marks
    bool handleParam(const std::string& tmpl, size_t i) const;
    std::map<std::string, std::set<size_t>> _cellParams;     // ...and what a cell guards, found by noteCellHolders
    bool cellParam(const std::string& tmpl, size_t i) const;
    std::map<std::string, std::set<size_t>> _cellBeside;     // ...a parameter kept both in a cell and beside it (noteCellHolders)
    bool cellBeside(const std::string& tmpl, size_t i) const;
    void noteCellHolders();
    bool writesThroughConst(const ClassInfo& ci, const std::string& p);
    bool hidesParam(const ClassInfo& ci, const std::string& p, bool cell);
    static bool castsTo(const SharedStatement& body, const std::function<bool(const SharedIdentifier&)>& names);
    bool namesCellAlone(const SharedIdentifier& t, const std::string& owner);
    bool _cellResult = false;                                // is the body being emitted a `const fn` whose result is what a cell guards?
    void cellPositions(const SharedIdentifier& t, const std::string& p, bool& under, bool& beside);
    bool resultFromCell(const MethodInfo* mi, const std::string& owner);
    std::map<std::string, ClassDeclarationNode*> _genericContractDecls;   // each generic contract as written, from the first pass
    std::map<std::string, bool> _onlyReads;                 // `<contract>#<i>`: does every member only read that parameter?
    bool onlyReads(const std::string& tmpl, size_t i);
    std::string mangleTypeArg(const std::string& tmpl, size_t i, SharedIdentifier a);
    // A read-only form (KR-532's step 2): its plain instance, whose C it is; the forms asked for while that instance's
    // record was being built, registered once it is stored; and what makes the plain types and functions.
    UndoTable<std::string, std::string> _constInstOf;
    UndoTable<std::string, std::vector<std::pair<std::string, std::vector<SharedIdentifier>>>> _readOnlyAfterPlain;
    void dropConstArgs(const std::string& tmpl, std::vector<SharedIdentifier>& concrete);
    // R3 (KR-532's step 2): a copyable handle instance's read-only form, registered beside it, so that a handle read
    // through a `const` place is typed with it (constFormIfReadOnly) and every copy of it is checked as types are.
    UndoTable<std::string, std::string> _constFormOf;   // a plain handle instance -> its read-only form
    std::set<const ASTNode*> _r3Busy;
    // S4-6 (KR-532): a type that can be copied and holds a writable handle none of its type arguments names (`Frame {
    // Shared<Leaf> s; }`, `Gf<T> { Shared<Leaf> s; T v; }`) has a read-only form too, and nothing in its name's arguments can
    // say it, so the form is the type's own name marked at the end. `_holders` are such types and templates, by the types
    // their fields are written with; `_ownForms` the forms, a set of its own since a last argument's form ends so as well
    // (`Optional<const Frame>`).
    std::set<std::string> _holders;
    SandboxTable<std::string, bool> _ownForms;
    std::set<std::string> _splitForms;                       // ...those a type has for its `T` alone (_cellBeside), with no handle of its own
    void registerPlainForms();
    void fileOwnForm(const std::string& cls);
    static bool copiesOut(const ClassInfo& ci) { return (ci.isBorrow ? !ci.closesWindow : ci.copyable || ci.kind == TypeKind::Value || !ci.variants.empty()); }
    bool writtenHolds(const SharedIdentifier& t, const std::string& owner, const std::vector<std::string>& own,
                      const std::vector<SharedIdentifier>* conc);
    bool anyFieldHolds(const std::string& owner, const ClassInfo& ci, const std::vector<std::string>& own,
                       const std::vector<SharedIdentifier>* conc);
    std::string readOnlyFormName(const std::string& tmpl, const std::string& mangled, std::vector<SharedIdentifier>& form, bool& own);
    bool ownFormTyped(SharedExpression e);
    void boxOwnForm(std::string& octy, const std::string& owner, bool held, int line);
    bool rejectOwnFormAs(const std::string& itf, const std::string& form, const std::string& what, int line);
    std::string stripOwnForms(const std::string& name) const;   // `name` with every own form in it named as its type
    std::string rawPtrFormHint(const std::string& form);         // what to write where a form is owed to a raw pointer its type holds
    bool ownFormsOnly(const std::string& form, const std::string& cls) const { return form != cls && stripOwnForms(form) == cls; }
    std::set<const ASTNode*> _constHandOff;   // a hand-off that may take a type's own form as the type (noteConstHandOff)
    std::set<const ASTNode*> _constHandOffBinding;   // ...and the ones that land in a `const` binding, which take a handle's too
    void registerReadOnlyForm(const std::string& tmpl, const std::string& mangled, const std::vector<SharedIdentifier>& concrete);
    bool readOnlyFormArgs(const std::string& tmpl, const std::string& mangled, std::vector<SharedIdentifier>& form, bool* unmet = nullptr);
    SharedIdentifier constFormType(SharedIdentifier t, std::string* named = nullptr);   // point b: a type argument's read-only form, or itself
    SharedIdentifier constFormArray(SharedIdentifier t, const std::string& mangled, bool leaf);   // ...an `InlineArray`'s
    // What constFormType found for each instance, for the length of the outermost question: nothing it reads changes in one.
    struct FormMemo {
        struct Entry { std::string name; std::vector<SharedIdentifier> args; bool own = false; };
        int depth = 0;
        std::unordered_map<std::string, Entry> at;
    };
    FormMemo _formMemo;
    struct FormQuery {
        FormMemo& m;
        explicit FormQuery(FormMemo& memo) : m(memo) { if (m.depth++ == 0) m.at.clear(); }
        ~FormQuery() { if (--m.depth == 0) m.at.clear(); }
    };
    // A handle over a contract is no generic type's instance (registerSmartPtr makes its type-erased C), yet it has a
    // template and arguments a read-only form is made from, as a generic contract's instance has.
    SandboxTable<std::string, GenericTypeInst> _contractHandleInsts;
    UndoTable<std::string, std::vector<std::string>> _contractFormAfter;   // an argument's instance -> contracts whose form waits on it
    bool instanceArgs(const std::string& cls, std::string& tmpl, std::vector<SharedIdentifier>& args) const;
    bool spelledArgs(const SharedIdentifier& t, std::string& tmpl, std::vector<SharedIdentifier>& args);
    bool isReadOnlyHandle(const std::string& cls) const;
    bool contractAllConst(const std::string& contract, std::string* writer = nullptr);   // E: every member a `const fn`
    void rejectFormParams(const std::string& form, const MethodInfo* mi, InvocationNode* call, const std::string& method,
                          SharedExpression receiver, bool viaDeref);
    bool _r3Off = false;   // F: classify a value as it was built, before a `const` place or a read-only handle adapted it
    std::string allConst(const std::string& cls) const { auto f = _constFormOf.find(cls); return f == _constFormOf.end() ? cls : f->second; }
    std::string constFormIfReadOnly(const std::string& cls, SharedExpression e);
    // KR-727: a `Copyable` resource's copy constructor is walked once more, after its own walk and with its C dropped, as
    // the copy a `const` caller makes sees it. `_copyView` is the type whose constructor that walk is in, null outside it,
    // and a body of another type met inside the walk is not in it. There the source is `const` with no exception, the
    // object being built is its type's read-only form, and each field of it is a place the constructor fills, typed as
    // that field's own form.
    ClassInfo* _copyView = nullptr;
    bool copyViewWhole(SharedExpression e) const;            // `this` in that walk
    bool copyViewField(SharedExpression e);            // ...and a field of it, `this.f`
    std::string copyViewFieldCType(const std::string& ct);   // what such a field is typed as
    static bool isCopyCtor(const ClassInfo& owner, const char* memberName, const SharedParameterList& params);
    bool _readView = false;          // point h: a generic `const fn` checked as its read-only caller sees it (emitted)
    std::string _routedRetC;   // the plain C type a read-only view's raw pointer is handed back as
    bool _emittingMutView = false;   // point h: ...and as its writable caller sees it, its C dropped
    bool pointHApplies(const ClassInfo& owner, bool isConstMethod, bool isStatic, const SharedIdentifier& result);
    // The typed route: a member whose result can carry its type's own pointer, and what follows from it
    int markedSlotParam(SharedExpression e);
    bool shallowSlotRead(SharedExpression e);
    std::map<SharedIdentifier, bool> _carriesPointer;   // by node, each kept alive
    bool resultCarriesPointer(const std::string& cls, const SharedIdentifier& result);
    bool carriesPointerTo(const SharedIdentifier& t, const std::vector<std::string>& ps, bool top);
    SharedIdentifier declaredResult(const ClassInfo& owner, const std::string& cName, const char* memberName);
    bool ownCallCarries(const MethodInfo* mi, const ClassInfo* owner);
    static std::string constRawCType(const std::string& ct);
    std::string dotOnTypeInstanceImpl(MemberAccessNode* recv, const std::string& typeName, InvocationNode* call);
    bool bindReadView(const ClassInfo& owner);
    std::set<std::string> markedParams(const ClassInfo& owner);
    std::set<std::string> viewPlainParams(const ClassInfo& owner, bool besideToo = true);
    void scanReadViews(const ClassInfo& ci, const std::set<const ASTNode*>* of = nullptr);
    // KR-727: ...and the generic calls a copy constructor makes in its second walk (`_copyView`), which no other scan is
    void scanCopyView(const ClassInfo& ci);
    bool _scanCopyView = false;   // in that scan: a local given exactly its type's read-only form is declared as it
    bool constFnTypeParamResult(InvocationNode* inv);
    bool memberResultNamesParam(const std::string& recv, const std::string& name, bool roRecv, bool onThis);
    bool resultNamesParam(const MethodInfo* mi, const ClassInfo* oc);
    bool contractResultCarries(InterfaceInfo& ii, const InterfaceMethod& m);
    bool readOnlyStepTo(const std::string& from, const std::string& to);
    std::string holderThroughConst(const std::string& from, const std::string& holder, SharedExpression recv);   // R3 for an auto-deref's receiver
    // A handle's instance (`Shared<…>`, `Weak<…>`, `Owned<…>`, `HeapOwner<…>`, read-only forms too): its template marks a
    // parameter `@handleFor`.
    bool handleInstance(const std::string& cls) const {
        auto g = _genericTypeInstOf.find(cls);
        return g != _genericTypeInstOf.end() && _handleParams.count(g->second);
    }
    // R4 (KR-532's step 2): a `const fn` hands back what its return type says. Where that is a handle written out (not a
    // bare type parameter), the `return` is checked as types are and no caller judges the result.
    bool resultIsSpelledHandle(const MethodInfo* mi, const std::string& cls, const std::string& retC);
    bool spelledHandle(const SharedIdentifier& d, const std::vector<std::string>& params, const std::string& retC);
    // A `const` binding (a `const` local or parameter, a `const ref` borrow) reads a handle as its read-only form (R3,
    // point c), so its declared `H<X>` takes an `H<const X>`: set while such a binding's value is checked.
    bool _constSink = false;
    SharedIdentifier constArgOf(SharedIdentifier x);
    SharedIdentifier deepConstArg(const SharedIdentifier& a, std::string* name = nullptr);   // decision 7: `const X` at a handle's argument as `const` of X's form
    SharedIdentifier plainTypeOf(SharedIdentifier t);
    void ensurePlainFnTwins();
    int _discarding = 0;   // how many `DiscardC`s are on: what is written now is checked and dropped
    struct DiscardC {   // while alive and `on`, what the emitter writes goes nowhere: a read-only form is checked only
        // ...and the ids its discarded bodies took are given back, so the C of every other body is numbered as it was, and
        // it registers nothing at file scope (`_discarding`): a helper or a body's land bytes would outlive its C
        CEmitter& e; std::ostream* saved = nullptr; std::ostringstream sink; size_t spans = 0; int temps = 0;
        DiscardC(CEmitter& em, bool on) : e(em) {
            if (on) { saved = e._out; e._out = &sink; spans = e._landSpans.size(); temps = e._tempCounter; ++e._discarding; }
        }
        ~DiscardC() {
            if (!saved) return;
            --e._discarding;
            if (!e._probingTemplate) e._droppedC += sink.str();   // only this text may name a body it calls (KR-767)
            e._out = saved;
            e._tempCounter = temps;
            if (e._landSpans.size() > spans) e._landSpans.erase(e._landSpans.begin() + (std::ptrdiff_t)spans, e._landSpans.end());
        }
    };
    // A read-only form's name is its plain instance's with this byte before a marked argument; the emitted C drops it. A byte
    // of its own: `\x01` to `\x04` tag the keys the call facts are looked up by (`V\x01field`), which hold such names.
public:
    static constexpr char kConstMark = '\x05';
    static bool hasConstMark(const std::string& n) { return n.find(kConstMark) != std::string::npos; }
    static std::string eraseConstMark(std::string n) {
        n.erase(std::remove(n.begin(), n.end(), kConstMark), n.end());
        return n;
    }
private:
    std::string handleForPositions(const SharedAttribute& at, const std::string& who, const SharedStringList& typeParams,
                                   const SharedStringList& comptimeParams, std::set<size_t>& out);
    void noteHandleParams(const std::string& tmpl, const SharedAttributeList& attributes, const SharedStringList& typeParams,
                          const SharedStringList& comptimeParams);
    // KR-544: a marked parameter is read-only whenever its argument is immutable, when the template is `Sendable` exactly
    // then: `Shared<T>` and `Weak<T>` over an immutable `T` never replace it. Asked by `when [T: nonconst]`.
    bool readOnlyByClause(const std::string& tmpl, size_t i, const std::vector<std::string>& params,
                          const std::vector<SharedIdentifier>& concrete);
    std::string nonconstWhy(const std::string& inst, size_t i);   // why `when [P: nonconst]` fails, or ""
    std::string constArgRefusal(const SharedIdentifier& holder, size_t i, const SharedIdentifier& a);
    bool constNarrows(const std::string& dst, const std::string& src);   // KR-532's A: a handle narrows to its read-only form
    bool narrowsTo(const std::string& dst, const std::string& src, ASTNode* value);   // ...and all that only gives up writing
    bool rejectConstWiden(const std::string& dst, const std::string& src, const char* what, int line);
    static bool holdsReadOnlyBeyond(const std::string& src, const std::string& dst);
    bool namesRefusedType(const SharedIdentifier& t);   // `DynamicArray<Command>` with `Command`'s import refused (KR-530), `DynamicArray<const int32>` (R1)
    bool leftOutAsRefused(const SharedIdentifier& t, int line);   // ...and its statement left out, where that was reported
    static void forEachConstArgName(const SharedIdentifier& t, const std::function<void(const SharedIdentifier&)>& f);
    bool constArgReaches(const SharedIdentifier& k, const char* what, const std::string& refFile);
    bool reportUnreachedIn(const SharedExpression& e, const char* what, int line);     // a constant or a type
    bool reportUnreachedFunction(const SharedExpression& e, int line);                 // a function named as a value
    void checkModulePaths(const std::vector<SharedCompilationUnit>& units);    // `a::b::X` outside an import (KR-87)
    // No name may be taken twice in one scope (KR-57/KR-87): a binding never takes a language name, nor the
    // name of a function or type in scope; a top-level declaration never takes a language name.
    bool isLanguageName(const std::string& nm);
    void checkBindingName(const std::string& nm, const char* kind, int srcLine);
    void checkDeclaredNames(const std::vector<SharedCompilationUnit>& units);
    std::set<std::string> _languageNames;   // filled on first use, after collection — see isLanguageName
    void checkDeclaredTypes(const std::vector<SharedCompilationUnit>& units);  // the same check over every DECLARED type (param/return/field)
    void checkConstMemberInits(ClassConstDeclarationNode* kd, ClassInfo* owner);   // a `const` field's / `comptime` constant's initializer (KR-102)
    // Every generic template NOBODY instantiates, walked once for its diagnostics alone.
    //
    // `analyze()` IS `emit()`, and the emit walk SKIPS a template body (`emitModuleContent`'s
    // `fn->typeParams` continues) — so every rule in this file is invisible inside an uninstantiated
    // generic BY CONSTRUCTION, and four distinct errors in one built clean. The fix is not another rule:
    // it is to stop skipping the body. This re-emits each such body into a throwaway sink with the type
    // params left SYMBOLIC (`_typeSubst` empty — `emitGenericInst` minus `bindInstParams`), so the whole
    // rule set applies to the concrete half of the body and keeps applying as rules are added.
    //
    // A `T`-typed expression goes quiet on its own: `cType` hands an unresolved name back unchanged, so it
    // lands in the `exprClass == ""` bucket ~40 callers already read as "not a class, take the raw-C path".
    // That is the pass's REACH, not a gap it hides — `--probe-templates` reports it as a column.
    //
    // Runs LAST, after every real emission: instantiation discovery is finished by then, so the walk
    // cannot register work the program does not use, and nothing downstream reads what it touches.
    void checkTemplatesAsWritten();
    bool _foreignWhole = true;                           // see setForeignWhole
    bool walkedAsWritten(const std::string& declFile) const;   // is a generic declared there one this walk takes?
    // The same walk for a generic TYPE or `enum` nobody instantiates. It could not exist before opaque
    // parameters: a `_genericTypes` entry is a SHAPE AWAITING SPECIALIZATION, not a class — its `when`
    // gates are unevaluated and its `ctors` map is not the one an instance gets — so handing it straight
    // to `emitClassDefinitions` failed 628 of 641 corpus fixtures when it was tried. What turns a shape
    // into a class is `registerGenericTypeInst`, and that needs real arguments; distinct synthetic ones
    // are exactly what an opaque parameter is. So this registers a probe instance and hands it to
    // `emitGenericTypeInst`, the very function a real instantiation goes through. Templates with one canonical
    // signature share their opaques (probeSignature), so a family that names itself registers once (KR-451).
    void checkTypeTemplatesAsWritten();
    SharedIdentifier probeConstArg();   // the placeholder a probe puts in a `const N: int32` slot
    SharedIdentifier constValueArg(int64_t v);   // a nameless comptime argument carrying `v`
    long _probeTypesWalked = 0;    // generic types given a probe instance
    // The probe's volume, printed as `--probe-templates`' `probe-total` line (KR-451): instances it registered,
    // registrations it asked for (a dedup hit included), and member-body scans it ran.
    long _probeRegistered = 0, _probeRequests = 0, _probeBodyScans = 0;
    // Set by the type half of the probe just before it registers a template's own instance, the one instance whose
    // member bodies a probe checks, and so the one whose bodies registration scans while probing. Consumed on entry;
    // the name that registration gives it lands in `_probeRootInst`, whether it registered it or found it registered.
    bool _probeRootNext = false;
    std::string _probeRootInst;
    std::set<std::string> _probeUnscanned;     // instances a probe registered without scanning their member bodies
    std::map<std::string, int> _probeSigIds;   // a generic type's canonical signature -> its shared opaques' id
    std::string _opaqueShareKey;               // set around buildOpaqueParams: name the opaques by that id
    std::set<std::string> valueParams(const std::string& key, const std::vector<std::string>& params,
                                      const std::vector<SharedIdentifier>& types);
    std::string probeSignature(const std::string& tmpl, const std::vector<std::string>& params,
                               const std::set<std::string>& values);
    void scanInstanceBodies(const ClassInfo& ci, const std::string& mangled);
    // A member that holds code (a method, a constructor, a destructor, an operator), handed over with the parameters
    // its body binds and what it returns; nothing for any other member. Every discovery walk takes its bodies from
    // here, a declaration's members or a type's registered ones, so a kind of member is listed once. Each walk kept a
    // list of its own and an operator was on none, so an instance named only in one was never made (KR-547).
    using BodyFn = std::function<void(SharedParameterList params, SharedIdentifier ret, SharedStatement body)>;
    void visitBody(ASTNode* member, const BodyFn& f);
    void forEachBody(const ClassInfo& ci, const BodyFn& f);
    void walkAdapterShare(const ImplEmit& e);   // one target's share of a `type adapter`, as its bodies are emitted
    // THE FILE RUNG, one predicate for every position: a reference to a symbol declared in ANOTHER file
    // requires that file to have `export`ed it. See the definition for the three deliberate blind spots.
    // True when `refFile` may name `key`; `quiet` answers without reporting (checkBindingName asks it).
    bool checkReach(const std::string& key, const std::string& spelled, const char* what, int line,
                    const std::string& refFile, bool qualified, bool quiet = false);
    std::string importedAs(const std::string& key) const;   // the name an import of this file gives `key`, or ""
    std::string declFileOf(const std::string& key) const;   // declaring unit of a resolved symbol, or ""
    std::string refFilePath() const;                        // the file a reference is written in, or ""
    // False until `_exported` is filled. Collection resolves names too, and the rung cannot be answered
    // against an empty export set — every reference would be rejected.
    bool _exportedReady = false;
    // A type spelling reaches no further than an `import` would: reject one naming a symbol its declaring
    // file does not `export`. Split out of `checkDeclaredTypes` because a LOCAL declaration gets this
    // clause alone, without the resolution half. Caller owns `_nsCtx`.
    void checkQualifiedExport(const SharedIdentifier& t, const char* what);
    // `null` into a slot whose declared type is a safe kama type — rejected. The sibling of the `== null`
    // rule, for the STORE direction. `whereClause` completes "so ___ cannot be `null`".
    void rejectNullInit(SharedIdentifier declType, SharedExpression init, const char* what, int line);
    bool rejectNullValue(const std::string& dstCType, SharedExpression value, const char* what, int line);
    std::string nullRepair(const std::string& ctype);
    std::set<const ASTNode*> _callbackNulls;   // each `null` an `extern fn`'s callback argument may yield
    void allowNullCallback(const std::string& calleeCName, const ParamSig& p, ASTNode* value);
    // The first expression type check kama has ever had. KINDS only — the four families a value can
    // belong to, not its width. `Unknown` is the whole design: it is what everything the classifier
    // cannot answer becomes, and it never diagnoses. Widening/narrowing WITHIN a kind is milestone 6.
    enum class TKind { Unknown, Num, Bool, Str, Aggregate };
    TKind kindOfCType(const std::string& ct);            // kind of an already-lowered C type name
    TKind declTypeKind(SharedIdentifier type);           // kind of a DECLARED kama type node
    TKind exprKind(SharedExpression e);                  // kind of an expression; Unknown unless certain
    // The LOWERED C type of any expression, "" when not certain. Total, and "" NEVER diagnoses — it is
    // `TKind::Unknown` one level down. This is the resolver every finer rule composes from: the kind
    // rule above reads it through `kindOfCType`, and width/conversion checking will read it directly.
    std::string typeOfExpr(SharedExpression e);
    std::string typeOfExprImpl(SharedExpression e);      // the uncached body; call typeOfExpr
    // KR-78: the three expression classifiers (`typeOfExpr`, `exprClass`, `exprIsString`) each ask about an
    // operator's operands, and each operand asks about ITS operands, so in `f(x) + f(x) + …` every level
    // re-walked the whole subtree below it — analysis grew as n^3.5 in the chain length (3.2 s at 70 terms).
    // One memo per OUTERMOST query: a query reads the emitter's state and never changes it, so within one
    // the answer for a node is fixed; across queries it is not (a local is declared, a `match` arm binds, a
    // generic body is re-walked under another substitution), so the memo is dropped when the outermost
    // query returns. Keyed by node address, which is stable for that long.
    struct ClassifierMemo {
        int depth = 0;
        std::unordered_map<const ASTNode*, std::string> type, cls;
        std::unordered_map<const ASTNode*, bool> str;
    };
    ClassifierMemo _clsMemo;
    struct ClassifierQuery {   // RAII: the outermost one clears the memo on the way in and out
        ClassifierMemo& m;
        explicit ClassifierQuery(ClassifierMemo& memo) : m(memo) { if (m.depth++ == 0) clear(); }
        ~ClassifierQuery() { if (--m.depth == 0) clear(); }
        void clear() { m.type.clear(); m.cls.clear(); m.str.clear(); }
    };
    std::string classifierCType(SharedIdentifier type);  // cType, but "" wherever cType would DIAGNOSE
    // The `match` subject's variant class, QUIETLY — the same four-step recovery `emitMatchSwitch` does
    // (`exprClass`, through a `give` hand-off, the discovery-stashed inline instance, the qualified
    // variant name), with no diagnostic on failure. "" when it is not a resolvable variant class, which
    // is the only answer a total classifier may give. `inlineSubj` (optional) reports steps 3–4.
    std::string matchSubjectClassQuiet(MatchNode* m, bool* inlineSubj = nullptr, std::string* handleCls = nullptr);
    // Install one arm's payload bindings for the duration of classifying that arm's value. Binds the
    // subject instance's type args itself, per resolution — the caller must NOT hold them open.
    std::vector<SavedLocalType> bindArmPayloadTypes(const ClassInfo& ci, const SharedMatchArm& a);
    void bindArmBlockLocals(const SharedMatchArm& a, std::vector<SavedLocalType>& bound);
    struct ArmSources {
        CEmitter& em; std::vector<SavedLocalType> bound;   // the block's locals have their types while this lives
        std::vector<SharedExpression> values; std::set<std::string> locals;
        ArmSources(CEmitter& e, const SharedMatchArm& a);
        ~ArmSources();
        bool place(const std::vector<std::string>& p) const { return !p.empty() && locals.count(p[0]); }
    };
    void noteNumericHandoff(const std::string& dstCType, SharedExpression value,
                            const char* what, int line);   // M5a measurement; silent unless the flag is on
    void noteNumericOperands(int opToken, SharedExpression lhs, SharedExpression rhs,
                             const char* posWhat, int line);   // the seventh position; same flag, same rows
    // Type IDENTITY, which the kind rule above cannot express. `TKind` has five buckets, so two DISTINCT
    // kama types that land in the same bucket are interchangeable at every hand-off — and the numeric
    // rules cannot catch them either, because they bail on any C spelling that is not a name they know.
    // A family is a set of types whose members are mutually non-interchangeable AND recognizable from an
    // already-lowered C type. `None` is silent, exactly as `TKind::Unknown` is.
    enum class IdFamily { None, Enum, Num, Sig, Char };
    IdFamily idFamilyOf(const std::string& ct);
    static const char* idFamilyName(IdFamily f);
    void noteTypeIdentity(const std::string& dstCType, SharedExpression value,
                          const char* what, int line);     // the identity measurement; same hidden flag
    void noteTypeIdentityOperands(int opToken, SharedExpression lhs, SharedExpression rhs,
                                  const char* opName, int line);
    std::string idTypeName(const std::string& ct);       // the name a diagnostic gives an identity-bearing type
    bool classDeclaresContract(const std::string& cls, const std::string& itf);
    // KR-406 — what a leaf inherits: the first contract in `ci`'s chain that `match` accepts, on `ci` or on an ancestor.
    // An ancestor's counts when it DECLARES it (`implements`), never when it derives it (`@generate`): a derived body
    // walks the ancestor's own fields, so the leaf's would be left out. `derivesContract` says which a class did.
    bool chainReachesContract(const ClassInfo& ci, const std::function<bool(const std::string&)>& match) const;
    bool derivesContract(const ClassInfo& k, const std::string& itf) const;
    std::string contractTemplateLeaf(const std::string& itf) const;   // `Equatable` for `Equatable<Shape>`, a leaf as is
    // Contracts a class needs a `C__kama_as_I` vtable for — its own plus every one reached through a base — and
    // whether an inherited one was declared static-only by whichever class in the chain declared it.
    std::vector<std::string> contractsToEmitFor(const ClassInfo& ci) const;
    bool contractIsStaticOnlyFor(const ClassInfo& ci, const std::string& itf) const;   // itf on `cls` or any base
    std::string handleContractOf(const std::string& c, const std::string& itf);
    std::map<std::string, int> condMoves(const std::map<std::string, MoveState>& before, int line,
                                         const StatementNode* loop = nullptr, const SharedExpression& test = nullptr);
    // KR-261 — a consuming method (`give fn`); see the block above lvalueMoveKey.
    std::string consumingFieldKey(SharedExpression e);
    bool consumingFieldIsParam(const std::string& key);
    void checkThisUsable(const std::string* field, int line);
    void seedConsumingReceiver(ClassInfo& owner);
    std::string consumeReceiverKey(SharedExpression receiver, int line);
    void checkConsumingDecl(ClassMethodDeclarationNode* md, const std::string& typeShown, const char* refusedKind,
                            bool inHierarchy);
    // KR-395, a `shared fn`: a method whose receiver is the `Shared` holding its object. The call is the proof, so
    // every call is judged where it is emitted (emitDispatch), and what that leaves is read out of the C the build
    // produced (scanCBodies): a use of the method's C name that the rule did not mark is refused.
    //   _sharedFnBody   emitting a `shared fn`'s body, where `this` is the handle and a `shared fn` may be called on it
    //   _sharedThisC    there, the C type of `Shared<This>`: what the hidden local is, and what ThisHandleNode builds
    //   _derefFrom      the class a call was auto-dereferenced from, for the dispatch it reaches and no other
    //   _sharedCallOk   the next direct call emitted is one the rule accepted: emitReorderedCall marks it in the C
    //   _sharedFnNames  each `shared fn`'s C name -> the method as written, for the refusal
    bool               _sharedFnBody = false;
    std::string        _sharedThisC;
    std::string        _derefFrom;
    std::vector<int>   _derefCaps;               // what the steps to this dispatch hand back (derefCap)
    bool               _derefInside = false;     // ...and whether they lead inside what the receiver names or holds
    bool               _derefReadOnly = false;   // the step that led to this dispatch was `deref()`: later steps are too (KR-664)
    bool               _sharedCallOk = false;
    std::map<std::string, std::string> _sharedFnNames;
    struct UnprovenSharedCall { std::string caller, callee, file; int line; };
    std::vector<UnprovenSharedCall> _unprovenSharedCalls;
    bool isSharedMethod(const MethodInfo* mi) const;
    void checkSharedDecl(ClassMethodDeclarationNode* md, const std::string& typeShown, const char* refusedKind);
    void checkImmutableMethodDecl(ClassMethodDeclarationNode* md, const std::string& typeShown);
    void bindSharedThis(const std::vector<SharedCompilationUnit>& units);
    bool sharedReceiverOk(const MethodInfo* mi, const std::string& method, const std::string& owner,
                          const std::string& derefFrom, SharedExpression recvExpr, int line);
    bool rejectThisHandleWrite(SharedExpression place, int line);
    void reportUnprovenSharedCalls();
    bool valueReachesContract(SharedExpression e, const std::string& c, const std::string& itf);
    // A concrete value bound to a contract it does not implement. One-sided: silent unless certain.
    void rejectContractNonConformance(const std::string& itf, SharedExpression value,
                                      const char* what, int line, bool armsJudged = true);
    std::string sigShapeNote(const std::string& srcCType, const std::string& dstCType);
    // Two distinct types that share a C spelling, at a hand-off. The identity peer of
    // `rejectNumericConversion`, for the families it and the kind rule both skip.
    void rejectTypeIdentityMismatch(const std::string& dstCType, SharedExpression value,
                                    const char* what, bool isInit, int line);
    void rejectNumericConversion(const std::string& dstCType, SharedExpression value,
                                 const char* what, bool isInit, int line);   // M6: no implicit conversion
    void rejectMixedOperands(int opToken, SharedExpression lhs, SharedExpression rhs,
                             const std::string& opName, int line);   // M6: the seventh position
    std::string indexElemTypeRaw(SharedExpression e);    // `a[i]`'s element type, class OR primitive
    static const char* kindName(TKind k);                // the word a diagnostic uses for a kind
    std::string valueNoun(TKind k, SharedExpression e);   // ...and for a VALUE: an aggregate is named by its type (KR-166)
    std::string unwrapHint(TKind want, SharedExpression e); // an Optional/Result whose payload is `want`: take it out
    static std::string unwrapHow(const std::string& leaf);  // the text of that way out, by the wrapper's leaf
    // Initializer whose KIND cannot be the declared type's. `what` completes "so ___ cannot be …".
    void rejectInitKindMismatch(SharedIdentifier declType, SharedExpression init, const char* what, int line);
    // The type `e` is declared as, when that type can never BE null; "" when `null` is legitimate there.
    // Resolves a bare local through its DECLARED type node before falling back to `exprClass`, which is
    // empty for a primitive and so cannot tell an `int32` from an `UnsafePtr`.
    std::string neverNullType(SharedExpression e);
    // Fall-off-the-end analysis: a non-void function must return on every path (or diverge).
    void checkReturns(FunctionDeclarationNode* fn, ClassMethodDeclarationNode* md, const char* what);
    bool alwaysExits(const SharedStatement& s) const;   // provably returns or diverges (one-sided: no => "cannot prove")
    bool isFloorBuiltinCall(const IdentifierNode* id) const;
    bool exprDiverges(const ASTNode* n) const;          // a `panic(...)` call
    bool hasLoopBreak(const SharedStatement& s) const;  // a `break` escaping THIS loop
    bool exprHasLoopBreak(const SharedExpression& e) const;   // ...in a `match` arm block inside an expression
    bool isLiteralTrue(const SharedExpression& e) const;
    // A ctor call spelled on a generic TEMPLATE name (`Box.make(…)`) — resolved from the assignment
    // target, so the two assignment paths share this one predicate. See the definition.
    bool isGenericDotCtorCall(ASTNode* r);
    std::string ptrElemType(SharedExpression e);   // if `e` is a raw `this.field[i]` where field is UnsafePtr<T>, the element C-type; else ""
    // The class `p[i]` points at when `p` is a raw pointer that is NOT a field (a local, a parameter, an element of an
    // array of pointers), from the pointer's own C type; else "". Only a `match` subject and a `borrow` host ask (KR-364).
    std::string rawPtrIndexElem(SharedExpression e);
    std::string rawPointeeCType(SharedExpression e, bool allowConst = false);  // pointee class of an `UnsafePtr<T>` expression (drop(ptr:)'s gate), "" otherwise
    bool inReadOnlyFormBody() const;
    std::string ptrLocalElemType(SharedExpression e);  // if `e` is `buf[i]` on a local/param/static UnsafePtr<T>, the element C-type; else "" (never a store's class)
    std::string exprClass(SharedExpression e);          // class name of expr, "" if unknown/primitive
    std::string memberFieldClass(std::string recv, MemberAccessNode* ma);   // the class of field `ma` off a `recv` receiver (auto-deref), ""
    bool fieldOnWrapper(const std::string& cls, const std::string& field);   // a handle's own field here, not its pointee's (KR-614)
    bool methodPastWrapper(const std::string& cls, const std::string& method);   // a call goes past a handle's own method it may not call (KR-663)
    std::string derefStep(const std::string& cls);   // one step down a handle: a smart pointer's object, a `Deref<T>` pointee, ""
    std::string memberHolder(const std::string& cls, const std::string& member, bool field,
                             std::vector<std::string>* chain = nullptr);   // the type on `cls`'s deref chain whose member is named (KR-664)
    std::vector<MethodInfo*> derefAccessors(const std::vector<std::string>& chain, SharedExpression recv, bool* readOnly);
    std::vector<std::string> derefCoercion(const std::string& cls, const std::function<bool(const std::string&)>& fits);   // KR-664
    bool rejectReadOnlyStep(const std::string& as, const std::vector<std::string>& chain, const std::string& what,
                            const std::string& declare, int line);
    std::string derefCoercionC(const std::vector<std::string>& chain, std::string p, bool wantMut, SharedExpression from,
                               std::string* readOnlyAt = nullptr);
    std::string receiverClass(SharedExpression e);      // exprClass, widened for a place reached THROUGH a raw element — see the definition
    std::string callReceiverClass(SharedExpression e);  // the class a method call's receiver names: emitMethodCall's rule, and callReturnTypeRaw's
    std::string conformanceReturnType(const std::string& implTy, const std::string& contract, const std::string& member);  // a contract-first member's declared return
    std::string exprClassImpl(SharedExpression e);      // the uncached body (see ClassifierMemo)
    // a MARKED hand-off whose SOURCE class did not resolve, into a destination that owns — a compiler bug, refused loudly
    void rejectUnresolvedHandoff(const std::string& srcCls, const std::string& dstCType,
                                 SharedExpression e, int handoff, const char* what, int line);
    std::string receiverScalarCType(SharedExpression e); // C scalar type of a primitive receiver place (`p.x`, `arr[i]`), "" if none
    // The exact KAMA type node behind a place expression (local/param/foreach binding, or a field through an
    // instance) — the only channel that keeps `char` apart from `uint32`, which share the C type `uint32_t`.
    SharedIdentifier receiverTypeNode(SharedExpression e);
    bool exprIsChar(SharedExpression e);                // true iff `e`'s kama type is `char` (a char literal, local/param/foreach binding, or a char field)
    int holeBuiltinType(SharedExpression e);            // IDENTIFIER_*_VAL of an interp hole's numeric kama type (local/param/field/literal), 0 if unknown
    void emitHoleSpec(const std::string& fv, SharedExpression hole, const std::string& spec);  // format-specifier fast-path for `${x:spec}`
    void emitHoleInto(const std::string& fv, SharedExpression hole, SharedString spec);        // render one hole into Formatter `fv` (spec / char / Formattable dispatch); shared by plain + tagged interpolation
    std::string lvalueCType(SharedExpression e);        // C type of an lvalue local/param/field, KEEPING collection/string types
    bool exprIsString(SharedExpression e);              // true iff `e` statically has kama type `string` (kama_string)
    bool exprIsStringImpl(SharedExpression e);          // the uncached body (see ClassifierMemo)
    std::string hoistStringTemp(SharedExpression e);    // owned-string RVALUE -> a scope-dtor'd temp (frees it); "" for lvalue/literal/non-string
    void emitStruct(ClassInfo& ci);
    void emitVariantStruct(ClassInfo& ci);   // tag + union layout of a discriminated-union enum
    void emitClassPrototypes(ClassInfo& ci);
    void emitClassDefinitions(ClassInfo& ci);
    // Emits a method / operator / named-`ctor` body. There is no `isCtor` flag: a named `ctor` is a static
    // factory with no `self`, so it needs none of the instance-ctor prologue the flag used to select.
    // `memberName` is the KAMA name of the member being emitted (not the mangled `cName`) — the mint grant
    // asks whether a `@viewable` contract declares a member by that name, and the mangled form cannot be
    // split back apart reliably once a generic instance is in it.
    void emitMethodOrCtorBody(const std::string& cName, const char* retType,
                              SharedParameterList params, SharedBlock body,
                              ClassInfo& owner, bool isConstMethod = false,
                              bool isStatic = false, bool isUnsafe = false,
                              const char* memberName = nullptr,
                              SharedAttributeList attrs = SharedAttributeList());
    // The `__attribute__((...))` a member attribute lowers to, computed by emitMethodOrCtorBody and
    // consumed by the signature line inside it. A member is not on declAttrPrefix's two function paths.
    std::string _memberAttrPrefix;
    // Bring zero-inited storage of class `ty` (named `nm` in C) up to a valid empty state — field
    // initializers, each field's `default` ctor, and the vtable pointer. Shared by the bare class-local
    // declaration path and by a `ctor`'s implicit `this` storage, which must agree exactly.
    // `moveKey` is the prefix under which the fill seeds per-field MOVE STATE; it defaults to `nm`
    // but differs where the C name differs from the source name (a ctor's storage: `__self` / `this`).
    void emitAggregateFill(const std::string& nm, const std::string& ty, int lineNo, int depth,
                           const std::string& moveKey = std::string(),
                           SharedExpression baseInit = SharedExpression(),
                           const std::set<std::string>* onlyFields = nullptr,
                           const FillHook* filledHook = nullptr,
                           int* heldCheck = nullptr);   // F5: the fill's last land check, for the caller to write
    // `this` in a ctor is `self`, a `T*`. True where the destination wants the `T` BY VALUE (a return temp,
    // a variant payload) and the pointer must therefore be dereferenced.
    bool ctorThisAsValue(SharedExpression e, const std::string& dstCType) const;
    std::string emitMemberAccess(MemberAccessNode* ma);
    void             rejectBaseMember(MemberAccessNode* ma);
    int              readMaxDepth(const SharedModifier& mod, int line);
    bool             isThisBase(SharedExpression e);
    void             rejectThisAssign(SharedExpression rhs, int line);   // `this = …` anywhere (KR-140)
    bool             exprMentionsThis(SharedExpression e);
    SharedExpression baseInstallOf(SharedStatement st);
    void             checkBaseInstall(ClassInfo& owner, SharedBlock body, int ctorLine, const CtorInfo* self);
    std::string emitMethodCall(InvocationNode* call, MemberAccessNode* recv);
    // A queued receiver comparison (`_recvAliasPending`) its call never placed is refused when the call's emission ends.
    struct RecvAliasGuard {
        CEmitter* e; const void* key; int line;
        ~RecvAliasGuard() {
            auto it = e->_recvAliasPending.find(key);
            if (it == e->_recvAliasPending.end()) return;
            for (auto& c : it->second)
                e->unsupported((c.shownArg + " and the receiver " + c.shownRecv + " may name one element, and this call "
                                "has no place to compare them when it runs — pass a distinct place, or copy one into a "
                                "local first").c_str(), line);
            e->_recvAliasPending.erase(it);
        }
    };
    // The later-write rule's sentence for the receiver, said once the arguments are emitted and only if they said
    // nothing: a `give` of the receiver in an argument is KR-644's to refuse, in its own words.
    struct LaterSay {
        CEmitter* e; std::string msg; const ASTNode* at = nullptr; long mark = 0;
        ~LaterSay() { if (!msg.empty() && e->_diagAttempts == mark) e->unsupported(msg.c_str(), at); }
    };
    void judgeReceiverArgs(InvocationNode* call, SharedExpression receiver, const std::string& cls, const std::string& mcls,
                           MethodInfo* rmi, const std::string& method, const MethodInfo* opMi, long recvSaid,
                           LaterSay& recvMoved,   // a call's receiver against its arguments (KR-655)
                           std::vector<SharedExpression>* kept = nullptr);   // the views it may keep, for the caller to widen
    // An operator judged as the call it is (KR-655) for as long as its operands are emitted: its receiver (the
    // method form's left operand, the indexed value) against its operand or index, by judgeReceiverArgs. The free form
    // takes both by value and has no receiver.
    struct OperatorCallJudge {
        std::shared_ptr<InvocationNode> call;     // the call the rules key on: `receiver.<op>(<param>: operand, …)`
        std::map<std::string, std::string> names; // each parameter as its operand is said: "index", "right-hand operand"
        std::unique_ptr<RecvAliasGuard> guard;
        LaterSay say;
        std::string shown;                        // as the author wrote it: `operator+`; a comparison's own token, `==`
        OperatorCallJudge(CEmitter& e, SharedExpression receiver, const std::string& cls, MethodInfo* op,
                          const std::vector<SharedExpression>& operands, int line, const std::string& as = std::string());
    };
    // An operator's call, emitted through emitReorderedCall as a method's is (KR-655): `self` is the receiver's address,
    // "" for the free form; `params` replaces the operator's own (an integer index, handed over untyped).
    // `reads`: a writable `operator[]` that writes nothing where it stands (indexOnlyReads).
    std::string emitOperatorCall(const OperatorCallJudge& judged, MethodInfo* op, SharedExpression receiver,
                                 const std::string& self, int line, const std::vector<ParamSig>* params = nullptr,
                                 bool reads = false);
    std::map<std::string, std::string> _pendingOperandNames;   // ...its operands' words, taken by emitReorderedCall
    bool        isTypeReceiver(MemberAccessNode* ma, std::string& outType);            // X.name -> X is a type?
    std::string unpinnedCtor(const std::string& disp, const std::string& method);   // "cannot tell which `Box` …"
    std::string unpinnedCtorReceiver(SharedExpression receiver);   // that sentence when `receiver` is such a ctor
    std::string madeShallow(const std::string& cls);
    std::string dotOnTypeInstance(MemberAccessNode* recv, const std::string& typeName,
                                  InvocationNode* call = nullptr); // X::<A>.name -> the instance
    std::string newVariantEnum(ObjectCreationNode* oc, const std::string& elem);
    std::string newVariantValue(const std::string& enumC, ObjectCreationNode* oc);
    SharedIdentifier inferDotCtorInstance(InvocationNode* inv, std::map<std::string, SharedIdentifier>& localTys);
    // Set when the header starts emitting: from here a generic instance registered for the first time would
    // have no struct or bodies, so an inference that needs one may only READ what discovery registered.
    bool _discoveryClosed = false;
    // What a member reached through a TYPE actually is, and the one sentence that names its right spelling.
    // Shared by the call path (`V.f(...)`, emitDotOnTypeCtorCall) and the read path (`V.f`,
    // rejectDotOnTypeRead) so the two can never disagree on how the `::`/`.` split is written.
    enum class DotMemberKind { Field, Const, Static, Ctor, Method };
    std::string dotOnTypeAdvice(DotMemberKind k, const std::string& disp, const std::string& typeName,
                                const std::string& member);
    // `nm` is bound as a VALUE here (local, param, field of the enclosing type, module static, comptime
    // param, function) — the set a `.` head resolves through before it could mean a type. A live binding
    // WINS over a same-spelled type, the precedence isTypeReceiver uses.
    bool isValueName(const std::string& nm, SharedStringList qualifier);
    bool isDataName(const std::string& nm, SharedStringList qualifier);   // a binding or module variable, not a function
    // A function's NAME where a value is wanted (`a * pi`, `float32 x = pi`): refused, naming the call. A
    // function is a value only where a `fnptr` is — see the definition.
    bool rejectFunctionAsValue(SharedExpression e, const char* what, int line, const std::string& dstCType = std::string());
    bool rejectFunctionAsBindable(const std::string& dstCType, SharedExpression value, const char* what, int line);
    // A condition takes a `bool` — there is no implicit truthiness (SPEC). Refuses a value of another kind.
    void requireBoolCondition(SharedExpression e, const char* what, int line);
    // `X.name` with no call, where `X` is a TYPE: an enum variant, a field, a `comptime` constant, a static
    // or a method reached with the constructor spelling. Reports and returns true; false when `X` is not
    // a type at all (the identifier arm then says what `X` is not).
    bool rejectDotOnTypeRead(MemberAccessNode* ma, IdentifierNode* head, const std::string& field);
    // `v.zz` on a value whose class is known and has no such field: a method named without its call, an
    // unproven bound on an opaque parameter, or simply no field of that name.
    void rejectMissingField(ClassInfo* ci, const std::string& cls, MemberAccessNode* ma, const std::string& field);
    std::string newFactoryCall(const std::string& cls, ObjectCreationNode* oc, int lineNo,   // new Type.name(...) factory
                               const std::string& intoPtr = "", bool* builtInto = nullptr);
    std::string newFactoryStore(const std::string& cls, ObjectCreationNode* oc, int lineNo, const std::string& slotPtr);
    // Does `new` write a value into the slot it allocates? A named ctor does, and so does an enum variant
    // (`new Geo::Point()`), which has no ctor name. Every heap destination asks HERE: the contract-handle
    // branches once asked `oc->ctorName` alone and left a variant's box uninitialized.
    bool        newBuildsValue(const std::string& cls, ObjectCreationNode* oc);
    std::string newElemCType(ObjectCreationNode* oc);      // the type a `new` boxes (KR-470: a value's own)
    std::string newValueUntyped(ObjectCreationNode* oc);
    std::string newShown(ObjectCreationNode* oc, const std::string& cls);
    std::string newValueText(ObjectCreationNode* oc);
    std::string newContractVtbl(const std::string& cls, const std::string& T, ObjectCreationNode* oc);
    void        emitNewFactoryMove(const std::string& cls, const std::string& slotPtr,  // new Type.name(...) construct
                                   ObjectCreationNode* oc, int lineNo, int depth);
    bool        ctorIsFallible(ObjectCreationNode* oc);                                 // new Type.name(...) ctor returns Result?
    std::string emitFallibleNewBox(const std::string& target, const std::string& lval, // M4b: fallible new -> Result<Owned<T>,E>
                                   ObjectCreationNode* oc, int srcLine);
    std::string tryNewCtorStmt(const std::string& cls, ObjectCreationNode* oc, int srcLine, const std::string& place);
    std::string emitTryNewBox(const std::string& target, const std::string& lval,      // M-step5: try new -> Optional<Owned<T>>
                              ObjectCreationNode* oc, int srcLine);
    std::string emitTryCast(const std::string& target, const std::string& lval,        // try cast<T> -> Optional<T>
                            CastNode* cst, int srcLine);
    // KR-504: a conversion one of whose ends is a type parameter or a type that converts through `Castable`'s members.
    enum BoundConv { BC_None, BC_Refused, BC_Probe, BC_Lower };
    BoundConv judgeBoundConversion(CastNode* v, const std::string& dst, const std::string& src);
    std::string boundConversion(CastNode* v, const std::string& dst, const std::string& src);   // `cast`, `truncate`
    std::string boundTryConversion(CastNode* v, const std::string& dst, const std::string& src,
                                   const std::string& target, const std::string& lval);         // `try cast`
    MethodInfo* conversionMember(ClassInfo* ci, const char* name);
    std::string fnOfOptional(const std::string& cls);
    bool zeroNullsFn(const std::string& ct, std::string& at, std::vector<std::string> within = {});
    std::string neverNullFn(const FieldInfo& f, const std::string& at);
    std::string nullableAdvice(const FieldInfo& f, const std::string& at, const char* how);
    std::string tagOf(const std::string& cls, const std::string& place);
    std::string payloadOf(const ClassInfo& ci, const std::string& place, const std::string& variant, const FieldInfo& f);
    static std::string nullableAt(const std::string& place);
    bool optionalSome(const std::string& optC, std::string& payloadC, std::string& field);
    std::string castUnwrap(const std::string& optC, const std::string& call, const std::string& conv, int line);
    // The enum cType a variant literal names (`IoError::NotFound` / `IoError::Other(...)`), or "" if `e`
    // isn't a variant reference. `exprClass` returns "" for a variant literal (its type comes from context),
    // so Model-C error boxing resolves the source enum through this.
    std::string variantExprEnumCType(SharedExpression e);
    std::string emitDotOnTypeCtorCall(InvocationNode* call, MemberAccessNode* recv, const std::string& typeName);
    // Does an invocation (a free-fn / method call) return a PLACE (`fn ref T` — a borrow), not a fresh
    // owned value? Used to gate materialize-and-drop of an owned rvalue receiver: a place must NOT be
    // dropped (dropping a copy of a borrow would double-free). isPlaceReturn is the discriminator.
    bool invocationReturnsPlace(InvocationNode* iv);
    // `globalHeap::<Pool>()` — the intrinsic naming the declared `@globalAllocator` instance (KR-66).
    // Recognized by NAME, as `addr`/`sizeof`/`drop` are, and only in the TURBOFISH form: a plain
    // `globalHeap()` a user happens to declare still resolves to their function. FIVE sites have to agree
    // on the answer (emitInvocation, callReturnTypeRaw, invocationReturnsPlace, borrowArgRoot and the
    // ref-return escape rule), which is why this is one predicate and not five string compares.
    bool isGlobalCall(ASTNode* n) const;
    // The declared type `global::<T>()` names (the allocator's or a board hook's), or "" when `T` is none of them.
    std::string globalInstanceType(InvocationNode* inv);
    // The C global holding a declared instance of `type`: `kama_global_allocator`, `kama_monotonic_clock`, ...
    std::string globalInstanceName(const std::string& type) const;
    void checkBoardHooks();   // KR-341 R2: each hook's rules, and a bare-metal program reaching a service no hook supplies
    // Does a returned place root in storage that outlives every frame? True for a module `static` and for
    // the global-allocator instance — see the ref-return rule in emitStatement.
    bool rootHasStaticStorage(SharedExpression e) const;
    MethodInfo* placeMethodOf(const std::string& cls, const std::string& method);   // resolve through `Deref<T>`
    MethodInfo* derefAccessor(const std::string& cls, SharedExpression recv, bool* isConstPlace = nullptr,
                              bool readOnlySoFar = false);   // `derefMut` or `deref` for this receiver
    std::string derefFnName(const std::string& cls, bool wantMut);   // the C name of the half a string-built site should call
    // Dispatch a call on a receiver of static class `clsName`, given the C pointer
    // expression `recvPtr` (e.g. "self" or "&(c)"): virtual -> via __vptr; else direct.
    // `site`, when non-null, is the source identifier the method was spelled at: the resolved method is
    // recorded against it for the reference index (M6 B3). Defaulted, like resolveUserName/resolveFunc,
    // so the compiler-internal callers with no user spelling in hand are unaffected.
    std::string emitDispatch(const std::string& clsName, const std::string& recvPtr,
                             const std::string& method, SharedArgumentList args, int srcLine,
                             const IdentifierNode* site = nullptr, SharedExpression recvExpr = nullptr);
    // Nothing is constructible by default: reject a nameless `Type(...)`/`new Type(...)`, with advice that
    // offers `of`/`zero` only for a transparent value. True if it rejected. Exempts intrinsic/extern.
    bool rejectNamelessConstruction(const ClassInfo& ci, const std::string& disp, bool viaNew, int srcLine);
    void checkNamelessNewBanned(ObjectCreationNode* oc, int line);   // the `new` entry point into the above

    // Statements
    void emitStatement(SharedStatement stmt, int depth);
    void emitStatementBody(SharedStatement stmt, int depth);
    // KR-796: a loop of numbers alone, over local copies of the headers of the arrays it indexes.
    struct LoopScan;
    struct LoopHeaders { std::map<std::vector<std::string>, std::string> at; std::vector<std::string> decls; };   // place -> its copy
    LoopHeaders* _loopHeaders = nullptr;          // those of the loop being emitted
    std::map<std::string, bool> _numberFns;       // a function called in one -> whether it computes with numbers alone
    bool emitLoopOverHeaders(SharedStatement loop, int depth);
    std::string loopHeader(SharedExpression recv, const std::string& cls, const std::string& addr);
    bool emitLadderFlat(IfNode* head, int depth);   // an `else if` ladder past 64 arms, one C `if` an arm (KR-307)
    // The move state after an `if`: each name it started with, merged from its two arms into `_moveState`.
    void joinIfArms(const std::map<std::string, MoveState>& before, const std::map<std::string, MoveState>& thenState,
                    const std::map<std::string, MoveState>& elseState, bool thenDiv, bool elseDiv);
    void emitAsm(AsmNode* a, int depth);   // `asm("...")` -> `__asm__ __volatile__("..." : : : "memory")` (MCU 6a)
    // std::log v2 (M7): recognize a `logError/Warn/Info/Debug/Trace(tag:, msg:)` facade call statement and
    // lower it in place — compile-strip below the floor + a runtime `kama_log_enabled` guard with the message
    // built INSIDE it (zero cost when filtered). `logFacadeLevel` returns true + the level ordinal (0..4) iff
    // `iv` resolves to a std::log facade fn (in a log-importing program) with both `tag:`/`msg:` present.
    bool logFacadeLevel(InvocationNode* iv, int& level);
    void emitLogFacade(InvocationNode* iv, int level, int depth);
    // Bind a facade string argument to a stable `kama_string` lvalue and return its temp name (usable as a
    // span via `.data`/`.len` and by address via `&`); an owned rvalue (interpolation/concat) becomes a
    // scope-dtor'd temp (dropped via dropCondTemps at the guard/wrapper it was hoisted into), a literal/lvalue
    // is a borrow temp (no drop). Setup is flushed into `_hoisted` at `depth`.
    std::string logSpanOf(SharedExpression e, int depth);
    std::string isolateStackArg(SharedExpression stack, int line, const std::string& whose);   // a `stack:` clause, or ""; `whose` says what it sizes
    // KR-313: what a child starts with — nothing, one place's address, or a record of every argument (spawnArgs).
    // `owns`: a field of the record has a destructor, and `<rec>__kama_drop` drops them (a spawn that fails, KR-502).
    struct SpawnArgs { enum Kind { None, Place, Record } kind = None; std::string rec, val; bool owns = false; };
    std::string holdSpawnRecord(const SpawnArgs& args, const std::string& at, bool boxed, std::string& clear);
    bool spawnArgs(IsolateNode* iso, InvocationNode* inv, const FuncSig& sig, bool held, SpawnArgs& out);
    const FuncSig* isolatePrep(IsolateNode* iso, bool held, SpawnArgs& args);   // shared front half of both forms
    std::string isolateTrampoline(const FuncSig& sig, const SpawnArgs& args, bool boxed);
    bool bundleBorrow(IsolateNode* iso, ArgumentNode* argNode, const ParamSig& p, const std::string& fname);
    void emitIsolate(IsolateNode* iso, int depth);   // `spawn worker(p: give x);` — deferred-join scope child (M4)
    std::string emitIsolateExpr(IsolateNode* iso);   // `Isolate h = spawn worker(...)` — RAII handle form
    // KR-3: `spawn fiber` — a child on this isolate's scheduler (docs/design/fibers.md decisions 9, 10).
    std::string fiberTargetRefusal() const;          // why this target has no fibers yet, or ""
    std::string threadTargetRefusal(const std::string& form) const;   // why this target starts no isolate, or ""
    const FuncSig* fiberPrep(IsolateNode* iso, bool held, SpawnArgs& args);
    std::string fiberUnstarted(const std::string& drop);   // a trampoline's check for a landing that came first (KR-502)
    std::string fiberReturned(const std::string& rc);      // ...and for one that came before its entry returned (F5)
    std::string holdReturnValue(const std::string& tmp, const std::string& cType, int depth);   // a `return`'s value, held while it unwinds
    const FuncSig* spawnEntry(IsolateNode* iso, InvocationNode* inv);
    std::map<std::string, FuncSig> _instSigs;   // a generic instance a `spawn` starts -> its signature (spawnEntry)
    const FuncSig* jobPrep(IsolateNode* iso, SpawnArgs& args);
    void emitJob(IsolateNode* iso, int depth);       // `spawn job step(a: ref w.ai);` — a job child of its `scope`, on the pool
    bool isBareMetal() const;
    void emitFiber(IsolateNode* iso, int depth);     // `spawn fiber work(job: give j);` — a child of its `scope`
    std::string emitFiberExpr(IsolateNode* iso);     // `Fiber<R> f = spawn fiber work(…);` — the held form
    bool spawnArgReads(IsolateNode* iso, const ArgumentNode* a);   // that argument's parameter is a `const ref`
    void emitScope(ScopeNode* sc, int depth);        // `scope { }` — structured concurrency + join barrier (M4)
    void emitBorrow(BorrowNode* bn, int depth);      // `borrow h as v { }` — the lexical window a view is minted into
    void emitParallelFor(ParallelForNode* pf, int depth);   // `parallel_for (ref T e in coll) { }` — disjoint-slice data-parallel (M6.3)
    SharedIdentifier parforViewType(SharedIdentifier elem);  // synthesize the `View<elem>` type node the loop iterates (M6.3)
    bool parforReads(ParallelForNode* pf);   // its workers only read what it splits: `const ref T e`, or a `View<const T>` chunk
    Scope* innermostTaskScope();                     // nearest enclosing `scope { }`, or null
    int    innermostTaskScopeIndex();                // its _scopes index, or -1
    bool   loopInsideTaskScope();                    // a loop body lies between that scope and here
    int    findScopeDeclaring(const std::string& name);   // _scopes index that declares `name`, or -1 (a param)
    int    findScopeBinding(const std::string& name);     // ...counting `match` and `foreach` binders too
    void emitBlock(BlockNode* block, int depth);
    void emitBlockScoped(BlockNode* block, int depth, bool loopBoundary, bool functionRoot);
    void emitBody(SharedStatement stmt, int depth, bool loopBoundary);  // brace-wrapped control-flow body
    std::string inlineStatement(SharedStatement stmt);         // for-clause form (no ; / newline)
    std::string emitForClause(SharedStatementList list);       // comma-joined inlineStatements
    std::string discardPlace(SharedExpression e, std::string s);   // `(void)` before a place call nothing reads

    // RAII cleanup
    void emitScopeCleanup(const Scope& s, int depth);          // reverse-order dtors for one scope
    void dropCondTemps(size_t preLoc, int depth);              // drop+unregister a condition's hoisted temps
    void dropStmtTemps(size_t preLoc, int depth);              // ...a plain statement's, at its end (KR-242)
    void adoptFrameEntry(LiveLocal& lv);                       // a just-registered owner's frame entry (KR-502)
    void adoptFrameEntryNow(LiveLocal& lv, int depth);         // ...whose declaration is the line just written
    const LiveLocal* frameOwner(const std::string& cVar) const;   // the local holding cVar's frame entry, or null
    const LiveLocal* findLive(const std::string& cVar) const;     // the live local cVar names, or null
    int         frameEntryOf(const std::string& cVar, std::string* place) const;   // a local's or a ctor field's entry
    void emitUnwindToLoop(int depth);                          // break/continue: innermost..loop boundary
    int  innermostLoopIndex() const;                           // the enclosing loop body's scope, or -1 (none in this function)
    bool assignTargetLive(const std::string& key) const;      // the assignment's target still holds a value to drop
    bool storeTargetLive(const std::string& key, int line);   // ...a store's own target, after its right side (KR-629)
    bool variantCopyable(const ClassInfo& c);                  // an enum copies when every payload does
    bool payloadCopyable(const std::string& cType_);           //   …one payload's type
    bool variantNeedsCopyFn(const ClassInfo& ci);              //   …and whether its copy is a call (`T__copy`)
    void emitVariantCopy(ClassInfo& ci);                       //   its generated `__copy`
    std::string notCopyableMessage(const std::string& cls, const char* otherwise);   // why `copy` of `cls` is refused
    std::string notCopyableReason(const std::string& t, std::set<std::string>& seen);  // …the type that is the cause
    std::set<std::string> _variantCopyVisiting;                //   the enums being judged (a recursive mention copies)
    void checkRearmed(const Scope& loop, int line, const char* where);   // back edge — given locals are live again
    void checkRefilled(const Scope& loop, int line, const char* where);  // back edge — filled holes are holes again (KR-495)
    bool holeDrops(const std::string& name);                            // a hole of a type with a drop (what refilling would leak)
    void noteHoleFill(const std::string& name, int line);               // a hole filled: every loop around it re-checks it
    bool outArgNamesHole(const ArgumentNode* a, int line);              // an `out` argument names a hole, or is refused (KR-495)
    void refuseCondFills(const std::map<std::string, MoveState>& before, int line, const char* what);
    void settleLoopExit(Scope& loop);                          // a given local's state after its loop
    const ASTNode* _writeTarget = nullptr;                     // the bare local an `=` is storing to — a write, not a read
    bool _nextLoopExitsNormally = true;                        // the loop site says whether its condition can end it
    const ASTNode* _nextLoopNode = nullptr;                     // ...and which loop it is
    const ForNode* _nextLoopForTail = nullptr;                  // ...and the `for` whose update follows its body
    void popLoopBody(int depth);                                // popScope, then a `for`'s update after its body
    void emitForUpdate(const ForNode* f, const Scope& loop, int depth);
    bool forClauseOwns(SharedStatementList list);               // a `for` clause one C expression cannot hold
    // ...and what its CONDITION moved: the condition runs before every pass, so a value it gives away must be given a
    // new value on every path back to the top, as a move in the body must (the body scope's `rearm`).
    std::map<std::string, int> _nextLoopCondMoves;
    // Every loop a `break` was emitted for. `hasLoopBreak` reads statements only, so a `break` in a `match` arm
    // inside an EXPRESSION (`int32 v = match (o) { …; case None: { break; } };`) is invisible to it; emission
    // resolves every `break` to its loop, so once a loop is emitted this answers exactly (KR-194).
    std::set<const ASTNode*> _loopsBroken;
    bool loopBroken(const ASTNode* loop, const SharedStatement& body) const { return _loopsBroken.count(loop) || hasLoopBreak(body); }
    bool isParallelForLoop(int loopIndex) const;               // that loop is the one a `parallel_for` body was outlined into
    bool inParallelForBody() const;                            // the current function is an outlined `parallel_for` body
    void emitLoopJump(int srcLine, bool isBreak, int depth);   // `break` / `continue`, judged and emitted
    void placeLoopExit(int depth);                             // after a C loop closes: its `break` label, if one was used
    int  _switchDepth = 0;                                     // C `switch`es (match arms) open around the statement now emitted
    int  _loopExitCounter = 0;                                 // `kama_brk<N>` — labels are function-scoped, N is program-wide
    std::string _loopExitPending;                              // a closed loop body's used label, awaiting placeLoopExit
    void emitUnwindAll(int depth);                             // return: innermost..function root
    void recordDestructibleLocal(const std::string& cVar, const std::string& className, bool userName = false);
    static bool stmtIsJump(SharedStatement s);                 // direct return/break/continue
    bool bodyDiverges(SharedStatement s) const;                // control never falls out of its bottom
    bool refuseUnreachable(const SharedStatement& prev, const SharedStatement& next);   // KR-194: a statement no path reaches
    // KR-211, Swift's exclusivity model. An ACCESS is to the storage of an object a `Shared` may hold (a "shared
    // class"): `obj` is that object, `lo`/`len` the part touched — one field, or the whole object when the place is
    // reached through one of its methods. All four are C. `shown` is the object as written, for a refusal.
    // `guard`: a C condition the access is taken under, else always (an arm's payload, held through its subject: KR-643).
    // `handle`: the object was reached through a handle (or a contract value), so only the code whose path it is on can
    // name it. `hand`: what a call handed back (KR-634, KR-714), a capture's id; its C holds `KAMA_HBI` where the object's
    // index goes, for the last pass over the C to repeat it for each one (handFrag).
    // `path`: the place it is on the path of; one place's objects are checked together, then held.
    struct AccessTarget { std::string obj, objLen, lo, len, shown, objCls, partCls, guard; bool whole = false;
                          bool handle = false; int hand = 0; int path = 0;
                          bool reached = false; };   // the place goes on past a `Shared` in it: read, whatever is done there
    bool writesTarget(const AccessTarget& t, bool modify) const { return modify && (_lending || !t.reached); }
    bool isSharedClass(const std::string& cls);
    bool isSharedContract(const std::string& iface);
    std::map<std::string, bool> _sharedContracts;
    std::set<std::string> _sharedClasses;
    bool _sharedClassesKnown = false;
    int sharedHandleKind(const std::string& cls);   // 1: a library `Shared<T>`, 2: a `Shared<Contract>`, 0: neither
    // `nth`: the object a handle further along the path leads to, past the first one the place is in (heldTargets).
    bool accessTargetOf(SharedExpression place, AccessTarget& t, bool* impure, bool bareWhole = false, int nth = 0);
    // A bare name that is no local or parameter but a field of the enclosing type: an implicit `this.<name>` (placePath's
    // resolution order). The access model asks it at a chain's root, where a local would be frame storage.
    bool isImplicitField(const IdentifierNode* id);
    bool handleAccessTarget(const std::string& handleCls, const std::string& handleC, const std::string& shown,
                            AccessTarget& t);
    std::string accessCheckC(const AccessTarget& t, bool modify, int line);
    bool enterAccess(SharedExpression place, bool modify, const std::string& handedC, const std::string& handedLenC,
                     int depth, int line, const std::string& handedCls = "", const std::vector<int>& caps = {});
    void beginAccess(const AccessTarget& t, bool modify, const std::string& handedC, const std::string& handedLenC,
                     int depth, int line, const std::string& handedCls = "", bool checked = false, bool writes = false);
    void checkBesideWindows(const AccessTarget& t, int depth, int line);
    std::vector<std::string> besideWindows(const std::string& span, int line, const std::set<std::string>& own, bool writes);
    void checkViewLend(const std::string& view, int depth, int line);
    void beginAccesses(const std::vector<AccessTarget>& in, bool modify, const std::string& handedC,
                       const std::string& handedLenC, int depth, int line, const std::string& handedCls = "");
    void placeTargets(SharedExpression place, std::vector<AccessTarget>& ts, int line);

    // ---- What a child on another thread is lent (KR-753) ----
    // Held from the `spawn` to the join, as a window is, and where the child may write it, against reads too: a read beside
    // a mutation on one thread passes, one beside a child's races. So the field reads the scope may run in the meantime are
    // checked, in the functions it reaches and nowhere else (resolveReads).
    struct ThreadLend { SharedExpression place; std::string view; bool reads; std::string shown; };   // a place, or a view by name
    std::vector<ThreadLend> _threadLends;      // the `spawn` being emitted's
    bool pruneThreadLends();
    void openThreadLends(const std::string& who, int depth, int line);
    void openLendsAfter(IsolateNode* iso, const SpawnArgs& args, std::string& arg, std::string& stk, int depth);
    void lendRecords(const ThreadLend& l, int depth, int line);
    void leavesToJoin(size_t from);
    std::string lendsBegun(int depth);         // "" where no landing leaves the body
    void lendsHeld(const std::string& was, int depth);
    bool lentFrameStorage(SharedExpression place);
    // A fiber child runs on this thread, so what it is lent is held only while it runs, which a wait would break: one that
    // waits is refused, and one that does not holds it from start to end (checkParkWindows, over the finished graph).
    struct FiberLend { std::string entry, who, shown, file; int line = 0; };
    std::vector<FiberLend> _fiberLends;
    std::map<std::string, int> _fiberHoldIx;   // an entry -> its trampoline's hold
    std::set<int> _fiberHolds;                 // ...those a site needs
    void noteFiberLend(IsolateNode* iso, SharedExpression place, const ParamSig& p, const std::string& fname);
    // On an isolate that runs fibers a place in an object a `Shared` may hold is lent to no other thread, since the parent
    // fiber's wait for the child lets another run beside it. A call holds such a place only where it can be freed, so one
    // that owns nothing is followed instead: from each call that passes one to each parameter a body lends. A parameter by
    // its position, `this` as kThisParam.
    enum { kThisParam = -1, kInShared = -2 };
    struct ParamLend { std::string who, file; int line = 0; };
    struct ArgPlace { std::string body, callee; int param = 0, root = 0; std::string shown, call, file; int line = 0; };
    std::map<std::pair<std::string, int>, ParamLend> _paramLends;   // (body, parameter) -> what lends it
    std::vector<ArgPlace> _argPlaces;          // `root`: the caller's parameter the place is in, or kInShared
    std::vector<std::string> _paramOrder;      // the body's parameters that borrow, "" for one that does not
    std::string _calleeKey;                    // what the call about to be emitted runs, where its C names no function
    std::vector<AccessTarget>* _plainTargets = nullptr;   // heldTargets notes here what owns nothing, which it does not hold
    std::set<int> paramsUnder(SharedExpression place);
    void noteParamLend(SharedExpression place, const std::string& who, int line);
    void noteArgPlace(const std::string& callee, int param, SharedExpression e, const std::string& call, bool inShared, int line);
    void checkFiberedLends(const std::set<std::string>& fibered);
    std::set<int> _lendRegions;                // the scopes that lend a place to write
    std::set<int> _besideRegions;              // ...and those that lend one at all while their body goes on
    std::set<int> _childRegions;               // ...a `parallel_for`'s included, which waits for its chunks
    bool _lending = false;                     // the access being begun is a lend's (accessMode)
    bool _besideWindows = false;               // ...to a child that reads while this body goes on (checkBesideWindows)
    std::string accessMode(bool modify);
    std::map<int, std::pair<std::string, std::string>> _plainHolds;   // a call's hold on numbers: its body, what it calls
    std::set<int> _plainLive;                  // ...those whose callee may lend a place to a child (resolveReads)
    std::set<std::string> _mayLend;            // ...the bodies that may, by handBodyKey
    bool _readAll = false;                     // ...reach a call no graph can see
    std::set<std::string> _readLive;           // the functions they reach
    bool _writeAll = false;                    // the same of `_besideRegions`, for a number handed on to be written
    std::set<std::string> _writeLive;
    int _readMarks = -1;
    std::vector<std::string> _readLocs;        // a marked read's `"file", line`
    std::map<std::string, int> _readLocOf;
    bool _fieldInner = false;                  // the field about to be emitted is part of one whose read is checked whole
    bool marksReads();
    bool readsField(MemberAccessNode* ma);
    std::string emitFieldPlace(MemberAccessNode* ma, bool covered);
    std::string readMark(const std::string& place, int line);
    void resolveReads();
    std::string expandReads(const std::string& text);

    // ---- What a call hands back through a `Shared` (KR-634, KR-714) ----
    // The objects are a run-time fact, recorded as the callee returns (`kama_handed`) and taken at the call. Whether a
    // callee hands any back, and how many, is known once every body is emitted (resolveHands), so the emitter marks each
    // place that may need it and the last pass over the C (expandHands) writes it or leaves nothing.
    // A use: what stores the result (`name`), or, for a call that only reads it, the callee, which needs nothing held
    // when it reaches no object another way (resolveHands).
    struct HandUse { int line = 0; std::string file, shown, name, reader; };
    // One call, `operator[]` or `Deref` step that may hand back: what it may run, what holds or stores what it hands
    // back, the checks a write through it makes, and how many objects it hands back (kHandMany: no bound).
    struct HandCap { std::set<PlaceCall> calls; std::vector<HandUse> uses, stores; std::vector<std::string> checks;
                     std::string shown; int line = 0; std::string file; int k = 0; bool live = false;
                     std::string self, at; };   // a handle's step: the object is what it returns (or `at` of it), this long
    static constexpr int kHandMany = 64;
    std::map<int, HandCap> _handCaps;
    std::map<std::tuple<std::string, const void*, std::string>, int> _handCapOf;   // body, node, step -> its capture, 0 for none
    // An object's part the callee names, or a capture's. `node`: the access that holds it; `own`: a part no handle leads
    // to, which only a child lent the name asks about (lendRecords).
    // `obj`: the object that part is in, as an access names it (`object, size, class`).
    struct HandEntry { std::string at, len, guard; int cap; std::string node; bool own; std::string obj; };
    struct HandRet { std::string body, type; std::vector<HandEntry> entries; };   // `type`: what it returns (handType)
    std::map<int, HandRet> _handRets;
    std::map<std::string, int> _handCount;    // body -> the most objects one of its returns hands back
    std::map<std::string, int> _handWidth;    // body -> how many entries a caller of it reads, 0 when none does
    std::map<int, std::set<int>> _handArms;   // a `?:` or value `match` -> its arms' captures, cleared before it chooses
    std::vector<int> _handArmOpen;
    // A name bound to a place or a view in such an object (a window's alias, a `ref` loop's element, a payload): what its
    // window holds, for a `return` of it, and the scope past which it may not be stored.
    struct HandAlias { std::vector<HandEntry> entries; int depth = 0; };
    std::map<std::string, HandAlias> _handAlias;
    std::vector<HandEntry> _handBegun;        // what the accesses begun since it was last cleared hold through a handle
    std::map<std::string, bool> _reachesShared;
    std::map<std::pair<std::string, std::string>, bool> _leadsTo;
    std::set<std::string> _handDenied;        // callees a call was told hand nothing back, held to it in resolveHands
    std::map<std::string, std::set<std::string>> _handSigTargets;   // a `fnptr` signature -> what binds a `Shared` to it (bindHands)
    std::map<std::string, std::string> _thunkOf;                    // a slot's thunk -> the method it calls
    int _anyShared = -1;
    int _handCounter = 0;                     // captures, returns and choices: apart from _tempCounter, so C with none keeps its names
    int _handMost = 0;
    int _pathCounter = 0;
    bool _holdAll = false;                    // heldTargets keeps every object: a window's, a write's
    bool _holdWhole = false;                  // ...and a place that is an object itself
    bool anySharedHandle();
    bool reachesShared(const std::string& cls);
    static std::string pointeeOf(std::string c);
    void partsOf(const std::string& cls, std::vector<std::string>& out);
    std::map<std::string, std::vector<std::string>> _derivedOf;   // a class -> those that extend it, of `_derivedOfN` classes
    size_t _derivedOfN = 0;
    bool leadsTo(const std::string& outer, const std::string& inner);
    bool mayBeOne(const std::string& a, const std::string& b);
    bool plainData(const std::string& cls);
    int handCap(const void* node, const std::string& step, const std::set<PlaceCall>& calls,
                const std::vector<std::string>& inputs, const std::string& shown, int line);
    int callCap(InvocationNode* inv);
    int indexCap(ElementAccessNode* ea);
    int derefCap(SharedExpression recv, const std::string& cls, bool through);
    int contractCap(SharedExpression recv);
    std::string handType(bool place, const std::string& cls);
    std::map<std::string, std::pair<std::string, std::string>> _bindHands;   // bindHands' wrappers: declaration, definition
    std::string bindHands(const std::string& sigCName, const std::string& method, const std::string& owner, const std::string& T);
    bool libraryHandle(const std::string& cls);
    void noteCoercion(SharedExpression arg, const ParamSig& p);
    // An argument or a receiver its use reaches the inside of through `Deref` steps nobody wrote, and what those hand back:
    // the place used is not the one written but one somewhere in it.
    std::map<const ASTNode*, std::vector<int>> _coerced;
    void callCallees(InvocationNode* ci, const std::vector<std::string>& past, std::set<PlaceCall>& out);
    bool handedTargets(SharedExpression place, std::vector<AccessTarget>& ts, int path);
    AccessTarget handTarget(int cap, const std::string& shown);
    static std::string handFrag(int cap, const std::string& c);
    std::string handWrap(int cap, const std::string& call);
    int openHandArms();
    std::string closeHandArms(int choice, const std::string& cond);
    void noteHandUse(const AccessTarget& t, int line, const std::string& reader = "");
    void refuseHandedStore(SharedExpression value, const std::string& name, int target, int line);
    void placeNames(SharedExpression e, std::set<std::string>& out);
    bool standsForPlace(const std::string& n);
    std::string virtualSizeC(const std::string& cls, const std::string& p);
    std::string contractSizeC(const std::string& iface, const std::string& v);
    void viewElements(const std::string& cls, std::set<std::string>& out);
    void viewSpans(const std::string& cls, const std::string& c,
                   const std::function<void(const std::string&, const std::string&, const std::string&)>& add);
    void aliasHands(SharedExpression value, std::vector<HandEntry>& out);
    void nameHands(const std::string& alias, SharedExpression host, int depth);
    std::string handReturn(SharedExpression value, int depth, int line);
    void resolveHands();
    std::set<std::string> handBodies(const std::string& callee);
    std::string expandHands(const std::string& text);
    std::string holdDrop(const std::string& h);
    std::string holdEnd(const std::string& h);
    std::string mintCall(InvocationNode* inv, SharedExpression recv, MethodInfo* mi, const std::string& recvC, int line);
    bool runsPastMint(SharedExpression host, const InvocationNode* mint);
    std::string dropHolds(const std::vector<std::string>& hs);   // holdPlace's, each let go or its box checked, last first
    std::map<std::string, int> _holdHand;     // a hold on what a call handed back -> its capture
    static std::string classLit(const std::string& cls) { return cls.empty() ? "0" : "\"" + cls + "\""; }
    // The access a method call's receiver makes, armed by emitDispatch for the emitReorderedCall it is about to make,
    // which takes it first thing (so no call among the arguments can).
    struct PendingAccess { AccessTarget t; bool modify = false; bool armed = false; std::string recvCls; bool handsNothing = false;
                           SharedExpression recv;   // the receiver, for a hold while the arguments run (KR-608)
                           std::vector<AccessTarget> more;    // the other objects the receiver's place is in, held as `t` is
                           std::vector<AccessTarget> views;   // what a forwarded view receiver reads, held as a view argument
                           std::vector<AccessTarget> whole;   // the receiver is an object itself, which the call does not hold
                           std::vector<AccessTarget> plain; };   // ...and those it is in and owns nothing: a number, a struct of them
    PendingAccess _recvAccess;
    // Set while a place a rule has already reached is emitted again for its address (accessTargetOf, holdPlace): an
    // operator on its path is lowered as its call and arms no access of its own (emitOperatorCall). Through the KR-655 work
    // each `kids[0]` in a held path re-armed a writable access inside the hold it was computing, and trapped against it.
    bool _placeAddressOnly = false;
    bool wholeTarget(SharedExpression e, AccessTarget& w);
    void armReceiverAccess(SharedExpression recvExpr, const MethodInfo* mi, const std::vector<int>* derefCaps = nullptr);
    const ASTNode* _writeChecked = nullptr;    // the write whose access is checked already, in this emission of it
    const ASTNode* _storeDiscarded = nullptr;  // a store whose value nothing reads: a `for` clause's (KR-682)
    std::string writeAccessC(SharedExpression target, int line);
    std::string firstWriteAccessC(SharedExpression target, int line);
    // A mutating method of a payload class asks once, at entry, whether its object is clean (`kama_tclean`, KR-211):
    // a callee's accesses close before it returns, so the answer holds for its writes through `this` outside its own
    // windows, which then branch on that local to a cold check (`_thisClean`).
    // A method with no loop is instead a wrapper over a fast body, which stays a leaf for the C compiler to inline, and
    // a checked twin (`__kama_checked`); a receiver in the caller's own frame takes the fast body directly. One with a
    // loop keeps one body, so the helpers its loop calls keep their single call site and are inlined.
    bool _thisClean = false;
    enum class CleanForm { None, OneBody, Twinned };
    std::map<std::string, CleanForm> _cleanForms;
    CleanForm cleanForm(const std::string& cName, ClassInfo& owner, bool isStatic, bool isConst, bool isCtor,
                        const SharedBlock& body, const char* memberName);
    bool _emittingCheckedTwin = false;
    bool _fastBody = false;   // emitting a twinned method's fast body, entered only when its object is clean
    bool recvIsFrameStorage(SharedExpression recvExpr, bool* throughThis = nullptr);
    std::string _localAlt;    // emitDispatch -> emitReorderedCall: the fast body to select when `kama_tclean` holds
    bool insideOwnWindow() const;
    int _holdSpans = 0;       // emitting what runs while a place is held (KR-608): checked as inside a window
    bool willHold(SharedExpression place, bool view, bool pointee, bool accessOnly = false);
    bool holdTargets(SharedExpression place, std::vector<AccessTarget>& ts, bool view, bool pointee, int sayAt, bool sayImpure,
                     SharedExpression* checkBox = nullptr);
    bool boxCheckable(SharedExpression box);   // a box whose pointer a place's use can compare (see the definition)
    std::map<std::string, std::string> _holdCheck;   // a box check (holdPlace) -> the C that compares it where it ends
    std::string _storeValueCheck;   // placeBeforeValue's box check, which the store runs after its value (checkedValue)
    std::string checkedValue(const std::string& value);
    // The innermost object a place is a member of whose type is `@packed`, or null (see the definition).
    SharedExpression packedContainer(SharedExpression place);
    std::string emitPackedCompound(AssignmentNode* v, SharedExpression pk, int binTok);
    const char* compoundOp(AssignmentNode* v);
    bool localUnwrittenBy(SharedExpression place, SharedExpression value);
    bool ownsNothing(const AccessTarget& t);   // a field that holds nothing a mutation could free
    bool matchAliasesPayload(MatchNode* m, ClassInfo& ci, const std::string& subjCls);
    void emitDtorDefinition(ClassInfo& ci);
    bool sharesByHandle(const std::string& c, std::set<std::string>& seen);
    bool fieldSharesByHandle(const std::string& c, std::set<std::string>& seen);
    bool dtorViewed(const ClassInfo& ci);

    // Expressions -> C expression text
    static std::string cEscapeStringBody(const std::string& s);   // escape a string's bytes for a C `"..."` body (no quotes/wrapper)
    static std::string kamaStrLit(const std::string& s);          // `kama_string_lit("…", n)` for a serde wire name
    std::string emitExpression(SharedExpression expr);
    std::string emitExpressionNode(SharedExpression expr);   // what emitExpression measures
    std::string emitHoistedInit(SharedExpression e);
    static const int KAMA_MAX_C_NEST = 400;   // see emitExpression
    int  _cNest = 0;
    // A long chain (KR-304): what its links classify as, kept for as long as it is emitted, and the C temporary
    // holding each link already emitted. See emitLongChain.
    static const size_t KAMA_CHAIN_FLAT_AT = 64;
    struct ChainPin { std::string type, cls; bool str; };
    std::unordered_map<const ASTNode*, ChainPin> _chainPins;
    std::unordered_map<const ASTNode*, std::string> _chainTemps;
    std::vector<SharedExpression> longChainSpine(SharedExpression root);
    bool chainLowersFlat(const std::vector<SharedExpression>& spine);
    bool chainLinkIsFreshValue(ASTNode* n);
    std::string emitLongChain(const std::vector<SharedExpression>& spine);
    // An operator's operands left to right, whatever C's argument order (see argIsConstant's OPERAND ORDER).
    bool operandMayAct(const SharedExpression& e);
    bool argIsPlainRead(const SharedExpression& e);   // a name or a field chain off one: no call, no move, no trap
    bool leftOperandTakesTemp(const SharedExpression& e);
    bool userOperatorCall(int token, const SharedExpression& lhs, const SharedExpression& rhs);   // KR-655
    std::string emitBinaryInOrder(int token, SharedExpression lhs, SharedExpression rhs, int line);
    std::string placeBeforeValue(const std::vector<std::string*>& parts, const SharedExpression& value, size_t h0,
                                 SharedExpression held = nullptr, int line = 0);
    // KR-608: the hold a place reached through a `Shared` takes while what is written after it runs, appended to `decls`
    // as a declaration; its name, or "" when the place cannot move or touches no shared object.
    std::vector<std::string> holdPlace(SharedExpression place, int line, std::vector<std::string>& decls,
                                       bool view = false, bool pointee = false, bool sayImpure = false);
    // What a held place holds: the object it is in and each object a handle further along its path leads to, or, for a
    // place a free function hands back, the objects its `ref` arguments hand it. `sayAt`: the line to refuse a link whose
    // reading runs code at (0: say nothing), past the first object, and at it too with `sayFirst`.
    // `past`: the place is a handle, and what is used is the object it holds (callsPastHandle, lendsObject).
    void heldTargets(SharedExpression place, std::vector<AccessTarget>& ts, bool view, int sayAt, bool sayFirst, bool past = false);
    bool callsPastHandle(SharedExpression recv, const std::string& method);
    bool lendsObject(const std::string& from, const std::string& to);
    bool forwardsHandedPlace(SharedExpression e);
    std::multiset<std::string> _armNames;   // payload bindings of the `match` arms heldTargets is walking, out of scope there
    bool armNameReached(SharedExpression e, int sayAt);   // a place rooted at one of them that nothing redirects: refused
    bool viewCallHost(InvocationNode* inv);
    bool armBindsView(MatchNode* m, const MatchArmNode& a, size_t i);
    bool armBindingTargets(MatchNode* m, const MatchArmNode& a, SharedExpression av, std::vector<AccessTarget>& ts, bool view,
                           int sayAt);
    // ...and whether one is held at all: what it reaches through a `Shared` (accessTargetOf), never a constructor's or a
    // destructor's own `this`. `view`: a view argument, held whatever it views.
    bool heldAtRunTime(SharedExpression place, bool view);
    std::map<std::string, std::string> _holdRegionEnd;   // a hold -> the marker that closes its park-rule region
    std::string _storeRegionEnd;   // placeBeforeValue's hold's region close, which placeFirst writes after the store
    std::string placeFirst(const std::string& pre, const std::string& store);
    // A plain `=` runs its indexes and its value in the order written, then reaches its place (KR-676): emitted in that
    // order, so every rule that follows emission sees the order the store runs in.
    struct StoreOrder {   // what orderStore put in temporaries, which stand for it until this ends
        CEmitter& em; std::vector<const ASTNode*> taken; bool span = false;
        explicit StoreOrder(CEmitter& e) : em(e) {}
        ~StoreOrder();
    };
    bool        orderStore(AssignmentNode* v, StoreOrder& o);
    bool        indexesBuiltin(ElementAccessNode* ea);
    bool        storeIndexes(const SharedExpression& t, std::vector<ElementAccessNode*>& ixs);
    bool        readMayChange(const SharedExpression& e, const std::vector<SharedExpression>& later);
    std::set<const ASTNode*> _storeTemps;   // evaluated already: a plain read from there on
    const ASTNode* _storeOrdered = nullptr;           // a store the statement ordered, which the expression arm does not again
    bool        storeValueFirst(AssignmentNode* v);
    bool        refuseStaleStore(const std::string& nm, ASTNode* at);
    bool        reachOnlyReads(const SharedExpression& e);
    bool        storesFromPlace(AssignmentNode* v);
    struct HeldValue { std::string t, value, read; size_t at = 0, after = 0; bool hoisted = false, place = false; };
    HeldValue   holdStoreValue(const std::string& value, const std::string& cls, bool place = false);
    std::string storeHeldValue(const HeldValue& h, const std::string& place, bool simple);
    std::string placeOnce(const std::string& place, int depth);   // a place a drop and a store both write, reached once
    std::string hoistPlaceOnce(const std::string& place);         // ...its address taken in the hoisted run
    void        storeOwner(const SharedExpression& target, const std::string& place, const std::string& cls,
                           const std::string& val, bool live, int depth);
    bool        dropRunsCode(const std::string& cls);
    bool        storesByName(const SharedExpression& target);
    std::string emitInterpolation(InterpolatedStringNode* is);   // `"a ${x} b"` -> a hoisted Formatter build
    std::string emitTaggedInterpolation(InterpolatedStringNode* is);   // `tag"a ${x} b"` -> a Template + a `<tag>(ref Template)` call
    std::string emitInvocation(InvocationNode* call);
    std::string emitInvocationImpl(InvocationNode* call);
    std::vector<std::string> _callFills;   // holes the call being emitted fills (emitInvocation settles them)
    void noteCallFill(const std::string& cVar);
    std::string emitVariantConstruction(ClassInfo& ci, const std::string& variant,
                                        SharedArgumentList args, int srcLine);
    // If `e` is an inline construction for exactly `targetCType` in a hoist-enabled context,
    // materialize a preceding temp (ISO C, no `({…})`) and return its name; else "". Generalizes the
    // argument-position lowering to any value site (return, variant payload, …).
    std::string tryHoistInlineCtor(SharedExpression e, const std::string& targetCType, int srcLine);
    std::string tryHoistInlineValue(SharedExpression e, const std::string& targetCType, int srcLine);
    // Materialize `value` (unwrapping a give/copy marker; resolving an inline ctor/`new`/bare-generic-ctor
    // from `dstCType`) and assign it into the already-declared lvalue `dst` of type `dstCType`, applying the
    // give/copy matrix for an OWNED value (smart-ptr / resource / collection / bindable — move consumes the
    // source, copy duplicates). Shared by `return` and value-producing `match` arms (`:= give x` / `:= List()`).
    void emitOwnedValueInto(const std::string& dst, const std::string& dstCType,
                            SharedExpression value, int line, int depth,
                            const char* what = "this value", bool kindChecked = false);
    // The kind rule against an ALREADY-LOWERED destination C type, for the hand-off sites that have one
    // (a return value, a `match` arm, a call argument) rather than a declared type node.
    // Two user classes that are not the same class, not an upcast, and not a widening. See the block
    // comment on the definition — the `ref` path always checked this and the by-value path never did.
    bool plainUserClass(const std::string& ct) const;
    std::string wrapperHint(const std::string& dstCType, const std::string& src);   // `Optional::Some(value: …)`
    static std::string aOrAn(const std::string& name);
    void rejectClassIdentityMismatch(const std::string& dstCType, SharedExpression value,
                                     const char* what, int line);
    void rejectValueKindMismatch(const std::string& dstCType, SharedExpression value,
                                 const char* what, int line);
    // KR-132: a strong handle given where its own `Weak` is wanted. True when it reported.
    bool rejectStrongToWeak(const std::string& dstCType, SharedExpression value, const char* what, int line);
    std::string handleElemOf(const std::string& cls);   // a Shared/Weak handle's element, either shape; "" otherwise
    // The variant type named by a `::` qualifier — a non-generic union directly, or a generic
    // template resolved to its target instance (`Optional` + `_variantTargetType` Optional_int32). null if none.
    std::string scalarEnumInstanceOf(const std::string& qualResolved);
    ClassInfo* resolveVariantType(const std::string& qualResolved);
    // The value-producing `match`. `emitMatch` lifts an expression-position match to a temp
    // (strict ISO C11 — no statement-expression); `emitMatchStatement` emits a statement-position
    // match (value discarded). Both build the switch via `emitMatchSwitch`.
    std::string emitMatch(MatchNode* m);
    void        emitMatchStatement(MatchNode* m, int depth);
    // A statement that discards a FRESH owning value (a call's result, not a place) drops it on the spot, as
    // the end of a statement drops any temporary. Emits the statement and answers true, or answers false
    // and emits nothing (no value, a place, or a value that owns nothing).
    bool        emitDiscardedValue(SharedExpression e, int depth, bool explicitDiscard = false);
    bool        emitArmStore(SharedExpression body, int depth);   // a brace-less statement arm `case X: s = f();`
    // Is `e` a call whose `Result` a statement throws away, and the `_ = expr;` statement that may.
    bool        isDiscardedResult(SharedExpression e);
    bool        isDiscardTarget(SharedExpression lhs) const;
    void        emitExplicitDiscard(SharedExpression rhs, int lineNo, int depth);
    std::string discardedOwningType(SharedExpression e);   // the C type such a statement must drop, or ""
    void        emitMatchSwitch(MatchNode* m, const std::string* resultTemp, int depth);
    // A `match` over a plain (payload-less) enum lowers to a C `switch` on the integer value,
    // with the same compile-time exhaustiveness + `_` wildcard as the tagged-union path.
    void        emitMatchPlainEnum(MatchNode* m, const std::string& enumTy, const std::string* resultTemp, int depth);
    std::string exprEnumType(SharedExpression e);       // plain-enum type name of expr, "" if not a plain enum
    // Validate one `@align(N)`/`@packed` into a type's layout state. See the definition for why N is
    // held to a power of two rather than passed through.
    void        readLayoutAttr(const AttributeNode& at, int& alignN, bool& packed, int line);
    // The trailing `__attribute__((packed, aligned(N)))` on a struct definition; "" when unannotated.
    std::string layoutAttrSuffix(const ClassInfo& ci) const;

    // The `default:` arm closing an exhaustive match's switch. `break` unless the tag is a pinned integer,
    // where the arm diverges instead — see the definition for why the dead edge is a compile error (an
    // unassigned temp in the value form, a missing return in the statement form) and not merely lost.
    void        emitMatchDefaultArm(bool hasWildcard, const std::string& what, int depth);

    // Merge per-arm move-states at a match join. A `match` is exhaustive, so a local moved on some but
    // not all reaching arms becomes MaybeMoved (rejected as an undecidable drop at scope exit) — the
    // same conditional-drop guard `if`/`else` has.
    void        mergeMatchMoveStates(const std::map<std::string, MoveState>& before,
                                     const std::vector<std::map<std::string, MoveState>>& armEnds,
                                     const std::vector<bool>& armDivs);

    // Const-correctness (deep): a const binding is immutable.
    std::set<std::string> _constLocals;                       // const local names in scope
    // A parallel body's captures while that body is emitted, each with the refusal a write of it gets. A capture
    // is a `const` place there (it is in `_constLocals` too), so every write path refuses it; rejectCaptureWrite says
    // it in the capture's own words. An `Atomic`, a synchronized handle, and one the body's scan already refused are not in it.
    std::map<std::string, std::string> _parCaptures;
    bool rejectCaptureWrite(SharedExpression place, int line);
    std::map<std::string, int64_t> _constLocalVals;           // 6b-2: local `const` name -> folded int (comptime uses: sizes/fills)
    std::set<std::string> _typeConstDenied;                   // KR-93: `Owner::NAME@line` already refused (one report per read,
                                                              // though collection and emission both resolve a size)
    std::string _constReaderType;                             // KR-93: the type whose members collection is reading, for
                                                              // the compile-time visibility of a `Type::NAME` constant
    std::map<std::string, int64_t> _moduleConsts;             // 6b-2: module `comptime` qualified name -> folded int
    std::set<std::string> _constStatics;                      // qualified names emitted as C `static const` (every `comptime` static)
    // THE FILE RUNG FOR MODULE-SCOPE VARIABLES. Qualified name -> the file that declared it. Without this
    // `declFileOf` returns "" for a module `comptime`/`static`, so `checkReach` waves through every
    // cross-file reference and the mistake only surfaces as a clang "use of undeclared identifier" — a
    // check/build divergence, and the reason the defect read as "a comptime cannot be exported" when the real
    // state was that module-scope variables had never been wired into the module system at all.
    std::map<std::string, std::string> _moduleVarFile;
    // KR-97: the declaration and its NAME node, same key — the def site `kama query` and the language server
    // point at. `_moduleStatics` holds only the type, and a def site without its name node would make a
    // rename rewrite the whole declaration.
    struct ModuleVarDecl { ASTNode* node; SharedIdentifier name; };
    std::map<std::string, ModuleVarDecl> _moduleVarDecl;
    // 6b-2: a type-associated `comptime` constant (`Type::NAME`). Keyed "<qualifiedClass>::<name>".
    // `decl`/`nameId` are the declaration and its NAME node, for the def site (KR-97).
    struct TypeConstInfo { bool hasValue; int64_t value; Visibility visibility; std::string owner; std::string cName; SharedIdentifier type; SharedExpression initializer; int line;
                           ASTNode* decl = nullptr; SharedIdentifier nameId; };
    SandboxTable<std::string, TypeConstInfo> _typeConsts;
    std::string typeConstCType(const TypeConstInfo& tc);   // its declared type, resolved in the OWNER's scope
    // `owner::name`, by the type a name resolved to. A generic type's constants are registered once, under its
    // template, so an instance (`This` inside `Box<int32>`) reads its template's.
    std::map<std::string, TypeConstInfo>::iterator findTypeConst(const std::string& owner, const std::string& name);
    // const-eval 6b-3: `comptime fn` registry — compile-time-only functions the interpreter runs. Free
    // fns are keyed by qualified name; type-associated ones as "<qualifiedClass>::<name>". NOT in _funcs:
    // a comptime fn is never emitted as a C symbol (comptime-only model). Populated in collect passes.
    // Each keeps the context of the file that DECLARED it — scope, imports, file rung — because its body
    // resolves names where it was written, never where it is called from (KR-95).
    struct ComptimeFn { FunctionDeclarationNode* node; NsCtx ctx; };
    std::map<std::string, ComptimeFn> _comptimeFns;
    // Type-associated `comptime fn` (`Type::name()`), keyed "<qualifiedClass>::<name>", with its visibility
    // (default private — a comptime fn is scoped/access-restricted by default) and owning type.
    struct ComptimeMethod { ClassMethodDeclarationNode* node; Visibility vis; std::string owner; NsCtx ctx; };
    std::map<std::string, ComptimeMethod> _comptimeMethods;
    std::string _ctCurrentOwner;   // type whose comptime fn body is evaluating (for private-visibility checks)
    bool isComptimeFnName(const std::string& name, SharedStringList qualifier, std::string& outKey) const;  // runtime-call rejection
    bool ctInDeclaringFile(const NsCtx& ctx, const std::function<bool()>& run);   // run a comptime body where it was written
    void duplicateFunction(const std::string& name, const std::string& firstFile, int firstLine, int line);
    // Purity is enforced structurally at evaluation time (the interpreter has no case for an impure
    // node → a clean "unsupported in comptime fn" diagnostic), the C++ constexpr model. See kama.comptime.cpp.

    // --- const-eval 6b-3: the comptime interpreter (kama.comptime.cpp) -----------------------------
    // A compile-time value the interpreter computes. Integers are held in int64 (like constValue) with a
    // width/sign tag so wrap happens on cast + typed store, exactly as the emitted C would (see ctTruncate).
    struct CTValue {
        enum Kind { Int, Float, Bool } kind = Int;
        int64_t i = 0;        // Int / Bool payload
        int     width = 32;   // Int declared width in bits (8/16/32/64) — drives wrap on store/cast
        bool    isSigned = true;
        double  f = 0.0;      // Float payload
        bool    isF32 = false;
        // An unsuffixed float LITERAL (or arithmetic on literals only) that no position has typed yet — `f` is
        // its value as a float64 and `lit32` as a float32, each rounded once from the source. A store, a cast and a
        // typed operand decide which one it is, exactly as the emitter's claims decide how it is spelled.
        bool    isLit = false;
        float   lit32 = 0.0f;
        std::vector<CTValue> elems;   // Stage 3: InlineArray<T,N> element values (kind is unused when set)
        bool isArray = false;         // Stage 3: this value is a fixed array (elems holds the elements)
        std::string elemCType;        // Stage 3: element C type, for baking `static const T name[N] = {…}`
        // KR-93: a `type value` — its fields in `elems`, in declaration order, named by `fieldNames`, and the
        // value type's ClassInfo key in `structClass` (which also bakes the C initializer's field names).
        bool isStruct = false;
        std::string structClass;
        std::vector<std::string> fieldNames;
        bool isVoid = false;          // KR-93: what a bare `return;` returns — fine from a `void` member, not a fn
        // An enum with payloads (`Optional::None`, `Shape::Square(s: 7)`): the instance's ClassInfo key in
        // `structClass`, the variant in `variant`, its payload in `elems` named by `fieldNames`, in declaration order.
        bool isVariant = false;
        std::string variant;
        // A payload-less enum's value (KR-417): its integer in `i`, at the enum's declared width, and the enum in
        // `enumClass`, which a `match` reads its arms' values from. Every typed store stamps it (ctCoerce), as does
        // naming a member (`Color::Red`); a store to an integer (`cast<int32>(c)`) clears it.
        std::string enumClass;
        // A function's name bound to an `fnptr` (`static F f = twice;`): the C symbol it decays to.
        bool isFnRef = false;
        std::string fnC;
        // A raw pointer (`UnsafePtr<T>`): its one compile-time value is `null`, since nothing at compile time allocates or
        // takes an address (ruled 2026-11-16, as Rust's, C++'s and Zig's constants hold a null pointer).
        bool isPtr = false;
        // Text (KR-599): a `comptime string`'s bytes, baked as a borrowed `kama_string` over static storage, exactly as a
        // literal is. Built from literals, other text constants, `+` and interpolation of them; never inside a `comptime fn`.
        bool isText = false;
        std::string text;
    };
    // A place in a call frame: a local (or `this`) and the fields and indices that reach inside it — a `borrow` alias
    // in a `comptime fn` (KR-123), resolved once when its window opens, as the run-time alias's pointer is.
    struct CTStep { bool isIndex = false; int64_t index = 0; std::string field; };
    struct CTPlace { std::string root; std::vector<CTStep> steps; };
    // One call frame. `stmtDepth` counts its statements running now: none while an initializer (a constant's, a field's)
    // is evaluated, so a `match` arm's `return`, `break` or `continue` there has no statement to take it (KR-417).
    struct CTEnv { std::map<std::string, CTValue> vars; std::map<std::string, CTPlace> aliases; int stmtDepth = 0;
                   std::map<std::string, SharedIdentifier> types; };   // `types`: each binding's declared type, as written
    bool ctPlaceOf(SharedExpression e, CTEnv& env, CTPlace& out);   // a place expression -> its resolved place
    bool ctEvalForSlot(SharedExpression e, CTEnv& env, const CTValue& slot, CTValue& out);   // a value for a place of known shape
    CTValue* ctSlot(CTEnv& env, const CTPlace& p, ASTNode* at);       // the storage that place names, or null (failed)
    enum class CTFlow { Normal, Return, Break, Continue, Fail };
    long _ctSteps = 0;      // step budget consumed by the current top-level comptime evaluation
    int  _ctDepth = 0;      // comptime-fn call-recursion depth
    bool _ctFailed = false; // a comptime diagnostic was already emitted this evaluation
    bool _ctQuiet = false;  // KR-93: a pre-pass evaluation — fail without reporting; the emission-time run reports
    std::string _ctRunning; // KR-93: the value type's member running now (`Perm.fromBits`), named by a failure inside it
    static const long CT_STEP_BUDGET = 1000000;   // runaway guard (cf. C++ constexpr-step limit)
    static const int  CT_MAX_DEPTH   = 256;
    // Baked comptime-fn-derived constant values, keyed by qualified cName; consulted at the const emit site.
    std::map<std::string, CTValue> _comptimeConstVals;
    std::map<std::string, CTValue> _comptimeLocalVals;   // KR-93: a local `comptime`'s interpreted value (floats, tables too)
    // KR-598: a constant's value as `kama query` answers it. `resolvedConstValue` reads the baked one, else evaluates the
    // initializer quietly where it was declared; `ctValueJson` maps it to JSON; `ctValueSpelled` gives a scalar or a case as
    // the source spells it, and "" for an aggregate, whose signature stops at its name.
    bool resolvedConstValue(const std::string& key, ASTNode* decl, SharedIdentifier type, SharedExpression init,
                            const std::string& owner, const CompilationUnit* unit, CTValue& out);
    Json ctValueJson(const CTValue& v);
    std::string ctValueSpelled(const CTValue& v);
    std::set<std::string> _ctErroredConsts;   // consts whose interpreter eval already errored (suppress a duplicate emit-time diagnostic)
    // Module `comptime` consts whose fold needed the interpreter (a `comptime fn` call), in declaration order.
    // `owner` is "" for a module constant; for a type constant (KR-93) it is the owning type, so the
    // evaluation runs with that type's private members in reach and mirrors its result into _typeConsts.
    struct CTDeferredConst { std::string cName; SharedIdentifier type; SharedExpression init; NsCtx ctx; int line; std::string owner; };
    std::vector<CTDeferredConst> _ctDeferredConsts;

    void evalComptimeConsts();                                                    // the deferred-const evaluation pass
    bool evalLocalComptime(SharedIdentifier type, SharedExpression init, const std::string& name, int line, CTValue& out);
    bool ctBindByName(SharedParameterList params, const std::vector<std::string>& names, std::vector<CTValue>& args,
                      const std::string& callee, int line);   // named args -> parameter order (KR-93)
    // KR-93: a `type value` at compile time — its shape, its ctor, its methods and operators run by the
    // interpreter (the dual-use widening SPEC reserved for comptime fns), and the reader it runs as.
    struct CTArg { std::string name; SharedIdentifier type; CTValue value; };   // one bound parameter
    bool ctValueProto(SharedIdentifier type, CTValue& proto);   // scalar / fixed array / enum / value type
    bool ctProtoOfCType(const std::string& ct, CTValue& proto);   // a primitive C type's scalar prototype
    bool ctStructProto(const std::string& cls, CTValue& proto, std::string& why);
    void ctCoerceTo(const CTValue& proto, CTValue& v);            // ctCoerce, which leaves an aggregate alone
    bool ctConstruct(ClassInfo& ci, const std::string& ctor, InvocationNode* inv, CTEnv& env, int line, CTValue& out);
    bool ctRunMember(ClassInfo& ci, std::vector<CTArg> bound, SharedStatement body, SharedIdentifier retType,
                     CTValue* self, const std::string& what, int line, CTValue& out, const MethodInfo* mi = nullptr);
    bool ctMemberVisible(const ClassInfo& ci, Visibility vis, const std::string& member);
    bool ctStructOperator(int token, const CTValue& lv, const CTValue* rv, int line, CTValue& out);
    bool ctMemberCast(CastNode* c, const std::string& dst, const std::string& optDest, const CTValue& v, CTValue& out);   // KR-504
    // What a `cast` to an integer or `char` does with a value the compiler holds, as run time decides it (KR-506).
    enum class CtCast { Fits, OutOfRange, Surrogate };
    CtCast ctCastJudge(const CTValue& to, bool toChar, const CTValue& v, int64_t& lo, uint64_t& hi);
    bool ctCastFits(CastNode* c, const std::string& dst, const CTValue& to, const CTValue& v);   // judged, or ctFail
    bool ctTryCast(CastNode* c, const std::string& dst, const std::string& optDest, const CTValue& v, CTValue& out);
    bool ctTryAnswer(CastNode* c, const std::string& dst, const std::string& optDest, const CTValue* value, CTValue& out);
    bool ctEvalQuiet(SharedExpression e, CTValue& out);   // a run-time site's constant operand, if it is one
    bool castsThroughMembers(ExpressionNode* e);   // a static initializer with a KR-504 cast goes to the interpreter
    bool castsToType(CastNode* c);   // its target is a type, which it converts through members (KR-504)
    bool ctSame(const CTValue& a, const CTValue& b, int line, bool& eq);
    bool ctStructEquals(const CTValue& a, const CTValue& b, int line, bool& eq);
    bool ctCallArgs(InvocationNode* inv, CTEnv& env, std::vector<CTValue>& args, std::vector<std::string>& names,
                    const std::function<std::string(const std::string&)>& destOf = nullptr);
    // KR-239: the destination a bare generic ctor reads its instance from, at compile time as at run time.
    std::string _ctReturnDest;   // the running member's or `comptime fn`'s return type, the destination of a `return`
    std::string ctDest(SharedIdentifier type);   // `type`'s C type, its generic instance registered if none was yet
    bool ctEvalTo(SharedExpression e, CTEnv& env, const std::string& dest, CTValue& out);
    std::string ctParamDest(SharedParameterList params, const std::string& name, const ClassInfo* owner,
                            const NsCtx* declared);
    // Run as `ci` for a dynamic extent: its scope, `This`, an instance's type arguments, const arguments and bound
    // overlay, and its FILE, both the one a visibility check judges a reference from (`_refUnit`) and the one a
    // diagnostic names (`_collectingUnitPath`). An adapter's member (`mi`) runs where the adapter was written, `This`
    // its target. All of it is restored on exit.
    struct CtOwnerScope {
        CEmitter& e; NsCtx ns; std::map<std::string, SharedIdentifier> subst; const CompilationUnit* ref; std::string unit;
        std::map<std::string, ConstBinding> consts; decltype(CEmitter::_boundOverlay) overlay; std::string thisType;
        std::string synth;
        CtOwnerScope(CEmitter& em, const ClassInfo& ci, const MethodInfo* mi = nullptr);
        ~CtOwnerScope();
    };
    // The type a receiver was written with (`B` for `this.raw` in `Fixed`'s body), from the frame's declarations: a
    // parameter of the running instance names its bound's members, a concrete type only its own (findMethod). Null
    // when the frame cannot tell.
    SharedIdentifier ctReceiverTypeNode(SharedExpression e, CTEnv& env);
    // The argument a bare type parameter names where a type is written (`T::m`, `B.ctor`), else null.
    SharedIdentifier ctTypeParamArg(IdentifierNode* id);
    std::string ctGenericInstance(MemberAccessNode* ma, const std::string& tmpl, InvocationNode* inv);
    bool ctEvalCallExpr(InvocationNode* inv, CTEnv& env, CTValue& out);   // a member / ctor call through `.`
    bool ctCallMember(ClassInfo& ci, MethodInfo& mi, InvocationNode* inv, CTEnv& env, CTValue* self,
                      const std::string& shown, int line, CTValue& out);
    // findMethod for a receiver of a `concrete` type (its own members) or of a type parameter (its bound's too).
    MethodInfo* ctFindMember(ClassInfo* ci, const std::string& name, bool concrete);
    // `viaParam`: the owner was named by a type parameter, so its bound's members are in reach (the overlay).
    bool ctStaticMember(ClassInfo* ci, bool viaParam, const std::string& name, const std::string& shown,
                        InvocationNode* inv, CTEnv& env, int line, CTValue& out, bool& handled);
    // `E::V` or `E::V(field: …)` of an enum with payloads, its instance read from the destination for a generic one
    // (`Optional::None`). `handled` is false when `owner` names no such variant, so the caller keeps its own diagnostic.
    bool ctVariant(const std::string& owner, const std::string& name, InvocationNode* inv, CTEnv& env, int line,
                   CTValue& out, bool& handled);
    // A constant's initializer, evaluated for a place of `type`: a `comptime` and a module `static` take this one
    // rule. `what` opens a failure's sentence ("a `comptime` initializer").
    bool ctEvalConstInit(SharedExpression init, SharedIdentifier type, const std::string& shown, const std::string& what,
                         int line, CTValue& v);
    // ON DEMAND, so a constant may read one declared after it, in any file order; a cycle is refused by name.
    enum class CTConstState { Pending, Evaluating, Done };
    std::map<std::string, CTConstState> _ctDeferredState;   // cName -> state, for every _ctDeferredConsts entry
    bool evalDeferredConst(const std::string& cName);        // false iff that constant failed
    void foldEnumMembers();                                                       // every plain enum's member values, after the consts
    bool enumMemberValue(EnumInfo& ei, size_t idx, int64_t& out);                 // one member, on demand (memoised, cycle-guarded)
    bool ctEvalCall(FunctionDeclarationNode* fn, const std::vector<CTValue>& args, int line, CTValue& out);
    bool ctEvalBody(SharedParameterList params, SharedBlock body, SharedIdentifier retType,
                    const std::vector<CTValue>& args, int line, CTValue& out);    // shared core for free fns + methods
    bool ctEvalExpr(SharedExpression e, CTEnv& env, CTValue& out);
    CTFlow ctEvalStmt(SharedStatement s, CTEnv& env, CTValue& ret);
    CTFlow ctRunStmt(SharedStatement s, CTEnv& env, CTValue& ret);   // ctEvalStmt's body; ctEvalStmt takes a pending flow
    // `match` at compile time (KR-417): the arm the subject's case names, its value in `val`, or the `return`, `break` or
    // `continue` an arm block took (a `return`'s value in `ret`). `asValue` is false for a `match` used as a statement.
    CTFlow ctEvalMatch(MatchNode* m, CTEnv& env, bool asValue, CTValue& val, CTValue& ret);
    // A `return`, `break` or `continue` inside a value-producing `match`'s arm leaves the expression it sits in: the
    // expression unwinds (evaluation answers false, with `_ctFailed` unset) and the statement holding it takes the flow,
    // as the run-time `match`, lifted before its statement, takes it there.
    CTFlow _ctPending = CTFlow::Normal;
    CTValue _ctPendingRet;
    const ASTNode* _ctFlowAt = nullptr;   // the `return`/`break`/`continue` that made the flow now unwinding
    static std::string ctFlowLeavesInit(const char* keyword);   // one refusal, from the check walk and the interpreter
    int _ctInitFloor = -1;   // the check walk is in a compile-time initializer: `_scopes`' size where it began, else -1
    struct LoopHead {   // marks the current scope as holding a loop's condition, or a `for`'s update, while it is emitted
        CEmitter& m; size_t at; const char* what; const StatementNode* node; SharedExpression test;
        LoopHead(CEmitter& e, const char* w, const StatementNode* loop, SharedExpression t = nullptr) : m(e), at(e._scopes.size()), what(w), node(loop), test(t)
        { if (at) swap(); }
        ~LoopHead() { if (at && at <= m._scopes.size()) swap(); }
        void swap() { Scope& s = m._scopes[at - 1]; std::swap(s.loopHead, what); std::swap(s.loopHeadNode, node); std::swap(s.loopTest, test); }
    };
    bool ctEnumProto(const std::string& ct, CTValue& proto);   // a payload-less enum: its declared width, and its type
    bool ctResolveConst(SharedIdentifier id, CTValue& out);                       // module/type comptime const -> CTValue
    bool ctTypeInfo(SharedIdentifier type, CTValue& proto);                       // Kama scalar/array type -> CTValue shape
    bool ctArrayInfo(SharedIdentifier type, CTValue& elemProto, int64_t& n, std::string& elemCType);  // InlineArray<T,N> shape
    bool ctVariantProto(const std::string& ct, CTValue& proto);   // an enum with payloads, no case chosen yet
    bool ctFillFields(ClassInfo& ci, CTValue& self, int line);     // field initializers, then elected defaults
    bool ctDefaultOf(const std::string& ct, int line, CTValue& out, bool& has);   // an elected default, run
    void electEnumDefault(ClassInfo& tci, MethodInfo& mi, ClassMethodDeclarationNode* md);   // `default ctor` on an enum           // the field still without a value, or ""
    bool ctBuildArrayInit(SharedExpression init, CTEnv& env, const CTValue& elemProto, size_t n, std::vector<CTValue>& out);  // [v;N] / [a,b,c]
    void ctCoerce(const CTValue& proto, CTValue& v);                              // coerce v to proto's kind/width (typed store)
    void ctTruncate(CTValue& v);                                                  // wrap an Int to its declared width
    bool ctFail(const char* what, int line);                                      // emit a comptime diagnostic, mark failed
    bool ctFail(const char* what, const ASTNode* at);                             // ...at the node's span (KR-147)
    template <class T> bool ctFail(const char* what, const std::shared_ptr<T>& at) { return ctFail(what, static_cast<const ASTNode*>(at.get())); }
    bool ctFailAt(const char* what, int line, int column, int endLine, int endColumn);
    std::string ctRender(const CTValue& v) const;                                 // scalar -> C initializer text
    static bool ctIsZero(const CTValue& v);                                       // all zero bytes (an aggregate renders `{0}`)
    static double ctAsF(const CTValue& v);
    static int64_t ctAsI(const CTValue& v);
    std::string rootBinding(SharedExpression e) const;
    std::string refReturnRoot(SharedExpression e, bool& isStatic);   // a returned place's root, through ref bindings
    // A `type extern value` keyed by its C spelling: `@linkName("kama_panic_info") type extern value PanicInfo` is
    // registered as `kama_panic_info`, which every emitted reference then spells, while kama code names it
    // `PanicInfo` (the resolver's extern rung maps it) and a diagnostic shows `PanicInfo` again.
    std::map<std::string, std::string> _externLinkKey;     // kama name -> C name
    std::map<std::string, std::string> _externLinkShown;   // C name -> kama name
    std::string externKey(ClassDeclarationNode* cd);
    bool rejectBareGeneric(const SharedIdentifier& t, const char* what, int line);   // `Src` for `Src<A>` (KR-183)
    bool rootIsTemporary(SharedExpression e) const;   // member/element chain rooted in a by-value call result
    // KR-124: is `ct` a `type view` that closes its window — and the signature rule that pins one to it.
    bool closesWindowCType(const std::string& ct) const {
        auto it = _classes.find(ct); return it != _classes.end() && it->second.closesWindow;
    }
    void checkClosingViewSignature(SharedParameterList params, const std::string& retCType, ClassInfo* owner,
                                   const std::string& member, bool isCtor, int line);
    bool _closingViewReturnOK = false;   // emitting the `return` of a function allowed to hand one back (its mint)
    int _closingViewRefusedLine = -1;           // a declaration refused for one: its initializer is not a second mistake
    // A `borrow` place host (KR-123): the places a write to which would move or free it — a field path's own, an
    // element's container, a place-returning call's receiver and every `ref`/`const ref` argument — and whether it
    // is rooted in no named storage at all.
    void borrowHostRoots(SharedExpression host, std::vector<std::vector<std::string>>& out);
    bool borrowHostIsTemporary(SharedExpression host);
    // The closing mint a `borrow` place host reaches through — `hits.lock()` in `hits.lock().value()` — and how many
    // it reaches (KR-226). The window holds the view it makes in a temporary, named here while the host is emitted.
    InvocationNode* closingMintIn(SharedExpression host, int* count);
    std::map<const InvocationNode*, std::string> _closingMintTemps;
    // KR-263: the closing mint a `foreach` header makes (`live.drain()`), the one such call emitExpression lets through,
    // checked first by foreachClosingMintOK; and the `ref`/`const ref` bindings of loops that hold one, whose places
    // close with the loop.
    const InvocationNode* _foreachMint = nullptr;
    std::set<std::string> _closingLoopRefs;
    bool foreachClosingMintOK(InvocationNode* inv, ForEachNode* fe, MethodInfo*& mi);
    const std::vector<ParamSig>* placeCallParams(InvocationNode* inv, bool* constPlace = nullptr);        // the root identifier a write targets
    // The PLACE a expression designates: the base binding plus its chain of field names. This is the
    // whole safety core of the view model — see `placesConflict`. Not `const`: resolving a bare field
    // name to `this.<name>` needs `findFieldOwner`.
    std::vector<std::string> placePath(SharedExpression e);
    static bool placesConflict(const std::vector<std::string>& a, const std::vector<std::string>& b);
    static bool deepConflict(const std::vector<std::string>& a, const std::vector<std::string>& b);
    static std::string placeText(const std::vector<std::string>& p);   // "this.inner.buf", for diagnostics
    // Decision 17: the storage a view NAME stands for — a `borrow` alias's host, a view parameter's own name, a payload of
    // a call on places or of a `@disjoint` parameter (each place, narrowed by its split step for a `@disjoint` `View`) —
    // or empty for any other view. Plural: a call on two places roots its payloads at both (KR-459 decision 2).
    // canonPlaces maps a used place through it, and conflictsCanon asks whether any of those overlaps a held place.
    std::vector<std::vector<std::string>> childViewPlaces(const std::string& name) const;
    bool viewPlacesInside(const std::string& name) const;   // a part only somewhere inside its childViewPlaces
    std::vector<std::vector<std::string>> canonPlacesDeep(const std::vector<std::string>& p) const;   // to a fixed point
    std::vector<std::vector<std::string>> canonPlaces(const std::vector<std::string>& p) const;
    bool conflictsCanon(const std::vector<std::string>& held, const std::vector<std::string>& used) const;
    // KR-487: the storage a VIEW expression may cover, as places, for holding a call's borrows apart; false when some of
    // it names nothing the compiler can tell apart from anything. `_viewStorageResolving` stops a store's own narrowing
    // (`v = v.slice(…)`, met again while scanning a loop for stores into `v`) from recursing.
    bool viewStoragePlaces(SharedExpression e, std::vector<std::vector<std::string>>& out);
    bool viewLocalHost(const std::string& nm, std::vector<std::vector<std::string>>& out, bool& exact);   // payloadSubjects
    void noteViewSource(Scope::ViewStorage& vs, SharedExpression e);   // a view stored into a local: exact, or not
    bool exactViewPlaces(const SharedExpression& e, std::vector<std::vector<std::string>>& at);
    bool exactViewPlace(SharedExpression e, std::vector<std::string>& p, int depth = 0);   // one place a view covers
    // A place as the storage it is in: canonPlacesDeep, and a root that is a view local or a view payload binding stands
    // for what it covers. False when some of that names nothing.
    bool storageOfPlace(const std::vector<std::string>& p, std::vector<std::vector<std::string>>& out);
    // Adds to `in` what each of its places stands for (storageOfPlace): a binding's subject, a contract local's objects.
    void addStorageOf(std::vector<std::vector<std::string>>& in);
    // The part of a place expression that names storage: past an element a program's own `operator[]` hands back, its
    // receiver whole, since the operator may hand back anything the receiver reaches.
    SharedExpression programIndexWhole(SharedExpression e);
    // A `borrow <place> as a` alias's place, or null: `a` is that place, written through as a `ref` parameter is.
    SharedExpression borrowPlaceHost(const std::string& name) const;
    bool inSyncCell(SharedExpression e);   // a place a lock's mint hands out (a lock's value)
    bool hasViewStorage(const std::string& name) const;
    bool typeOwnsBufferOf(const std::string& t, const std::string& elem, std::set<std::string>& seen);
    // The container whose buffer a `@disjoint` view payload views, and the places from the root down to it (KR-705).
    struct ViewOwner { std::vector<SharedExpression> places; std::string root; bool pure = true, aliasable = false, viaShared = false; };
    bool viewOwnerOf(SharedExpression arg, ViewOwner& out, int depth = 0);
    std::set<std::string> _viewStorageResolving;
    static bool isSplitStep(const std::string& s) { return !s.empty() && s[0] == '%'; }   // `%<line>#<id>/<half>`
    // A child's hold on a place, once it is known to outlive the scope: the loop rule, the moved check, the scope's
    // disjointness and the record the body is held to. A `ref` argument and a view argument share it (bundleBorrow).
    bool childView(IsolateNode* iso, ArgumentNode* argNode, const ParamSig& p, const std::string& fname);
    bool childHold(IsolateNode* iso, const std::vector<std::string>& place, bool reads,
                   SharedExpression readerArg, const std::string& how);
    // The innermost enclosing `borrow` whose frozen host overlaps `p`, or null. Walks `_scopes` back to
    // front, exactly as `markMoved` does for its own scope-shaped question.
    const Scope::FrozenPlace* frozenConflict(const std::vector<std::string>& p) const;
    // ELEMENT-AWARE places: `placePath`'s answer when there is one, else an element as its container's path plus "[]"
    // (some element: nothing proves two indices apart), a field of one extending that, and a call that returns a place
    // as every root it may point into, whole. What a write through `e` may land in, and what a view of `e` reads.
    void elemPlaces(SharedExpression e, std::vector<std::vector<std::string>>& out);
    // Places a call or an expression reads in place while the rest of it is emitted (KR-644): a `ref`/`const ref`, view
    // or contract argument, a receiver, a left operand read where it lives, an indexed collection, a store's holder.
    // `markMoved` refuses a `give` of one, which would take what it reads. `refill`: a move of exactly this place is
    // judged elsewhere: a store's own place, which the `give` leaves to be filled again (`this.d = keep(v: give
    // this.d)`), or a consumed receiver, which KR-261 refuses moving in its own call.
    // `depth`: `_scopes.size()` when it was held, so a loop whose scope is at or past it is inside the construct.
    struct HeldPlace { std::vector<std::string> place; std::string what; bool refill = false; size_t depth = 0;
                       std::string via; };   // `via`: the contract local that borrows it, when it is held as one's (heldOf)
    std::vector<HeldPlace> _heldInFlight;
    // A statement or a `match` arm every path of which jumps (`return`, `panic`, `break`, `continue`) may leave the
    // constructs that hold places around it, so a move of one of those in it waits (`held`: how many were held when it
    // opened; `depth`: the scopes open then). When it closes the move stands only if control can come back to the use:
    // a `break`/`continue` in it lands on a loop inside the construct and outside the region, or the region turns out
    // to fall through after all. A `return`, a jump to a loop around the construct, or one to a loop inside the region
    // (which still leaves) never reaches it. A move that stands waits on the region around this one, if it too opened
    // inside the construct; otherwise it is refused. A move set aside keeps EVERY held place it would take, each judged on
    // its own: one held again inside the enclosing region is reached from there even when the outer one is not.
    struct DeferredHold { size_t held; size_t depth; std::string msg; };
    // A jump is numbered as emitted, and a region's jumps are emitted in the order they run, since none is written in a
    // loop's header (KR-628): a move reaches only through a jump numbered after it (`seq`, the next number when it ran).
    struct DeferredMove { std::vector<DeferredHold> holds; int line; const ASTNode* at; std::string key; size_t seq; };
    struct LeaveJump { size_t seq; size_t loop; };
    struct LeaveFrame {
        size_t held; size_t depth; SharedStatement stmt; const ASTNode* expr;
        std::vector<DeferredMove> deferred; std::vector<LeaveJump> jumps;
    };
    std::vector<LeaveFrame> _leaveFrames;
    size_t _jumpSeq = 0;
    struct HeldLeave {   // a region that leaves: a statement, or a `match` arm's block or expression
        CEmitter& em; bool on;
        HeldLeave(CEmitter& m, SharedStatement s, const ASTNode* e = nullptr, bool loopBody = false);
        ~HeldLeave();
    };
    bool regionLeaves(const LeaveFrame& f) const { return f.stmt ? bodyDiverges(f.stmt) : (f.expr && exprDiverges(f.expr)); }
    void reportMove(const DeferredMove& d, const DeferredHold& h);
    // While a value-first store's place is emitted, where in _heldRefused the moves its value had refused begin: the place
    // runs after the value since 0.9.1297, and its read of such a local said the same mistake twice.
    size_t _placeAfterValue = (size_t)-1;
    struct PlaceAfterValue {
        CEmitter& e; size_t saved;
        PlaceAfterValue(CEmitter& em, size_t at) : e(em), saved(em._placeAfterValue) { em._placeAfterValue = at; }
        ~PlaceAfterValue() { e._placeAfterValue = saved; }
    };
    std::vector<std::string> _heldRefused;   // the places a held use refused a move of, so a later check says it once
    struct HeldMark {   // drops what was held after it, at the end of a construct that holds as it goes
        std::vector<HeldPlace>& v; size_t n;
        ~HeldMark() { if (n < v.size()) v.erase(v.begin() + (long)n, v.end()); }
    };
    const ASTNode* _moveAt = nullptr;   // the `give` being emitted, where a refused move is pointed at
    SharedExpression _moveSrc;          // what moveOnlySource last judged, read (and cleared) by the next markMoved
    struct HeldScope;
    HeldScope* holdStoreTarget(AssignmentNode* as);
    std::string heldText(SharedExpression e);   // a held place as a diagnostic names it: `d[…]`, never the index's text
    void heldOf(const std::vector<std::string>& p, const std::string& what, bool refill, std::vector<HeldPlace>& out);
    struct HeldScope {   // holds `e`'s places for its own lifetime
        CEmitter& em; size_t mark;
        HeldScope(CEmitter& m, const SharedExpression& e, const std::string& what, bool refill = false);
        ~HeldScope() { em._heldInFlight.erase(em._heldInFlight.begin() + (long)mark, em._heldInFlight.end()); }
    };
    struct HeldPause {   // a body emitted mid-expression (a worker, an instance) holds nothing of its caller's
        std::vector<HeldPlace>& v; std::vector<HeldPlace> saved;
        std::vector<LeaveFrame>& f; std::vector<LeaveFrame> savedF;
        CEmitter& e; std::map<std::string, HandAlias> alias; std::vector<HandEntry> begun; std::vector<int> arms;
        explicit HeldPause(CEmitter& m) : v(m._heldInFlight), f(m._leaveFrames), e(m) { swapAll(); }
        ~HeldPause() { swapAll(); }
        void swapAll() { saved.swap(v); savedF.swap(f); alias.swap(e._handAlias); begun.swap(e._handBegun); arms.swap(e._handArmOpen); }
    };
    bool elemSteps(SharedExpression e, std::vector<ElementAccessNode*>& out);
    enum class BorrowPair { Apart, Overlap, Check };
    BorrowPair judgeBorrowPair(const std::vector<std::string>& px, const SharedExpression& ex,
                               const std::vector<std::string>& py, const SharedExpression& ey,
                               std::string& shown, std::string& why);
    // A receiver beside an argument that names the same container's element (`bs[i].collide(other: ref bs[j])`):
    // judged a Check in emitMethodCall, compared in emitReorderedCall once the receiver is emitted. Keyed by the call's
    // argument list, the one object that reaches emitReorderedCall unchanged; a guard there refuses any left unplaced.
    struct RecvAliasCheck { std::string param, shownRecv, shownArg; };
    std::map<const void*, std::vector<RecvAliasCheck>> _recvAliasPending;
    // Whether a write to `w` moves or frees storage a VIEW frozen at `f` reads: `w` covers `f`, or lies inside it by a
    // path with no element in it. An element written in place (`f` = {d}, `w` = {d, []}) moves no buffer.
    static bool writeHits(const std::vector<std::string>& f, const std::vector<std::string>& w);
    // `reader`: the access only reads, as a `const ref` child does, so a freeze whose holder only reads is no conflict.
    // `loops`: the `foreach (ref …)` bindings `w` was reached through, whose own loops it never hits. `inside`: the write
    // is somewhere strictly inside `w` (AliasSubject), so it moves no storage a view frozen at `w` itself reads. `via`:
    // the binding a write that frees and moves nothing (writesPlainOnly) is made through, which may be a part a `match`
    // arm binds over a `@disjoint` value.
    const Scope::FrozenPlace* frozenWriteConflict(const std::vector<std::string>& w, bool reader = false,
                                                  const std::set<std::string>* loops = nullptr, bool inside = false,
                                                  const std::string& via = std::string()) const;
    const std::vector<std::string>* frozenAliasRoot(const std::string& name) const;  // the place a `borrow` ALIAS views
    // A place a binding stands at (payloadSubjects): `how` it is reached ("a payload of `c`, an element of `xs`"); `exact`,
    // the storage itself rather than a call's roots, which stand for anything inside them; the `foreach (ref …)` bindings
    // it was reached through, whose loops a write through them never hits; and the root of the place it was reached from.
    struct AliasSubject { std::vector<std::string> place; std::string how; bool exact; std::set<std::string> loops;
                          std::string from; std::set<std::string> via;   // `via`: every binding it was reached through
                          std::vector<std::string> deep;   // `place` with each payload a step entered, and each call's object
                          bool inside = false; };   // somewhere strictly inside `place`, never its own storage
                                                    // (what a view a call made covers there)
    // The places a place stands at through `match` payload bindings (KR-645) and `foreach (ref …)` bindings, transitively,
    // the rest of its path kept past an exact one. `exact`: `place` is the place itself (exactPlace), not a call's roots.
    // `hold`: what holds `place` still (a loop over it), where a view named whole over elements that own nothing holds
    // the buffer it covers alone; a write of one whole writes its elements.
    std::vector<AliasSubject> payloadSubjects(const std::vector<std::string>& place, bool exact = true, bool hold = false);
    void endInsideViews(const std::vector<AliasSubject>& at, int line);   // KR-704: a write ends the views a call made
    bool viewOfPlain(const std::string& vt);   // a view type over elements that own nothing
    bool writesPlainOnly(SharedExpression target);   // a write that frees and moves no storage
    bool exactPlace(ASTNode* n);   // names, fields and elements alone: elemPlaces gives the place itself
    bool fieldsNameable(const std::string& cls);   // this code can name a field of `cls` (its own methods, a `friend`)
    bool elementAnywhere(ElementAccessNode* ea);   // an `operator[]`'s element, somewhere in a type whose fields it can name
    // A loop's or window's own places (`own`) are the storage it views exactly, its chain of mints from a place they are.
    bool ownPlacesExact(SharedExpression op, const std::vector<std::vector<std::string>>& own, int depth = 0);
    // The fields a program's own mint `member` of `cls` views below its receiver, read off a body `return this.f.view();`.
    // std's own method: one std declares, or an intrinsic of a builtin (`string.bytes()`), never a program's.
    static bool stdOwnMethod(const MethodInfo* mi) { return mi && (mi->isIntrinsic || mi->cName.compare(0, 5, "std__") == 0); }
    bool mintFieldPath(const std::string& cls, const std::string& member, std::vector<std::string>& path, int depth = 0);
    bool viewReadsExactly(SharedExpression ax, const std::vector<std::vector<std::string>>& in);   // judged by writeHits
    SharedExpression inlineViewBase(SharedExpression e);   // the in-place storage a view reads, or null (KR-641)
    bool foreachElementBinding(const std::string& name) const;   // a live `foreach (ref …)` loop's binding
    bool elementStore(SharedExpression op, std::vector<std::vector<std::string>>& out);   // where `op[…]` is all of it
    std::map<std::string, SharedExpression> _viewAliasRecv;   // a view `borrow`'s alias -> the receiver its mint was called on
    std::set<std::string> _lockWindows;   // the view `borrow` aliases a lock's mint opened (isLockMint)
    bool madeForLoop(const SharedExpression& e);   // a loop's operand that a call made for it, which the loop then owns
    // what a loop over `host` holds for its body, `alias` naming the element or the operand (KR-713)
    void freezeLoopHost(Scope& sc, SharedExpression host, const std::string& alias, int line, bool reads, bool named = false);
    // `places`, then every place each stands at through its bindings, each once; `info` gets one entry per place added.
    void holdAliasSubjects(std::vector<std::vector<std::string>>& places, std::vector<AliasSubject>* info = nullptr,
                           bool hold = false);
    void viewRootPlaces(SharedExpression e, std::vector<std::vector<std::string>>& out, bool named = false);   // every place a VIEW may borrow
    std::set<std::string> byRefArgNames(InvocationNode* inv);   // a call's `ref`/`const ref`/`out` arguments, by name
    bool callSignature(InvocationNode* inv, std::vector<ParamSig>& ps, bool* writesReceiver);   // the callee's, resolved
    bool argWrites(const ArgumentNode* a, const std::vector<ParamSig>* ps);   // a `ref`/`out`/contract argument written
    bool exprIsScalarPlace(SharedExpression e);   // a number, a `bool`, a `char`: owns no storage
    // Set by the compound-assignment check alone: a scalar's write is no write it weighs (the other scans keep it).
    bool _writeScanSkipsScalars = false;
    // The window rule, as a DEPTH: the `_scopes` index of the innermost `borrow` window a view expression's root
    // depends on, `kViewCaller` when it roots in what the caller holds (a by-value view parameter, a view built from
    // one), or `kViewUnbounded` when nothing bounds it (a mint from a container this frame may still grow).
    static constexpr int kViewCaller = -1;
    static constexpr int kViewUnbounded = INT_MAX;
    static constexpr int kViewTemporary = INT_MAX - 1;   // a contract value's object nothing holds past the statement
    int viewDepthOf(SharedExpression e);
    struct ArmNames {   // an arm's names, bound while a question about its value is asked outside it
        CEmitter& em; std::vector<SavedLocalType> bound;
        ArmNames(CEmitter& e, MatchNode* m, const SharedMatchArm& a, int subjectDepth);
        ~ArmNames();
    };
    bool refuseArmViewOfLocal(SharedExpression value, int line, const SharedMatchArm& a);   // a block arm's `:=` view of a local it declares
    bool isVariantLiteral(SharedExpression e);   // `Optional::None`, `Result::Ok(value: v)` — an enum case written in place
    bool carriesView(const SharedExpression& e);   // a view, or a case or an inferred view constructor that holds one
    int innermostWindowDepth() const;                       // where a binding declared HERE is bounded
    int aliasWindowDepth(const std::string& alias) const;   // the window a `borrow` alias belongs to, or -2
    int viewBindingDepth(const std::string& name) const;    // a view local's or parameter's recorded depth
    // A store into a view binding may not outlive what it stores (KR-225 decision 6): `x = e` needs
    // viewDepthOf(e) <= x's depth. Called on every assignment, whatever its operator.
    void checkViewStore(SharedExpression lhs, SharedExpression rhs, bool plainStore, int line);
    const ASTNode* _storeChecked = nullptr;          // the statement's assignment, judged by the store rules already
    const ASTNode* _storeRefused = nullptr;          // a store whose value has no home (KR-241): nothing more is emitted for it
    bool checkStoredBorrow(const ASTNode* node, SharedExpression lhs, SharedExpression rhs, bool plainStore, int line);
    struct PendingPublicViewCtor { std::string cls; ClassMethodDeclarationNode* md = nullptr; SharedStringList typeParams; std::string unit; };
    std::vector<PendingPublicViewCtor> _pendingPublicViewCtors;   // decided by checkViewSurfaces, once every class is known
    void checkViewSurfaces();
    bool typeNodeIsView(SharedIdentifier t, std::set<std::string>& seen) const;   // a view, or an enum holding one
    void markViewEnums();
    bool typeReachesRawPtr(SharedIdentifier t, const std::set<std::string>& typeParams, std::set<std::string>& seen);
    bool viewByRefTypeArg(FunctionDeclarationNode* tmpl, const std::map<std::string, SharedIdentifier>& bind, int line);
    int bindingScope(const std::string& name) const;                         // the `_scopes` index a binding lives in
    int contractObjectDepth(SharedExpression e, const std::string& iface, std::set<std::string>* met = nullptr);   // where a contract value's object lives
    bool checkContractObject(const std::string& name, SharedExpression rhs, bool isStore, int line);   // true: a temporary, refused
    bool typeReachesContract(const std::string& t, const std::string& itf, std::set<std::string>& seen);   // KR-686
    std::string unlentObject(SharedExpression e, const std::string& itf = "");   // why `e`'s object is not one the caller lent this call, else ""
    // KR-686, in a loop: judge `x`, found lent (unlentObject), again once a pass is over, when it is rooted at a contract
    // variable; `say` refuses it with the reason. Where a binding or a store made now is recorded (contractFlowAt, below
    // the scope at `top`), a record lowered past the end of the scope at `dying`, and a record settled (bound again,
    // judged again when a next pass is reached, then handed to the loop around it).
    void rejudgeInLoop(SharedExpression x, const std::string& itf, std::function<void(const std::string&)> say);
    Scope::ContractFlow* contractFlowAt(int top);
    void lowerContractFlow(Scope::ContractFlow& f, int dying);
    void settleContractFlow(Scope::ContractFlow f, bool nextPass, Scope::ContractFlow* outer);
    // A loop's condition, or a `for`'s update in its C header, being emitted: what it hands a contract variable is the
    // loop's (its passes run it), though the loop's scope is not open yet, or for a `do … while` closed already.
    // `_headFlowAt` is `_scopes`' size where the head began.
    Scope::ContractFlow* _headFlow = nullptr;
    size_t _headFlowAt = 0;
    struct HeadFlow {
        CEmitter& m; Scope::ContractFlow* was; size_t at;
        HeadFlow(CEmitter& e, Scope::ContractFlow* f) : m(e), was(e._headFlow), at(e._headFlowAt)
        { e._headFlow = f; e._headFlowAt = e._scopes.size(); }
        ~HeadFlow() { m._headFlow = was; m._headFlowAt = at; }
    };
    Scope::ContractFlow _nextLoopFlow;            // a `while`'s or `for`'s head, which its body's scope takes
    Scope::ContractFlow* _doFlowSink = nullptr;   // a `do … while` body's, settled after its condition…
    bool _doNextPass = false;                     // …if that condition is reached
    bool _replayingContract = false;              // settleContractFlow binding again: nothing new is recorded
    void judgeContractReseat(const std::vector<ParamSig>& params, SharedArgumentList args, SharedExpression receiver,
                             const std::string& callee, int line);   // what a `ref` contract argument may be pointed at
    // Each object a call lends that it may point its `ref` contract argument `c` (parameter `p`) at; true stops the walk.
    using ReseatLend = std::function<bool(const std::string& c, const ParamSig& p, const SharedExpression& lend, bool view,
                                          const std::string& seenAs)>;
    void reseatLends(const std::vector<ParamSig>& params, SharedArgumentList args, SharedExpression receiver,
                     const ReseatLend& fn);
    SharedIdentifier mintReturnTypeNode(SharedExpression host, std::map<std::string, SharedIdentifier>& localTys);
    SharedIdentifier forwardedReturnNode(std::string cls, const std::string& method);   // through a box, Deref<T>, a contract
    bool rejectFrozenWrite(SharedExpression target, int line, bool reader = false);
    // rejectFrozenWrite's judgement of the places `ws` a write reaches: `target` is what is said written, and `shown`,
    // when set, how (a view argument's elements, KR-710); `inside`: each of `ws` stands for somewhere strictly in it.
    bool rejectFrozenPlaces(std::vector<std::vector<std::string>> ws, SharedExpression target, int line, bool reader,
                            const std::string& via, bool inside = false, const std::string& shown = "");
    // A writable view argument of elements that own storage lets the callee replace one in place (KR-710).
    bool mutViewWritesOwners(const std::string& ct, int depth = 0);
    void judgeViewArgWrites(SharedExpression arg, const std::string& paramCType, const std::string& callee,
                            const std::string& param, int line);
    void viewArgWritePlaces(SharedExpression arg, const std::string& ct, std::vector<std::vector<std::string>>& at,
                            std::vector<std::vector<std::string>>& in, int depth = 0);   // what a writable view argument writes
    std::vector<std::pair<std::vector<std::string>, int>> _viewArgWrites;   // noted once the call's arguments have run
    // Every PLACE a statement uses — `c`, `c.f`, a method's receiver, an element's container — at its widest
    // nameable extent, so a disjoint sibling field is told apart (see emitScope's child-borrow check).
    // `writesOnly`: just the places the statement WRITES — an assignment or `++`/`--` target, a non-`const fn`
    // receiver, a `ref`/`out` argument (a `spawn`ed child's included), a `give`n place. `alsoExpr` is walked
    // after `s`, for a single-expression `match` arm, which need not be a statement node. `onStore` is handed every
    // store the walk meets, for a caller that needs what was stored as well as where (viewStoragePlaces).
    // A store of `v` into the place `to`, for a question about views: `whole` false where a method of `to` was handed `v`.
    using ViewStore = std::function<void(const SharedExpression& to, const SharedExpression& v, bool whole)>;
    void widenViewStorage(const SharedExpression& to, const SharedExpression& v, bool whole);
    // A binding of a contract variable the walk meets (with `writesOnly`), for what a loop's next pass finds it bound to:
    // its declaration (`declared`), a store `c = from`, and each object a call handed `ref c` may point it at (reseatLends).
    using ContractBind = std::function<void(const std::string& name, const SharedExpression& from, int line, bool declared)>;
    void forEachPlaceUse(SharedStatement s, const std::function<void(const std::vector<std::string>&, int)>& fn,
                         bool writesOnly = false, SharedExpression alsoExpr = nullptr, const ASTNode* after = nullptr,
                         const ViewStore* onStore = nullptr, const ContractBind* onBind = nullptr);
    int usedInLoop(const std::string& nm, int at);
    int useLine(const std::string& nm, const StatementNode* s, const SharedExpression& e);
    bool testReadsRebound(const std::string& nm, const StatementNode* loop, const SharedExpression& test);
    void noteEndedBefore(Scope& loop);
    bool endsWithItsPlace(const std::string& nm) const;
    // View-return escape check (B4): the root a returned view ultimately BORROWS. `viewReturnRoot`
    // dispatches on the return form (view ctor / chained call / bare place); `borrowArgRoot` traces a
    // view-ctor's borrowed-pointer argument through `addr(of: …)` and a `recv.dataPtr()` call.
    std::string viewReturnRoot(SharedExpression e) const;
    // A receiver a call hands back by value that is no view: a temporary, so a view of it borrows nothing that lasts.
    bool isFreshValueReceiver(const SharedExpression& recv) const;
    SharedParameterList viewCtorParams(IdentifierNode* typeId, const std::string& method) const;
    bool viewOwnStorage(SharedExpression e) const;   // a view method's own by-value field, not its borrow
    std::string borrowArgRoot(SharedExpression e) const;
    // The root a view CONSTRUCTOR call borrows, matched BY ARGUMENT NAME against the ctor's declared
    // parameters — every one of them that can carry a borrow, not just the first one written.
    std::string viewCtorBorrowRoot(IdentifierNode* typeId, const std::string& method,
                                   SharedArgumentList args) const;
    // Does a borrowed root outlive the call? (`this`, a `ref` param, or a view param.) The single
    // predicate behind the B4 return check and the ctor-argument check, so the two cannot drift.
    bool        isSafeViewRoot(const std::string& root) const;
    bool        rootIsConst(const std::string& root) const;   // const local/param/this/field
    bool        rootsInComptimeConst(SharedExpression e);      // KR-93: a `comptime` constant, or a place inside one
    // A `const` field is a read-only place once its object is built. `constFieldStep`: is this ONE step a read of
    // such a field ("" if not, else its name)? `constFieldInChain`: the first one some step of the place passes through.
    std::string constFieldStep(ASTNode* n, bool teardown = true, std::string* declaredBy = nullptr);
    std::string constFieldInChain(SharedExpression e);
    // Access control.
    Visibility  visibilityOf(SharedModifierList mods, Visibility dflt, int line);
    Visibility  fieldVisibility(const ClassInfo& ci, SharedModifierList mods, int line);   // per-field
    bool        modHas(SharedModifierList mods, const char* name);
    // KR-93: every member form shares ONE modifier list, so every word parses on every member; a word the
    // member's kind has no use for is refused here instead of dropped. `ctx` says what owns the member.
    enum class MemberOwner { Type, Contract, Enum };
    void        rejectInertModifiers(ASTNode* member, const ClassInfo* owner, MemberOwner ctx);
    bool        canAccess(ClassInfo* owner, Visibility vis, const std::string& memberIn, int line);
    bool        accessAllowed(ClassInfo* owner, Visibility vis, const std::string& memberIn);   // canAccess, silent
    // KR-93: may a compile-time position read this type constant here, and the one refusal every such
    // position gives (worded as canAccess's, so the run-time read of the same line dedups onto it).
    bool        typeConstReadable(const TypeConstInfo& tc, const std::string& name, const IdentifierNode* at = nullptr);
    void        stampConstReaders(const SharedClassMemberDeclarationList& members, const SharedString& reader);
    void        stampConstReader(const SharedIdentifier& t, const SharedString& reader);
    void        reportTypeConstAccess(const TypeConstInfo& tc, const std::string& name, int line);
    // Is the current function an instance of generic free function `tmplKey`, corresponding to `ownerArgs`?
    bool        fnTemplateCorresponds(const std::string& tmplKey, const std::string& ownerArgs);
    // The comptime interpreter's slice of canAccess: does `ownerKey` grant `member` to the type `fromType`?
    bool        comptimeFriendGrants(const std::string& ownerKey, const std::string& member, const std::string& fromType);
    void        checkFieldAccess(ClassInfo* owner, const std::string& field, int line);
    void        resolveFriends();   // resolve each class's raw friend grants to keys
    bool        friendModulePresent(SharedStringList qual);   // does a `friend` path name a module this program loaded?
    bool        friendLeftOut(SharedStringList qual, const std::string& val);   // ...or a declaration it left out?
    void        checkConstWrite(SharedExpression target, int srcLine);  // error if writing const
    void        checkConstPlaceReturn(bool isConst, bool isRef, bool isConstRef, const std::string& m, int line);
    // error if a body-level BINDER (a local, a `foreach` variable, a `match` payload binding) takes the
    // name of a comptime param bound in this instantiation — see the definition for why.
    void        checkConstParamBinder(const std::string& nm, const char* kind, int srcLine);
    // kama's shadowing ban, at a BINDER rather than a declaration — a `for` counter, a `foreach` variable
    // or a `match` payload binding may no more take a live name than `T x = …` may. Same three questions
    // and the same three messages as the declarator's check, so the rule reads identically wherever it
    // fires; `kind` names the binder. See the definition for why the binders were ever outside it.
    void        checkBinderShadow(const std::string& nm, const char* kind, int srcLine);
    bool        isConstReceiver(SharedExpression receiver);             // const-call restriction (a const root, or a const raw pointer step)
    bool        readThroughConst(SharedExpression e);                   // R3 (KR-532): `e` is read through a `const` place
    bool        shallowAtHandleParam(SharedExpression e);               // E2 (KR-532): a marked type's own `T` pointer, read in its `const fn`
    bool behindMarkedSlot(SharedExpression e);
    bool        _bodyInForm = false;                                    // E2: the member being checked is one its instance's read-only form has too
    void        constSources(SharedExpression e, bool& viaThis, bool& viaOther);
    bool        constDerived(SharedExpression e) { bool t = false, o = false; constSources(e, t, o); return t || o; }
    bool        isVariantConstruction(InvocationNode* inv);
    const VariantCase* variantCaseOf(InvocationNode* inv, ClassInfo** owner = nullptr);
    void        noteConstHandOff(SharedExpression v, bool toConst, bool constFnReturn = false);
    void        bindForeachConst(ForEachNode* fe, const std::string& elemTy);
    std::map<const ASTNode*, std::pair<bool, bool>> _armHandOff;    // a `match` arm's value: noteConstHandOff's two answers, noted at the arm
    std::string _copySource;   // a `Copyable` copy constructor's source: `const` in its body, a handle copy out of it excepted (KR-677)
    // R3 types what is read through a `const` place, and the copy source is `const` for what the body may do to it (a
    // write, a non-`const fn` call, a `ref` argument), not for the type of what is copied out of it: the copy holds what
    // its source holds. So R3's two questions are asked with the source's own `const` lifted.
    struct CopySourceLift {
        CEmitter& e; bool had;
        explicit CopySourceLift(CEmitter& e) : e(e), had(!e._copyView && !e._copySource.empty() && e._constLocals.erase(e._copySource) != 0) {}
        ~CopySourceLift() { if (had) e._constLocals.insert(e._copySource); }
    };
    std::map<std::string, SharedExpression>  _constBindingSource;   // a `match` binding made `const` by its subject: that subject
    // Never-null definite assignment for `Owned`/`Shared` fields (Stage 1): each must be set before the
    // ctor returns and never read before it is set. `Weak` is exempt (nullable). v1 = straight-line.
    std::string ctorFieldRef(SharedExpression e, ClassInfo& owner, const std::set<std::string>& locals);
    void        scanOwningReads(SharedExpression e, ClassInfo& owner, const std::set<std::string>& owning,
                                const std::set<std::string>& assigned, const std::set<std::string>& locals,
                                std::string& bad, int& badLine);
    void        analyzeCtorStmt(SharedStatement st, ClassInfo& owner, const std::set<std::string>& owning,
                                std::set<std::string>& assigned, std::set<std::string>& locals, bool topLevel);
    void        checkNamedCtorComplete(ClassInfo& owner, SharedBlock body);
    void        checkViewCtorEscape(ClassInfo& owner, ClassMethodDeclarationNode* mnode);   // a view ctor may only borrow its params
    // Does the type have a DEFAULT (`when [T: default]`, `T.default()`, a ctor's fill of an unassigned field)?
    // By nature for the language's own types whose zero IS a value; by election for everything a program
    // declares, enums included (KR-106). See the definition. `concreteCType` is the type ALREADY resolved to
    // its concrete C name (under the active _typeSubst / per instance).
    bool        isDefaultFillable(const std::string& concreteCType);
    // That default's C expression when it is not all-zero bytes (an elected ctor's call, an `InlineArray`'s
    // element-wise fill), else "" — `(T){0}` is then the value. Asked only where isDefaultFillable holds.
    std::string defaultValueExpr(const std::string& concreteCType);
    std::string emitNaturalDefault(InvocationNode* call, MemberAccessNode* ma);   // `X.default()`, X default by nature
    // Owning read-before-assign is a compile error. `params` (optional) brings the `out` parameters into
    // the analysis: they start UNASSIGNED, so reading one is an error and every return must have filled it.
    void        checkDefiniteAssignment(SharedBlock body, SharedParameterList params = SharedParameterList());
    std::string emitFnPtrBind(const std::string& sigCName, SharedExpression init, int line);
    // The one resolver behind every `fnptr` bind, and the two judgements over it. See the block comment
    // on `resolveFnPtrTarget` for why the split exists (only a local initializer used to be checked).
    bool resolveFnPtrTarget(SharedExpression init, FnPtrTarget& out);
    bool resolveTypeMemberFn(IdentifierNode* id, FnPtrTarget& out);
    MethodInfo* typeMemberNamed(IdentifierNode* id, std::string& cls, ClassInfo*& owner);
    std::string memberResultCType(const std::string& ownerCls, const MethodInfo& mi);
    std::string readOnlyCallersResult(const std::string& cls, const std::string& name, std::string retC, std::string& why);
    std::string methodValueRefusal(const std::string& cls, const MethodInfo& mi, ClassInfo* owner, const std::string& name);
    void checkFnPtrBind(const std::string& sigCName, const FnPtrTarget& t, int line);
    void checkFnPtrValueBind(const std::string& dstCType, SharedExpression value, int line);
    // A kama function crossing to C — the seam must DECLARE the callee's threading contract (row 1).
    void checkForeignCrossing(const std::string& calleeCName, const ParamSig& p,
                              SharedExpression argExpr, int line);
    bool        sigMatches(const SigInfo& sig, const FuncSig& fn) const;
    bool        copySharesObject(const std::string& c) const;   // a by-value `const` of it promises something of the caller's object
    // KR-534: `const` on a borrowed parameter (a `ref` one, a contract value) is part of a signature, so a function
    // binds only to a `fnptr` that agrees on it. What to say when that alone keeps `fn` from `sig`; "" otherwise.
    std::string sigConstMismatch(const SigInfo& sig, const FuncSig& fn) const;
    // BindableFunctionPtr<Sig> — construct/promote/invoke a bindable callable.
    void        emitBindableBind(const std::string& nm, const std::string& octy,
                                 const SharedArgumentList& args, int ln, int depth);
    InvocationNode* bindableBindCall(const SharedExpression& e);
    void        emitBindablePromote(const std::string& nm, const std::string& ty,
                                    SharedExpression init, int depth, int handoff);
    std::string emitBindableInvoke(const std::string& shown, const std::string& recv, const std::string& cls,
                                   SharedArgumentList args, int line, bool throughConst, SharedExpression lender);
    // Emit `cName(leadArg, <args reordered to params>)`. leadArg "" omits self.
    // `trailingArg` is a RAW C argument appended after the declared ones — the mirror of `leadArg`, which
    // has always carried `self` the same way. It exists for the serde graph parameter, which is a C fact
    // with no kama parameter to match: a synthetic ParamSig cannot work, because every declared param is
    // looked up BY NAME in the argument list and a missing one is "missing argument in call".
    // `shown` is the callee as the SOURCE spells it (`add`, `Point.at`, `Box::tag`) — what a label diagnostic
    // names; `cName` is what the C calls, an expression for an indirect callee (KR-103).
    // `freeAlt`: a bindable's free function, called with the same arguments and no lead when the lead is null.
    std::string emitReorderedCall(const std::string& shown, const std::string& cName, const std::string& leadArg,
                                  const std::vector<ParamSig>& params, SharedArgumentList args, int srcLine,
                                  const std::string& trailingArg = "", const std::string& freeAlt = "");
    // The by-value hand-off of one argument into its parameter, shared by a call and an operator's operand.
    std::string byValueArg(const ParamSig& p, SharedExpression argExpr, int handoff, std::string val, int srcLine,
                           long argSaid);
    // Field-wise init of an extern (C-POD) struct from NAMED args (`nm.f = e; …`). The struct is
    // already `= {0}`, so only provided fields are set; unknown field / positional arg = clean error.

    // Helpers
    std::string cType(SharedIdentifier type);
    std::string cTypeSpelled(SharedIdentifier type);   // cType's body; cType also notes a refused spelling (KR-530)
    // The C types of spellings refused where they are written (`DynamicArray<Command>`), for a destination known only by
    // its C type — a `return`, a parameter. A node at hand asks `namesRefusedType` instead: the same rule.
    std::set<std::string> _refusedCTypes;
    bool refusedCType(const std::string& c) const { return !_refusedCTypes.empty() && _refusedCTypes.count(c); }
    // The conformance-registry key: the KAMA spelling for a scalar primitive, `cType` for everything else.
    // `cType` is not injective (`char` and `uint32` both emit `uint32_t`), and a conformance must be.
    std::string primKey(SharedIdentifier type);
    std::string primKeyOfCType(const std::string& ct);   // the same, recovered from a C type (`uint32_t` -> `uint32`)
    std::string typeArgDisplay(SharedIdentifier type);   // a resolved type as a diagnostic names it: `int32`, `Box<int32>`
    static bool isScalarPrimKey(const std::string& k);   // true iff `k` names a scalar primitive, not a C type
    std::string cFunctionName(const std::string& kamaName);   // main -> kama_main
    std::string mangledFunctionName(FunctionDeclarationNode* fn, bool& isEntryPoint);
    std::string binaryOperator(int token) const;
    std::string assignmentOperator(int token);
    // Render an expression back to READABLE KAMA source text (not C) for diagnostic messages — the
    // auto-stringified condition in `assert(cond: …)`. Pure (no emitter side effects, never calls
    // emitExpression); covers the forms that appear in conditions and returns "" for anything else so
    // the caller degrades to a bare "assertion failed". Reusable for future compiler diagnostics.
    std::string unparseExpr(SharedExpression expr) const;
    // Operator overloading. `operatorMangle` maps a token + arity-class (0=unary, ≥1=binary)
    // to a stable C-safe method name (`kama_op_add`, `kama_op_neg`, …), "" if the op has no such form.
    // `operatorParamList` synthesizes a ParameterList from an operator declarator's param1/param2 so
    // all normal method machinery (paramListC, paramSigsOf, emitMethodOrCtorBody) is reused verbatim.
    int         operatorTokenOf(const std::string& spelling);   // source spelling -> token (friend grants)
    std::string operatorMangle(int opToken, int arity);
    // Type-based dispatch: the full operator name adds an operand-type suffix so one type can carry
    // several `operator*` (mat*vec vs mat*mat, v*v vs v*s). `findBinaryOperator` resolves `a OP b` by operand
    // types; given the operands, it also picks a scalar overload by width, and says in `why` when it cannot.
    // `ownTypeParams` is a generic template's parameter list, null everywhere else (see operatorOperandKey).
    std::string operatorOperandKey(SharedIdentifier paramType, const std::string& owner,
                                   const std::vector<std::string>* ownTypeParams = nullptr);
    std::string operatorName(const ClassOperatorDeclaratorNode* d, int arity, const std::string& owner,
                             const std::vector<std::string>* ownTypeParams = nullptr);
    MethodInfo* findBinaryOperator(int token, const std::string& lc, const std::string& rc, ClassInfo** ownerOut,
                                   SharedExpression lhs = nullptr, SharedExpression rhs = nullptr,
                                   std::string* why = nullptr);
    std::string pickScalarOperand(SharedExpression e, const std::vector<std::string>& widths, const std::string& what,
                                  std::string* why);
    // An operator on a contract value, called through its vtable.
    const InterfaceMethod* contractOperator(int token, int arity, const std::string& iface, SharedExpression rhs,
                                            std::string* why = nullptr);
    std::vector<ParamSig> contractMemberParams(const std::string& iface, const InterfaceMethod& m);
    std::string emitContractOperator(const std::string& iface, const InterfaceMethod* m, SharedExpression recv,
                                     SharedExpression operand, int line);
    SharedParameterList operatorParamList(ClassOperatorDeclaratorNode* d);
    // An operator cannot take a `string` operand; reports it against `where` and returns true when it refused.
    bool refuseStringOperand(ClassOperatorDeclaratorNode* d, const std::string& where, int line);
    std::string emitBinaryOperator(int token, SharedExpression lhs, SharedExpression rhs, int line);   // user operand → dispatch, else raw C
    int         compoundToBinary(int token);   // PLUSEQ -> PLUS … (compound assignment on a user type)
    std::string bareCtorClass(SharedExpression e);       // the class if `e` is a bare inline ctor call, else ""
    std::string dotCtorFactoryClass(SharedExpression e); // the class if `e` is a dot-on-type ctor call `T.make(…)`, else "" (arg path only)
    std::string ctorNameOfCall(const ClassInfo& ci, const std::string& called) const;   // `default` -> the elected ctor (KR-358)
    void        rejectUnhoistableCtor(SharedExpression e);   // clean error for an inline ctor with no statement slot
    std::string hoistCtorIfInline(SharedExpression e);   // an inline ctor operand → a hoisted temp name, else ""
    std::string emitOperandByValue(SharedExpression e);  // emit an operator operand by value (hoisting an inline ctor)
    std::string emitUnaryUserOp(int opToken, SharedExpression operand, int line);   // unary/incr/decr on a user type
    std::string operatorResultClass(int opToken, int arity, SharedExpression lhs, SharedExpression rhs);  // nested-operator type
    std::string operatorResultType(int opToken, int arity, SharedExpression lhs, SharedExpression rhs);   // ...a number too (KR-612)
    // `&<operand>` for a method-form/unary operator's `self`. A simple lvalue is addressed
    // directly; an rvalue (a nested operator result / call) is first materialized into a hoisted temp
    // (ISO C — no statement-expressions) so chained `a + b + c` works.
    std::string addrOfOperand(SharedExpression e, const std::string& cls, int line);
    // The address of `e`'s place `placeC`, given as the `self` of a member of `cls` (which takes `cls*`): cast when the
    // place is read-only, since `const fn` is ABI-neutral. Every receiver address is formed here (KR-557).
    std::string receiverAddr(SharedExpression e, const std::string& cls, const std::string& placeC);

    // Both render their message through demangleForDisplay first, so an internal mangled name
    // (`_F<file>__Plain`, `std__collections__Map_int32_..._GlobalAllocator`) can never reach the user or the LSP.
    const std::string& diagFile() const;   // the file a diagnostic belongs to — see the definition
    void unsupported(const char* rawWhat, int srcLine);
    // ...and the form that names the SYMBOL the defect is about, for the sites an editor can offer a fix
    // on (an unimported name, an unknown type). See Diagnostic::subject.
    void unsupported(const char* rawWhat, int srcLine, const std::string& subject);
    // ...and the forms that take the NODE the defect is about (KR-147): its span gives the diagnostic a column, so
    // an editor underlines the construct instead of the line from its start, and `--diagnostics` can point at it.
    void unsupported(const char* rawWhat, const ASTNode* at, const std::string& subject = std::string());
    template <class T> void unsupported(const char* rawWhat, const std::shared_ptr<T>& at,
                                        const std::string& subject = std::string()) {
        unsupported(rawWhat, static_cast<const ASTNode*>(at.get()), subject);
    }
    // The one record every form funnels into, at an explicit span (column 0-based, as the lexer counts; 0s = unknown).
    void unsupportedAt(const char* rawWhat, int srcLine, int column, int endLine, int endColumn, const std::string& subject);
    // Set around a message that quotes a FILE as written and holds no C name, so it skips the demangling above, which
    // read `a__b.kama` as `a::b.kama` (KR-473 decision 6).
    bool _diagVerbatim = false;
    // The statement or expression being EMITTED (null outside emission, never a synthesized node). A line-only
    // diagnostic raised on its line takes its span: it is the construct the emitter is looking at (KR-147).
    const ASTNode* _posNode = nullptr;
    struct PosGuard {
        CEmitter& e; const ASTNode* saved;
        PosGuard(CEmitter& em, const ASTNode* n);   // kama.cemit.cpp: ASTNode is incomplete here
        ~PosGuard() { e._posNode = saved; }
    };
    // Mangled -> source spelling, applied at the single point a message becomes visible (see the .cpp).
    // `cRegister` additionally strips the user register `k_` off a token no table claimed — true only for
    // text that came out of EMITTED C, never for a diagnostic. See demangleEmitted() above, and the
    // fallback branch in the .cpp for why it is gated on depth as well as on the flag.
    std::string demangleForDisplay(const std::string& msg, int depth = 0, bool cRegister = false) const;
    // A call's resolved return type, UNFILTERED (class, plain enum or primitive). exprClass keeps the
    // classes; exprEnumType keeps the enums. See the .cpp.
    std::string callReturnTypeRaw(InvocationNode* inv);
    // The signature a value of C type `ct` is called through — a `fnptr` type, or a `BindableFunctionPtr`'s — or
    // nullptr when `ct` is not callable.
    const SigInfo* calledSig(const std::string& ct) const;
    const SigInfo* calleeSig(InvocationNode* inv);
    // Is this call's callee a bare name bound to a local or parameter? Then it is a call THROUGH that value and
    // never a function: the function tables answer a name the file cannot see (an `extern` is one global key,
    // a sibling's private function is resolved for its diagnostic), so they must not be asked.
    bool callsThroughLocal(const InvocationNode* inv) const;
    // The extern-call gate. CALLING a C function is the unsafe act — the declaration is bodiless, so it
    // carries no marker of its own. No scalar exemption: see the definition.
    void gateExternCall(const FuncSig& sig, const std::string& name, int line);

    // Where an attribute was written. It used to be inferred from `fn` being null, which could say only
    // "function or static" — a member has no FunctionDeclarationNode either, so it would have been read
    // as a static and rejected with the wrong noun. The site is named explicitly instead.
    enum class AttrSite { Function, ModuleStatic, Member };

    // What a `@test` or `@testFixture` says about itself (KR-747): null, empty, false or 0 where it says nothing.
    struct TestAttr {
        IdentifierNode* fixture = nullptr;
        IdentifierNode* unless = nullptr;
        std::string     skip, panics, refused;
        bool            alone = false, shared = false;
        int             timeout = 0;   // seconds
    };
    void readTestAttr(const AttributeNode& at, TestAttr& out);
    TestAttr testAttrOf(const FunctionDeclarationNode& fn);
    void judgeTestAttr(FunctionDeclarationNode* fn, const CompilationUnit& unit);
    // What a `@testFixture` function makes, and what a test's `ref` parameter is lent of it: an `Owned`'s or a `Shared`'s
    // object, as at any call, and otherwise the value itself.
    struct FixtureValue {
        bool             result = false;     // the function returns a `Result`, whose `Ok` holds the value
        bool             contract = false;   // the object lent is a contract's, which a parameter borrows by value
        std::string      cType, lentC;
        SharedIdentifier type, lent;
    };
    FixtureValue fixtureValueOf(const FuncSig& f);
    bool answersUnless(const FuncSig& f);
    bool takesFixture(FunctionParameterNode* p, const FixtureValue& v, bool shared, bool& lent);
    void checkTests(const std::vector<SharedCompilationUnit>& units);
    void dropMains(const std::vector<SharedCompilationUnit>& userUnits);
    void addTestEntries(const std::vector<SharedCompilationUnit>& userUnits);
    void emitTestDispatch();
    bool emitTestLend(const FunctionDeclarationNode& fn);
    std::string testEntry(const std::string& what, const CompilationUnit* unit, size_t n);
    void gateTestProgram(const std::string& key, InvocationNode* call);
    void rejectTestFnUse(const std::string& key, const std::string& name, const IdentifierNode* site);
    bool resultSides(const std::string& cls, std::string& ok, std::string& err);

    // MCU step 4: lower `@interrupt` / `@section(".x")` to a C `__attribute__((...))` prefix.
    // `fn` is null at every site but Function (it carries `@interrupt`'s return/param/expose probes).
    std::string declAttrPrefix(const SharedAttributeList& attrs, FunctionDeclarationNode* fn, int line,
                               AttrSite site = AttrSite::Function);
    bool fnHasNoHeap(FunctionDeclarationNode* fn) const;                 // does this fn carry `@noheap`?
    bool hasNoHeapAttr(const SharedAttributeList& attrs) const;          // ...same question, node-free
    bool hasAttr(const SharedAttributeList& attrs, const char* name) const;   // ...for any attribute name
    void rejectIfNoHeap(const char* what, int line);                    // the ONE no-heap gate (`--no-heap`/`@noheap`)
    void rejectNoHeapIndirect(const char* what, int line);              // ...and its half for an unresolvable call
#if !KAMA_INHERITANCE
    void rejectInheritance(const char* what, int line);                 // the ONE gate for KAMA_INHERITANCE=0
#endif

    // Multi-file: collect a whole program, then emit declarations (shared
    // header) and definitions (per module) separately.
    void collectProgram(const std::vector<SharedCompilationUnit>& units);
    // Typedefs, structs, prototypes and macros. Returns the region that holds bodies, which is finished, and written by
    // finishHeaderContent, once the generic instances' bodies are (writeReachedBodies).
    std::string emitHeaderContent(const std::vector<SharedCompilationUnit>& units);
    void finishHeaderContent(const std::string& bodies);
    // One file's vtables and definitions, held until the header is finished: what a generic body in the header turns out to
    // define for every unit (a private constant, a primitive's vtable, a helper) this unit leaves out, and the includes a
    // unit needs are read from its finished text.
    struct ModuleText {
        std::string statics;
        struct Constant { ModuleVariableDeclaration* decl; size_t from, to; };
        std::vector<Constant> constants;       // the file's private `comptime`s, as ranges of `statics`
        std::vector<FileHelper> helpers;
        std::set<std::string> helperKeys, intrinsicVtbls;   // what `helpers` holds, for a body written after the rest
        std::string body;
        bool entry = false;                    // it holds `main`, whose pool call is defined at its end (emitPoolBeforeMain)
        int unit = -1;                         // which one, as HeldInst says it
    };
    ModuleText emitModuleContent(SharedCompilationUnit unit, bool runtimeSlots);
    void flushModuleContent(ModuleText& m);
    // MCU step 1: module-level `static`. `declOnly` emits the header's `extern` declaration of a MUTABLE
    // static (nothing for a `comptime`); the default emits the definition — see the definition for why
    // a mutable static has external linkage.
    void emitModuleStaticDecl(ModuleVariableDeclaration* mv, bool declOnly = false);
};

#endif // __KAMA_CEMIT_H__
