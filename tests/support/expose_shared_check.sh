#!/usr/bin/env bash
# Smoke-test `kama build --shared` + `expose`: build a native shared library from a kama module
# that has NO `main` (a reload module), then dlopen/dlsym its exported C-ABI symbols from a C host and
# assert the call returns the expected value. Then the same for `OUTPUT=STATIC`, linked by a C host and by
# a kama program. run_tests.sh is exit-code-only, so this lives apart.
#
# Usage: tools/cdev exec tests/support/expose_shared_check.sh
set -euo pipefail

KAMA="${KAMA:-./kama}"
CC="${HOSTCC:-cc}"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

case "$(uname -s)" in
  Darwin) ext=dylib ;;
  MINGW*|MSYS*|CYGWIN*) ext=dll ;;
  *) ext=so ;;
esac

# A reload-module: exposed entry points, no `main`. A loose file is in no module, so its FILE name
# qualifies each symbol: `add` exports as `mod_add`, and only `@linkName` fixes a symbol verbatim.
cat > "$tmp/mod.kama" <<'KAMA'
expose fn int32 add(int32 a, int32 b) { return a + b; }
expose fn int32 mul(int32 a, int32 b) { return a * b; }
@linkName("renamed") expose fn int32 sub(int32 a, int32 b) { return a - b; }   // exported as `renamed`
KAMA

"$KAMA" build --shared "$tmp/mod.kama" -o "$tmp/libmod.$ext"

# A tiny C host that loads the library and calls the exported symbols.
#
# ⚠️ Windows has no <dlfcn.h> and no -ldl: mingw-w64 ships neither, so the POSIX spelling does not fail
# at load time — it fails to COMPILE, and the guard reads as "the --shared proof did not pass" when what
# it means is "this host was written for one of the two platforms". LoadLibrary/GetProcAddress is the
# same three operations under different names, so the branch is in the host rather than in the script.
cat > "$tmp/host.c" <<'C'
#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#define OPEN(p)     ((void*)LoadLibraryA(p))
#define SYM(h, n)   ((void*)GetProcAddress((HMODULE)(h), (n)))
#define CLOSE(h)    FreeLibrary((HMODULE)(h))
#define WHY         "GetLastError %lu", (unsigned long)GetLastError()
#else
#include <dlfcn.h>
#define OPEN(p)     dlopen((p), RTLD_NOW)
#define SYM(h, n)   dlsym((h), (n))
#define CLOSE(h)    dlclose(h)
#define WHY         "%s", dlerror()
#endif
typedef int (*binop)(int, int);
int main(void) {
    void* h = OPEN(LIBPATH);
    if (!h) { fprintf(stderr, "load failed: "); fprintf(stderr, WHY); fprintf(stderr, "\n"); return 2; }
    binop add = (binop)SYM(h, "mod_add");
    binop mul = (binop)SYM(h, "mod_mul");
    binop sub = (binop)SYM(h, "renamed");   /* the `@linkName`, not the kama name `sub` */
    if (!add || !mul || !sub) { fprintf(stderr, "symbol lookup failed: "); fprintf(stderr, WHY); fprintf(stderr, "\n"); return 3; }
    if (SYM(h, "sub") || SYM(h, "mod_sub")) { fprintf(stderr, "`sub` is exported under a kama-derived name despite @linkName\n"); return 4; }
    if (SYM(h, "add")) { fprintf(stderr, "`add` is exported BARE — the module (here the file) must qualify it\n"); return 5; }
    int r = add(40, 2) + mul(0, 0) + sub(5, 5);   /* 42 */
    CLOSE(h);
    return r;
}
C

# -ldl is glibc's, and only glibc's: mingw-w64 resolves LoadLibrary out of kernel32 with no extra library.
case "$(uname -s)" in
  MINGW*|MSYS*|CYGWIN*) dl= ;;
  *) dl=-ldl ;;
esac
"$CC" -DLIBPATH="\"$tmp/libmod.$ext\"" "$tmp/host.c" ${dl:+$dl} -o "$tmp/host"
set +e
"$tmp/host"; got=$?
set -e
if [ "$got" != 42 ]; then
    echo "FAIL expose_shared_check (got $got, expected 42)"
    exit 1
fi

# --- The same, as a STATIC library (KR-381) ---------------------------------------------------------------------
# A C host links the archive and calls through the header kama writes beside it. A function that prints reaches the
# runtime's slots (the panic hook among them), which only the entry TU, the one with `main`, used to define: a
# library with none linked with `kama_panic_hook` and three more undefined. They now travel as an archive member of
# their own, so the host pulls them and a kama program that defines them itself does not.
cat > "$tmp/smod.kama" <<'KAMA'
import { core::println };
expose fn int32 add(int32 a, int32 b) { return a + b; }
expose fn int32 shout(int32 n) { println(s: "static ${n}"); return n; }
KAMA
"$KAMA" build "$tmp/smod.kama" --select OUTPUT=STATIC -o "$tmp/libsmod.a"
cat > "$tmp/shost.c" <<'C'
#include "smod.kama.h"
int main(void) { return smod_add(40, 1) + smod_shout(1); }   /* 42 */
C
"$CC" -I"$tmp" "$tmp/shost.c" "$tmp/libsmod.a" -o "$tmp/shost"
set +e
sout=$("$tmp/shost"); sgot=$?
set -e
if [ "$sgot" != 42 ] || [ "$sout" != "static 1" ]; then
    echo "FAIL expose_shared_check (static: got $sgot and \"$sout\", expected 42 and \"static 1\")"
    exit 1
fi
# ...and a kama program, whose entry TU defines the slots, links the same archive without a duplicate.
cat > "$tmp/app.kama" <<'KAMA'
extern "smod.kama.h";
extern fn int32 smod_add(int32 a, int32 b);
unsafe fn int32 viaLibrary() { return smod_add(a: 40, b: 2); }
fn uint8 main() { return cast<uint8>(viaLibrary()); }
KAMA
LIBRARY_PATH="$tmp" "$KAMA" build "$tmp/app.kama" --link smod -o "$tmp/app"
set +e
"$tmp/app"; agot=$?
set -e
if [ "$agot" != 42 ]; then
    echo "FAIL expose_shared_check (a kama program linking the static library: got $agot, expected 42)"
    exit 1
fi
# ...and as one OBJECT, which a host links whole, so its one unit defines the slots as a --shared module's does.
"$KAMA" build "$tmp/smod.kama" --select OUTPUT=OBJECT -o "$tmp/smod.o"
"$CC" -I"$tmp" "$tmp/shost.c" "$tmp/smod.o" -o "$tmp/ohost"
set +e
oout=$("$tmp/ohost"); ogot=$?
set -e
if [ "$ogot" != 42 ] || [ "$oout" != "static 1" ]; then
    echo "FAIL expose_shared_check (object: got $ogot and \"$oout\", expected 42 and \"static 1\")"
    exit 1
fi
msvc="no MSVC ABI"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
    # An executable exports nothing on Windows, as on ELF without `-rdynamic`: `KAMA_EXPORT` is `dllexport` in a `--shared`
    # build alone. Before, every `.exe` with an `expose fn` carried an export table.
    cat > "$tmp/xexe.kama" <<'KAMA'
expose fn int32 add(int32 a, int32 b) { return a + b; }
fn uint8 main() { return cast<uint8>(add(a: 40, b: 2)); }
KAMA
    "$KAMA" build "$tmp/xexe.kama" -o "$tmp/xexe.exe"
    if objdump -p "$tmp/xexe.exe" | grep -q 'Export Table'; then
        echo "FAIL expose_shared_check (an executable with an \`expose fn\` exports it)"; exit 1
    fi

    # --- The MSVC ABI (KR-462 decision 8), on a host with Visual Studio ---------------------------------------------
    # A DLL and its import library `<name>.dll.lib`, and a static library `<name>.lib` archived by `lib.exe`, each linked
    # by a kama program through a manifest's `link` and run. `link: ["mod.dll"]` is `mod.dll.lib` to `link.exe`.
    m="$tmp/msvc"; mkdir -p "$m/dll" "$m/lib" "$m/exe"
    if "$KAMA" build --shared "$tmp/mod.kama" --target x86_64-windows-msvc -o "$m/dll/mod.dll" > "$m/out" 2>&1; then
        for f in mod.dll mod.dll.lib; do
            [ -f "$m/dll/$f" ] || { echo "FAIL expose_shared_check (msvc --shared wrote no $f)"; ls "$m/dll"; exit 1; }
        done
        cp "$tmp/smod.kama" "$m/lib/"
        "$KAMA" build "$m/lib/smod.kama" --target x86_64-windows-msvc --select OUTPUT=STATIC
        [ -f "$m/lib/smod.lib" ] || { echo "FAIL expose_shared_check (msvc OUTPUT=STATIC wrote no smod.lib)"; ls "$m/lib"; exit 1; }
        consume() {   # consume <dir> <link name> <header> <symbol> -> the exit code of a kama program linking it
            p="$m/p_$2"; mkdir -p "$p/src"; cp "$1/$3" "$p/src/"
            printf '{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src",\n  "link": ["%s"], "ldflags": ["-L%s"], "modules": { ".": { "visibility": "internal" } } }\n' \
                "$2" "$(cygpath -m "$1")" > "$p/kama.json"
            printf 'extern "%s";\nextern fn int32 %s(int32 a, int32 b);\nunsafe fn int32 via() { return %s(a: 40, b: 2); }\nfn uint8 main() { return cast<uint8>(via()); }\n' \
                "$3" "$4" "$4" > "$p/src/app.kama"
            "$KAMA" build "$p/kama.json" --target x86_64-windows-msvc -o "$p/app.exe"
            cp "$1"/*.dll "$p/" 2>/dev/null || true
            set +e; "$p/app.exe"; r=$?; set -e
            echo "$r"
        }
        dgot=$(consume "$m/dll" mod.dll mod.kama.h mod_add | tail -1)
        lgot=$(consume "$m/lib" smod smod.kama.h smod_add | tail -1)
        if [ "$dgot" != 42 ] || [ "$lgot" != 42 ]; then
            echo "FAIL expose_shared_check (msvc: a kama program through mod.dll.lib -> $dgot, through smod.lib -> $lgot, expected 42)"
            exit 1
        fi
        "$KAMA" build "$tmp/xexe.kama" --target x86_64-windows-msvc -o "$m/exe/xexe.exe"
        if [ -e "$m/exe/xexe.lib" ] || [ -e "$m/exe/xexe.exp" ]; then
            echo "FAIL expose_shared_check (msvc: an executable with an \`expose fn\` wrote an import library)"; exit 1
        fi
        msvc="msvc: through mod.dll.lib -> $dgot, through smod.lib -> $lgot"
    elif grep -qF 'no Visual Studio' "$m/out"; then
        msvc="no Visual Studio"
    else
        cat "$m/out"; echo "FAIL expose_shared_check (msvc --shared did not build)"; exit 1
    fi
    ;;
esac
echo "PASS expose_shared_check (dlsym mod_add/mod_mul/renamed -> $got; a C host and a kama program link the static library -> $sgot; a C host links the object -> $ogot; $msvc)"
