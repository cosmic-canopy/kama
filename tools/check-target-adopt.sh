#!/bin/sh
# check-target-adopt.sh — a program adopts a package's target, and only so is the Xbox built (KR-463 decision B).
#
# A console's toolchain, its system libraries and its packaging belong to its platform package, which a licensed
# developer receives. A package sets nothing for a program by being its dependency, so the program adopts the
# package's target by name: `"select": { "TARGET": { "XBOX": { "from": "gdk" } } }` makes the package's own `XBOX`
# entry the program's, triple, toolchain and flags, as if the program had declared it. An SDK's place on this machine
# is an `$env{NAME}` reference in it, as Microsoft's MSBuild props and CMake toolchains read `GameDKCoreLatest`.
#
# Held here, with a stub package and `--cc "echo clang"`, which prints the command line instead of running it, so
# every host checks the rules with no SDK installed:
#   - the adopted entry reaches the build once, its `$env{…}` expanded, beside the program's own `link`, and the image
#     is the Win32 family's (`.exe`, `/STACK`) without desktop's five system libraries — though the program imports
#     nothing from the package, whose kama alone would not reach the build: adopting its target reaches it;
#   - a reference to an unset variable is refused, naming it and the package, in an adopted entry and in a package's
#     entry that a target of the program's own takes by name;
#   - `x86_64-xbox-msvc` with no adopted target builds nothing (`kama check` still answers: it needs no toolchain);
#   - `from` naming no dependency, a target the package lacks, a key beside `from`, a relative path in the package's
#     flags and a package's own adoption are each refused by name;
#   - kama.local.json merges over an adopted target field by field, as over one the program declares.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
FIXTURE="$ROOT/tests/arith.kama"
if [ ! -x "$KAMA" ]; then echo "check-target-adopt: $KAMA not built" >&2; exit 1; fi

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
fail() { echo "check-target-adopt: FAIL — $1" >&2; [ -f "${2:-}" ] && sed 's/^/    /' "$2" >&2; exit 1; }

# The SDK's place, absolute in this host's own spelling: kama.exe reads `C:/…`, and msys2 hands an environment value on
# as it is written.
sdk="$tmp/sdk"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) sdk=$(cygpath -m "$sdk") ;; esac

mkdir -p "$tmp/plat/src" "$tmp/app/src" "$tmp/out"
cat > "$tmp/plat/kama.json" <<'EOF'
{ "name": "plat", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },
  "select": { "TARGET": {
    "XBOX":  { "triple": "x86_64-xbox-msvc", "cflags": ["-D_GAMING_XBOX", "-I$env{KAMA_ADOPT_SDK}/include"],
               "ldflags": ["-L$env{KAMA_ADOPT_SDK}/lib"], "link": ["xgameplatform"] },
    "LOOSE": { "triple": "x86_64-xbox-msvc", "cflags": ["-Iinclude"] },
    "RELAY": { "from": "other" }
  } } }
EOF
printf 'export { plat };\nfn int32 plat() { return 1; }\n' > "$tmp/plat/src/plat.kama"
cp "$FIXTURE" "$tmp/app/src/main.kama"
app() {   # app <the program's select.TARGET body>
    cat > "$tmp/app/kama.json" <<EOF
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "plat": { "path": "../plat" } },
  "link": ["progown"],
  "select": { "TARGET": { $1 } } }
EOF
}
app '"XBOX": { "from": "plat" }'
"$KAMA" pkg install "$tmp/app/kama.json" > "$tmp/install.log" 2>&1 || fail "the stub package did not install:" "$tmp/install.log"

build() {   # build <label> <args...> — the stubbed line in $tmp/<label>.out, what kama said in $tmp/<label>.err
    _l=$1; shift
    "$KAMA" build --release "$@" > "$tmp/$_l.out" 2> "$tmp/$_l.err" && return 0 || return 1
}
refused() {   # refused <label> <words> <args...> — the build fails, saying <words>
    _l=$1; _w=$2; shift 2
    if build "$_l" "$@"; then fail "$_l built, and must be refused:" "$tmp/$_l.out"; fi
    grep -qF -- "$_w" "$tmp/$_l.err" || fail "$_l was refused without saying \`$_w\`:" "$tmp/$_l.err"
}

# The adopted target, its SDK found through the environment.
KAMA_ADOPT_SDK="$sdk" build xbox --cc "echo clang" "$tmp/app/kama.json" --target XBOX -o "$tmp/out/xbox" \
    || fail "the adopted XBOX did not build:" "$tmp/xbox.err"
for f in "-target x86_64-windows-msvc" "-D_GAMING_XBOX" "-I$sdk/include" "-L$sdk/lib" "-lxgameplatform" "-lprogown" \
         "-Wl,/STACK:8388608" "-Wl,/OPT:REF" "xbox.exe"; do
    grep -qF -- "$f" "$tmp/xbox.out" || fail "the adopted XBOX's command line lacks \`$f\`:" "$tmp/xbox.out"
done
for f in "xbox-msvc" "\$env{" "-lws2_32" "-liphlpapi" "-lbcrypt" "-lshell32" "-ladvapi32"; do
    if grep -qF -- "$f" "$tmp/xbox.out"; then fail "the adopted XBOX's command line holds \`$f\`:" "$tmp/xbox.out"; fi
done
# Once: the package's entry is the program's target now, so the package's own pass over it adds nothing.
awk '{ if (gsub(/-D_GAMING_XBOX/, "&") > 1) bad = 1 } END { exit bad }' "$tmp/xbox.out" \
    || fail "the adopted entry's flags reached one command twice:" "$tmp/xbox.out"
KAMA_ADOPT_SDK="$sdk" build xboxdll --cc "echo clang" "$tmp/app/kama.json" --shared --target XBOX -o "$tmp/out/xboxdll" \
    || fail "the adopted XBOX did not build a DLL:" "$tmp/xboxdll.err"
for f in "xboxdll.dll" "-Wl,/IMPLIB:"; do
    grep -qF -- "$f" "$tmp/xboxdll.out" || fail "the adopted XBOX's DLL line lacks \`$f\`:" "$tmp/xboxdll.out"
done

# An SDK this machine lacks is named, with the package whose target reads it.
( unset KAMA_ADOPT_SDK; refused unset '$env{KAMA_ADOPT_SDK}' --cc "echo clang" "$tmp/app/kama.json" --target XBOX -o "$tmp/out/u" )
grep -qF "adopted from \`plat\`" "$tmp/unset.err" || fail "the unset variable's refusal does not name the package:" "$tmp/unset.err"

# The console's triple with no adopted target builds nothing: not bare, and not as a target of the program's own.
refused bare "Adopt its target" --cc "echo clang" "$FIXTURE" --target x86_64-xbox-msvc -o "$tmp/out/b"
app '"XBOX": { "triple": "x86_64-xbox-msvc" }'
( KAMA_ADOPT_SDK="$sdk"; export KAMA_ADOPT_SDK
  refused own "Adopt its target" --cc "echo clang" "$tmp/app/kama.json" --target XBOX -o "$tmp/out/o" )
# A target of the program's own takes the package's entry of its name as any dependency's, `$env{…}` read the same way.
( unset KAMA_ADOPT_SDK
  refused ownunset "dependency \`plat\`'s target \`XBOX\` reads \`\$env{KAMA_ADOPT_SDK}\`" \
      --cc "echo clang" "$tmp/app/kama.json" --target XBOX -o "$tmp/out/ou" )
"$KAMA" check "$FIXTURE" --target x86_64-xbox-msvc > "$tmp/check.log" 2>&1 \
    || fail "kama check refused x86_64-xbox-msvc, which needs no toolchain to check:" "$tmp/check.log"

# Each malformed adoption, by name.
app '"XBOX": { "from": "nope" }'
refused nodep "is not one of this project's \`dependencies\`" --cc "echo clang" "$tmp/app/kama.json" --target XBOX -o "$tmp/out/n"
app '"PS5": { "from": "plat" }'
refused notarget "declares no target \`PS5\`" --cc "echo clang" "$tmp/app/kama.json" --target PS5 -o "$tmp/out/p"
app '"XBOX": { "from": "plat", "cc": "clang" }'
refused extrakey "takes \`from\`, \`default\` and \`packagerInputs\` alone" --cc "echo clang" "$tmp/app/kama.json" --target XBOX -o "$tmp/out/e"
app '"LOOSE": { "from": "plat" }'
refused loose "declares a relative path" --cc "echo clang" "$tmp/app/kama.json" --target LOOSE -o "$tmp/out/l"
app '"RELAY": { "from": "plat" }'
refused relay "in turn" --cc "echo clang" "$tmp/app/kama.json" --target RELAY -o "$tmp/out/r"

# `default` beside `from`, and a machine's kama.local.json over the adopted target, field by field: its `cc` is the
# compiler, and the package's flags stay.
app '"XBOX": { "from": "plat", "default": true }'
printf '{ "select": { "TARGET": { "XBOX": { "cc": "echo localcc" } } } }\n' > "$tmp/app/kama.local.json"
KAMA_ADOPT_SDK="$sdk" build local "$tmp/app/kama.json" -o "$tmp/out/local" || fail "the adopted default did not build:" "$tmp/local.err"
for f in "localcc" "-D_GAMING_XBOX"; do
    grep -qF -- "$f" "$tmp/local.out" || fail "kama.local.json over the adopted target lost \`$f\`:" "$tmp/local.out"
done

echo "check-target-adopt: OK (an adopted target builds once with its \$env{} expanded; the bare Xbox triple, a target of its own and five malformed adoptions refused by name)"
