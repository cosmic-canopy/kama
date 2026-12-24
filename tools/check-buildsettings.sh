#!/bin/sh
# check-buildsettings.sh — what a DEPENDENCY contributes to the C command line, and what it must not.
#
# `cflags`/`ldflags`/`link` used to be read only from the ROOT manifest. A dependency's copies were read
# nowhere at all — at build time a dep's kama.json was consulted for its `source`, its `name` and its
# `dependencies`, and for nothing else — so every consumer had to repeat the block and drift between the
# copies was silent. A two-package project carried it twice.
#
# Two halves, and the second is the one that would be missing from a guard written only for the fix:
# a rule that propagates EVERYTHING would pass every positive case here. So the negative half asserts
# that a dependency canNOT reach into the consumer's toolchain (`cc`, `sysroot`), canNOT impose
# `no-heap` (which changes what compiles, program-wide), and canNOT demand a `webgpu` SDK download.
#
# Everything uses a PATH dependency, so this guard needs no git, no curl and no sha256 — it has no SKIP
# leg, unlike check-packages.sh. `--cc echo` prints the fully assembled command line instead of running
# it, which is the instrument check-target.sh established.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
if [ ! -x "$KAMA" ]; then echo "check-buildsettings: $KAMA not built" >&2; exit 1; fi

fail=0
tmp=$(mktemp -d); trap 'kama_rm_tree "$tmp"' EXIT

ok()  { echo "  ok: $1"; }
bad() { echo "  FAIL: $1" >&2; fail=1; }

# A consumer project with N vendored path dependencies. The consumer's manifest comes in on stdin so
# each case can say something different about the root tier; every dep manifest is written by the case.
# The program imports each dependency, as a consumer does: a package's C is compiled only into a program
# that reaches the package (KR-437), so a consumer importing nothing would prove nothing about its C.
#
#   app <name> <dep>... <<'JSON' … JSON
app() {
    d="$tmp/$1"; shift
    kama_rm_tree "$d"; mkdir -p "$d/src"
    names=""
    for dep in "$@"; do
        mkdir -p "$d/vendor/$dep/src"
        printf 'export { %s_ping };\nfn int32 %s_ping() { return 1; }\n' "$dep" "$dep" > "$d/vendor/$dep/src/$dep.kama"
        names="$names${names:+, }$dep::${dep}_ping"
    done
    { [ -z "$names" ] || printf 'import { %s };\n' "$names"; printf 'fn uint8 main() { return 7; }\n'; } > "$d/src/app.kama"
    cat > "$d/kama.json"
}

# The assembled command line for a project, with the C compiler stubbed out. `pkg install` first: the
# dependency VIEW (`.kama/deps/<name>` -> the package) is what the build walks, and only install builds it.
cmdline() {
    d="$tmp/$1"
    if ! "$KAMA" pkg install "$d/kama.json" >"$tmp/o" 2>"$tmp/e"; then
        echo "__INSTALL_FAILED__"; cat "$tmp/e" >&2; return 0
    fi
    "$KAMA" build "$d/kama.json" --cc "echo CC:" -o "$d/app" 2>/dev/null || true
}

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a dependency's build settings reach the build"

app dep1 geo <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cflags": ["-DROOT_TIER"],
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/dep1/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "cflags": ["-DDEP_PROJECT_TIER"], "ldflags": ["-Wl,--dep-ld"], "link": ["m"],
  "select": { "TARGET": { "HOST": { "cflags": ["-DDEP_TARGET_TIER"] } } },
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline dep1)
for want in "-DDEP_PROJECT_TIER" "-DDEP_TARGET_TIER" "-Wl,--dep-ld" "-lm"; do
    if printf '%s' "$line" | grep -qF -- "$want"; then
        ok "a dependency's $want reaches the command line"
    else
        bad "a dependency's $want did not reach the command line"
        printf '%s\n' "$line" | sed 's/^/    /' >&2
    fi
done

# ORDER: dependencies contribute first, then the project, then the CLI. So a consumer can always have
# the last word over a dependency wherever the C compiler resolves a repeated flag last-wins — which is
# the whole reason the order is fixed rather than incidental.
order=$(printf '%s' "$line" | tr ' ' '\n' | grep -x -- '-DDEP_PROJECT_TIER\|-DDEP_TARGET_TIER\|-DROOT_TIER' | tr '\n' ' ')
case "$order" in
    "-DDEP_PROJECT_TIER -DDEP_TARGET_TIER -DROOT_TIER"*)
        ok "dependency flags come BEFORE the project's, so the project has the last word" ;;
    *)  bad "flag order is wrong; got: $order" ;;
esac

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: two dependencies naming the same library link it once"

# `link` is a NAME list, so a repeat is pure noise and two packages both wanting -lm is the ordinary
# case. (`cflags`/`ldflags` are deliberately NOT deduped: they are raw text where a repeat can be
# load-bearing, and where last-wins is the semantic.)
app dup geo phys <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "link": ["m"],
  "dependencies": { "geo": { "path": "./vendor/geo" }, "phys": { "path": "./vendor/phys" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
for dep in geo phys; do
    cat > "$tmp/dup/vendor/$dep/kama.json" <<JSON
{ "name": "$dep", "version": "1.0.0", "kind": "library", "source": "src", "link": ["m"],
  "modules": { ".": { "visibility": "public" } } }
JSON
done
line=$(cmdline dup)
n=$(printf '%s' "$line" | tr ' ' '\n' | grep -c -x -- '-lm' || true)
[ "$n" = "1" ] \
    && ok "three declarations of \`m\` link it once" \
    || { bad "expected one -lm, got $n"; printf '%s\n' "$line" | sed 's/^/    /' >&2; }

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a target's \`link\` replaces its OWN manifest's list, nobody else's"

# `link`-replace exists so a project can say "not that one, here" about ITS OWN list. If it were global,
# a dependency declaring select.TARGET.<T>.link would silently delete the consumer's -lm — i.e. adding a
# dependency could break your link. Resolution is therefore per-manifest, and only then concatenated.
app repl geo <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "link": ["m"],
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/repl/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "link": ["z"],
  "select": { "TARGET": { "HOST": { "link": ["curl"] } } },
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline repl)
if printf '%s' "$line" | grep -q -- '-lcurl' && printf '%s' "$line" | grep -qE -- '-lm( |$)' \
   && ! printf '%s' "$line" | grep -qE -- '-lz( |$)'; then
    ok "the dep's target \`link\` replaced the DEP's own list and left the consumer's alone"
else
    bad "per-manifest \`link\` replacement is wrong (want -lcurl and -lm, not -lz)"
    printf '%s\n' "$line" | sed 's/^/    /' >&2
fi

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a dependency canNOT redefine the consumer's build"

# The line is: does this say how the dependency's own code must be compiled, or does it redefine the
# consumer's build? `no-heap` changes what COMPILES, program-wide — a dependency must be able neither to
# impose it nor to lift it. Asserted with a program that genuinely allocates: under `--no-heap` the
# string concatenation below is refused by name, so if the key propagated this build would fail.
app noheap geo <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/noheap/src/app.kama" <<'KAMA'
fn uint8 main() {
    string a = "x";
    string b = a + "y";
    return cast<uint8>(cast<int32>(b.length()) + 5);   // 7
}
KAMA
cat > "$tmp/noheap/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "no-heap": true,
  "modules": { ".": { "visibility": "public" } } }
JSON
if "$KAMA" pkg install "$tmp/noheap/kama.json" >/dev/null 2>&1 \
   && "$KAMA" build "$tmp/noheap/kama.json" -o "$tmp/noheap/app" >"$tmp/o" 2>"$tmp/e"; then
    ok "a dependency's \`no-heap\` does not become the consumer's"
else
    bad "a dependency's \`no-heap\` reached the consumer's build"; head -2 "$tmp/e" >&2
fi
# ...and the control: the consumer saying it itself DOES refuse the same program, so the case above is
# not passing because the rule stopped working.
cat > "$tmp/noheap/kama.json" <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "no-heap": true,
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" build "$tmp/noheap/kama.json" -o "$tmp/noheap/app2" >"$tmp/o" 2>"$tmp/e"; then
    bad "the consumer's OWN \`no-heap\` no longer refuses a heap allocation — the case above proves nothing"
else
    ok "...while the consumer's own \`no-heap\` still refuses it (the case above is armed)"
fi

# `webgpu` selects an SDK and can hard-fail a build that has not fetched one. A dependency must not be
# able to make its consumer's build demand a download. Pointing KAMA_WGPU_DIR at nothing makes "the key
# reached the build" observable on any machine, which is the technique check-manifest.sh uses for the
# project-level key.
app wg geo <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/wg/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "webgpu": true,
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/wg/kama.json" >/dev/null 2>&1 || true
if KAMA_WGPU_DIR="$tmp/wg/nowhere" "$KAMA" build "$tmp/wg/kama.json" -o "$tmp/wg/app" >"$tmp/o" 2>"$tmp/e"; then
    ok "a dependency's \`webgpu\` does not make the consumer's build demand the SDK"
else
    bad "a dependency's \`webgpu\` reached the consumer's build"; head -2 "$tmp/e" >&2
fi

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a dependency's RELATIVE include path is refused, not propagated"

# It would resolve against the CONSUMER's working directory rather than against the dependency — so it
# either fails loudly or, worse, silently finds the consumer's own include/. The root's own relative
# paths are untouched: those are the consumer's business and have always been CWD-relative.
app relpath geo <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/relpath/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "cflags": ["-Iinclude"],
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/relpath/kama.json" >/dev/null 2>&1 || true
if "$KAMA" build "$tmp/relpath/kama.json" -o "$tmp/relpath/app" >"$tmp/o" 2>"$tmp/e"; then
    bad "a dependency's relative -I was accepted"
elif grep -qF 'relative path in its build flags' "$tmp/e" && grep -qF 'geo' "$tmp/e"; then
    ok "refused, naming the dependency and the flag"
else
    bad "refused, but the message does not name the problem"; head -3 "$tmp/e" >&2
fi
# ...while the same flag on the ROOT is the consumer's own business. A SEPARATE project, deliberately:
# the walk reads the materialized `.kama/deps` view rather than the manifest's declared list (that is
# what makes it transitive, and it is the same view the import path uses), so merely deleting the
# `dependencies` key above would leave the stale view — and the dep — still in play.
app relroot <<'JSON'
{ "name": "relroot", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cflags": ["-Iinclude"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/relroot/kama.json" -o "$tmp/relroot/app" >"$tmp/o" 2>"$tmp/e" \
    && ok "...while the same flag on the root project is accepted" \
    || { bad "a relative -I on the ROOT was refused"; head -2 "$tmp/e" >&2; }

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: \`csources\` compiles the C family by extension, each with its own flags and driver"

# The runnable end-to-end proofs are tests/csources_basic.d/, tests/csources_dep.d/,
# tests/csources_cxx.d/ and tests/csources_cxx_dep.d/ — they build the sources and call into them, on
# every leg. What lives here is the part an exit code cannot see: which flags and which DRIVER each
# command got, the refusals, where the object lands, and the collision two packages can cause.

# An extension outside the C family is refused by name, listing the four languages, rather than reaching
# the C compiler as whatever it guesses.
app hdr <<'JSON'
{ "name": "hdr", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/thing.h"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" build "$tmp/hdr/kama.json" -o "$tmp/hdr/app" >"$tmp/o" 2>"$tmp/e"; then
    bad "a .h in \`csources\` was accepted"
elif grep -qF '`.cpp`/`.cc`/`.cxx` (C++)' "$tmp/e" && grep -qF '`.mm` (Objective-C++)' "$tmp/e"; then
    ok "a non-C-family entry is refused, naming the languages csources compiles"
else
    bad "a .h entry was refused without saying why"; head -3 "$tmp/e" >&2
fi

# Fake drivers that print their own name, so the COMMAND is observable without compiling anything: each
# line of output is one command, starting with the driver that ran it. `cc`/`c++` is the pairing
# deriveCxxDriver reads from the name, and `mycc` is a C driver with no C++ spelling at all.
# ⚠️ A `#!/bin/sh` stub is not executable by kama on WINDOWS: the driver runs each command through
# `system()`, which is cmd.exe there, and cmd cannot run a shell script — every C++ case below failed with
# "is not recognized as an internal or external command" until this wrote a `.cmd` twin (measured 2026-09-17
# verifying the C++ csources work on Windows). cmd applies PATHEXT even to a full path, so the EXTENSIONLESS
# name the cases already pass keeps working, and nothing else in this file changes.
stub() {   # stub <dir> <name>
    printf '#!/bin/sh
echo "%s $*"
' "$2" > "$1/$2"; chmod +x "$1/$2"
    case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
        # It DELEGATES to the sh stub rather than echoing itself, so the output is byte-identical on
        # every platform: cmd's `%*` keeps the quotes kama wrote, where a shell strips them, and the
        # `-o <path>` match below is written for the stripped form.
        printf '@"%s" "%%~dp0%s" %%*\r\n' "$(cygpath -m "$(command -v sh)")" "$2" > "$1/$2.cmd" ;;
    esac
}
mkdir -p "$tmp/bin"
for d in x86-gcc x86-g++ mycc mycxx; do
    stub "$tmp/bin" "$d"
done

app langs <<'JSON'
{ "name": "langs", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/a.c", "csrc/a.cpp", "csrc/b.m", "csrc/c.mm"],
  "cflags": ["-DALL_TUS"], "cxxflags": ["-DCXX_ONLY"], "objcflags": ["-DOBJC_ONLY"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/langs/csrc"; for f in a.c a.cpp b.m c.mm; do : > "$tmp/langs/csrc/$f"; done
# `line <output>`: the one command that writes `$tmp/langs/<output>` — an object, or `app` for the link.
# The fake driver echoes its arguments after the shell has removed their quotes, hence the bare path.
# ⚠️ Match the path the way KAMA WRITES it, not the way this shell spells it: on msys2 `$tmp` is
# `/tmp/tmp.X` while the driver writes `C:/msys64/tmp/tmp.X`, so every one of these lookups came back
# empty there (measured 2026-09-17).
# And the link writes `app.exe` there: kama names a Windows program `.exe` on both ABIs since 0.9.1074.
tmpw="$tmp"; app=app
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) tmpw=$(cygpath -m "$tmp"); app='app\.exe' ;; esac
line() { grep -e " -o $tmpw/langs/$1\$" -e " -o $tmpw/langs/$1 " "$tmp/o" | head -1; }
# An object is written in the build's own directory, `.kama-cache/<binary>/` beside the output, cached or not (KR-586).
obj() { line ".kama-cache/app/$1"; }
# `--no-cache`: this case is about the per-language FLAGS, and it finds each command by the object path it writes, so
# every object must be compiled here, none reused. check-obj-cache.sh owns the cache's own behaviour.
if "$KAMA" build "$tmp/langs/kama.json" -j 2 --no-cache --cc "$tmp/bin/x86-gcc" -o "$tmp/langs/app" >"$tmp/o" 2>"$tmp/e"; then
    kc=$(obj app.o); c=$(obj csrc__self__a.c.o); cxx=$(obj csrc__self__a.cpp.o)
    m=$(obj csrc__self__b.m.o); mm=$(obj csrc__self__c.mm.o); ld=$(line "$app")
    case "$kc" in x86-gcc\ *-std=c11*) ok "kama's own C: the C driver, ISO c11" ;; *) bad "kama's own C command: $kc" ;; esac
    case "$c"  in x86-gcc\ *-std=gnu11*"-x c "*) ok "a .c entry: the C driver, gnu11, -x c" ;; *) bad "the .c command: $c" ;; esac
    case "$cxx" in x86-g++\ *-std=gnu++17*"-x c++ -DCXX_ONLY"*) ok "a .cpp entry: the derived C++ driver, gnu++17, cxxflags after -x c++" ;; *) bad "the .cpp command: $cxx" ;; esac
    case "$m"  in x86-gcc\ *-std=gnu11*"-x objective-c -DOBJC_ONLY"*) ok "a .m entry: the C driver, gnu11, objcflags" ;; *) bad "the .m command: $m" ;; esac
    case "$mm" in x86-g++\ *-std=gnu++17*"-x objective-c++ -DCXX_ONLY -DOBJC_ONLY"*) ok "a .mm entry: the C++ driver, both flag lists" ;; *) bad "the .mm command: $mm" ;; esac
    case "$ld" in x86-g++\ *) ok "a build holding C++ links with the C++ driver" ;; *) bad "the link command: $ld" ;; esac
    for cmdl in "$kc" "$c" "$m"; do
        case "$cmdl" in *CXX_ONLY*) bad "cxxflags reached a non-C++ TU: $cmdl" ;; esac
    done
    for cmdl in "$kc" "$c" "$cxx"; do
        case "$cmdl" in *OBJC_ONLY*) bad "objcflags reached a non-Objective-C TU: $cmdl" ;; esac
    done
    case "$cxx$mm" in *-Werror=incompatible-pointer-types*) bad "a C-only -Werror promotion reached a C++ TU" ;; *) ok "...and the C-only promotions stay off the C++ TUs" ;; esac
    # The folder a build runs in is on the quote path alone, for every language: on `-I`, a `VERSION` file there is C++'s
    # `<version>` on a file system that ignores case, and a `math.h` is C's `<math.h>` (KR-480).
    for cmdl in "$kc" "$c" "$cxx" "$m" "$mm"; do
        case "$cmdl" in *"-I. "*) bad "a TU puts the build's folder on -I: $cmdl" ;; *"-iquote . "*) ;; *) bad "a TU lost \`-iquote .\`: $cmdl" ;; esac
    done
    ok "...and every TU has the build's folder on \`-iquote\`, none on \`-I\`"
else
    bad "the four-language build failed"; head -3 "$tmp/e" >&2
fi

# The same sources minus the C++ ones: nothing links a C++ runtime, which is what keeps a headless
# server that shares a package with a C++ UI free of libstdc++.
sed 's/"csrc\/a.cpp", //; s/, "csrc\/c.mm"//' "$tmp/langs/kama.json" > "$tmp/langs/k2" && mv "$tmp/langs/k2" "$tmp/langs/kama.json"
if "$KAMA" build "$tmp/langs/kama.json" -j 2 --cc "$tmp/bin/x86-gcc" -o "$tmp/langs/app" >"$tmp/o" 2>"$tmp/e"; then
    grep -qF 'x86-g++' "$tmp/o" && bad "a build with no C++ entry used the C++ driver" \
        || ok "a build with no C++ entry never runs the C++ driver"
else
    bad "the C/Objective-C build failed"; head -3 "$tmp/e" >&2
fi

# A driver with no C++ spelling is refused BY NAME, pointing at both routes; `--cxx` is the route.
app nocxx <<'JSON'
{ "name": "nocxx", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/a.cpp"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/nocxx/csrc"; : > "$tmp/nocxx/csrc/a.cpp"
if "$KAMA" build "$tmp/nocxx/kama.json" --cc "$tmp/bin/mycc" -o "$tmp/nocxx/app" >"$tmp/o" 2>"$tmp/e"; then
    bad "a C++ build with an underivable --cc was accepted"
elif grep -qF 'no' "$tmp/e" && grep -qF -- '--cxx <compiler>' "$tmp/e"; then
    ok "a C++ build whose --cc has no C++ spelling is refused, naming --cxx"
else
    bad "the underivable-driver refusal did not say what to do"; head -3 "$tmp/e" >&2
fi
if "$KAMA" build "$tmp/nocxx/kama.json" --cc "$tmp/bin/mycc" --cxx "$tmp/bin/mycxx" -j 2 -o "$tmp/nocxx/app" >"$tmp/o" 2>"$tmp/e" \
   && grep -qF 'mycxx' "$tmp/o"; then
    ok "...and --cxx names it"
else
    bad "--cxx did not supply the C++ driver"; head -3 "$tmp/e" >&2
fi

# The derivation keeps a prefix, a version suffix and a subcommand: `clang-17` → `clang++-17`, a bare `cc`
# → `c++`, and the bundled `"…/zig" cc` → `"…/zig" c++` (zig takes the one-invocation path, so this also
# covers the link there).
for pair in "clang-17 clang++-17" "cc c++" "zig zig"; do
    set -- $pair
    mkdir -p "$tmp/drv"
    stub "$tmp/drv" "$1"; stub "$tmp/drv" "$2"
    if [ "$1" = zig ]; then drv="\"$tmp/drv/zig\" cc"; want="zig c++ "; label="zig cc"
    else drv="$tmp/drv/$1"; want="$2 "; label=$1; fi
    if "$KAMA" build "$tmp/nocxx/kama.json" --cc "$drv" -o "$tmp/nocxx/app" >"$tmp/o" 2>"$tmp/e" \
       && grep -q "^$want" "$tmp/o"; then
        ok "the C++ spelling of \`$label\` is derived: $want"
    else
        bad "the C++ driver was not derived from \`$1\` (want $want)"; head -3 "$tmp/o" "$tmp/e" >&2
    fi
    kama_rm_tree "$tmp/drv"
done

# A dependency's `cxxflags` is held to the same portability rule as its `cflags`.
app relcxx relpkg <<'JSON'
{ "name": "relcxx", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "relpkg": { "path": "./vendor/relpkg" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/relcxx/vendor/relpkg/kama.json" <<'JSON'
{ "name": "relpkg", "version": "1.0.0", "kind": "library", "source": "src", "cxxflags": ["-Iinclude"],
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/relcxx/kama.json" >/dev/null 2>&1 || true
"$KAMA" build "$tmp/relcxx/kama.json" -o "$tmp/relcxx/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "a dependency's relative -I in cxxflags was accepted" \
    || { grep -qF 'relative path in its build flags' "$tmp/e" \
         && ok "a dependency's relative -I in cxxflags is refused like one in cflags" \
         || { bad "a relative cxxflags path failed for the wrong reason"; head -2 "$tmp/e" >&2; }; }

app absol <<'JSON'
{ "name": "absol", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["/etc/shim.c"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/absol/kama.json" -o "$tmp/absol/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "an absolute \`csources\` path was accepted" \
    || { grep -qF 'relocatable' "$tmp/e" \
         && ok "an absolute path is refused — a manifest must stay relocatable" \
         || { bad "an absolute path was refused for the wrong reason"; head -2 "$tmp/e" >&2; }; }

app missing <<'JSON'
{ "name": "missing", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/nope.c"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/missing/kama.json" -o "$tmp/missing/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "a \`csources\` path that does not exist was accepted" \
    || { grep -qF 'does not exist' "$tmp/e" \
         && ok "a path that is not there is named by kama, not by the C compiler" \
         || { bad "a missing csource failed for the wrong reason"; head -2 "$tmp/e" >&2; }; }

# TWO PACKAGES SHIPPING `shim.c`. Without an owner prefix on the object name they write the same file —
# a silent overwrite, and a RACE under -j. A csource always compiles to its own object, on the per-TU
# path (`-j 2`) and on the one-invocation path alike (it cannot share kama's `-std=`), so both are built.
app twoshims geo phys <<'JSON'
{ "name": "twoshims", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" }, "phys": { "path": "./vendor/phys" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
for dep in geo phys; do
    mkdir -p "$tmp/twoshims/vendor/$dep/csrc"
    cat > "$tmp/twoshims/vendor/$dep/kama.json" <<JSON
{ "name": "$dep", "version": "1.0.0", "kind": "library", "source": "src", "csources": ["csrc/shim.c"],
  "modules": { ".": { "visibility": "public" } } }
JSON
    printf 'int kama_%s_shim(void) { return 1; }\n' "$dep" > "$tmp/twoshims/vendor/$dep/csrc/shim.c"
done
rc=0
"$KAMA" pkg install "$tmp/twoshims/kama.json" >/dev/null 2>&1 || rc=1
# ⚠️ A DIFFERENT `-o` PER PASS, because this loop builds and then RUNS the program twice. On Windows the
# image of a process that has just exited stays open for a while, so a second link over the SAME path
# dies with `ld: cannot open output file …/app.exe: Permission denied` — nothing to do with csources or
# with kama: `clang h.c -o h.exe`, run it, recompile, reproduces it 5 times in 6 on the same box.
# docs/platforms/windows.md states the remedy this now follows: give each build its own output path
# rather than retrying. The two passes are about `-j 2` vs `-j 1`, and they do not need to share a name.
for j in 2 1; do
    [ "$rc" = 0 ] && { "$KAMA" build "$tmp/twoshims/kama.json" -j $j -o "$tmp/twoshims/app-j$j" >"$tmp/o" 2>"$tmp/e" || rc=1; }
    # The program's own exit code is 7 by construction (see `app`), so only the BUILD is being judged here.
    [ "$rc" = 0 ] && { arc=0; "$tmp/twoshims/app-j$j" >/dev/null 2>&1 || arc=$?; [ "$arc" = 7 ] || rc=1; }
done
if [ "$rc" = 0 ]; then
    ok "two packages both shipping csrc/shim.c compile to different objects"
else
    bad "two packages shipping the same C file name collided"; head -3 "$tmp/e" >&2
fi

# The objects land in dirname(-o) and the user's .c is never touched: `tools/check-clean-tree.sh` holds
# the general rule, and this is the csources-shaped instance of it.
[ -f "$tmp/twoshims/vendor/geo/csrc/shim.o" ] || [ -f "$tmp/twoshims/vendor/geo/csrc/shim.c.o" ] \
    && bad "a csource's object was written beside the user's source" \
    || ok "...and neither object was written into the package that owns the source"

# OUTPUT=OBJECT is one translation unit by definition, and a csource is a second one. Refused by name
# rather than as clang's "cannot specify -o when generating multiple output files".
app objkind <<'JSON'
{ "name": "objkind", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/x.c"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/objkind/csrc"; printf 'int kama_objkind_x(void) { return 1; }\n' > "$tmp/objkind/csrc/x.c"
"$KAMA" build "$tmp/objkind/kama.json" --select OUTPUT=OBJECT -o "$tmp/objkind/app.o" >"$tmp/o" 2>"$tmp/e" \
    && bad "OUTPUT=OBJECT accepted a build with two translation units" \
    || { grep -qF 'single translation unit' "$tmp/e" \
         && ok "OUTPUT=OBJECT with a csource is refused by name, pointing at OUTPUT=STATIC" \
         || { bad "OUTPUT=OBJECT failed for the wrong reason"; head -2 "$tmp/e" >&2; }; }

# Kama's own C stays ISO `c11` beside a `gnu11` csource ON THE ONE-INVOCATION PATH. `-std=` is not
# positional, so one command holding both used to compile kama's C as GNU C — on zig, on wasm, and at
# `-j 1`. tests/csources_std_split.d/ proves it on every leg's DEFAULT path (per-TU natively, one
# invocation on wasm); these force the one-invocation path natively, where the fixture cannot reach.
split="$ROOT/tests/csources_std_split.d"
for how in "-j 1" "--cc zig-cc"; do
    set -- -j 1
    if [ "$how" = "--cc zig-cc" ]; then
        command -v zig >/dev/null 2>&1 || { echo "  skip: no zig on PATH for the \`$how\` leg"; continue; }
        set -- --cc "zig cc"
    fi
    arc=0
    if "$KAMA" build "$split/kama.json" "$@" -o "$tmp/split" >"$tmp/o" 2>"$tmp/e"; then
        "$tmp/split" >/dev/null 2>&1 || arc=$?
        [ "$arc" = 10 ] && ok "kama's C stays ISO and the csource GNU in one invocation ($how)" \
            || bad "one invocation compiled a TU in the wrong C mode ($how): exit $arc, want 10 (tens = kama's C is ISO, ones = the csource is ISO)"
    else
        bad "the std-split fixture failed to build ($how)"; head -3 "$tmp/e" >&2
    fi
done

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a \`csources\`/\`cincludes\` entry's \`compileFor\` is the @compileFor rule"

# The runnable proof is tests/csources_gated.d/ (one file per side of ARCH_WASM32, on every leg). Here: the
# refusals, and the two things an exit code cannot show — a DEPENDENCY's gate, and a declared select value.
gate() {   # gate <name> <csources JSON list> — a project with csrc/a.c and csrc/b.c present
    app "$1" <<JSON
{ "name": "$1", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": [$2],
  "select": { "AUDIO": { "NONE": { "default": true }, "MINI": {} } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
    mkdir -p "$tmp/$1/csrc"; : > "$tmp/$1/csrc/a.c"; : > "$tmp/$1/csrc/b.c"
}
gaterej() {   # gaterej <name> <want> <what>
    if "$KAMA" build "$tmp/$1/kama.json" --cc "echo CC:" -o "$tmp/$1/app" >"$tmp/o" 2>"$tmp/e"; then
        bad "$3 — accepted"
    elif grep -qF -- "$2" "$tmp/e"; then ok "$3"
    else bad "$3 — refused without \"$2\""; head -2 "$tmp/e" >&2; fi
}

gate gundecl '{ "path": "csrc/a.c", "compileFor": ["NOT_DECLARED"] }'
gaterej gundecl 'references undeclared flag `NOT_DECLARED`' "an undeclared flag in a gate is refused, as in @compileFor"
# ...and the same for the three RESERVED namespaces, which used to be a free pass here exactly as they
# were in a source gate (KR-69): any `OS_`/`ARCH_`/`ABI_` spelling validated, so a typo silently dropped
# the .c from every build. A name must be one some target kama knows can produce, and the message points
# at the nearest one. This is the third caller of kamaGateLitActive; the other two have xfail fixtures.
gate gcomp '{ "path": "csrc/a.c", "compileFor": ["OS_WINODWS"] }'
gaterej gcomp 'no target kama knows has `OS_WINODWS` (did you mean `OS_WINDOWS`?)' \
        "a misspelled triple component in a gate is refused, naming the nearest known one"
gate gstub '{ "path": "csrc/a.c", "compileFor": ["ARCH_RISCV64"] }'
gaterej gstub 'declare one under `select.TARGET`' \
        "a correctly spelled component no target has is refused, and says how to declare one"
gate gnever '{ "path": "csrc/a.c", "compileFor": ["DEBUG", "RELEASE"] }'
gaterej gnever 'can never be active' "a gate no configuration can activate is refused"
gate gkey '{ "path": "csrc/a.c", "compilefor": ["DEBUG"] }'
gaterej gkey 'unknown key `compilefor` in a `csources` entry' "a misspelled entry key names itself"
gate gshape '{ "path": "csrc/a.c", "compileFor": ["DEBUG || RELEASE"] }'
gaterej gshape 'is not one' "a gate literal that is not FLAG or !FLAG is refused"
gate gmissing '{ "path": "csrc/gone.c", "compileFor": ["!HOSTED"] }'
gaterej gmissing 'gated out of this build, and still refused' "a gated-OUT entry that does not exist is still refused"

# A declared select value is a flag like any other: the entry follows `--select`.
gate gsel '{ "path": "csrc/a.c", "compileFor": ["MINI"] }, { "path": "csrc/b.c", "compileFor": ["!MINI"] }'
"$KAMA" build "$tmp/gsel/kama.json" -j 2 --cc "echo CC:" -o "$tmp/gsel/app" >"$tmp/o" 2>"$tmp/e" || true
"$KAMA" build "$tmp/gsel/kama.json" -j 2 --cc "echo CC:" --select AUDIO=MINI -o "$tmp/gsel/app" >"$tmp/o2" 2>>"$tmp/e" || true
if grep -qF 'csrc/b.c' "$tmp/o" && ! grep -qF 'csrc/a.c' "$tmp/o" \
   && grep -qF 'csrc/a.c' "$tmp/o2" && ! grep -qF 'csrc/b.c' "$tmp/o2"; then
    ok "a gate on a declared select value follows --select"
else
    bad "a select-value gate did not pick its entry"; head -3 "$tmp/e" >&2
fi

# A DEPENDENCY's gate is judged against the consumer's build — the one it compiles into — for its
# csources and its cincludes alike.
app gdep gpkg <<'JSON'
{ "name": "gdep", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "gpkg": { "path": "./vendor/gpkg" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/gdep/vendor/gpkg/csrc" "$tmp/gdep/vendor/gpkg/inc_on" "$tmp/gdep/vendor/gpkg/inc_off"
: > "$tmp/gdep/vendor/gpkg/csrc/on.c"; : > "$tmp/gdep/vendor/gpkg/csrc/off.c"
cat > "$tmp/gdep/vendor/gpkg/kama.json" <<'JSON'
{ "name": "gpkg", "version": "1.0.0", "kind": "library", "source": "src",
  "csources":  [{ "path": "csrc/on.c", "compileFor": ["HOSTED"] }, { "path": "csrc/off.c", "compileFor": ["!HOSTED"] }],
  "cincludes": [{ "path": "inc_on", "compileFor": ["HOSTED"] }, { "path": "inc_off", "compileFor": ["!HOSTED"] }],
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline gdep)
if printf '%s' "$line" | grep -qF 'csrc/on.c' && ! printf '%s' "$line" | grep -qF 'csrc/off.c' \
   && printf '%s' "$line" | grep -qF 'inc_on' && ! printf '%s' "$line" | grep -qF 'inc_off'; then
    ok "a dependency's gated csources and cincludes follow the consumer's build"
else
    bad "a dependency's gates were not applied"; printf '%s\n' "$line" | sed 's/^/    /' | head -5 >&2
fi

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a dependency EDGE and a \`link\` entry take \`compileFor\` too (KR-144)"

# A dependency gated by a FACT: its C — sources, libraries — reaches only a build its gate admits, judged by
# the same rule. It stays installed either way (the lock does not change by platform). `HOSTED` holds on this
# host, so `!HOSTED` is the gated-out half; a link entry the same way, by a fact rather than a target NAME.
gedge() {   # gedge <name> <edge gate JSON>
    app "$1" gnat <<JSON
{ "name": "$1", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "gnat": { "path": "./vendor/gnat", "compileFor": $2 } },
  "link": ["kr144root", { "name": "kr144on", "compileFor": ["HOSTED"] }, { "name": "kr144off", "compileFor": ["!HOSTED"] }],
  "modules": { ".": { "visibility": "internal" } } }
JSON
    mkdir -p "$tmp/$1/vendor/gnat/csrc"; : > "$tmp/$1/vendor/gnat/csrc/nat.c"
    cat > "$tmp/$1/vendor/gnat/kama.json" <<'JSON'
{ "name": "gnat", "version": "1.0.0", "kind": "library", "source": "src", "csources": ["csrc/nat.c"],
  "link": ["kr144dep"], "select": { "GNATMODE": { "ON": { "default": true, "cflags": ["-DKR446_SEL"] } } },
  "modules": { ".": { "visibility": "public" } } }
JSON
}
gedge gein '["HOSTED"]'
line=$(cmdline gein)
if printf '%s' "$line" | grep -qF 'csrc/nat.c' && printf '%s' "$line" | grep -qF -- '-lkr144dep' \
   && printf '%s' "$line" | grep -qF -- '-lkr144on' && ! printf '%s' "$line" | grep -qF -- '-lkr144off' \
   && printf '%s' "$line" | grep -qF -- '-lkr144root'; then
    ok "an active dependency edge compiles and links its C; a gated \`link\` entry follows its fact"
else
    bad "an active edge or a gated link entry was not applied"; printf '%s\n' "$line" | sed 's/^/    /' | head -5 >&2
fi
gedge geout '["!HOSTED"]'
line=$(cmdline geout)
if ! printf '%s' "$line" | grep -qF 'csrc/nat.c' && ! printf '%s' "$line" | grep -qF -- '-lkr144dep' \
   && [ -d "$tmp/geout/.kama/deps/gnat" ]; then
    ok "a gated-out dependency adds no C to the build, and still installs"
else
    bad "a gated-out dependency still reached the C command line, or did not install"; printf '%s\n' "$line" | sed 's/^/    /' | head -5 >&2
fi
# ...nor its `select` group's flags. The group joins the build before the edges are judged, so the default value of a
# gated-out package once put its flags on every compile line (KR-446); an active one's still do.
printf '%s' "$line" | grep -qF -- '-DKR446_SEL' \
    && bad "a gated-out dependency's select value still added its flags" \
    || ok "...nor its select value's flags"
cmdline gein | grep -qF -- '-DKR446_SEL' \
    && ok "...which an active edge's package does add" \
    || bad "an active dependency's select value added no flags"
# The two Windows ABIs by their facts (KR-462 decision 9): a DLL's import library is `x.dll.lib` to `link.exe` and is
# found by `-lx` under GNU ld, so a package names each for the ABI that reads it. `ABI_GNU` alone holds for glibc Linux
# too, so the mingw entry states `OS_WINDOWS` with it. Resolved per triple through the stubbed compiler.
app gabi <<'JSON'
{ "name": "gabi", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "link": [{ "name": "kr462dll.dll", "compileFor": ["ABI_MSVC"] }, { "name": "kr462dll", "compileFor": ["OS_WINDOWS", "ABI_GNU"] }],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" pkg install "$tmp/gabi/kama.json" >"$tmp/o" 2>"$tmp/e" || { bad "gabi did not install"; cat "$tmp/e" >&2; }
for spec in "x86_64-windows-msvc -lkr462dll.dll" "x86_64-windows-gnu -lkr462dll" "x86_64-linux-gnu -"; do
    set -- $spec
    line=$("$KAMA" build "$tmp/gabi/kama.json" --cc "echo CC:" --target "$1" -o "$tmp/gabi/app_$1" 2>"$tmp/e" || true)
    got=$(printf '%s' "$line" | tr ' ' '\n' | tr -d '"' | grep -E '^-lkr462' | tr '\n' ' ')
    if [ "$got" = "${2%-} " ] || { [ "$2" = - ] && [ -z "$got" ]; }; then
        ok "an ABI-gated \`link\` entry resolves on $1 (${got:-none})"
    else
        bad "an ABI-gated \`link\` entry on $1 linked '${got}', not '$2'"; head -3 "$tmp/e" >&2
    fi
done
# Closed like every other manifest object: a key a dependency entry does not take, or a known key of the wrong
# shape, used to be skipped — `"compileFor"` itself was accepted and ignored before this.
depkey() {   # depkey <name> <entry JSON> <want> <what>
    app "$1" <<JSON
{ "name": "$1", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "x": $2 }, "modules": { ".": { "visibility": "internal" } } }
JSON
    if "$KAMA" check "$tmp/$1/kama.json" >"$tmp/o" 2>"$tmp/e"; then bad "$4 — accepted"
    elif grep -qF -- "$3" "$tmp/e"; then ok "$4"
    else bad "$4 — refused without \"$3\""; head -2 "$tmp/e" >&2; fi
}
depkey dkbogus '{ "path": "./vendor/x", "bogus": 1 }' 'unknown key `bogus` in dependency' "an unknown dependency key is refused"
depkey dkshape '{ "path": 1 }' '`path` in dependency' "a dependency key of the wrong shape is refused"
depkey dkgate '{ "path": "./vendor/x", "compileFor": ["OS_WINODWS"] }' 'did you mean `OS_WINDOWS`' \
       "a dependency gate is judged by the @compileFor rule"

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a build-flag entry takes \`compileFor\` too, judged where it sits"

# The fourth list a fact gates, after `csources`, `link` and a dependency edge: a platform layer that needs
# `-L/opt/homebrew/lib` or `-Wl,-framework,Cocoa` on macOS alone says so by the FACT, which a `select.TARGET` arm
# cannot — it matches how the build was spelled, and a plain host build on a Mac spells none. A gated-out
# argument leaves the line; the rest keep the order they were written in, in every list and in a select value.
app gflags <<'JSON'
{ "name": "gflags", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cflags":  ["-DKRGF_A", { "flag": "-DKRGF_ON", "compileFor": ["HOSTED"] },
              { "flag": "-DKRGF_OFF", "compileFor": ["!HOSTED"] }, "-DKRGF_Z"],
  "ldflags": [{ "flag": "-DKRGF_LD_ON", "compileFor": ["HOSTED"] }, { "flag": "-DKRGF_LD_OFF", "compileFor": ["!HOSTED"] }],
  "select": { "BUILD_TYPE": { "GF": { "inherits": "DEBUG",
      "cflags": [{ "flag": "-DKRGF_SEL_ON", "compileFor": ["HOSTED"] }, { "flag": "-DKRGF_SEL_OFF", "compileFor": ["!HOSTED"] }] } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/gflags/kama.json" --cc "echo CC:" --select BUILD_TYPE=GF -o "$tmp/gflags/app" >"$tmp/o" 2>"$tmp/e" || true
order=$(grep -o -- '-DKRGF_[A-Z_]*' "$tmp/o" | head -4 | tr '\n' ' ')
if [ "$order" = "-DKRGF_A -DKRGF_ON -DKRGF_Z -DKRGF_SEL_ON " ] && grep -qF -- '-DKRGF_LD_ON' "$tmp/o" \
   && ! grep -qF -- '_OFF' "$tmp/o"; then
    ok "a gated flag reaches the line only where its fact holds, in the order it was written"
else
    bad "gated flags misapplied: '$order'"; head -3 "$tmp/o" >&2; head -3 "$tmp/e" >&2
fi
flagrej() {   # flagrej <name> <cflags entry JSON> <want> <what>
    app "$1" <<JSON
{ "name": "$1", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cflags": [$2], "modules": { ".": { "visibility": "internal" } } }
JSON
    if "$KAMA" build "$tmp/$1/kama.json" --cc "echo CC:" -o "$tmp/$1/app" >"$tmp/o" 2>"$tmp/e"; then bad "$4 — accepted"
    elif grep -qF -- "$3" "$tmp/e"; then ok "$4"
    else bad "$4 — refused without \"$3\""; head -2 "$tmp/e" >&2; fi
}
flagrej gftypo '{ "flag": "-DX", "compileFor": ["OS_WINODWS"] }' 'did you mean `OS_WINDOWS`' \
        "a flag's gate is judged by the @compileFor rule"
flagrej gfkey '{ "flags": "-DX" }' 'unknown key `flags` in a `cflags` entry' "a flag entry is closed like every manifest object"
flagrej gfbare '{ "compileFor": ["HOSTED"] }' 'needs `flag`' "a flag entry without its argument is refused"
flagrej gfesc '{ "flag": "-DX=\\\"h.h\\\"", "compileFor": ["HOSTED"] }' 'escapes a character for a shell' \
        "a gated flag keeps the one-argument rule"

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a select value carries build flags — a sanitizer build is a build type (KR-145)"

# `ASAN2` inherits `ASAN` inherits `DEBUG`: its flags are its bases' first, then its own, after the project's,
# on the compile line and (ldflags) the link line. One build type of ANY target, chosen with --select.
app selfl <<'JSON'
{ "name": "selfl", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cflags": ["-DKR145_PROJ"],
  "select": { "BUILD_TYPE": {
      "ASAN":  { "inherits": "DEBUG", "cflags": ["-DKR145_ASAN"], "ldflags": ["-DKR145_ASAN_LD"] },
      "ASAN2": { "inherits": "ASAN",  "cflags": ["-DKR145_ASAN2"] } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/selfl/kama.json" --cc "echo CC:" --select BUILD_TYPE=ASAN2 -o "$tmp/selfl/app" >"$tmp/o" 2>"$tmp/e" || true
order=$(grep -o -- '-DKR145_[A-Z0-9_]*' "$tmp/o" | head -3 | tr '\n' ' ')
if [ "$order" = "-DKR145_PROJ -DKR145_ASAN -DKR145_ASAN2 " ] && grep -qF -- '-DKR145_ASAN_LD' "$tmp/o"; then
    ok "a select value's flags follow the project's, base first along \`inherits\`, and its ldflags reach the link"
else
    bad "select-value flags missing or out of order: '$order'"; head -3 "$tmp/o" >&2
fi
"$KAMA" build "$tmp/selfl/kama.json" --cc "echo CC:" -o "$tmp/selfl/app" >"$tmp/o" 2>"$tmp/e" || true
grep -qF -- '-DKR145_ASAN' "$tmp/o" && bad "a select value's flags reached a build that did not choose it" \
                                    || ok "an unchosen select value adds nothing"
# A TARGET entry that cannot resolve is refused by `kama check` too, which never selects it — not only by the
# `kama build --target` that does.
app notrip <<'JSON'
{ "name": "notrip", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "select": { "TARGET": { "WEIRD": { "cflags": ["-DX"] } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" check "$tmp/notrip/kama.json" >"$tmp/o" 2>"$tmp/e"; then bad "kama check accepted a target entry with no triple"
elif grep -qF "declares no \`triple\`" "$tmp/e"; then ok "kama check refuses a target entry that has no triple and is no built-in"
else bad "the triple-less target was refused for the wrong reason"; head -2 "$tmp/e" >&2; fi

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: \`cincludes\` puts a package's include tree on the path, under the path rules"

# The runnable proof is tests/cincludes_dep.d/: a dependency whose header lives in include/, not beside
# its .c, reached by both the C and the kama extern. What lives here is the refusals — the same three
# every file-naming key shares — and that a directory which is not there is named by kama.
app incabs <<'JSON'
{ "name": "incabs", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cincludes": ["/usr/include"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/incabs/kama.json" -o "$tmp/incabs/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "an absolute \`cincludes\` path was accepted" \
    || { grep -qF 'relocatable' "$tmp/e" \
         && ok "an absolute include dir is refused — a manifest must stay relocatable" \
         || { bad "an absolute include dir was refused for the wrong reason"; head -2 "$tmp/e" >&2; }; }

app incdot <<'JSON'
{ "name": "incdot", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cincludes": ["../include"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/incdot/kama.json" -o "$tmp/incdot/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "a \`cincludes\` path escaping with .. was accepted" \
    || { grep -qF 'escapes the project' "$tmp/e" \
         && ok "an include dir escaping the package with .. is refused" \
         || { bad "the .. include dir was refused for the wrong reason"; head -2 "$tmp/e" >&2; }; }

app incmiss <<'JSON'
{ "name": "incmiss", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cincludes": ["include"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/incmiss/kama.json" -o "$tmp/incmiss/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "a \`cincludes\` directory that does not exist was accepted" \
    || { grep -qF 'is not a directory' "$tmp/e" \
         && ok "a directory that is not there is named by kama, not by a missing header three steps later" \
         || { bad "a missing include dir failed for the wrong reason"; head -2 "$tmp/e" >&2; }; }

# A non-array is refused by shape, like every other list key.
app incshape <<'JSON'
{ "name": "incshape", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "cincludes": "include",
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/incshape/kama.json" -o "$tmp/incshape/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "a string \`cincludes\` was accepted" \
    || ok "\`cincludes\` must be an array"

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: \`emSettings\` MERGES with kama's own, instead of losing to them"

# The defect: emcc is LAST-WINS on a repeated `-s`, and kama emitted its own
# `-sEXPORTED_RUNTIME_METHODS=UTF8ToString,HEAPU8` AFTER the project's `cflags` — so the only way a
# project could say this at all was also the way it silently lost. Now the key is structured, kama's
# settings declare their own kind, and a LIST unions.
#
# These are command-line facts an exit code cannot see, and a wasm-only fixture does not fit
# run_tests.sh's every-leg model — so they live here rather than in tests/.
emline() {
    "$KAMA" build "$tmp/$1/kama.json" --target wasm --cc "echo emcc" -o "$tmp/$1/app.html" 2>/dev/null || true
}

app emmerge <<'JSON'
{ "name": "emmerge", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "emSettings": { "EXPORTED_RUNTIME_METHODS": ["ccall"], "STACK_SIZE": "4MB",
                  "ALLOW_MEMORY_GROWTH": false },
  "modules": { ".": { "visibility": "internal" } } }
JSON
# The program has to reach std::net::web, because that is what makes kama emit the two runtime methods
# its JS glue needs — the setting there is nothing to union WITH otherwise, and the case would pass
# while testing nothing.
cat > "$tmp/emmerge/src/app.kama" <<'KAMA'
import { std::net::web::WsConnection };

fn uint8 main() { return 7; }
KAMA
line=$(emline emmerge)
printf '%s' "$line" | grep -qF -- "-sEXPORTED_RUNTIME_METHODS=UTF8ToString,HEAPU8,ccall" \
    && ok "a list setting UNIONS: the stdlib's names survive and the project's is added" \
    || { bad "the project's EXPORTED_RUNTIME_METHODS did not merge with kama's"
         printf '%s\n' "$line" | tr ' ' '\n' | grep -- '-s' | sed 's/^/    /' >&2; }
printf '%s' "$line" | grep -qF -- "-sSTACK_SIZE=4MB" \
    && ok "a string scalar reaches the command line verbatim" \
    || bad "a string scalar did not reach the command line"
# `false`, against kama's own `=1` (KR-554): a boolean that matched kama's default would pass with the project's value lost.
printf '%s' "$line" | grep -qF -- "-sALLOW_MEMORY_GROWTH=0" && ! printf '%s' "$line" | grep -qF -- "-sALLOW_MEMORY_GROWTH=1" \
    && ok "a boolean renders as =0, and wins over kama's own =1" \
    || bad "a boolean setting did not render, or kama's own growth beat the project's"
# ...and every -s is in the LINK tail, after the inputs, because that is what it is. (Before this they
# sat among the compile flags, which is exactly how the collision above went unnoticed.)
#
# ⚠️ Matched on a quote-STRIPPED copy. kama quotes every input path, and `--cc "echo emcc"` — the
# instrument that makes this line readable at all — goes through the platform's system(): /bin/sh strips
# those quotes before `echo` sees them, cmd.exe does not. So the same correct ordering reads `…app.c `
# on POSIX and `…app.c" ` on Windows, and a pattern written against one reports the OTHER as "the
# setting is still among the compile flags". The order is what is under test; the quoting is the
# instrument's.
case "$(printf '%s' "$line" | tr -d '"')" in
    *".c "*"-sEXIT_RUNTIME"*) ok "the settings are emitted in the link tail, after the inputs" ;;
    *) bad "an -s setting is still emitted among the compile flags" ;;
esac
# KR-490: emcc writes its .js and .html in the HOST's line ending unless told, so a Windows build's were CRLF and one
# program differed by host. The flag goes on every host, so a Linux leg holds a Windows-only output down.
printf '%s' "$line" | grep -qF -- "--output-eol linux" \
    && ok "the link asks emcc for LF outputs on every host" \
    || bad "the link passes emcc no \`--output-eol linux\`, so a Windows build's .js and .html end their lines in CRLF"

# The project beats kama's own default for a scalar.
app emscalar <<'JSON'
{ "name": "emscalar", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "emSettings": { "EXIT_RUNTIME": 0 },
  "modules": { ".": { "visibility": "internal" } } }
JSON
line=$(emline emscalar)
printf '%s' "$line" | grep -qF -- "-sEXIT_RUNTIME=0" && ! printf '%s' "$line" | grep -qF -- "-sEXIT_RUNTIME=1" \
    && ok "the project overrides one of kama's own scalars" \
    || { bad "the project could not override -sEXIT_RUNTIME"; printf '%s\n' "$line" | sed 's/^/    /' >&2; }

# A setting reaches emcc as the manifest wrote it, whatever the host's shell makes of its characters: a JS library
# symbol is spelled `$name`, and `sh` used to read these two as empty variables, so emcc got `=,` on Linux and macOS.
app emdollar <<'JSON'
{ "name": "emdollar", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "emSettings": { "DEFAULT_LIBRARY_FUNCS_TO_INCLUDE": ["$addRunDependency", "$removeRunDependency"] },
  "modules": { ".": { "visibility": "internal" } } }
JSON
line=$(emline emdollar)
printf '%s' "$line" | grep -qF -- '-sDEFAULT_LIBRARY_FUNCS_TO_INCLUDE=$addRunDependency,$removeRunDependency' \
    && ok "a setting's \`\$\` reaches emcc as written" \
    || { bad "a setting's \`\$name\` did not reach emcc as written"; printf '%s\n' "$line" | tr ' ' '\n' | grep -- '-s' | sed 's/^/    /' >&2; }

# TWO DEPENDENCIES disagreeing on one scalar is refused by name. Picking the alphabetically-later
# package would be a silent answer to a question only the consumer can settle.
app emconf geo phys <<'JSON'
{ "name": "emconf", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" }, "phys": { "path": "./vendor/phys" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/emconf/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "emSettings": { "STACK_SIZE": "4MB" }, "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$tmp/emconf/vendor/phys/kama.json" <<'JSON'
{ "name": "phys", "version": "1.0.0", "kind": "library", "source": "src",
  "emSettings": { "STACK_SIZE": "16MB" }, "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/emconf/kama.json" >/dev/null 2>&1 || true
if "$KAMA" build "$tmp/emconf/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emconf/app.html" \
        >"$tmp/o" 2>"$tmp/e"; then
    bad "two dependencies disagreeing on a scalar setting was resolved silently"
elif grep -qF 'geo' "$tmp/e" && grep -qF 'phys' "$tmp/e" && grep -qF 'STACK_SIZE' "$tmp/e"; then
    ok "two dependencies disagreeing is refused, naming both and the setting"
else
    bad "the conflict was refused without naming both"; head -3 "$tmp/e" >&2
fi
# ...and the project stating it settles the question, with no error.
cat > "$tmp/emconf/kama.json" <<'JSON'
{ "name": "emconf", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "emSettings": { "STACK_SIZE": "8MB" },
  "dependencies": { "geo": { "path": "./vendor/geo" }, "phys": { "path": "./vendor/phys" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
line=$(emline emconf)
printf '%s' "$line" | grep -qF -- "-sSTACK_SIZE=8MB" \
    && ok "...and the project stating it settles the conflict" \
    || { bad "the project's value did not settle the dependency conflict"; printf '%s\n' "$line" | sed 's/^/    /' >&2; }

# A dependency's `EXPORTED_FUNCTIONS` keeps the program's `main` (KR-488). emcc exports `_main` by itself only while no
# list is given, so up to `0.9.1103` one library naming its own entry points built a program whose `main` never ran,
# with only emcc's `-Wunused-main` to say so. kama lists `_main` first; a list unions after it.
app emmain geo <<'JSON'
{ "name": "emmain", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/emmain/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "emSettings": { "EXPORTED_FUNCTIONS": ["_malloc"] }, "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/emmain/kama.json" >/dev/null 2>&1 || true
line=$(emline emmain)
printf '%s' "$line" | grep -qF -- "-sEXPORTED_FUNCTIONS=_main,_malloc" \
    && ok "a dependency's EXPORTED_FUNCTIONS keeps \`_main\`, so the program's \`main\` runs" \
    || { bad "a dependency's EXPORTED_FUNCTIONS dropped \`_main\`"; printf '%s\n' "$line" | tr ' ' '\n' | grep -- '-s' | sed 's/^/    /' >&2; }
# ...and a single value, which kama could not add `_main` to, is refused, naming who wrote it.
cat > "$tmp/emmain/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "emSettings": { "EXPORTED_FUNCTIONS": "_malloc" }, "modules": { ".": { "visibility": "public" } } }
JSON
if "$KAMA" build "$tmp/emmain/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emmain/app.html" >"$tmp/o" 2>"$tmp/e"; then
    bad "a single-value EXPORTED_FUNCTIONS was accepted, and with it a program whose \`main\` never runs"
elif grep -qF 'EXPORTED_FUNCTIONS' "$tmp/e" && grep -qF 'dependency `geo`' "$tmp/e"; then
    ok "a single-value EXPORTED_FUNCTIONS is refused, naming the dependency"
else
    bad "a single-value EXPORTED_FUNCTIONS was refused without naming the dependency"; head -3 "$tmp/e" >&2
fi

# `jsLibraries` is a plain append list — emcc accumulates `--js-library`, so there is no collision to
# resolve. A dependency's reaches the build for the same reason its `csources` does: a package that
# binds a browser API ships the glue that binds it.
app jslib geo <<'JSON'
{ "name": "jslib", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "jsLibraries": ["js/own.js"],
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/jslib/js" "$tmp/jslib/vendor/geo/js"
printf 'mergeInto(LibraryManager.library, {});\n' > "$tmp/jslib/js/own.js"
printf 'mergeInto(LibraryManager.library, {});\n' > "$tmp/jslib/vendor/geo/js/dep.js"
cat > "$tmp/jslib/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "jsLibraries": ["js/dep.js"],
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/jslib/kama.json" >/dev/null 2>&1 || true
line=$(emline jslib)
if printf '%s' "$line" | grep -qF -- "own.js" && printf '%s' "$line" | grep -qF -- "dep.js"; then
    ok "both the project's and a dependency's \`jsLibraries\` reach the link"
else
    bad "a \`jsLibraries\` entry did not reach the link"; printf '%s\n' "$line" | sed 's/^/    /' >&2
fi
"$KAMA" build "$tmp/jslib/kama.json" -o "$tmp/jslib/app" >"$tmp/o" 2>"$tmp/e" \
    && ok "...and they are inert on a native build" \
    || { bad "jsLibraries broke a native build"; head -2 "$tmp/e" >&2; }

# emcc's other FILE inputs (KR-161). As raw `ldflags` they reached the link verbatim and the link runs where
# the build was started, so `--shell-file web/shell.html` built only from the manifest's own directory. The
# structured keys resolve against the declaring manifest, like `jsLibraries`; built here from `/`. An entry
# without `@dst` keeps the place its relative spelling gave it in the virtual filesystem.
app emfiles geo <<'JSON'
{ "name": "emfiles", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "shellFile": "web/shell.html", "embedFiles": ["assets"], "preloadFiles": ["data/level.bin@/levels/1.bin"],
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/emfiles/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "embedFiles": ["fonts"],
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/emfiles/kama.json" >/dev/null 2>&1 || true
line=$(cd / && "$KAMA" build "$tmp/emfiles/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emfiles/app.html" 2>/dev/null || true)
# A dependency's path runs through its view link, `.kama/deps/geo`, as `csources` do. Matched quote-stripped and
# native-spelled: cmd.exe's `echo` keeps the quotes (see the link-tail case above), and kama writes the path it
# was given as Windows spells it, `D:/…/tmp/…`, where this shell spells `$tmp` as `/tmp/…`.
line=$(printf '%s' "$line" | tr -d '"')
efd="$(kama_native_path "$tmp")/emfiles"
emok=1
for want in "--shell-file $efd/web/shell.html" "--embed-file $efd/assets@/assets" \
            "--preload-file $efd/data/level.bin@/levels/1.bin" "--embed-file $efd/.kama/deps/geo/fonts@/fonts"; do
    printf '%s' "$line" | grep -qF -- "$want" \
        || { emok=0; bad "the link line lacks $want, built from /"; printf '%s\n' "$line" | sed 's/^/    /' >&2; }
done
[ "$emok" = 1 ] \
    && ok "\`shellFile\`, \`embedFiles\` and \`preloadFiles\` resolve against their manifest, a dependency's too"
# A scoped dependency is held at its full name (`.kama/deps/@acme/geo`, KR-291), and emcc splits `src@dst` at the
# first `@`, reading `@@` as a literal one — so the `@` in the path is doubled.
sed 's/"geo": { "path"/"@acme\/geo": { "path"/' "$tmp/emfiles/kama.json" > "$tmp/emfiles/k2" && mv "$tmp/emfiles/k2" "$tmp/emfiles/kama.json"
sed 's/"name": "geo"/"name": "@acme\/geo"/' "$tmp/emfiles/vendor/geo/kama.json" > "$tmp/emfiles/k2" && mv "$tmp/emfiles/k2" "$tmp/emfiles/vendor/geo/kama.json"
"$KAMA" pkg install "$tmp/emfiles/kama.json" >/dev/null 2>&1 || true
line=$(cd / && "$KAMA" build "$tmp/emfiles/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emfiles/app.html" 2>/dev/null || true)
line=$(printf '%s' "$line" | tr -d '"')
printf '%s' "$line" | grep -qF -- "--embed-file $efd/.kama/deps/@@acme/geo/fonts@/fonts" \
    && ok "...and a scoped dependency's path doubles its \`@\`, which emcc reads as a literal one" \
    || { bad "a scoped dependency's embedFiles path does not escape its \`@\`"; printf '%s\n' "$line" | sed 's/^/    /' >&2; }
sed 's/"@acme\/geo": { "path"/"geo": { "path"/' "$tmp/emfiles/kama.json" > "$tmp/emfiles/k2" && mv "$tmp/emfiles/k2" "$tmp/emfiles/kama.json"
sed 's/"name": "@acme\/geo"/"name": "geo"/' "$tmp/emfiles/vendor/geo/kama.json" > "$tmp/emfiles/k2" && mv "$tmp/emfiles/k2" "$tmp/emfiles/vendor/geo/kama.json"
"$KAMA" pkg install "$tmp/emfiles/kama.json" >/dev/null 2>&1 || true
# A dependency may pack files, never choose the page.
cat > "$tmp/emfiles/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "shellFile": "page.html",
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" build "$tmp/emfiles/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emfiles/app.html" >"$tmp/o" 2>"$tmp/e" \
    && bad "a dependency's \`shellFile\` was accepted" \
    || { grep -qF 'the page a program runs in is the project' "$tmp/e" \
         && ok "...and a dependency naming a \`shellFile\` is refused" \
         || { bad "a dependency's shellFile was refused for the wrong reason"; head -3 "$tmp/e" >&2; }; }
# A dependency's raw relative emcc file flag names the key that replaces it.
cat > "$tmp/emfiles/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "ldflags": ["--embed-file", "fonts"],
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" build "$tmp/emfiles/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emfiles/app.html" >"$tmp/o" 2>"$tmp/e" \
    && bad "a dependency's relative \`--embed-file\` was accepted" \
    || { grep -qF 'Name it with the `embedFiles` key' "$tmp/e" \
         && ok "...and a dependency's relative \`--embed-file\` in \`ldflags\` is refused, naming \`embedFiles\`" \
         || { bad "a dependency's relative --embed-file was refused for the wrong reason"; head -3 "$tmp/e" >&2; }; }
# A target entry takes what a project takes (KR-162): a wasm configuration is a target, and refusing
# `jsLibraries`/`emSettings` there ("unknown key in the target") left no structured way to give one
# configuration its own glue. Lists append after the project's, like `ldflags`; the target has the last word on
# an `emSettings` scalar and on `shellFile`; an `emSettings` list unions.
app emtgt geo <<'JSON'
{ "name": "emtgt", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "jsLibraries": ["js/own.js"], "shellFile": "web/default.html",
  "emSettings": { "STACK_SIZE": "4MB", "EXPORTED_RUNTIME_METHODS": ["ccall"] },
  "select": { "TARGET": { "WEB": { "triple": "wasm32-emscripten-none", "jsLibraries": ["js/web.js"],
      "shellFile": "web/page.html", "preloadFiles": ["levels"],
      "emSettings": { "STACK_SIZE": "8MB", "EXPORTED_RUNTIME_METHODS": ["cwrap"] } } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
# …and a dependency's own `WEB` arm contributes, as its `ldflags` would.
cat > "$tmp/emtgt/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "select": { "TARGET": { "WEB": { "triple": "wasm32-emscripten-none", "jsLibraries": ["js/geoweb.js"] } } },
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/emtgt/kama.json" >/dev/null 2>&1 || true
line=$("$KAMA" build "$tmp/emtgt/kama.json" --target WEB --cc "echo emcc" -o "$tmp/emtgt/app.html" 2>"$tmp/e" || true)
line=$(printf '%s' "$line" | tr -d '"')   # quote-stripped and native-spelled, as in the case above
etd="$(kama_native_path "$tmp")/emtgt"
tok=1
printf '%s' "$line" | grep -qF -- "geo/js/geoweb.js" || { tok=0; bad "a dependency's target \`jsLibraries\` did not reach the link"; }
printf '%s' "$line" | grep -qE -- "own\.js.*web\.js" || { tok=0; bad "a target's \`jsLibraries\` did not follow the project's"; }
printf '%s' "$line" | grep -qF -- "-sSTACK_SIZE=8MB" && ! printf '%s' "$line" | grep -qF -- "-sSTACK_SIZE=4MB" \
    || { tok=0; bad "a target's \`emSettings\` scalar did not have the last word"; }
printf '%s' "$line" | grep -q -- "EXPORTED_RUNTIME_METHODS=[^ ]*ccall" && printf '%s' "$line" | grep -q -- "EXPORTED_RUNTIME_METHODS=[^ ]*cwrap" \
    || { tok=0; bad "a target's \`emSettings\` list did not union with the project's"; }
printf '%s' "$line" | grep -qF -- "--shell-file $etd/web/page.html" && printf '%s' "$line" | grep -qF -- "--preload-file $etd/levels@/levels" \
    || { tok=0; bad "a target's \`shellFile\`/\`preloadFiles\` did not reach the link"; }
[ "$tok" = 1 ] && ok "a target entry takes \`jsLibraries\`, \`emSettings\` and the file keys, after the project's" \
    || { printf '%s\n' "$line" | sed 's/^/    /' >&2; head -3 "$tmp/e" >&2; }

# The path rules every file-naming key shares.
app emabs <<'JSON'
{ "name": "emabs", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "shellFile": "/tmp/shell.html", "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/emabs/kama.json" -o "$tmp/emabs/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "an absolute \`shellFile\` was accepted" \
    || { grep -qF '`shellFile` path "/tmp/shell.html" is absolute' "$tmp/e" \
         && ok "...and an absolute \`shellFile\` is refused on every target" \
         || { bad "an absolute shellFile was refused for the wrong reason"; head -3 "$tmp/e" >&2; }; }

# INERT on a non-wasm target, not refused: the same manifest builds both, and `subsystem` set the
# precedent for an accepted no-op. The SHAPE is still validated everywhere, which is the half that
# makes a typo findable by whoever wrote it rather than by whoever ships to the web.
nat=$("$KAMA" build "$tmp/emmerge/kama.json" --cc "echo CC:" -o "$tmp/emmerge/app" 2>/dev/null || true)
[ -n "$nat" ] && ! printf '%s' "$nat" | grep -q -- '-sSTACK_SIZE' \
    && ok "emSettings are inert on a native build, not an error" \
    || { bad "emSettings leaked into a native build (or the build failed)"; printf '%s\n' "$nat" | sed 's/^/    /' >&2; }

app emshape <<'JSON'
{ "name": "emshape", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "emSettings": { "STACK_SIZE": { "nope": 1 } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$tmp/emshape/kama.json" -o "$tmp/emshape/app" >"$tmp/o" 2>"$tmp/e" \
    && bad "an object-valued emSetting was accepted" \
    || { grep -qF 'must be an array of strings, a string, a number or a boolean' "$tmp/e" \
         && ok "...while a value of no legal shape is refused on EVERY target, naming the four" \
         || { bad "a malformed emSetting was refused for the wrong reason"; head -2 "$tmp/e" >&2; }; }

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: \`reproducible-float\` forbids the C compiler fusing a*b+c"

# ⚠️ THIS CANNOT BE A tests/*.d FIXTURE, and finding out why is the reason the oracle lives here.
# run_tests.sh builds every fixture in DEBUG, where `a * b + c` is emitted as
# `KAMA_ADD_T(f64, KAMA_MUL_T(f64, a, b), c)` — the trap-checking macros, which already break the single expression
# clang would have contracted. So a debug fixture passes identically with and without the key: it would
# look like coverage and assert nothing. The divergence only exists in a release build, which only a
# guard can ask for.
fp="$tmp/fp"
mkdir -p "$fp/src"
cat > "$fp/src/main.kama" <<'KAMA'
// Exit code = how many of 64 triples give a different result for `a * b + c` than for the same
// multiply and add written as two statements. Under clang's default `-ffp-contract=on` the
// one-expression form may fuse into an FMA and the two-statement form may not, so on a target WITH an
// FMA the two disagree — which is what makes a cross-target program's numerics depend on its target.
fn uint8 main() {
    int32 differ = 0;
    int32 i = 1;
    while (i <= 64) {
        float64 a = cast<float64>(i) * 0.7853981633974483f64 + 1.0f64;
        float64 b = cast<float64>(i) * 1.4142135623730951f64 + 0.5f64;
        float64 c = cast<float64>(i) * 2.7182818284590452f64 + 0.25f64;
        float64 fused = a * b + c;
        float64 prod  = a * b;
        float64 split = prod + c;
        if (fused != split) { differ = differ + 1; }
        i = i + 1;
    }
    return cast<uint8>(differ);
}
KAMA
cat > "$fp/kama.json" <<'JSON'
{ "name": "fp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$fp/kama.json" --release -o "$fp/off" >"$tmp/o" 2>"$tmp/e" \
    || bad "the fp fixture would not build"
base=0; [ -x "$fp/off" ] && { "$fp/off" >/dev/null 2>&1 || base=$?; }
cat > "$fp/kama.json" <<'JSON'
{ "name": "fp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "reproducible-float": true,
  "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" build "$fp/kama.json" --release -o "$fp/on" >"$tmp/o" 2>"$tmp/e" \
    || bad "the fp fixture would not build with the key"
withkey=0; [ -x "$fp/on" ] && { "$fp/on" >/dev/null 2>&1 || withkey=$?; }
if [ "$base" -eq 0 ]; then
    # No FMA on this host (baseline x86-64 SSE2, or a target that never contracts), so there is nothing
    # for the key to prevent. Said out loud rather than reported as a pass: this leg is inert here.
    ok "the oracle is inert on this host (nothing contracts: $base of 64 differ without the key)"
    [ "$withkey" -eq 0 ] || bad "the key made results differ where nothing contracted ($withkey of 64)"
elif [ "$withkey" -eq 0 ]; then
    ok "$base of 64 triples differ without the key, 0 with it"
else
    bad "the key did not stop contraction ($base of 64 without, $withkey with)"
fi

# The command line, which is checkable on every host and on a target this machine cannot run.
app rfl <<'JSON'
{ "name": "rfl", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "reproducible-float": true,
  "modules": { ".": { "visibility": "internal" } } }
JSON
line=$("$KAMA" build "$tmp/rfl/kama.json" --cc "echo CC:" -o "$tmp/rfl/app" 2>/dev/null || true)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && ok "the flag reaches a native build" || bad "the flag did not reach a native build"
line=$("$KAMA" build "$tmp/rfl/kama.json" --target wasm --cc "echo emcc" -o "$tmp/rfl/a.html" 2>/dev/null || true)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && ok "...and wasm, where it is a no-op but the command line must not fork per target" \
    || bad "the flag did not reach the wasm build"

# A target says "not this one", exactly as it can for `no-heap` and `webgpu`.
app rfloff <<'JSON'
{ "name": "rfloff", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "reproducible-float": true,
  "select": { "TARGET": { "HOST": { "reproducible-float": false } } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
line=$("$KAMA" build "$tmp/rfloff/kama.json" --cc "echo CC:" -o "$tmp/rfloff/app" 2>/dev/null || true)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && bad "a target's \`reproducible-float: false\` did not turn it off" \
    || ok "a target turns it off again, the way it can for no-heap and webgpu"

# ...and the control, so the two cases above cannot both pass by the flag never being emitted at all.
app rflnone <<'JSON'
{ "name": "rflnone", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } } }
JSON
line=$("$KAMA" build "$tmp/rflnone/kama.json" --cc "echo CC:" -o "$tmp/rflnone/app" 2>/dev/null || true)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && bad "a project that never asked for it got -ffp-contract=off" \
    || ok "...and a project that never asked for it gets nothing"

# A DEPENDENCY's `reproducible-float` reaches the consumer. Unlike `no-heap` and `webgpu` (asserted
# above NOT to propagate) this key can only turn contraction off, and it states a requirement of the
# dependency's own arithmetic — which the consumer compiles. 0.9.169 shipped it grouped with the other
# two, so a dependency's raw `-ffp-contract=off` cflag propagated and the key replacing it did not.
app rfldep geo <<'JSON'
{ "name": "rfldep", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/rfldep/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "reproducible-float": true,
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline rfldep)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && ok "a dependency's project-tier \`reproducible-float\` reaches the consumer's build" \
    || { bad "a dependency's \`reproducible-float\` did not reach the consumer's build"
         printf '%s\n' "$line" | sed 's/^/    /' >&2; }

# ...from the dependency's TARGET tier too — its own `select.TARGET` overrides its own project tier,
# per-manifest, before the join (the same rule `link` follows).
cat > "$tmp/rfldep/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "select": { "TARGET": { "HOST": { "reproducible-float": true } } },
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline rfldep)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && ok "...and from the dependency's target tier" \
    || bad "a dependency's target-tier \`reproducible-float\` did not reach the consumer's build"

# ...and it is ONE-WAY: a dependency saying `false` takes nothing from a consumer that asked.
app rfldepoff geo <<'JSON'
{ "name": "rfldepoff", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "reproducible-float": true,
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/rfldepoff/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "reproducible-float": false,
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline rfldepoff)
printf '%s' "$line" | grep -qF -- "-ffp-contract=off" \
    && ok "...and a dependency's \`false\` cannot turn it off for a consumer that asked" \
    || bad "a dependency's \`reproducible-float: false\` overrode the consumer's \`true\`"

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a dependency the program does not reach adds nothing (KR-443)"

# A package's C goes with its kama (KR-437), and so does everything else it adds: a program importing nothing from a
# package takes none of its libraries, flags, include paths, JS libraries, emcc files and settings, or
# `reproducible-float`. Go applies a package's `#cgo` flags only when it is imported, Rust a crate's `#[link]` only
# when it is linked. Each assertion has its control: the same consumer importing the package takes all of it, so a
# package that contributed nothing for some other reason cannot pass the first half.
app unr geo <<'JSON'
{ "name": "unr", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/unr/vendor/geo/csrc" "$tmp/unr/vendor/geo/inc" "$tmp/unr/vendor/geo/js" "$tmp/unr/vendor/geo/fonts"
: > "$tmp/unr/vendor/geo/csrc/geo.c"; : > "$tmp/unr/vendor/geo/fonts/a.ttf"
printf 'mergeInto(LibraryManager.library, {});\n' > "$tmp/unr/vendor/geo/js/geo.js"
cat > "$tmp/unr/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "csources": ["csrc/geo.c"], "cincludes": ["inc"], "link": ["kr443geo"],
  "cflags": ["-DKR443_C"], "ldflags": ["-Wl,--kr443-ld"], "reproducible-float": true,
  "select": { "GEOMODE": { "FAST": { "default": true, "cflags": ["-DKR443_SEL"] } } },
  "jsLibraries": ["js/geo.js"], "embedFiles": ["fonts"], "emSettings": { "STACK_SIZE": "4MB" },
  "modules": { ".": { "visibility": "public" } } }
JSON
# What of geo's reaches a line: its C, its include directory, its library, its flags, its JS and emcc files and setting.
geoparts() { tr ' ' '\n' | grep -E 'geo\.c|deps/geo/inc|kr443geo|KR443_|kr443-ld|ffp-contract|geo\.js|fonts|STACK_SIZE=4MB' || true; }
reach() {   # reach yes|no — whether the consumer imports geo
    if [ "$1" = yes ]; then printf 'import { geo::geo_ping };\nfn uint8 main() { return 7; }\n' > "$tmp/unr/src/app.kama"
    else printf 'fn uint8 main() { return 7; }\n' > "$tmp/unr/src/app.kama"; fi
}
reach no
native=$(cmdline unr | geoparts); web=$(emline unr | geoparts)
stats=$("$KAMA" stats "$tmp/unr/kama.json" 2>&1 | grep -E 'csources|link' || true)
if [ -z "$native$web" ]; then
    ok "a dependency the program imports nothing from adds nothing to the native or the emcc command line"
else
    bad "an unreached dependency still reached the command line:"; printf '%s\n%s\n' "$native" "$web" | sed 's/^/    /' >&2
fi
[ -z "$stats" ] && ok "...and \`kama stats\` counts none of its C (KR-447)" \
                || { bad "\`kama stats\` counts an unreached dependency's C: $stats"; }
reach yes
native=$(cmdline unr | geoparts | tr '\n' ' '); web=$(emline unr | geoparts | tr '\n' ' ')
if printf '%s' "$native" | grep -qF 'geo.c' && printf '%s' "$native" | grep -qF 'deps/geo/inc' \
   && printf '%s' "$native" | grep -qF -- '-lkr443geo' && printf '%s' "$native" | grep -qF -- '-DKR443_C' \
   && printf '%s' "$native" | grep -qF -- '-DKR443_SEL' && printf '%s' "$native" | grep -qF -- 'ffp-contract' \
   && printf '%s' "$web" | grep -qF 'geo.js' && printf '%s' "$web" | grep -qF 'fonts' && printf '%s' "$web" | grep -qF 'STACK_SIZE=4MB'; then
    ok "...while a program importing it takes every one of them"
else
    bad "a reached dependency's contributions are missing: native '$native' web '$web'"
fi
"$KAMA" stats "$tmp/unr/kama.json" 2>&1 | grep -qF 'kr443geo' \
    && ok "...and \`kama stats\` counts its C and its library" || bad "\`kama stats\` lost a reached dependency's library"

# `link` is deduplicated AFTER the drop. Before it, the first entry of `m` was kept, here the unreached package's,
# which sorts first, so dropping that package's entries afterwards would take `-lm` from a program two others want it for.
app lnk aun geo <<'JSON'
{ "name": "lnk", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src", "link": ["m"],
  "dependencies": { "aun": { "path": "./vendor/aun" }, "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { geo::geo_ping };\nfn uint8 main() { return 7; }\n' > "$tmp/lnk/src/app.kama"
cat > "$tmp/lnk/vendor/aun/kama.json" <<'JSON'
{ "name": "aun", "version": "1.0.0", "kind": "library", "source": "src", "link": ["m", "kr443aun"],
  "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$tmp/lnk/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src", "link": ["m"],
  "modules": { ".": { "visibility": "public" } } }
JSON
line=$(cmdline lnk)
n=$(printf '%s' "$line" | tr ' ' '\n' | grep -cx -- '-lm' || true)
if [ "$n" = 1 ] && ! printf '%s' "$line" | grep -qF -- '-lkr443aun'; then
    ok "a library a reached package and the project want is linked once, whichever package listed it first"
else
    bad "-lm appears $n times, or the unreached package's library is linked"; printf '%s\n' "$line" | sed 's/^/    /' >&2
fi

# An `emSettings` conflict is judged among the packages the program reaches: the value of a package it does not reach
# is no conflict, and the reached package's value stands. Both reached, it is still refused (above).
app emunr aun geo <<'JSON'
{ "name": "emunr", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "aun": { "path": "./vendor/aun" }, "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { geo::geo_ping };\nfn uint8 main() { return 7; }\n' > "$tmp/emunr/src/app.kama"
cat > "$tmp/emunr/vendor/aun/kama.json" <<'JSON'
{ "name": "aun", "version": "1.0.0", "kind": "library", "source": "src",
  "emSettings": { "STACK_SIZE": "16MB" }, "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$tmp/emunr/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "emSettings": { "STACK_SIZE": "4MB" }, "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/emunr/kama.json" >/dev/null 2>&1 || true
if "$KAMA" build "$tmp/emunr/kama.json" --target wasm --cc "echo emcc" -o "$tmp/emunr/app.html" >"$tmp/o" 2>"$tmp/e" \
   && grep -qF -- '-sSTACK_SIZE=4MB' "$tmp/o"; then
    ok "an unreached package's emSettings value is no conflict, and the reached package's stands"
else
    bad "an unreached package's emSettings still conflicted, or the reached value is missing"; head -3 "$tmp/e" >&2
fi

# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: a broken dependency manifest is fatal to a build, not to a query"

# The same split `strictImports` draws. A build that would read settings from a manifest it cannot parse
# must say so; refusing to answer a question about a file the user is looking at, over a manifest in
# some package, punishes the wrong thing.
app broken geo <<'JSON'
{ "name": "consumer", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "dependencies": { "geo": { "path": "./vendor/geo" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$tmp/broken/vendor/geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "source": "src",
  "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$tmp/broken/kama.json" >/dev/null 2>&1 || true
printf '{ "name": "geo", oops\n' > "$tmp/broken/vendor/geo/kama.json"
# The query is asked of the file alone, which reaches no dependency view, so it imports nothing: only the manifest
# is in question.
printf 'fn uint8 main() { return 7; }\n' > "$tmp/broken/src/app.kama"
if "$KAMA" build "$tmp/broken/kama.json" -o "$tmp/broken/app" >"$tmp/o" 2>"$tmp/e"; then
    bad "a build read a dependency manifest it could not parse and said nothing"
else
    ok "a build refuses, naming the dependency's manifest"
fi
"$KAMA" query "$tmp/broken/src/app.kama" --symbols >"$tmp/o" 2>"$tmp/e" \
    && ok "...while \`kama query\` still answers" \
    || { bad "\`kama query\` refused over a broken dependency manifest"; head -2 "$tmp/e" >&2; }

[ "$fail" = 0 ] || { echo "check-buildsettings: FAILED" >&2; exit 1; }
# ---------------------------------------------------------------------------------------------------
echo "check-buildsettings: the section-GC link flags ride the link line only"
# `--release` adds `-Wl,-dead_strip` (ld64) / `-Wl,--gc-sections -s` (GNU). They were appended to the
# flag prefix every per-TU `-c` job shares, and clang says "'linker' input unused" once per compile-only
# job — 121 lines for a package vendoring libsodium, the first thing its consumer saw (ROADMAP row 3).
# A `csources` entry is what makes the build per-TU (two inputs), and `--cc "echo CC:"` prints each job.
app gcl <<'JSON'
{ "name": "gcl", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/shim.c"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/gcl/csrc"; printf 'int gcl_shim(void) { return 1; }\n' > "$tmp/gcl/csrc/shim.c"
lines=$("$KAMA" build "$tmp/gcl/kama.json" --release --cc "echo CC:" -o "$tmp/gcl/app" 2>/dev/null | grep "^CC:" || true)
if printf '%s\n' "$lines" | grep -- " -c " | grep -qE -- "dead_strip|gc-sections"; then
    bad "a per-TU compile line carries the section-GC LINK flag ('linker' input unused, once per TU)"
    printf '%s\n' "$lines" | sed 's/^/    /' >&2
else ok "no per-TU compile line carries a link flag"; fi
if printf '%s\n' "$lines" | grep -v -- " -c " | grep -qE -- "dead_strip|gc-sections"; then
    ok "the link line carries the section-GC flag"
else
    bad "the link line lost the section-GC flag"; printf '%s\n' "$lines" | sed 's/^/    /' >&2
fi

echo "check-buildsettings: and the mirror — a COMPILE flag does not ride the link line"
# The other direction of the same rule, and the one that was actually wrong (found building
# an engine). The per-TU path reuses the compile prefix for the link — deliberately, so a
# `--cc "clang -fsanitize=…"` reaches both — and that carried the user's `cflags` onto a command that
# compiles nothing. `-x <lang>` is the flag that turns this from redundant into fatal: it is a sticky
# clang MODE flag, so on the link it applies to the `.o` inputs and clang lexes Mach-O bytes as source.
# The link printed twenty `source file is not valid UTF-8`, each naming an object file and nothing else.
#
# Asserted with `-x objective-c` itself rather than a stand-in, because the flag's stickiness IS the bug.
app xmode <<'JSON'
{ "name": "xmode", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",
  "csources": ["csrc/shim.c"], "cflags": ["-DXMODE_TIER"],
  "modules": { ".": { "visibility": "internal" } } }
JSON
mkdir -p "$tmp/xmode/csrc"; printf 'int xmode_shim(void) { return 1; }\n' > "$tmp/xmode/csrc/shim.c"
lines=$("$KAMA" build "$tmp/xmode/kama.json" --cc "echo CC:" -o "$tmp/xmode/app" 2>/dev/null | grep "^CC:" || true)
if printf '%s\n' "$lines" | grep -v -- " -c " | grep -q -- "-DXMODE_TIER"; then
    bad "the link line carries the project's \`cflags\` — a compile flag on a link command"
    printf '%s\n' "$lines" | sed 's/^/    /' >&2
else ok "the link line carries none of the project's \`cflags\`"; fi
if printf '%s\n' "$lines" | grep -- " -c " | grep -q -- "-DXMODE_TIER"; then
    ok "every per-TU compile line still carries them"
else
    bad "a per-TU compile line LOST the project's \`cflags\` — the excision took too much"
    printf '%s\n' "$lines" | sed 's/^/    /' >&2
fi
# Position, not just presence: a `-I` in `cflags` is expected to shadow kama's own include paths, so the
# span must be cut out of the link WITHOUT moving it on the compile.
if printf '%s\n' "$lines" | grep -- " -c " | grep -q -- "-DXMODE_TIER.*-I"; then
    ok "they keep their position, ahead of kama's own include paths"
else
    bad "the project's \`cflags\` moved: they no longer precede kama's \`-I\` flags"
    printf '%s\n' "$lines" | sed 's/^/    /' >&2
fi

echo "check-buildsettings: PASS (a dependency contributes cflags/ldflags/link, before the project and
  deduped for link, resolved per-manifest so its target's \`link\` replaces only its own; and it cannot
  reach the consumer's no-heap, webgpu or working directory; the section-GC flags ride the link line
  only, and the project's \`cflags\` ride the compile lines only, in position)"
