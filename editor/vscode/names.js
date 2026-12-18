// names.js — the kama name layer for the debugger, as pure functions over DAP messages.
//
// What is left after LLDB has done everything it can. `include/kama_lldb.py` owns values, and its
// `frame-format` hook owns frame names — so a plain `lldb` and every non-VS-Code editor already get
// readable stacks. Two things it cannot reach, and they are what this file is for:
//
//   * a LOCAL's name. `frame variable` prints the DWARF name and LLDB has no hook to rewrite it.
//   * the DROPPED DEFAULTS in a frame name. The LLDB hook is lexical — `DynamicArray<int32,
//     kama::GlobalAllocator>::add` — because leaving out an argument at its default needs the resolved
//     program, which only `kama demangle` has. So this layer upgrades what that one produced rather than
//     replacing it, and the table is indexed by BOTH spellings so the two meet.
//
// Both require sitting between VS Code and the debug adapter and editing the DAP traffic.
//
// ⚠️ NO `vscode` IMPORT, DELIBERATELY. Everything here is a plain function over plain objects so it can
// be run by node and asserted — see tools/check-extension-names.sh. The extension has no test harness of
// any kind, and this is the one part of it with real logic to get wrong.

const fs = require('fs');
const path = require('path');

// ---------------------------------------------------------------------------------------------------
// The table
// ---------------------------------------------------------------------------------------------------

// A mangled name is turned back by `kama demangle`, which runs the compiler's front end — the only
// thing that can render `std__collections__DynamicArray__kama_of__int32__kama_and__kama__GlobalAllocator__kama_end`
// as `DynamicArray<int32>`, because the argument spellings and the dropped default live in the resolved
// program, not in the text of the name.
//
// ⚠️ IT MUST BE BUILT UP FRONT, not asked per stop. `onDidSendMessage` is synchronous — there is
// nowhere to await — while `createDebugAdapterTracker` may return a Thenable that VS Code awaits. So
// the whole table is resolved in that window and every later rewrite is a Map lookup. This is a
// refinement of the roadmap's "batched over stdin, one process per debug session": the batching is
// front-loaded into session start, because the place the names are needed cannot wait.
//
// `lexical` is the fallback for a name the table never saw, and it exists because the mangling is
// reversible BY CONSTRUCTION (SPEC § *C names*): strip exactly one `k_`, drop a scope prefix, and read a
// generic instance's markers as its brackets (kama 0.9.850): `Pair__kama_of__int32__kama_end` is
// `Pair<int32>`. It cannot drop a defaulted argument — that is what the table is for — but it is never
// wrong about the register, and it means a name the analysis missed still reads better than raw C. A
// compiler before 0.9.850 joined an instance with `_` (`Pair_int32`), which this leaves as it is.
function brackets(s) {
  return s.replace(/__kama_of__/g, '<').replace(/__kama_and__/g, ', ').replace(/__kama_end/g, '>').replace(/__/g, '::');
}

const MODULE_PATH = /^[A-Za-z0-9]+(?:_[A-Za-z0-9]+)*(?:__[A-Za-z0-9]+(?:_[A-Za-z0-9]+)*)+$/;

function lexical(name) {
  if (typeof name !== 'string' || !name) return name;
  let s = name;
  // `kama_main` is the entry point under the compiler's own register.
  if (s === 'kama_main') return 'main';
  // A file-private scope is `kF_<stem>__`, or `kU_<escaped stem>__` for a name C cannot join (`café.kama` is
  // `kU_cafZC3ZA9`, kama 0.9.1074); a module scope is `<a>__<b>__`. All are prefixes no user
  // can spell in source, so they come off; what is left may itself be `k_`-prefixed and must not be
  // stripped again — a type the author called `k_Box` emits `kF_kk__k_Box`.
  // `k_F` is the spelling before kama 0.9.818, read for a compiler that is pinned or not yet updated, since
  // the extension updates by itself and the compiler does not. KR-305 retires it.
  const fileScoped = /^(?:kF_|kU_|k_F)[A-Za-z0-9_]+?__(.+)$/.exec(s);
  if (fileScoped) return brackets(fileScoped[1]);
  // A scoped package heads its names with `kS_<scope>__<name>__`, which reads back as `@scope/name`.
  const scoped = /^kS_([A-Za-z0-9_]+?)__([A-Za-z0-9_]+?)(?:__(.+))?$/.exec(s);
  if (scoped) return '@' + scoped[1] + '/' + scoped[2] + (scoped[3] ? '::' + brackets(scoped[3]) : '');
  if (s.startsWith('kama__')) return brackets(s.slice(6));
  if (s.startsWith('k_')) return s.slice(2);
  // What is left is kama's only as a module path: identifier segments joined by `__`, each non-empty with
  // no edge `_`, which is every name kama joins (SPEC § *C names*). Anything else is the process's own C or
  // C++ and comes through untouched: `__libc_start_call_main` read as `::libc_start_call_main`, and
  // libc++'s `std::__1::basic_string` as `std::::1::basic_string`.
  return MODULE_PATH.test(s) ? brackets(s) : s;
}

// Build the lookup used for the whole session. `answers` maps a mangled spelling to what `kama
// demangle` said; anything absent falls through to `lexical`.
function makeTable(answers) {
  const map = answers instanceof Map ? answers : new Map(Object.entries(answers || {}));
  // ⚠️ ALSO index by the LEXICAL form, because the name may already be half-demangled by the time it
  // gets here. `include/kama_lldb.py` renames frames LLDB-side, which is what gives a plain `lldb` and
  // every non-VS-Code editor a readable call stack — so a `stackTrace` response can arrive carrying
  // `Pair<int32>::make` rather than `kF_app__Pair__kama_of__int32__kama_end__make`. Keyed only by the mangled spelling, the
  // lookup would miss and the generic arguments would never be rendered: the LLDB layer's floor would
  // silently become the ceiling. The two layers have to meet on a common key.
  const alias = new Map();
  for (const [mangled, display] of map) {
    const lex = lexical(mangled);
    if (lex !== display && !map.has(lex)) alias.set(lex, display);
  }
  // display -> mangled, built on first use. Only the request direction needs it, and most sessions
  // never type a watch expression or a function breakpoint at all.
  let reverse = null;
  const one = (name) => {
    if (typeof name !== 'string' || !name) return name;
    const hit = map.get(name);
    if (hit !== undefined) return hit;
    const lex = alias.get(name);
    if (lex !== undefined) return lex;
    return lexical(name);
  };
  return {
    name: one,
    frame: one,
    // A type as the debugger spells it may be a pointer (`kama__Optional__kama_of__string__kama_end *`) or otherwise
    // decorated; rewrite the identifier and leave the decoration alone.
    type: (t) => (typeof t === 'string' ? t.replace(/[A-Za-z_][A-Za-z0-9_]*/g, (tok) => one(tok)) : t),
    // The REQUEST direction. A user types `near.value` in the watch box; the adapter must be asked
    // about `k_near`. Only the head is mangled: the rest of the path is navigated through synthetic
    // children, which kama_lldb.py already presents under kama names.
    mangle: (expr) => {
      if (typeof expr !== 'string' || !expr) return expr;
      // WHOLE-STRING first. A function breakpoint is a rendered name in its entirety —
      // `Pair<int32>::make` — and it is not an identifier at all, so the head rule below would make
      // `k_Pair<int32>::make` out of it. A watch expression is the other shape and falls through.
      if (reverse === null) {
        reverse = new Map([...map].map(([k, v]) => [v, k]));
        // A user typing a function breakpoint types what they SEE, which may be either layer's
        // rendering, so both resolve back to the one symbol the adapter knows.
        for (const [lex, display] of alias) if (!reverse.has(lex)) reverse.set(lex, reverse.get(display));
      }
      const whole = reverse.get(expr);
      if (whole !== undefined) return whole;
      const m = /^([A-Za-z_][A-Za-z0-9_]*)/.exec(expr);
      if (!m) return expr;
      const head = m[1];
      const hit = reverse.get(head);
      if (hit !== undefined) return hit + expr.slice(head.length);
      // Not a name the analysis knew: it is a local, and a local is `k_` plus what the author wrote.
      return 'k_' + head + expr.slice(head.length);
    },
  };
}

// A compiler-owned local is machinery, not a binding the author wrote: `kama_ret_0`, `kama_self`,
// `kama_match0`, `kama_msub1`, `kama_heap0`. Showing them in a variables pane is noise, and worse, it
// invites someone to conclude their program has variables it does not.
//
// ⚠️ `kama_main` is NOT machinery — it is `main`. Filtering on the register alone would hide the one
// frame every stack ends at.
function isCompilerOwned(name) {
  return typeof name === 'string' && name.startsWith('kama_') && name !== 'kama_main';
}

// ---------------------------------------------------------------------------------------------------
// The DAP rewriting
// ---------------------------------------------------------------------------------------------------

// Which messages carry a name, and what must NOT be touched:
//
//   stackTrace response   body.stackFrames[].name       the CALL STACK
//   variables response    body.variables[].name/.type   LOCALS
//   variables response    body.variables[].evaluateName LEAVE IT. It is the string sent back in an
//                                                       `evaluate` request, so keeping the C spelling
//                                                       is what keeps Add-to-Watch and Copy-Value
//                                                       working without a second translation.
//   scopes response       body.scopes[].variablesReference   nothing to rename, but this is how we
//                                                       learn which refs hold FRAME LOCALS
//   evaluate request      arguments.expression          the watch box, mangled on the way in
//
// ⚠️ WHY THE SCOPE-REF BOOKKEEPING. A `variables` response is used for two different things: a frame's
// locals, and the children of a value. The children of a value are produced by kama_lldb.py, which has
// ALREADY renamed them. Renaming everything here would strip a second `k_` off a field the author
// really did call `k_x` (emitted `k_k_x`, rendered `k_x` by the formatter, and `x` by a second pass).
// So only responses to requests that asked about a ref named in a `scopes` response are touched.
function makeTracker(table, opts) {
  const hideCompilerLocals = !opts || opts.hideCompilerLocals !== false;
  const scopeRefs = new Set();
  const pending = new Set();

  return {
    onWillReceiveMessage(m) {
      // Some hosts hand the tracker a STRING rather than a parsed object. Nothing below is safe on
      // one, and a throw here takes the debug session with it.
      if (!m || typeof m !== 'object') return;
      if (m.type !== 'request' || !m.arguments) return;
      if (m.command === 'variables' && scopeRefs.has(m.arguments.variablesReference)) pending.add(m.seq);
      else if (m.command === 'evaluate') m.arguments.expression = table.mangle(m.arguments.expression);
      else if (m.command === 'setFunctionBreakpoints' && Array.isArray(m.arguments.breakpoints)) {
        // A function breakpoint is typed by a human, so it is typed in kama. `br set -n probe` against
        // a kama binary resolves to nothing today; the symbol is `kF_app__probe`.
        for (const b of m.arguments.breakpoints) if (b && b.name) b.name = table.mangle(b.name);
      }
    },

    onDidSendMessage(m) {
      if (!m || typeof m !== 'object' || m.type !== 'response' || !m.body) return;
      if (m.command === 'scopes') {
        for (const s of m.body.scopes || []) scopeRefs.add(s.variablesReference);
      } else if (m.command === 'stackTrace') {
        for (const f of m.body.stackFrames || []) if (f && f.name) f.name = table.frame(f.name);
      } else if (m.command === 'variables' && pending.delete(m.request_seq)) {
        let vars = m.body.variables || [];
        if (hideCompilerLocals) vars = vars.filter((v) => !v || !isCompilerOwned(v.name));
        for (const v of vars) {
          if (!v) continue;
          if (v.name) v.name = table.name(v.name);      // evaluateName is deliberately left alone
          if (v.type) v.type = table.type(v.type);
        }
        m.body.variables = vars;
      } else if (m.command === 'evaluate' && m.body.type) {
        m.body.type = table.type(m.body.type);
      }
    },
  };
}


// ---------------------------------------------------------------------------------------------------
// Which sessions are kama's, and what `kama demangle` should analyze for them
// ---------------------------------------------------------------------------------------------------
//
// Here rather than in extension.js for the same reason as everything else in this file: it can be run
// by node and asserted. It takes the open file as an argument instead of reaching for
// `vscode.window.activeTextEditor`, which is the only thing that tied it to the editor.

// The nearest `kama.json` at or above `from`, stopping at `stop` (exclusive of going past it).
function findManifest(from, stop) {
  let dir = from;
  for (let i = 0; i < 24 && dir; i++) {
    const m = path.join(dir, 'kama.json');
    try { fs.accessSync(m, fs.constants.R_OK); return m; } catch (_) { /* keep walking */ }
    if (stop && dir === stop) break;
    const up = path.dirname(dir);
    if (up === dir) break;
    dir = up;
  }
  return '';
}

function kamaOperand(config, folder, openKamaFile) {
  if (typeof config.kama === 'string') {
    return path.isAbsolute(config.kama) || !folder
      ? config.kama
      : path.join(folder.uri.fsPath, config.kama);
  }
  const root = folder ? folder.uri.fsPath : undefined;
  // Beside the binary first, then the workspace root: a workspace may hold several projects, and the
  // one being launched is the one whose manifest is above its own output.
  if (config.program) {
    const found = findManifest(path.dirname(config.program), root);
    if (found) return found;
  }
  if (root) {
    const found = findManifest(root, root);
    if (found) return found;
  }
  // Nothing discoverable. Only meaningful when the config SAID it is kama — then the file in front of
  // the user is the best answer available; otherwise this is not a kama project and we say so with ''.
  if (config.kama && openKamaFile) return openKamaFile;
  return '';
}

// ---------------------------------------------------------------------------------------------------
// Which BINARIES are kama's: the build mark (KR-472)
// ---------------------------------------------------------------------------------------------------
//
// Since kama 0.9.1075 every program whose `main` is kama's carries a build mark (SPEC.md § *C names*). The mark is
// `0xFF`, then `kama build:` and the compiler's version, NUL-terminated and 16-aligned, in a section of its own:
// `.kama` on ELF and PE, `__kama` in `__DATA` on Mach-O. It is read here by the section's NAME, as Go's
// debug/buildinfo reads `.go.buildinfo`, and never by searching the whole file. A foreign program can carry a kama
// one inside it, such as an installer's payload, and a debug binary can be gigabytes.
//
// No tool runs. Asking `nm` is what this replaced:
//   * Windows has no `nm`, neither a bundled install nor msys2 off the Windows PATH;
//   * an MSVC image has no symbol table, because its names are in the PDB;
//   * a symbol table lists no types.
//
// Returns the version, or null when the file carries no mark or cannot be read.
const MARK = Buffer.from('\xffkama build:', 'latin1');

function buildMark(file) {
  let fd;
  try {
    fd = fs.openSync(file, 'r');
    const read = (pos, len) => {
      const b = Buffer.alloc(len);
      return b.subarray(0, fs.readSync(fd, b, 0, len, pos));
    };
    const sec = markSection(read, 0, 0);
    if (!sec) return null;
    const data = read(sec.offset, Math.min(sec.size, 4096));
    for (let i = 0; i + MARK.length <= data.length; i += 16) {
      if (data.compare(MARK, 0, MARK.length, i, i + MARK.length) !== 0) continue;
      const end = data.indexOf(0, i + MARK.length);
      return data.toString('latin1', i + MARK.length, end < 0 ? data.length : end);
    }
    return null;
  } catch (_) {
    return null;   // a short read on a file that is not what its magic claims throws a RangeError
  } finally {
    if (fd !== undefined) { try { fs.closeSync(fd); } catch (_) { /* nothing to do */ } }
  }
}

const cstr = (b, at, len) => b.toString('latin1', at, at + len).split('\0')[0];

// Where the mark's section sits in the file, `{ offset, size }`, for the object file that starts at `base`. Null when
// the format has no such section, or is none of the three.
function markSection(read, base, depth) {
  const h = read(base, 64);
  if (h.length < 32) return null;
  if (h[0] === 0x7f && h.toString('latin1', 1, 4) === 'ELF') {
    const is64 = h[4] === 2, le = h[5] === 1;
    const u16 = (b, o) => (le ? b.readUInt16LE(o) : b.readUInt16BE(o));
    const u32 = (b, o) => (le ? b.readUInt32LE(o) : b.readUInt32BE(o));
    const word = (b, o) => (is64 ? Number(le ? b.readBigUInt64LE(o) : b.readBigUInt64BE(o)) : u32(b, o));
    const shoff = word(h, is64 ? 0x28 : 0x20);
    const shentsize = u16(h, is64 ? 0x3a : 0x2e), shnum = u16(h, is64 ? 0x3c : 0x30);
    const shstrndx = u16(h, is64 ? 0x3e : 0x32);
    const sh = read(base + shoff, shentsize * shnum);
    const at = (i) => {
      const o = i * shentsize;
      return { name: u32(sh, o), offset: word(sh, o + (is64 ? 0x18 : 0x10)), size: word(sh, o + (is64 ? 0x20 : 0x14)) };
    };
    const strs = at(shstrndx);
    const names = read(base + strs.offset, strs.size);
    for (let i = 0; i < shnum; i++) {
      const s = at(i);
      if (cstr(names, s.name, 6) === '.kama') return { offset: base + s.offset, size: s.size };
    }
    return null;
  }
  if (h[0] === 0x4d && h[1] === 0x5a) {                                  // 'MZ': a PE image
    const pe = h.readUInt32LE(0x3c);
    const coff = read(base + pe, 24);
    if (coff.readUInt32LE(0) !== 0x00004550) return null;                // 'PE\0\0'
    const nsec = coff.readUInt16LE(6), optional = coff.readUInt16LE(20);
    const tab = read(base + pe + 24 + optional, nsec * 40);
    for (let i = 0; i < nsec; i++) {
      const o = i * 40;
      if (cstr(tab, o, 8) !== '.kama') continue;
      const virtualSize = tab.readUInt32LE(o + 8), rawSize = tab.readUInt32LE(o + 16);
      return { offset: base + tab.readUInt32LE(o + 20), size: virtualSize ? Math.min(virtualSize, rawSize) : rawSize };
    }
    return null;
  }
  const thin = h.readUInt32LE(0);
  if (thin === 0xfeedfacf || thin === 0xfeedface) {                     // Mach-O, little-endian as every Apple target is
    const is64 = thin === 0xfeedfacf;
    const ncmds = h.readUInt32LE(16);
    const cmds = read(base + (is64 ? 32 : 28), h.readUInt32LE(20));
    for (let i = 0, off = 0; i < ncmds && off + 8 <= cmds.length; i++) {
      const cmd = cmds.readUInt32LE(off), size = cmds.readUInt32LE(off + 4);
      if (cmd === (is64 ? 0x19 : 0x1)) {                                 // LC_SEGMENT_64, LC_SEGMENT
        const nsects = cmds.readUInt32LE(off + (is64 ? 64 : 48));
        const first = off + (is64 ? 72 : 56), stride = is64 ? 80 : 68;
        for (let j = 0; j < nsects; j++) {
          const s = first + j * stride;
          if (cstr(cmds, s, 16) !== '__kama' || cstr(cmds, s + 16, 16) !== '__DATA') continue;
          return is64 ? { offset: base + cmds.readUInt32LE(s + 48), size: Number(cmds.readBigUInt64LE(s + 40)) }
                      : { offset: base + cmds.readUInt32LE(s + 40), size: cmds.readUInt32LE(s + 36) };
        }
      }
      if (size < 8) break;
      off += size;
    }
    return null;
  }
  const fat = h.readUInt32BE(0);
  if ((fat === 0xcafebabe || fat === 0xcafebabf) && depth === 0) {      // a universal binary: the first slice with one
    const n = Math.min(h.readUInt32BE(4), 16), stride = fat === 0xcafebabf ? 32 : 20;
    const archs = read(base + 8, n * stride);
    for (let i = 0; i < n; i++) {
      const at = fat === 0xcafebabf ? Number(archs.readBigUInt64BE(i * stride + 8)) : archs.readUInt32BE(i * stride + 8);
      const s = markSection(read, base + at, depth + 1);
      if (s) return s;
    }
  }
  return null;
}

// `kama demangle <operand> --table`'s output, `<C name>\t<kama name>` per line, as the Map makeTable takes. A Windows
// compiler ends its lines with CRLF.
function parseTable(text) {
  const map = new Map();
  for (const line of String(text || '').split('\n')) {
    const tab = line.indexOf('\t');
    if (tab > 0) map.set(line.slice(0, tab), line.slice(tab + 1).replace(/\r$/, ''));
  }
  return map;
}

module.exports = { lexical, makeTable, makeTracker, isCompilerOwned, findManifest, kamaOperand, buildMark, parseTable };
