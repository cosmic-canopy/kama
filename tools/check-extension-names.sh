#!/bin/sh
# check-extension-names.sh — the VS Code name layer rewrites the DAP traffic correctly.
#
# `editor/vscode/names.js` is what makes LOCALS, the CALL STACK and the watch box read in kama rather
# than in the emitted C. No data formatter can reach those — they come from the debug info — so the
# extension edits the DAP messages in both directions, and the rules for doing that are the only part
# of the extension with real logic to get wrong:
#
#   * a `variables` response is used BOTH for a frame's locals and for the children of a value, and the
#     children have already been renamed by include/kama_lldb.py. Renaming both would strip a second
#     `k_` off a field the author really did call `k_x`.
#   * `evaluateName` must keep the C spelling, because it is the string sent back in an `evaluate`
#     request; rewriting it breaks Add-to-Watch.
#   * the REQUEST direction has to mangle, not demangle — the user types `near`, the adapter knows
#     `k_near`.
#
# The repo has no JS test harness at all, which is why names.js is deliberately free of any `vscode`
# import: it is plain functions over plain objects, and node can drive them here.
#
# ⚠️ WHAT THIS DOES NOT COVER, stated so nobody reads a green line as more than it is: whether VS Code
# honours an in-place edit made inside `onDidSendMessage`. An extension may only register a
# DebugAdapterDescriptorFactory for a debug type it defines, and `lldb` is CodeLLDB's, so a tracker is
# the only interception point available; a tracker is documented to OBSERVE. It works because the
# message object is not cloned before the tracker sees it. If that ever changes, names revert to the C
# spelling and this guard still passes. Only a live session can catch that — done 2026-09-20 on
# VS Code 1.125.1 + CodeLLDB 1.12.3 (macOS): the Call Stack read `probe`/`main` and Variables read
# `s = "hello"`, `pt = (x = 3, y = 4)`. Re-run that check by hand when the editor updates.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"          # kama_rm_tree

if ! command -v node >/dev/null 2>&1; then
    echo "check-extension-names: SKIP (no node on this host)"
    exit 0
fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT

# The extension must actually USE the module, or these rules are asserted about dead code. Same shape
# check-editors.sh uses to keep Zed's `"lsp"` spelling honest.
grep -q "require('./names')" "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — extension.js no longer requires ./names" >&2; exit 1; }
grep -q 'registerDebugAdapterTrackerFactory' "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — extension.js no longer registers a debug adapter tracker" >&2; exit 1; }
grep -q 'kamaSession' "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — the launch config no longer marks the session, so the tracker would rewrite every lldb session in the window" >&2; exit 1; }
# A PROJECT debugs from its own launch.json, and the ▶ button that runs one cannot invoke an extension
# command. Without this provider such a session gets no formatters and no name layer — raw C structs and
# mangled names, looking exactly like a working session. It is the difference between "the debugger
# shows kama" being true for a toy and true for a project.
grep -q 'registerDebugConfigurationProvider' "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — extension.js no longer registers a debug configuration provider, so a project's own launch.json gets neither formatters nor demangled names" >&2; exit 1; }
grep -q 'resolveDebugConfigurationWithSubstitutedVariables' "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — the provider must resolve WithSubstitutedVariables; \`program\` is still \${workspaceFolder}/… in the earlier hook and the symbol table cannot be read from it" >&2; exit 1; }
# The name layer must be gated a SECOND time on the binary's own symbols. Detection keys off a
# `kama.json` in the workspace, and a workspace can hold a kama project beside a Rust or C++ one — whose
# stack the lexical fallback would happily rewrite, since most C++ symbols contain `__`.
grep -q 'syms === null ? !mark.explicit : syms.length === 0' "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — the tracker no longer gates on the binary carrying kama symbols, so a foreign binary in a workspace that merely contains a kama.json would have its stack rewritten" >&2; exit 1; }
# ...and since kama 0.9.1075 that gate reads the build mark first (KR-472). `nm` is only the fallback for a binary from an
# older compiler: Windows has no `nm`, and an MSVC image has no symbol table. The table comes from the compiler for the
# same reasons, and because a symbol table lists no types. tools/check-build-mark.sh reads real binaries.
grep -q 'names.buildMark(mark.program) === null' "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — the tracker no longer gates on the build mark, so every session on Windows or the MSVC ABI is back to C names" >&2; exit 1; }
grep -q "\['demangle', file, '--table'\]" "$ROOT/editor/vscode/extension.js" \
    || { echo "check-extension-names: FAIL — the session's table no longer comes from \`kama demangle --table\`, so a local's type keeps its defaulted arguments" >&2; exit 1; }

cat > "$tmp/t.js" <<'JS'
const assert = require('assert');
const { lexical, makeTable, makeTracker, isCompilerOwned, kamaOperand, buildMark, parseTable } = require(process.argv[2]);
let n = 0;
const eq = (got, want, what) => { assert.deepStrictEqual(got, want, what + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want)); n++; };

// --- the lexical fallback: what a name with no table entry still reads as -------------------------
eq(lexical('k_near'),           'near',       'a local loses the register');
eq(lexical('k_k_near'),         'k_near',     'EXACTLY one strip: the author really wrote k_near');
eq(lexical('kF_app__Pair'),     'Pair',       'a file-private scope comes off');
eq(lexical('kF_kk__k_Box'),     'k_Box',      "a declaration's leaf keeps its own k_");
eq(lexical('kU_cafZC3ZA9__h'),  'h',          "an escaped file name's scope comes off too (`café.kama`, kama 0.9.1074)");
// The spelling before kama 0.9.818, read for a pinned or older compiler until KR-305 retires it.
eq(lexical('k_Fapp__Pair'),     'Pair',       "a compiler before 0.9.818's file-private scope comes off");
eq(lexical('k_Fkk__k_Box'),     'k_Box',      '...and its leaf keeps its own k_');
eq(lexical('k_Foo'),            'Foo',        'a local that starts with F is no scope');
eq(lexical('kama_main'),        'main',       'the entry point');
eq(lexical('kama__print'),      'print',      'the prelude scope is implicit in source');
eq(lexical('std__collections__Map'), 'std::collections::Map', 'a module scope reads as a path');
// Not every `__` is a kama join: a name kama joins never starts or ends with `_` nor holds `__`
// (SPEC § *C names*), so the process's own C and C++ come through as they are.
eq(lexical('__libc_start_call_main'), '__libc_start_call_main', "glibc's frame is not a module path");
eq(lexical('__GI_raise'),       '__GI_raise',       '...nor any name that starts with `__`');
eq(lexical('geo___x'),          'geo___x',          '...nor a join beside an edge `_`');
eq(lexical('std::__1::basic_string<char>'), 'std::__1::basic_string<char>', "...nor libc++'s inline namespace");
eq(lexical('__int128'),         '__int128',         "...nor a C type's own name, which `type` rewrites token by token");
eq(lexical('kS_acme__sc__val'), '@acme/sc::val', "a scoped package's prefix reads as its full name");
eq(lexical('kS_acme__sc'),      '@acme/sc',      '...and alone, as the package');
// A generic instance's markers read as its brackets (kama 0.9.850, KR-319); a compiler before that joined with `_`,
// which reads as it always did.
eq(lexical('kF_app__Pair__kama_of__int32__kama_end__make'), 'Pair<int32>::make', 'an instance reads by its markers');
eq(lexical('kama__Optional__kama_of__kF_app__Pair__kama_of__int32__kama_end__kama_end'), 'Optional<kF_app::Pair<int32>>',
   '...nested, with the lexical floor on its argument');
eq(lexical('kF_app__Pair_int32__make'), 'Pair_int32::make', "an older compiler's `_` join is left as it was");

// --- compiler-owned locals are machinery, except the one that is not ----------------------------
for (const t of ['kama_ret_0', 'kama_self', 'kama_match0', 'kama_msub1', 'kama_heap0'])
  eq(isCompilerOwned(t), true, t + ' is machinery');
eq(isCompilerOwned('kama_main'), false, 'kama_main is `main`, not machinery');
eq(isCompilerOwned('k_near'),    false, 'a user local is not machinery');

// --- the table wins over the fallback, which is the whole point of running the front end ---------
const DA = 'std__collections__DynamicArray__kama_of__string__kama_and__kama__GlobalAllocator__kama_end';
const table = makeTable({
  'kF_app__Pair__kama_of__int32__kama_end__make': 'Pair<int32>::make',
  [DA]: 'DynamicArray<string>',
  [DA + '__add']: 'DynamicArray<string>::add',
});
eq(table.frame('kF_app__Pair__kama_of__int32__kama_end__make'), 'Pair<int32>::make', 'a frame renders its type arguments');
// A session's table comes from its own compiler, and one before 0.9.850 wrote `Pair_int32`.
const older = makeTable({ 'kF_app__Pair_int32__make': 'Pair<int32>::make' });
eq(older.frame('kF_app__Pair_int32__make'), 'Pair<int32>::make', "an older compiler's frame");
eq(older.frame('Pair_int32::make'), 'Pair<int32>::make', '...and its half-demangled one');
eq(table.type(DA + ' *'), 'DynamicArray<string> *', 'a pointer keeps its decoration');
eq(table.name('k_near'), 'near', 'a name the table never saw falls back');

// --- `kama demangle --table` (kama 0.9.1075): the session's table, types included ---------------------------------
const parsed = parseTable(DA + '\tDynamicArray<string>\r\n' + DA + '__add\tDynamicArray<string>::add\n\nno tab here\n');
eq(parsed.get(DA), 'DynamicArray<string>', 'a CRLF line reads without its CR');
eq(parsed.size, 2, 'a line with no tab is no entry');
eq(makeTable(parsed).type(DA), 'DynamicArray<string>', "a local's type drops its default, as its frame does");

// --- the build mark's reader answers null for anything that is not a marked binary --------------------------------
eq(buildMark(process.argv[2]), null, 'a text file has no mark');
eq(buildMark(process.argv[2] + '.missing'), null, 'nor has a file that does not exist');

// --- the DAP rewriting ---------------------------------------------------------------------------
const tr = makeTracker(table);

// A `scopes` response is how we learn which refs hold FRAME LOCALS.
tr.onDidSendMessage({ type: 'response', command: 'scopes', body: { scopes: [{ variablesReference: 1000 }] } });

const stack = { type: 'response', command: 'stackTrace',
                body: { stackFrames: [{ name: 'kF_app__Pair__kama_of__int32__kama_end__make' }, { name: 'kama_main' },
                                      { name: '__libc_start_call_main' }] } };
tr.onDidSendMessage(stack);
eq(stack.body.stackFrames.map((f) => f.name), ['Pair<int32>::make', 'main', '__libc_start_call_main'],
   "the call stack, libc's frame left alone");

// A locals request against a scope ref -> renamed.
tr.onWillReceiveMessage({ type: 'request', command: 'variables', seq: 7, arguments: { variablesReference: 1000 } });
const locals = { type: 'response', command: 'variables', request_seq: 7,
  body: { variables: [
    { name: 'k_near',   type: 'int32_t',    evaluateName: 'k_near' },
    { name: 'k_k_x',    type: 'int32_t',    evaluateName: 'k_k_x' },
    { name: 'kama_ret_0', type: 'int32_t',  evaluateName: 'kama_ret_0' },
  ] } };
tr.onDidSendMessage(locals);
eq(locals.body.variables.map((v) => v.name), ['near', 'k_x'], 'locals renamed, machinery hidden');
eq(locals.body.variables[0].evaluateName, 'k_near', 'evaluateName keeps the C spelling');

// THE ONE THAT MATTERS: a `variables` response for the CHILDREN of a value is not a scope ref, and
// kama_lldb.py has already renamed those. Touching them would strip a second `k_`.
const kids = { type: 'response', command: 'variables', request_seq: 9,
               body: { variables: [{ name: 'k_x', type: 'int32_t' }] } };
tr.onDidSendMessage(kids);
eq(kids.body.variables.map((v) => v.name), ['k_x'], "a value's children are left alone (already renamed)");

// The request direction: the watch box is typed in kama.
const ev = { type: 'request', command: 'evaluate', seq: 11, arguments: { expression: 'near' } };
tr.onWillReceiveMessage(ev);
eq(ev.arguments.expression, 'k_near', 'a watch expression is mangled on the way in');
const ev2 = { type: 'request', command: 'evaluate', seq: 12, arguments: { expression: 'near.value' } };
tr.onWillReceiveMessage(ev2);
eq(ev2.arguments.expression, 'k_near.value', 'only the head is mangled; the path is synthetic children');

// A function breakpoint is typed by a human, so it is typed in kama.
const fb = { type: 'request', command: 'setFunctionBreakpoints', seq: 13,
             arguments: { breakpoints: [{ name: 'Pair<int32>::make' }] } };
tr.onWillReceiveMessage(fb);
eq(fb.arguments.breakpoints[0].name, 'kF_app__Pair__kama_of__int32__kama_end__make', 'a function breakpoint is mangled back');

// --- the two layers must MEET. kama_lldb.py renames frames LLDB-side, so a stackTrace response can
// --- arrive already lexically demangled; keyed only by the mangled spelling the table would miss it
// --- and a defaulted argument would never be dropped — the LLDB floor would become the ceiling.
eq(table.frame('std::collections::DynamicArray<string, kama::GlobalAllocator>::add'), 'DynamicArray<string>::add',
   'a half-demangled frame still upgrades');
eq(table.mangle('std::collections::DynamicArray<string, kama::GlobalAllocator>::add'), DA + '__add',
   '...and still resolves back for a breakpoint');

// --- WHICH SESSIONS ARE KAMA'S. Detection, not a key you have to know to add: a key you must add is
// --- itself a way for a project to debug with mangled names. `type: "lldb"` is shared with every
// --- Rust, C++ and Swift session in the window, so a false positive here reaches someone else's.
const os = require('os'), fsx = require('fs'), px = require('path');
const tmp = fsx.mkdtempSync(px.join(os.tmpdir(), 'kamaop-'));
fsx.mkdirSync(px.join(tmp, 'proj', 'build'), { recursive: true });
fsx.mkdirSync(px.join(tmp, 'plain', 'build'), { recursive: true });
fsx.writeFileSync(px.join(tmp, 'proj', 'kama.json'), '{"name":"p"}');
const folder = (n) => ({ uri: { fsPath: px.join(tmp, n) } });

eq(kamaOperand({ program: px.join(tmp, 'proj/build/app') }, folder('proj'), ''),
   px.join(tmp, 'proj', 'kama.json'),
   'a kama project is DETECTED with no key in the launch config');
eq(kamaOperand({ program: px.join(tmp, 'plain/build/app') }, folder('plain'), ''), '',
   'a project with no kama.json is left alone');
eq(kamaOperand({ kama: 'src/main.kama', program: px.join(tmp, 'plain/build/app') }, folder('plain'), ''),
   px.join(tmp, 'plain', 'src/main.kama'),
   'an explicit relative path still wins, for a manifest detection cannot find');
eq(kamaOperand({ program: px.join(tmp, 'plain/build/app') }, undefined, ''), '',
   'no workspace folder and no key: nothing to go on, so nothing is claimed');
eq(kamaOperand({ kama: true, program: px.join(tmp, 'plain/build/app') }, folder('plain'), '/x/open.kama'),
   '/x/open.kama',
   'with an explicit opt-in and nothing discoverable, the open file is the operand');
eq(kamaOperand({ program: px.join(tmp, 'plain/build/app') }, folder('plain'), '/x/open.kama'), '',
   '...but an open .kama alone never opts a foreign project in');
fsx.rmSync(tmp, { recursive: true, force: true });

// --- hostile input: a tracker that throws takes the debug session with it ------------------------
for (const bad of [undefined, null, 'a string, as some hosts send', 42, {}, { type: 'response' }]) {
  tr.onWillReceiveMessage(bad);
  tr.onDidSendMessage(bad);
}
n++;
console.log('  ok: ' + n + ' assertions');
JS

if ! node "$tmp/t.js" "$ROOT/editor/vscode/names.js" > "$tmp/out" 2>&1; then
    echo "check-extension-names: FAIL — the name layer does not behave as specified:" >&2
    sed 's/^/  /' "$tmp/out" >&2
    exit 1
fi
cat "$tmp/out"
echo "check-extension-names: OK (locals, call stack, watch and breakpoints; a value's children untouched)"
