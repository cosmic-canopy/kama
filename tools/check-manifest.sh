#!/bin/sh
# check-manifest.sh — the `kama.json` SCHEMA guard.
#
# Every rule here is a rejection, and a rejection has no guard until something proves it fires — the
# house rule this repo learned the hard way (a SPEC claim that `foreach (char c in s)` was "a type
# error" went unenforced for months because no fixture asserted the rejection). The positive shapes are
# already covered everywhere else in the suite; what needs holding down is that a MALFORMED manifest is
# refused, with the message that names the actual problem.
#
# ⚠️ These cannot live in tests/xfail/. run_tests.sh's xfail leg runs `kama build <one .kama file>`, and
# a manifest rejection needs a DIRECTORY TREE around that file. Worse, dropping a kama.json into
# tests/xfail/ would change manifest discovery for all ~439 fixtures in it — the subdirectories already
# there (cola/, epriv/, …) are import targets, not fixture roots. So the trees get built in a temp dir,
# the way check-packages.sh builds its package fixtures.
#
# Run standalone or from `./dev check` (which glob-enrolls every tools/check-*.sh).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-manifest: $KAMA not built" >&2; exit 1; fi

fail=0
tmp=$(mktemp -d); trap 'kama_rm_tree "$tmp"' EXIT

ok()  { echo "  ok: $1"; }
bad() { echo "  FAIL: $1" >&2; fail=1; }

# A project tree with one buildable source file and the manifest given on stdin.
#   proj <name> <<'JSON' … JSON
proj() {
    d="$tmp/$1"; kama_rm_tree "$d"; mkdir -p "$d/src"
    printf 'fn uint8 main() { return 7; }\n' > "$d/src/app.kama"
    cat > "$d/kama.json"
}

# Same, for the cases whose manifest is deliberately broken in a way that stops it naming an entry.
# (An executable project states its `entry`; these are testing what happens before that is reached.)

# The manifest must be REFUSED, non-zero, with no artifact, and the error must contain $2.
#
# ⚠️ The project is named BY ITS MANIFEST, not by a file inside it. `kama build <d>/src/app.kama` is a
# LOOSE build now — it applies no manifest at all — so every assertion here would pass a broken manifest
# by never reading it. That is the whole operand rule (§2g.32) turned on the guard that tests it.
reject() {
    d="$tmp/$1"; want="$2"; what="$3"
    rm -f "$d/out.bin"
    if "$KAMA" build "$d/kama.json" -o "$d/out.bin" >"$tmp/o" 2>"$tmp/e"; then
        bad "$what — accepted, but must be REJECTED"; return
    fi
    if [ -f "$d/out.bin" ]; then bad "$what — rejected but still wrote an artifact"; return; fi
    if ! grep -qF "$want" "$tmp/e"; then
        bad "$what — rejected, but the error is missing \"$want\""; head -2 "$tmp/e" >&2; return
    fi
    ok "$what"
}

# The manifest must be ACCEPTED and the program must build and run. Silence is the claim, so every
# rejection above is paired with one of these — otherwise a rule that rejects EVERYTHING would pass.
#
# ⚠️ For an EXECUTABLE project only. A library has no `main`, so `kind` now picks OUTPUT=STATIC for it and
# the artifact is an archive with nothing to run — use acceptLib for those.
accept() {
    d="$tmp/$1"; what="$2"
    rm -f "$d/out.bin"
    if ! "$KAMA" build "$d/kama.json" -o "$d/out.bin" >"$tmp/o" 2>"$tmp/e"; then
        bad "$what — rejected, but must be accepted"; head -3 "$tmp/e" >&2; return
    fi
    # `|| rc=$?`, not `; rc=$?` — the fixture exits 7 on purpose and `set -e` would kill the guard.
    rc=0; "$d/out.bin" >/dev/null 2>&1 || rc=$?
    [ "$rc" -eq 7 ] || { bad "$what — built but ran with exit $rc, expected 7"; return; }
    ok "$what"
}

# A LIBRARY manifest must be accepted, and what it produces is an archive: `kind` picks the OUTPUT
# default, so `kama build <lib>/kama.json` stops at the archive rather than failing at the linker looking
# for a `main` a library was never going to have.
acceptLib() {
    d="$tmp/$1"; what="$2"
    rm -f "$d/out.a"
    if ! "$KAMA" build "$d/kama.json" -o "$d/out.a" >"$tmp/o" 2>"$tmp/e"; then
        bad "$what — rejected, but must be accepted"; head -3 "$tmp/e" >&2; return
    fi
    [ -s "$d/out.a" ] || { bad "$what — accepted but produced no archive"; return; }
    ok "$what"
}

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: an unknown key is an error, not a silent skip"

# The whole reason this rule exists: `"sourses"` used to be accepted and ignored, so a typo'd key looked
# exactly like a key that did nothing — and the manifest is about to carry the module map, where a
# swallowed key would mean a swallowed visibility decision.
proj typo <<'JSON'
{ "name": "typo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "sourses": ["src"], "modules": { ".": { "visibility": "internal" } } }
JSON
reject typo 'unknown key `sourses`' "a misspelled key names itself"

proj typo <<'JSON'
{ "name": "typo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
accept typo "the correctly spelled key builds"

# `license` is registry metadata (an SPDX id, what `kama seed --license` writes) that the compiler never
# reads — but the reader is closed, so it has to be KNOWN, and its shape is held to a string like every
# other key rather than skipped.
proj lic <<'JSON'
{ "name": "lic", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "license": "MIT", "modules": { ".": { "visibility": "internal" } } }
JSON
accept lic "\`license\` is a known key"

# The same rule one level down, inside a `select` arm. Measured before it: `"cflgas"` in a HOST arm built
# and ran, a per-target flag that silently did nothing.
proj armtypo <<'JSON'
{ "name": "armtypo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "TARGET": { "HOST": { "cflgas": ["-DX"] } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject armtypo 'unknown key `cflgas` in the target `HOST`' "a misspelled key in a target arm names itself"

proj armlocal <<'JSON'
{ "name": "armlocal", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } } }
JSON
printf '{ "select": { "TARGET": { "HOST": { "ldflgas": [] } } } }\n' > "$tmp/armlocal/kama.local.json"
reject armlocal 'unknown key `ldflgas` in the target `HOST`' "...and in a kama.local.json arm"

# A target takes no `dependencies` (docs/packages.md): a dependency is listed once, and the importing file carries the
# gate. Cargo's `[target.'cfg(…)'.dependencies]` is the shape refused.
proj tdeps <<'JSON'
{ "name": "tdeps", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "TARGET": { "HOST": { "dependencies": { "geo": { "path": "../geo" } } } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject tdeps 'unknown key `dependencies` in the target `HOST`' "a target arm takes no \`dependencies\`"

# ...which costs a platform-only package nothing where it is not imported: a dependency no compiled file imports is not
# built. Its one file names a header no platform has, so building it would fail.
mkdir -p "$tmp/onlyelsewhere/src"
printf '{ "name": "onlyelsewhere", "version": "0.1.0", "kind": "library", "source": "src", "modules": { ".": { "visibility": "public" } } }\n' \
    > "$tmp/onlyelsewhere/kama.json"
printf 'export { start };\nextern "<kama_no_such_header.h>";\nextern fn int32 nowhere();\nunsafe fn int32 start() { return nowhere(); }\n' \
    > "$tmp/onlyelsewhere/src/backend.kama"
proj unimported <<'JSON'
{ "name": "unimported", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "onlyelsewhere": { "path": "../onlyelsewhere" } } }
JSON
"$KAMA" pkg install "$tmp/unimported/kama.json" >"$tmp/o" 2>"$tmp/e" || { bad "pkg install of a path dependency failed"; head -2 "$tmp/e" >&2; }
accept unimported "a dependency no compiled file imports is not built"

proj valtypo <<'JSON'
{ "name": "valtypo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "AUDIO": { "NONE": { "default": true }, "MINI": { "inherit": "NONE" } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject valtypo 'unknown key `inherit` in `select.AUDIO.MINI`' "a misspelled key in a select value names itself"

proj flagtypo <<'JSON'
{ "name": "flagtypo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "flags": { "DEFLATE": { "defualt": true } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject flagtypo 'unknown key `defualt` in `flags.DEFLATE` — a flag takes `default`' "a misspelled key in a flag names itself, not built with the flag off"

proj flagbare <<'JSON'
{ "name": "flagbare", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "flags": { "DEFLATE": true },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject flagbare '`flags.DEFLATE` must be an object' "a flag that is not an object is refused, not declared with the flag off"

proj flagdflt <<'JSON'
{ "name": "flagdflt", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "flags": { "DEFLATE": { "default": "yes" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject flagdflt '`default` in `flags.DEFLATE` must be true or false' "a non-boolean flag \`default\` is refused, not read as false"

proj valdflt <<'JSON'
{ "name": "valdflt", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "select": { "AUDIO": { "NONE": { "default": "yes" } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject valdflt '`default` in `select.AUDIO.NONE` must be true or false' "a non-boolean \`default\` is refused, not read as false"
proj licbad <<'JSON'
{ "name": "licbad", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "license": 1, "modules": { ".": { "visibility": "internal" } } }
JSON
reject licbad 'expected a string' "a non-string \`license\` is refused, not skipped"
# ...and says where (up to 0.9.865 a manifest's error had no position), and names a comment, which JSON has none of.
proj strpos <<'JSON'
{ "name": "strpos", "version": "0.1.0",
  "kind": "executable", "entry": "src/app.kama",
  "license": 1,
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject strpos 'expected a string (line 3, column 14)' "a manifest's error names its line and column"
proj jsoncmt <<'JSON'
{ "name": "jsoncmt", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  // the root module
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject jsoncmt 'a comment at line 2, column 3 — kama.json is JSON, which has no comments' "a comment in kama.json is named as one"
# A value no command captures is still read as JSON: up to 0.9.867 `"entry": src/app.kama` passed `kama check`, which
# skips `entry`, and `kama run` then called the entry missing. Both refuse it now, saying where.
proj entryunq <<'JSON'
{ "name": "entryunq", "version": "0.1.0", "kind": "executable",
  "entry": src/app.kama,
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject entryunq '(line 2, column 12)' "an unquoted \`entry\` is refused at build, naming where"
if "$KAMA" check "$tmp/entryunq/kama.json" >"$tmp/o" 2>"$tmp/e"; then
    bad "kama check passed a manifest whose \`entry\` is not JSON"
elif grep -qF '`src/app.kama` is not a JSON value — a string is quoted: "src/app.kama" (line 2, column 12)' "$tmp/e"; then
    ok "kama check refuses an unquoted \`entry\` it does not capture, naming where"
else
    bad "kama check refused an unquoted \`entry\`, but not with its place"; head -2 "$tmp/e" >&2
fi

# `kama` is the compiler-version RANGE a package's source needs (docs/packages.md § What compiler a package
# needs). Held to a version range in the reader — the value set is closed — and checked against THIS
# compiler at build: a range it satisfies builds, one it cannot is refused by name, with both versions.
proj kreq <<'JSON'
{ "name": "kreq", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "kama": ">=0.0.1", "modules": { ".": { "visibility": "internal" } } }
JSON
accept kreq "a \`kama\` range this compiler satisfies builds"
proj kreqhigh <<'JSON'
{ "name": "kreqhigh", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "kama": ">=99.0.0", "modules": { ".": { "visibility": "internal" } } }
JSON
reject kreqhigh 'needs kama >=99.0.0' "a \`kama\` range this compiler cannot satisfy is refused, naming both versions"
proj kreqbad <<'JSON'
{ "name": "kreqbad", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "kama": "latest", "modules": { ".": { "visibility": "internal" } } }
JSON
reject kreqbad 'must be a compiler version range' "a \`kama\` value that is not a range is refused by the reader"
# A manifest written for a NEWER compiler: what this one cannot read is refused, but when the manifest's own
# `kama` range excludes this compiler, the refusal leads with THAT — an update is the fix, not an edit. A
# satisfied range leaves the refusal alone (then it IS a typo), and the rule reaches an inner key too.
proj kreqfuture <<'JSON'
{ "name": "kreqfuture", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "futurekey": true, "kama": ">=99.0.0", "modules": { ".": { "visibility": "internal" } } }
JSON
reject kreqfuture 'the package needs kama >=99.0.0' "a key from a newer compiler, under a range this one misses, says to update"
grep -q 'could not read: unknown key `futurekey`' "$tmp/e" || bad "the too-old refusal dropped what it could not read"
proj kreqtypo <<'JSON'
{ "name": "kreqtypo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "futurekey": true, "kama": ">=0.0.1", "modules": { ".": { "visibility": "internal" } } }
JSON
reject kreqtypo 'unknown key `futurekey`' "an unknown key under a range this compiler satisfies is a plain typo"
if grep -q 'needs kama' "$tmp/e"; then bad "a satisfied range still blamed the compiler's version"; fi
proj kreqinner <<'JSON'
{ "name": "kreqinner", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "kama": ">=99.0.0", "publish": { "include": ["x"] }, "modules": { ".": { "visibility": "internal" } } }
JSON
reject kreqinner 'the package needs kama >=99.0.0' "an unknown INNER key under a range this compiler misses says to update too"
proj pubok <<'JSON'
{ "name": "pubok", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "publish": { "exclude": ["tools/", "NOTES.md"] }, "modules": { ".": { "visibility": "internal" } } }
JSON
accept pubok "a \`publish.exclude\` list is read by every command, not only by publish"
proj pubtypo <<'JSON'
{ "name": "pubtypo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "publish": { "exlude": ["tools/"] }, "modules": { ".": { "visibility": "internal" } } }
JSON
reject pubtypo 'unknown key `exlude` in `publish`' "a typo inside \`publish\` is refused, not skipped — skipped, it would ship what it named"
proj pubshape <<'JSON'
{ "name": "pubshape", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "publish": ["tools/"], "modules": { ".": { "visibility": "internal" } } }
JSON
reject pubshape '`publish` must be a JSON object' "a \`publish\` that is not an object is refused by the reader"
proj kreqnum <<'JSON'
{ "name": "kreqnum", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "kama": 1, "modules": { ".": { "visibility": "internal" } } }
JSON
reject kreqnum 'expected a string' "a non-string \`kama\` is refused, not skipped"

# Recognition is split from storage, so a key the READER was not asked to capture must still be
# recognized. `kama build` never captures `entry`/`version`, and before the split those fell down the
# same path as a typo — this is the case that would regress if the two were re-fused.
proj unasked <<'JSON'
{ "name": "unasked", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "toolchain": "v1",
  "out": "artifacts", "modules": { ".": { "visibility": "internal" } } }
JSON
accept unasked "keys this command does not read are still recognized"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: the pre-1.0 \`main\` key names its rename"

proj legacy <<'JSON'
{ "name": "legacy", "version": "0.1.0", "kind": "executable", "main": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject legacy '`main` is now `entry`' "the legacy \`main\` key is refused by name"

# Every command, not just `kama run` — which is what moving the check into the reader bought. Before
# this, `kama build` accepted the manifest silently and only `kama run` mentioned the rename.
if (cd "$tmp/legacy" && "$KAMA" run kama.json >"$tmp/o" 2>"$tmp/e"); then
    bad "\`kama run\` accepted a manifest with the legacy \`main\` key"
elif grep -qF '`main` is now `entry`' "$tmp/e"; then
    ok "\`kama run\` reports the rename too"
else
    bad "\`kama run\` rejected it without naming the rename"; head -2 "$tmp/e" >&2
fi

proj legacy <<'JSON'
{ "name": "legacy", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
accept legacy "the renamed \`entry\` key builds"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: \`kind\` is required, and its value set is closed"

proj nokind <<'JSON'
{ "name": "nokind", "version": "0.1.0", "modules": { ".": { "visibility": "internal" } } }
JSON
reject nokind 'no `kind`' "a project with no \`kind\` is refused"

# The value set is closed, and it is checked in the READER — so a near-miss is caught even on a command
# that never reads the key. Without that, `"libary"` would be a well-formed string nobody looked at.
proj badkind <<'JSON'
{ "name": "badkind", "version": "0.1.0", "kind": "libary", "modules": { ".": { "visibility": "internal" } } }
JSON
reject badkind '`kind` must be "library", "executable", "app" or "tests"' "a misspelled \`kind\` value names the four"

proj badkind <<'JSON'
{ "name": "badkind", "version": "0.1.0", "kind": "tests", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject badkind 'has no `entry`' "\`kind\`: a project of tests with an \`entry\` is refused"

# The programs a project's tests start (KR-747). What is in a folder is asked when a test names it (check-test-refused.sh).
proj programs <<'JSON'
{ "name": "programs", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "programs": { "tool": "/usr/bin" }, "modules": { ".": { "visibility": "internal" } } }
JSON
reject programs 'is the folder of its project, relative to this manifest' "\`programs\` naming an absolute path is refused"
proj programs <<'JSON'
{ "name": "programs", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "programs": ["../tool"], "modules": { ".": { "visibility": "internal" } } }
JSON
reject programs '`programs` is an object' "\`programs\` as a list is refused"

# A folder opens and reads as nothing, so every command once took one for an empty file: a check of it answered OK.
for verb in check build test stats; do
    rc=0; "$KAMA" $verb "$tmp/programs/" >"$tmp/o" 2>"$tmp/e" || rc=$?
    if [ "$rc" = 2 ] && grep -qF 'is a folder — name' "$tmp/e" && grep -qF 'programs/kama.json' "$tmp/e"; then ok "[kama $verb] refuses a folder, naming its kama.json"
    else bad "[kama $verb] of a folder answered $rc"; head -2 "$tmp/o" "$tmp/e" >&2; fi
done

proj badkind <<'JSON'
{ "name": "badkind", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
acceptLib badkind "\`kind\`: library builds, as an archive"

proj badkind <<'JSON'
{ "name": "badkind", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
accept badkind "\`kind\`: executable builds"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: \`source\` names one real subdirectory"

# The default. Every fixture above already leans on it — this one says so out loud, because the absence
# of a key is the easiest claim in the file to break without noticing.
proj dflt <<'JSON'
{ "name": "dflt", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
acceptLib dflt "an absent \`source\` defaults to src/"

# `.` is refused, and this is the rule that keeps "no kama.json under source" exemption-free: with `.`,
# the manifest itself, .kama/deps, out/ and any vendored project would all sit INSIDE the source root.
proj dot <<'JSON'
{ "name": "dot", "version": "0.1.0", "kind": "library", "source": ".", "modules": { ".": { "visibility": "public" } } }
JSON
reject dot '`source` must name a subdirectory' "\`source\`: \".\" is refused"

proj esc <<'JSON'
{ "name": "esc", "version": "0.1.0", "kind": "library", "source": "../elsewhere", "modules": { ".": { "visibility": "public" } } }
JSON
reject esc 'may not reach outside the project' "\`source\` may not escape with .."

proj abs <<'JSON'
{ "name": "abs", "version": "0.1.0", "kind": "library", "source": "/etc", "modules": { ".": { "visibility": "public" } } }
JSON
reject abs 'must be relative to the manifest' "\`source\` may not be absolute"

# A source root that is simply not there. The build says so rather than resolving to nothing, which is
# the trap `kama seed` exists to prevent: a project that builds for its author and is empty to everyone.
proj gone <<'JSON'
{ "name": "gone", "version": "0.1.0", "kind": "library", "source": "lib", "modules": { ".": { "visibility": "public" } } }
JSON
reject gone 'does not exist' "a \`source\` naming a missing directory is named"

# A package is imported as a DEPENDENCY — the whole of §2i's other half — so these three assertions are
# spelled as one: a project that declares a path dep on `geo`, with `geo`'s layout varied underneath it.
#
# ⚠️ They used to be spelled as a loose `app.kama` importing a sibling DIRECTORY, which worked only
# because a loose build walked the filesystem for `geo/`. That walk is gone (§2i: the operands are the
# compilation), and the danger is not that the old spelling fails — it is that it fails for a reason that
# has nothing to do with `source`, so all three would have gone on "passing" while testing nothing.
dep="$tmp/dep"
mkdir -p "$dep/app/src" "$dep/geo/src"
printf '%s\n' '{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",' \
              '  "modules": { ".": { "visibility": "internal" } },' \
              '  "dependencies": { "geo": { "path": "../geo" } } }' > "$dep/app/kama.json"
printf 'import { geo::v };\nfn uint8 main() { return cast<uint8>(v()); }\n' > "$dep/app/src/main.kama"
printf '{ "name": "geo", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$dep/geo/kama.json"

# A package root's `source` is the WHOLE answer: `geo.kama` sits BESIDE the source root, not in it, so
# the package must not resolve. Before the gate a flat listing picked it up, and the package was
# importable by a layout it had never declared — the mirror of the bug the key exists to prevent, and
# invisible until a consumer's build changed shape underneath them.
printf 'export { v };\nfn int32 v() { return 7; }\n' > "$dep/geo/geo.kama"
"$KAMA" pkg install "$dep/app/kama.json" >"$tmp/o" 2>"$tmp/e" \
    || { bad "the path dependency would not install"; head -2 "$tmp/e" >&2; }
if "$KAMA" build "$dep/app/kama.json" -o "$dep/out.bin" >"$tmp/o" 2>"$tmp/e"; then
    bad "a package resolved by a layout it never declared (the flat fallback is not gated)"
elif grep -qF "cannot resolve module 'geo'" "$tmp/e"; then
    ok "a package root's \`source\` is the whole answer — no fallback to a flat listing"
else
    bad "the ungated-layout import failed for the wrong reason"; head -2 "$tmp/e" >&2
fi

# ...and the same package resolves the moment its sources are where it says they are.
mv "$dep/geo/geo.kama" "$dep/geo/src/geo.kama"
if "$KAMA" build "$dep/app/kama.json" -o "$dep/out.bin" >"$tmp/o" 2>"$tmp/e"; then
    rc=0; "$dep/out.bin" >/dev/null 2>&1 || rc=$?
    [ "$rc" -eq 7 ] && ok "...and it resolves once they are under the source root" \
                    || bad "resolved, but ran with exit $rc"
else
    bad "the declared layout did not resolve"; head -2 "$tmp/e" >&2
fi

# A MALFORMED manifest in a package this project DEPENDS on stops the build, naming that file. A module
# name is `<project>::<…>` (§2b), so such a package has no name to be imported by either — but the
# reported failure is now the manifest itself, which is the more useful of the two: the reader is told
# which file to fix rather than which import stopped working.
#
# ⚠️ This assertion used to expect `cannot resolve module 'geo'`, and the change is deliberate. A build
# reads a dependency's `cflags`/`ldflags`/`link` now (tools/check-buildsettings.sh), so silently skipping
# a manifest it cannot parse would silently drop a `-lm` and surface as a link error somewhere else —
# exactly the silent drift that row exists to kill. It costs nothing in reach: `kama pkg install` already
# refuses a child manifest it cannot read, so a tree that installs at all has readable ones, and this
# only changes WHEN the problem is reported. The half that must NOT change is below: an editor sits above
# trees it does not own, and `kama query`/`kama lsp` stay lenient (asserted in check-buildsettings.sh).
cp "$dep/geo/kama.json" "$tmp/geo.json.good"
printf '{ "name": "geo", oops\n' > "$dep/geo/kama.json"
if "$KAMA" build "$dep/app/kama.json" -o "$dep/out.bin" >"$tmp/o" 2>"$tmp/e"; then
    bad "a package with an unparseable manifest still resolved — by what name?"
elif grep -qF "geo/kama.json" "$tmp/e"; then
    ok "an unparseable dependency manifest stops the build, naming that file"
else
    bad "the unparseable-manifest build failed for the wrong reason"; head -2 "$tmp/e" >&2
fi
printf 'fn int32 alone() { return 1; }\n' > "$dep/app/src/solo.kama"
"$KAMA" check "$dep/app/src/solo.kama" >"$tmp/o" 2>"$tmp/e" \
    && ok "...while a file that does not import it is unaffected by the broken JSON above it" \
    || { bad "a broken manifest elsewhere in the tree stopped an unrelated file from checking"; head -2 "$tmp/e" >&2; }
cp "$tmp/geo.json.good" "$dep/geo/kama.json"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: \`link\` names native libraries once, per project"

# `--cc echo` prints the command instead of running it, which is how check-target.sh inspects a link tail
# without needing the library to exist. There was no manifest key for this before: only per-target
# `ldflags` and the CLI `--link`, so a project needing -lm everywhere had nowhere to say so once.
mkdir -p "$tmp/lnk/src"
printf 'fn uint8 main() { return 0; }\n' > "$tmp/lnk/src/app.kama"
cat > "$tmp/lnk/kama.json" <<'JSON'
{ "name": "lnk", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "link": ["m"], "modules": { ".": { "visibility": "internal" } } }
JSON
tail_out=$("$KAMA" build --cc "echo" "$tmp/lnk/kama.json" -o "$tmp/lnk/app" 2>/dev/null || true)
printf '%s' "$tail_out" | grep -qF -- "-lm" \
    && ok "a project's \`link\` reaches the link tail" \
    || { bad "\`link\` did not reach the link tail"; printf '%s\n' "$tail_out" | sed 's/^/    /' >&2; }

# A target OVERRIDES it wholesale rather than adding to it — the only way to say "not on this one".
cat > "$tmp/lnk/kama.json" <<'JSON'
{ "name": "lnk", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "link": ["m"],
  "select": { "TARGET": { "WINDOWS": { "link": ["ws2_32"] } } }, "modules": { ".": { "visibility": "internal" } } }
JSON
tail_out=$("$KAMA" build --cc "echo" "$tmp/lnk/kama.json" --target WINDOWS -o "$tmp/lnk/app" 2>/dev/null || true)
if printf '%s' "$tail_out" | grep -qF -- "-lws2_32" && ! printf '%s' "$tail_out" | grep -qE -- '-lm( |$)'; then
    ok "a target's \`link\` REPLACES the project's, rather than adding to it"
else
    bad "target \`link\` did not override the project's"; printf '%s\n' "$tail_out" | sed 's/^/    /' >&2
fi

# ...and a target that says nothing about `link` still inherits the project's.
tail_out=$("$KAMA" build --cc "echo" "$tmp/lnk/kama.json" -o "$tmp/lnk/app" 2>/dev/null || true)
printf '%s' "$tail_out" | grep -qE -- '-lm( |$)' \
    && ok "...while a target that never mentions it inherits" \
    || { bad "a silent target lost the project's \`link\`"; printf '%s\n' "$tail_out" | sed 's/^/    /' >&2; }

# `cflags`/`ldflags` are string ARRAYS at the project tier too, and the reader is strict about it: the
# single most likely typo is the scalar form, and a tolerated scalar would be a flag silently dropped.
# (Their composition with the target tier is asserted in tools/check-target.sh §9c, which owns the
# `--cc echo` command-line instrument; what belongs here is the SCHEMA.)
proj cfscalar <<'JSON'
{ "name": "cfscalar", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "cflags": "-DNOPE", "modules": { ".": { "visibility": "internal" } } }
JSON
reject cfscalar '`cflags` must be a JSON array' "a scalar \`cflags\` is refused, not read as one flag"

proj ldscalar <<'JSON'
{ "name": "ldscalar", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "ldflags": ["-Wl,--as-needed", 7], "modules": { ".": { "visibility": "internal" } } }
JSON
reject ldscalar '`ldflags` entries are compiler arguments or' "a non-string, non-entry element in \`ldflags\` is refused"

proj flagsok <<'JSON'
{ "name": "flagsok", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "cflags": ["-DFINE"], "ldflags": [], "modules": { ".": { "visibility": "internal" } } }
JSON
accept flagsok "the project tier of \`cflags\`/\`ldflags\` builds"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: \`webgpu\` is a project property, not a flag to remember"

# The other half of the CLI/manifest gap `link` closed. Both are permanent facts about the artifact
# rather than per-invocation choices, and `webgpu` is a LINKING decision — the class `link` just gained a
# key for. (`no-heap`, the third, is asserted in tools/check-noheap.sh beside the flag it mirrors.)
#
# Asserted through the SDK-absent error rather than a real WebGPU build: pointing KAMA_WGPU_DIR at
# nothing makes "the key reached the build" observable on a machine with no wgpu-native drop, which is
# every machine that has not run tools/fetch-webgpu.sh.
mkdir -p "$tmp/wg/src"
printf 'fn uint8 main() { return 7; }\n' > "$tmp/wg/src/app.kama"
cat > "$tmp/wg/kama.json" <<'JSON'
{ "name": "wg", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "webgpu": true, "modules": { ".": { "visibility": "internal" } } }
JSON
if KAMA_WGPU_DIR=/nonexistent-wgpu "$KAMA" build "$tmp/wg/kama.json" -o "$tmp/wg/app" >"$tmp/o" 2>"$tmp/e"; then
    bad "the manifest's \`webgpu\` did not reach the build"
elif grep -qF "needs the wgpu-native SDK" "$tmp/e"; then
    ok "a project's \`webgpu\` reaches the build without the flag"
else
    bad "\`webgpu\` failed for some other reason"; head -2 "$tmp/e" >&2
fi

# The control, and it is the one that matters: without the key the SAME build succeeds, so the assertion
# above is about `webgpu` and not about KAMA_WGPU_DIR being unset.
cat > "$tmp/wg/kama.json" <<'JSON'
{ "name": "wg", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
KAMA_WGPU_DIR=/nonexistent-wgpu "$KAMA" build "$tmp/wg/kama.json" -o "$tmp/wg/app" >"$tmp/o" 2>"$tmp/e" \
    && ok "...and without it the same build is unaffected" \
    || { bad "the control build failed"; head -2 "$tmp/e" >&2; }

# A target overrides it wholesale, the same as `link` — a WASM build gets WebGPU from the browser and
# wants no native SDK at all.
cat > "$tmp/wg/kama.json" <<'JSON'
{ "name": "wg", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "webgpu": true,
  "select": { "TARGET": { "HOST": { "webgpu": false } } }, "modules": { ".": { "visibility": "internal" } } }
JSON
KAMA_WGPU_DIR=/nonexistent-wgpu "$KAMA" build "$tmp/wg/kama.json" -o "$tmp/wg/app" >"$tmp/o" 2>"$tmp/e" \
    && ok "a target's \`webgpu\`: false overrides the project's" \
    || { bad "a target could not turn \`webgpu\` off"; head -2 "$tmp/e" >&2; }

# `reproducible-float` is the third key of exactly this shape, so its value set is closed for exactly
# the same reason: `"yes"` must be refused by name rather than read as some truthiness nobody wrote
# down. (What the key DOES — and the release-only measurement behind it — is in
# tools/check-buildsettings.sh, which can ask for a release build.)
proj rfbad <<'JSON'
{ "name": "rfbad", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "reproducible-float": "yes", "modules": { ".": { "visibility": "internal" } } }
JSON
reject rfbad 'expected `true` or `false`' "a non-boolean \`reproducible-float\` is refused by name"

proj rfok <<'JSON'
{ "name": "rfok", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "reproducible-float": true, "modules": { ".": { "visibility": "internal" } } }
JSON
accept rfok "...while the boolean form builds"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: projects do not nest"

proj nest <<'JSON'
{ "name": "nest", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/nest/src/inner"
printf '{ "name": "inner", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$tmp/nest/src/inner/kama.json"
reject nest 'projects do not nest' "a kama.json inside \`source\` is refused"

# The passing twin, and the whole reason `source` may not be "." — a vendored project BESIDE the source
# root is a separate project, not a nested one, and needs no exemption to stay legal.
kama_rm_tree "$tmp/nest/src/inner"
mkdir -p "$tmp/nest/vendor/inner/src"
printf '{ "name": "inner", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$tmp/nest/vendor/inner/kama.json"
printf 'export { w };\nfn int32 w() { return 1; }\n' > "$tmp/nest/vendor/inner/src/inner.kama"
accept nest "...while one BESIDE it is just another project"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: the workspace is its own file, with its own schema"

# `projects` moved OUT of kama.json, and the rejection names where it went. This is the migration
# instruction, so it must fire on the ordinary build path, not only where a workspace is read.
proj oldws <<'JSON'
{ "name": "oldws", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "projects": ["libs/*"], "modules": { ".": { "visibility": "internal" } } }
JSON
reject oldws 'now lives in kama_workspace.json' "\`projects\` in a kama.json names the file it moved to"

# ---------------------------------------------------------------------------------------------------
# The workspace file is READ by `kama pkg install` — never by a build, because a project must compile
# identically whether or not its siblings are checked out (§2a's extractability invariant). So every
# assertion below drives install, and the fixture is a three-member workspace with path deps along a
# chain, which needs no network.
#
#   ws/kama_workspace.json
#   ws/libs/geom/kama.json     <- a library
#   ws/libs/net/kama.json      <- depends on ../geom BY PATH
#   ws/libs/app/kama.json      <- depends on ../net; installed FROM here
#
# Three links, not two, and that is load-bearing: the top-level-only rule exempts `<root manifest>`, so a
# dep the installed project declares itself never reaches the gate at all. `geom` has to arrive as a
# TRANSITIVE request from `net` for the workspace to be what permits it.
ws="$tmp/ws"
mkws() {   # mkws <<'JSON' … JSON   — rebuild the tree, workspace file from stdin
    kama_rm_tree "$ws"; mkdir -p "$ws/libs/geom/src" "$ws/libs/net/src" "$ws/libs/app/src"
    printf '{ "name": "geom", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$ws/libs/geom/kama.json"
    printf 'export { v };\nfn int32 v() { return 7; }\n' > "$ws/libs/geom/src/geom.kama"
    printf '%s\n' '{ "name": "net", "version": "0.1.0", "kind": "library",' \
                  '  "modules": { ".": { "visibility": "public" } },' \
                  '  "dependencies": { "geom": { "path": "../geom" } } }' > "$ws/libs/net/kama.json"
    printf 'import { geom::v };\nexport { u };\nfn int32 u() { return v(); }\n' > "$ws/libs/net/src/net.kama"
    printf '%s\n' '{ "name": "app", "version": "0.1.0", "kind": "library",' \
                  '  "modules": { ".": { "visibility": "public" } },' \
                  '  "dependencies": { "net": { "path": "../net" } } }' > "$ws/libs/app/kama.json"
    printf 'import { net::u };\nexport { w };\nfn int32 w() { return u(); }\n' > "$ws/libs/app/src/app.kama"
    cat > "$ws/kama_workspace.json"
}

# The workspace must be REFUSED by install, non-zero, with the error naming $1.
wsreject() {
    want="$1"; what="$2"
    if "$KAMA" pkg install "$ws/libs/app/kama.json" >"$tmp/o" 2>"$tmp/e"; then
        bad "$what — accepted, but must be REJECTED"; return
    fi
    grep -qF "$want" "$tmp/e" \
        || { bad "$what — rejected, but the error is missing \"$want\""; head -2 "$tmp/e" >&2; return; }
    ok "$what"
}

# Silence is the claim for every `optional: true` rule below, so each has one of these.
wsaccept() {
    what="$1"
    "$KAMA" pkg install "$ws/libs/app/kama.json" >"$tmp/o" 2>"$tmp/e" \
        && ok "$what" || { bad "$what — rejected, but must be accepted"; head -3 "$tmp/e" >&2; }
}

mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false } } }
JSON
wsaccept "a member may path-depend on a sibling the workspace lists"

# The gate is the DECLARATION, not adjacency: the same two directories with no workspace over them.
rm -f "$ws/kama_workspace.json"
wsreject 'only allowed at the top level' "...and may not, with no workspace file over them"

mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false }, "tools/codegen": { "optional": false } } }
JSON
wsreject 'no project at `tools/codegen`' "a missing MANDATORY member is refused, by path"

mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false }, "tools/codegen": { "optional": true } } }
JSON
wsaccept "...while an absent OPTIONAL one is silent"

# `optional` means something on a glob too, and it is what catches a mistyped root.
mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false }, "libz/*": { "optional": false } } }
JSON
wsreject '`libz/*` matched no project' "a MANDATORY glob matching nothing is refused"

mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false }, "libz/*": { "optional": true } } }
JSON
wsaccept "...while an OPTIONAL glob may match nothing"

# There is no default and no bare {}: which members may be absent is stated at every entry.
mkws <<'JSON'
{ "projects": { "libs/*": { } } }
JSON
wsreject 'does not say whether it is "optional"' "an entry with no \`optional\` is refused"

mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false, "kind": "library" } } }
JSON
wsreject 'unknown key `kind`' "an unknown key INSIDE an entry is refused"

# A different file with a different schema — not kama.json with extra keys tolerated.
mkws <<'JSON'
{ "name": "acme", "version": "0.1.0", "projects": { "libs/*": { "optional": false } } }
JSON
wsreject 'does not belong in kama_workspace.json' "a project key at the workspace top level is refused"

# `dependencies` is the ONE other legal key: build-time, host-built tooling. Parsed and validated so a
# typo cannot hide in it, though nothing consumes the entries yet.
mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false } },
  "dependencies": { } }
JSON
wsaccept "...while \`dependencies\` is legal there"

# A workspace root is not a project. Members sit BESIDE the file, so "projects do not nest" says nothing
# about them — but a root that is also a project would be a project composing projects, which is the one
# shape this whole split exists to remove.
mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false } } }
JSON
printf '{ "name": "acme", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$ws/kama.json"
wsreject 'a workspace root is not a project' "a kama.json beside a kama_workspace.json is refused"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: a project's name is its root module"

# §2a.2. `kama seed` has refused a hyphenated name since 1a — `import my-lib::{ … }` is a parse error, so
# the name is a dead end and refusing it beats shipping one. This is that rule reaching the MANIFEST,
# which is where a project that was not seeded gets read.
proj badname <<'JSON'
{ "name": "my-lib", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject badname 'is not a legal kama identifier' "a hyphenated project name is refused"
reject badname 'Try "my_lib"' "...and the message spells the name that would work"

proj goodname <<'JSON'
{ "name": "my_lib", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
accept goodname "...while the underscored form builds"

# A SCOPE reaches C (KR-291: a scoped package's names are `kS_<scope>__<name>__…`), so it is held to the
# identifier rule too. It was exempt through 0.9.817 as registry routing, and this case accepted `@my-org`.
proj scopedname <<'JSON'
{ "name": "@my-org/geo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject scopedname 'Try "@my_org"' "a hyphen in a package SCOPE is refused, and the message spells the scope that would work"
proj scopedgood <<'JSON'
{ "name": "@my_org/geo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
accept scopedgood "...while the underscored scope builds"
proj scopedjoin <<'JSON'
{ "name": "@a__b/geo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject scopedjoin '`a__b` has `__` inside it' "a scope holding \`__\`, which a C join cannot keep apart"
proj scopededge <<'JSON'
{ "name": "@a_/geo", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject scopededge '`a_` ends with `_`' "a scope ending in \`_\` (KR-300: \`@a_/net\` and \`@a/_net\` were both \`kS_a___net\`)"

# A project's name heads its C names, so it is a segment C can join: no `__` inside it (no `import` could
# spell `a__b` anyway; it installed and was a dead end), and not `k` + an uppercase tag (+ `_`), the
# register of the prefixes kama builds — a project `kF_app` would spell `app.kama`'s private names. Nor a `_` at
# either end (KR-300): project `geo_`'s module `x` and project `geo`'s module `_x` both emitted `geo___x`, and a
# program depending on both was refused as two units that "would both generate" one file (0.9.820).
for nm in a__b kF_app kS_x kS geo_ _geo; do
    proj "cname_$nm" <<JSON
{ "name": "$nm", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
done
reject cname_a__b '`a__b` has `__` inside it' "a project name holding \`__\`"
reject cname_kF_app '`kF_app` opens `kF_`, a prefix kama builds' "a project name opening a built prefix"
reject cname_kS_x '`kS_x` opens `kS_`' "...any uppercase tag"
reject cname_kS '`kS` opens `kS_`' "...and the tag alone, which a \`__\` join extends"
reject cname_geo_ '`geo_` ends with `_`' "a project name ending in \`_\`"
reject cname__geo '`_geo` starts with `_`' "...or starting with one"
proj cname_kfine <<'JSON'
{ "name": "kFine", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
accept cname_kfine "...while \`kFine\`, whose third letter is no \`_\`, builds"

# `global` names the always-in-scope FLOOR (§2f.29), and it is reserved by exactly this rule rather than
# by separate machinery — that is the whole point of the correction that section carries: `global` is not
# a third kind of scope, it is a project name nobody else may claim. A project taking it would put its
# symbols where every file's unqualified names already resolve.
proj globalname <<'JSON'
{ "name": "global", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
reject globalname '`global` is reserved — it named the floor' "a project claiming the retired floor's name"

# KR-88: a project's name heads every C name its modules emit (`<project>__…`), so a name whose prefix would
# open one of kama's own registers is reserved — a project `k`'s `x` was `k__x`, which is also what a local
# `_x` emits (the `k_` register), and kama accepted what clang then refused.
for rn in k k_tools kama kama_ext; do
proj "cregname_$rn" <<JSON
{ "name": "$rn", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
done
reject cregname_k        'would begin with `k_`'    "a project named k (the user register)"
reject cregname_k_tools  'would begin with `k_`'    "a project name starting k_"
reject cregname_kama     'would begin with `kama_`' "a project named kama (the compiler register)"
reject cregname_kama_ext 'would begin with `kama_`' "a project name starting kama_"

# KR-111: `std` and `core` are reserved too — a package claiming either installs and can never be imported
# (`import core::v` reaches the floor module). They were NOT refused on this rung once, because `lib/kama.json`'s
# own `name` IS "std" and refusing it unconditionally refused the standard library; the reader now knows the file it
# reads, and exempts the compiler's own two manifests by canonical path. `check-self-import` and `check-runtime-dir`
# hold that exemption in both layouts.
for rn in std core; do
proj "${rn}name" <<JSON
{ "name": "$rn", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } } }
JSON
done
reject stdname  'resolves to the standard library' "a project named std"
reject corename 'resolves to the standard library' "a project named core"


# ---------------------------------------------------------------------------------------------------
echo "check-manifest: the module map states a name and an audience for every node"

# SPEC.md §Modules. The map is NESTED because composition has to be written down rather
# than inferred: with flat `a/b` keys, adding or deleting an unrelated `"serialization"` entry would
# silently rename `serialization/json`'s PUBLIC API. So a module's name is the chain of keys read down to
# it, and nothing a sibling does can change it.
#
# None of these check that the folder exists, deliberately: §2b.11 lists a node whose folder holds no
# `.kama` files today, and requiring the directory would mean adding or moving a folder invalidates the
# manifest — the same wrong coupling that keeps `visibility` from being conditional on file presence. A
# listed module with nothing behind it fails at the `import`, where the message can say so.

# The passing twin for the whole section, and it carries the shapes the rejections are about: a nested
# node, a list, and a NARROW PARENT WITH A PUBLIC CHILD — visibility does not nest in either direction
# (§2c), so `detail` being reachable only from `net::web` says nothing about `net`'s own children.
proj modok <<'JSON'
{ "name": "modok", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".":      { "visibility": "internal" },
               "net":    { "visibility": ["detail"],
                           "modules": { "web": { "visibility": "public" } } },
               "detail": { "visibility": ["net::web"] } } }
JSON
accept modok "a nested map, a list, and a narrow parent over a public child"

# The map itself is REQUIRED, and required NON-EMPTY. It was optional while `visibility` was only
# form-checked and a file could still name itself with a `namespace` declaration; with the declaration
# deleted the map is the only way left to name a module, so a project without one has no API to speak of.
# The smallest legal map is the root — which is what `modok` above and every `accept` in this file carry,
# so the passing twin for this pair is the whole rest of the section.
proj modnone <<'JSON'
{ "name": "modnone", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama" }
JSON
reject modnone 'no `modules`' "a project with no module map at all"

# ...and `{}` is not a way to satisfy that. A map listing nothing decides nothing, which is exactly what
# omitting the key used to mean — accepting it would leave the requirement satisfiable by a decorative
# key, which is the rot the `entry` key hit in 1c.
proj modempty <<'JSON'
{ "name": "modempty", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { } }
JSON
reject modempty '`modules` is empty' "an empty module map"

# The same argument one level down: a node whose own `modules` lists nothing.
proj modemptychild <<'JSON'
{ "name": "modemptychild", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" },
               "net": { "visibility": "public", "modules": { } } } }
JSON
reject modemptychild 'is empty' "an empty nested module map"

# `visibility` is required on EVERY node, including one whose folder holds no `.kama` files yet. Making
# it conditional on file presence would mean adding a source file invalidates the manifest.
proj modnovis <<'JSON'
{ "name": "modnovis", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { } } }
JSON
reject modnovis 'does not state a `visibility`' "a node with no \`visibility\`"

proj modbadvis <<'JSON'
{ "name": "modbadvis", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "privateish" } } }
JSON
reject modbadvis 'must be "public", "internal", "children"' "a visibility word nobody defined"

# An unimportable module can only be dead code — no path from `main` enters it. Banning the empty list is
# what lets the manifest ALONE prove there is no unreachable module, with no call-graph analysis.
proj modempty <<'JSON'
{ "name": "modempty", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": [] } } }
JSON
reject modempty 'an unimportable module can only be dead code' "an empty \`visibility\` list"

# Same argument, other half: an empty subtree is an empty audience.
proj modleaf <<'JSON'
{ "name": "modleaf", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": "children" } } }
JSON
reject modleaf 'an empty subtree is an empty audience' "\"children\" on a leaf node"

# The inner key set is closed for the same reason the top level is — here a swallowed key is a swallowed
# VISIBILITY decision, which is the one this campaign is actually about.
proj modunk <<'JSON'
{ "name": "modunk", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "public", "visibilty": "public" } } }
JSON
reject modunk 'unknown key `visibilty` in the module' "a misspelled key inside a node names itself"

# A key is one path segment AND a segment of the module's name, so it has to be spellable in an `import`.
# `my-lib` is not an error in itself — that is what `name` is for — so the message says so.
proj modseg <<'JSON'
{ "name": "modseg", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "my-lib": { "visibility": "public" } } }
JSON
reject modseg 'give that node a `name` that is' "a folder whose name is not an identifier"

# ...and the twin that proves the escape it names actually works. This pair exists because the first cut
# checked the KEY as it was read, which refused `my-lib` before it could ever see the `name` that fixes
# it — so the rejection above was firing on the one manifest §2b.10 says is correct.
proj modescape <<'JSON'
{ "name": "modescape", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" },
               "my-lib": { "visibility": "public", "name": "mylib" } } }
JSON
accept modescape "...and a \`name\` is the escape for exactly that folder"

# The override has to be spellable too, or it just moves the problem.
proj modbadname <<'JSON'
{ "name": "modbadname", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" },
               "my-lib": { "visibility": "public", "name": "still-not" } } }
JSON
reject modbadname 'which is not a legal kama identifier' "a \`name\` that is itself not an identifier"

# A module segment joins its project's C names too: `c__d` would spell module `c`'s `d`, and `kF_app`
# under a project spells the private names of that project's `app.kama` (`p__kF_app__h`).
proj modjoinseg <<'JSON'
{ "name": "modjoinseg", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "c__d": { "visibility": "public" } } }
JSON
reject modjoinseg '`c__d` has `__` inside it' "a module segment holding \`__\`"
proj modedgeseg <<'JSON'
{ "name": "modedgeseg", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "_x": { "visibility": "public" } } }
JSON
reject modedgeseg '`_x` starts with `_`' "a module segment starting with \`_\`"
proj modbuilt <<'JSON'
{ "name": "modbuilt", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "net": { "visibility": "public", "name": "kF_app" } } }
JSON
reject modbuilt '`kF_app` opens `kF_`' "a module \`name\` opening a built prefix"

proj modjoin <<'JSON'
{ "name": "modjoin", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "net": { "visibility": "public", "name": "a::b" } } }
JSON
reject modjoin 'overrides ONE segment' "a \`::\`-joined \`name\` smuggling hierarchy past the nesting"

# The root's identity IS the project name, so there is nothing here to override.
proj modrootname <<'JSON'
{ "name": "modrootname", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal", "name": "core" } } }
JSON
reject modrootname 'is the project root and takes no `name`' "a \`name\` on \".\""

# Two paths on one identity: an `import` would pick one of them by parse order.
proj modcollide <<'JSON'
{ "name": "modcollide", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".":      { "visibility": "internal" },
               "net":    { "visibility": "public" },
               "detail": { "visibility": "public", "name": "net" } } }
JSON
reject modcollide 'two modules compose to the same name' "two paths composing to one name"

# `modcollide::X` would name both the project root and the module.
proj modself <<'JSON'
{ "name": "modself", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": "public", "name": "modself" } } }
JSON
reject modself "which is this project's own name" "a module composing to its own project's name"

# `global::X` is the always-in-scope floor (§2f), so a module claiming it is unreachable by construction.
proj modglobal <<'JSON'
{ "name": "modglobal", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": "public", "name": "global" } } }
JSON
reject modglobal 'a module may not be named `global`' "a module claiming the floor's name"

# A `visibility` list fails OPEN — a typo grants access to nobody it meant to — so silence is the worst
# outcome available and the check has to be here rather than at the use site.
proj modghost <<'JSON'
{ "name": "modghost", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": ["nosuch"] } } }
JSON
reject modghost 'which is not a module in this project' "a list naming a module that does not exist"

# The list is ADDITIVE — a module's own files always see each other — so it never names itself.
proj modmyself <<'JSON'
{ "name": "modmyself", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": ["detail"] } } }
JSON
reject modmyself 'names itself' "a list naming the module it is on"

# `importsOnly` (KR-308) is the importer's half of an edge, and its names are held as `visibility`'s are: a typo
# would refuse an edge for a reason nobody wrote. `"."` names the root, as the map's own key does, and `[]` is a
# module that imports none of its package, which is a rule and not dead text.
proj modimponly <<'JSON'
{ "name": "modimponly", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".":      { "visibility": "internal" },
               "net":    { "visibility": "internal", "importsOnly": [".", "net::web"],
                           "modules": { "web": { "visibility": "internal", "importsOnly": [] } } } } }
JSON
accept modimponly "an \`importsOnly\` naming the root and a nested module, and an empty one"
proj modimpghost <<'JSON'
{ "name": "modimpghost", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": "internal", "importsOnly": ["nosuch"] } } }
JSON
reject modimpghost '`importsOnly` for the module `detail` names `nosuch`, which is not a module in this project' "an \`importsOnly\` naming a module that does not exist"
proj modimpself <<'JSON'
{ "name": "modimpself", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": "internal", "importsOnly": ["detail"] } } }
JSON
reject modimpself '`importsOnly` for the module `detail` names itself' "an \`importsOnly\` naming the module it is on"
proj modimpword <<'JSON'
{ "name": "modimpword", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" }, "detail": { "visibility": "internal", "importsOnly": "public" } } }
JSON
reject modimpword 'expected a JSON array of strings for `importsOnly`' "an \`importsOnly\` that is not a list"

# `"."` is the PROJECT root, so it is only meaningful at the top of the map.
proj modnestroot <<'JSON'
{ "name": "modnestroot", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" },
               "net": { "visibility": "public", "modules": { ".": { "visibility": "public" } } } } }
JSON
reject modnestroot 'belongs at the top of `modules`' "a nested \".\""

# A backstop against a malformed or hand-generated file spinning the parser — the first self-recursive
# reader in the manifest, so it is the first one that could.
{
  printf '{ "name": "moddeep", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { '
  i=1; while [ "$i" -le 10 ]; do printf '"m%d": { "visibility": "public", "modules": { ' "$i"; i=$((i+1)); done
  printf '"leaf": { "visibility": "public" } '
  i=1; while [ "$i" -le 10 ]; do printf '} } '; i=$((i+1)); done
  printf '} }\n'
} > "$tmp/moddeep.json"
proj moddeep < "$tmp/moddeep.json"
reject moddeep 'nests more than 8 deep' "a module map nested past the depth backstop"

# A workspace has no `source` and no root module, so there is nothing for a module map to be relative
# to — and §2a's extractability invariant forbids a project's identity depending on this file at all.
# Its own refusal rather than the generic unknown-key one, because the reason is specific.
mkws <<'JSON'
{ "projects": { "libs/*": { "optional": false } },
  "modules":  { ".": { "visibility": "public" } } }
JSON
wsreject 'belongs in a project'"'"'s kama.json' "\`modules\` in a kama_workspace.json"

# ---------------------------------------------------------------------------------------------------
# A flag entry is ONE argument, exactly as written — so a flag written for the shell that used to read it is
# refused, naming the spelling that works now (tests/cflags_one_argument.d is the positive half). A manifest error
# says `kama: <path>:`, never `error:`, which is why this is here and not an xfail fixture.
proj flagdollar <<'JSON'
{ "name": "flagdollar", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } }, "ldflags": [ "-Wl,-rpath,\\$ORIGIN" ] }
JSON
reject flagdollar 'Write `-Wl,-rpath,$ORIGIN`' "an ldflags entry keeping a \$ from a shell"
proj flagquote <<'JSON'
{ "name": "flagquote", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } }, "cflags": [ "-DCFG=\\\"cfg.h\\\"" ] }
JSON
reject flagquote 'Write `-DCFG="cfg.h"` (in the JSON string a quote is still' "a cflags entry keeping a quote from a shell"
proj flagplain <<'JSON'
{ "name": "flagplain", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } }, "cflags": [ "-DCFG=\"cfg.h\"", "-DMSG=\"a b & c\"" ] }
JSON
accept flagplain "flag entries with quotes, spaces and & are each one argument"

# ---------------------------------------------------------------------------------------------------
echo "check-manifest: \`assets\` (KR-283 step 3)"

# The directory std::asset reads: it must exist, it is the root's alone, and every name in it must mean one file on
# every host, which a build checks once for all of them.
proj assetsmissing <<'JSON'
{ "name": "assetsmissing", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "assets": "data",
  "modules": { ".": { "visibility": "internal" } } }
JSON
reject assetsmissing 'which is not a directory' "an \`assets\` naming no directory"
proj assetsok <<'JSON'
{ "name": "assetsok", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "assets": "data",
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/assetsok/data/levels"; printf 'x' > "$tmp/assetsok/data/levels/1.json"
accept assetsok "an \`assets\` directory"
[ -f "$tmp/assetsok/assets/levels/1.json" ] && ok "the build copies the assets beside the executable" \
                                           || bad "no assets/levels/1.json beside the built executable"
proj assetsdep <<'JSON'
{ "name": "assetsdep", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "dependencies": { "assetlib": { "path": "lib" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/assetsdep/lib/src" "$tmp/assetsdep/lib/data"
printf '{ "name": "assetlib", "version": "0.1.0", "kind": "library", "assets": "data",\n  "modules": { ".": { "visibility": "public" } } }\n' \
    > "$tmp/assetsdep/lib/kama.json"
printf 'fn int32 seven() { return 7; }\n' > "$tmp/assetsdep/lib/src/assetlib.kama"
if "$KAMA" pkg install "$tmp/assetsdep/kama.json" >"$tmp/o" 2>"$tmp/e"; then
    reject assetsdep 'only the project being built ships assets' "a dependency naming \`assets\`"
else
    bad "a path dependency for the \`assets\` check did not install"; head -2 "$tmp/e" >&2
fi
# Two names that differ only in case, and a name holding `\`, exist only on a file system that keeps them apart: where
# this one does not (Windows, macOS by default), the build there cannot meet them either.
mkdir -p "$tmp/fold"; : > "$tmp/fold/a"; : > "$tmp/fold/A"
if [ "$(ls "$tmp/fold" | wc -l)" -eq 2 ]; then
    proj assetscase <<'JSON'
{ "name": "assetscase", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "assets": "data",
  "modules": { ".": { "visibility": "internal" } } }
JSON
    mkdir -p "$tmp/assetscase/data"; : > "$tmp/assetscase/data/level.json"; : > "$tmp/assetscase/data/Level.json"
    reject assetscase 'differ only in case' "two assets whose names differ only in case"
    proj assetsslash <<'JSON'
{ "name": "assetsslash", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "assets": "data",
  "modules": { ".": { "visibility": "internal" } } }
JSON
    mkdir -p "$tmp/assetsslash/data"; : > "$tmp/assetsslash/data/a\\b.json"
    reject assetsslash 'which Windows reads as a separator' "an asset whose name holds a backslash"
else
    ok "skipped the case and backslash names: this file system folds case, so no project here can hold them"
fi

# A `select` value's own directory (KR-432): added to the root's, one namespace, and the root's alone. A build that
# switches value over the same output takes the other value's files away.
proj assetsvalue <<'JSON'
{ "name": "assetsvalue", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "assets": "data",
  "select": { "BUILD": { "HARNESS": { "assets": "goldens", "default": true }, "SHIP": { "assets": "shipped" } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/assetsvalue/data" "$tmp/assetsvalue/goldens/levels" "$tmp/assetsvalue/shipped"
printf 'x' > "$tmp/assetsvalue/data/a.txt"; printf 'g' > "$tmp/assetsvalue/goldens/levels/f.txt"
printf 's' > "$tmp/assetsvalue/shipped/s.txt"
accept assetsvalue "a select value's \`assets\`, added to the root's"
av="$tmp/assetsvalue/assets"
if [ -f "$av/a.txt" ] && [ -f "$av/levels/f.txt" ] && [ ! -e "$av/s.txt" ]; then
    ok "the build copies the root's assets and the chosen value's, and not another value's"
else
    bad "the assets beside the executable are not the root's and the default value's alone"
fi
if "$KAMA" build "$tmp/assetsvalue/kama.json" --select BUILD=SHIP -o "$tmp/assetsvalue/out.bin" >"$tmp/o" 2>"$tmp/e" \
   && [ -f "$av/s.txt" ] && [ ! -e "$av/levels/f.txt" ]; then
    ok "\`--select\` of another value ships its directory instead, over the same output"
else
    bad "\`--select BUILD=SHIP\` did not swap the value's assets beside the executable"; head -2 "$tmp/e" >&2
fi
# Under `kama run` the program reads the directories where they are, which `$KAMA_ASSET_DIR` lists as PATH does.
cat > "$tmp/assetsvalue/src/app.kama" <<'KAMA'
import { std::asset::readText };
fn bool reads(string name, string want) {
    return match (readText(name: name)) { case Ok(value: s): s == want; case Err(error: e): false; };
}
fn uint8 main() {
    if (reads(name: "a.txt", want: "x") && reads(name: "levels/f.txt", want: "g")) { return 7; }
    return 1;
}
KAMA
rc=0; "$KAMA" run "$tmp/assetsvalue/kama.json" >"$tmp/o" 2>"$tmp/e" || rc=$?
[ "$rc" -eq 7 ] && ok "\`kama run\` reads the root's directory and the chosen value's in place" \
                || { bad "\`kama run\` over two asset directories exited $rc, expected 7"; head -2 "$tmp/e" >&2; }
for p in assetsboth assetsfold assetsvaluemissing; do
    proj "$p" <<JSON
{ "name": "$p", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "assets": "data",
  "select": { "BUILD": { "HARNESS": { "assets": "goldens", "default": true } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
    mkdir -p "$tmp/$p/data/levels"
done
mkdir -p "$tmp/assetsboth/goldens/levels" "$tmp/assetsfold/goldens"
: > "$tmp/assetsboth/data/levels/1.json"; : > "$tmp/assetsboth/goldens/levels/1.json"
: > "$tmp/assetsfold/data/level.json"; : > "$tmp/assetsfold/goldens/Level.json"
reject assetsboth 'is in both `data` and `goldens`' "a name in two asset directories"
reject assetsfold 'differ only in case' "two names in two asset directories that differ only in case"
reject assetsvaluemissing '`select.BUILD.HARNESS.assets` names' "a select value's \`assets\` naming no directory"
proj assetsdepvalue <<'JSON'
{ "name": "assetsdepvalue", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "dependencies": { "assetlib": { "path": "lib" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/assetsdepvalue/lib/src" "$tmp/assetsdepvalue/lib/goldens"
printf '{ "name": "assetlib", "version": "0.1.0", "kind": "library",\n  "select": { "BUILD": { "HARNESS": { "assets": "goldens" } } },\n  "modules": { ".": { "visibility": "public" } } }\n' \
    > "$tmp/assetsdepvalue/lib/kama.json"
printf 'fn int32 seven() { return 7; }\n' > "$tmp/assetsdepvalue/lib/src/assetlib.kama"
if "$KAMA" pkg install "$tmp/assetsdepvalue/kama.json" >"$tmp/o" 2>"$tmp/e"; then
    reject assetsdepvalue 'names `select.BUILD.HARNESS.assets`' "a dependency's select value naming \`assets\`"
else
    bad "a path dependency for the select-value \`assets\` check did not install"; head -2 "$tmp/e" >&2
fi

# ---------------------------------------------------------------------------------------------------
[ "$fail" -eq 0 ] && echo "check-manifest: PASS" || echo "check-manifest: FAIL" >&2
exit "$fail"
