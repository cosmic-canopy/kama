#!/bin/sh
# check-packages.sh — M2.1 package-store guard. The `.d/` fixture harness only runs `kama build`, never
# `kama install`, so fetch/store/integrity live here. Everything is NETWORK-FREE: a `file://` git repo and
# a local `file://` tarball stand in for real remotes (curl/git both speak file://), mirroring how the net
# tests gate off live I/O. KAMA_STORE points at a throwaway dir so the real ~/.kama/store is never touched.
# It proves:
#   1. git dep → fetched into the content-addressed store, `.kama/deps/<name>` links into it, kama.lock
#      records commit + integrity, and the built program runs (end-to-end).
#   2. re-install → BYTE-IDENTICAL kama.lock (reproducibility + store dedup), exit 0.
#   3. url tarball dep with no `integrity` → trust-on-first-use records the computed sha256.
#   4. url dep with a WRONG `integrity` → install FAILS non-zero and nothing enters the store (tamper).
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"

if [ ! -x "$KAMA" ]; then echo "check-packages: $KAMA not built" >&2; exit 1; fi
# The store hash and git fetch shell out; skip gracefully where those tools are absent (they ship on the
# base image, but a bare host may lack them — a skip must not fail the suite).
if ! command -v git >/dev/null 2>&1; then echo "check-packages: SKIP (git not available)"; exit 0; fi
if ! command -v sha256sum >/dev/null 2>&1 && ! command -v shasum >/dev/null 2>&1; then
    echo "check-packages: SKIP (no sha256sum/shasum)"; exit 0
fi
if ! command -v curl >/dev/null 2>&1; then echo "check-packages: SKIP (curl not available)"; exit 0; fi

tmp=$(mktemp -d)
# `$furl`: a file:// URL for something under $tmp, spelled for a NATIVE tool. kama is a native program and runs
# `curl` through the host shell, so on msys2 the URL must not carry an msys path: `file:///tmp/x` opens only
# in an msys curl (/usr/bin), and the day a native one lands in /ucrt64/bin ahead of it — it arrives as a
# dependency of cmake, measured 2026-09-18 — the download fails with curl (37). `file:///C:/msys64/tmp/x`
# opens in both. (The `git` URLs below stay `file://$tmp/…`: git here is msys git, measured.)
furl="file://$tmp"
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) furl="file:///$(cygpath -m "$tmp")" ;; esac
trap 'kama_rm_tree "$tmp"' EXIT
# Native-spelled: KAMA_STORE reaches kama through the ENVIRONMENT, which msys2 does not path-convert the
# way it converts arguments (see kama_native_path in tools/kama-bin.sh). Left as `/tmp/…` the store landed
# on a different drive root than the one this guard writes its fixtures to.
#
# The `file://` URLs below stay POSIX on purpose. git here is msys2's own build, which resolves `/tmp/x`
# natively and reads a `file:///C:/x` URL as the path `/C:/x` — "does not appear to be a git repository".
export KAMA_STORE="$(kama_native_path "$tmp")/store"   # isolate the store; NOT KAMA_HOME (that selects the stdlib root)

# ---- a tiny package as a local git repo, tagged v1.0.0 -----------------------------------------------
geo="$tmp/geo-src"
mkdir -p "$geo/src"
cat > "$geo/kama.json" <<'JSON'
{ "name": "geo", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$geo/src/geo.kama" <<'KAMA'
export { area };
fn int32 area() { return 30; }
KAMA
git -C "$geo" init -q
git -C "$geo" -c user.email=t@t -c user.name=t add -A
git -C "$geo" -c user.email=t@t -c user.name=t commit -qm init
git -C "$geo" tag v1.0.0

# ---- a consumer project depending on it via a file:// git URL ----------------------------------------
proj="$tmp/proj"
mkdir -p "$proj/src"
cat > "$proj/kama.json" <<JSON
{
  "name": "consumer",
  "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": {
    "geo": { "git": "file://$geo", "rev": "v1.0.0" }
  },
  "modules": { ".": { "visibility": "internal" } }
}
JSON
cat > "$proj/src/main.kama" <<'KAMA'
import { geo::area };
fn uint8 main() { return cast<uint8>(area()); }   // 30
KAMA

# 1. install → store + view + lock ---------------------------------------------------------------------
if ! "$KAMA" pkg install "$proj/kama.json" >"$tmp/install.out" 2>&1; then
    echo "check-packages: FAIL — git install errored:" >&2; sed 's/^/  /' "$tmp/install.out" >&2; exit 1
fi
lock="$proj/kama.lock"
if ! grep -q '"commit"' "$lock" || ! grep -q '"integrity": "sha256-' "$lock"; then
    echo "check-packages: FAIL — kama.lock missing commit/integrity for the git dep:" >&2
    sed 's/^/  /' "$lock" >&2; exit 1
fi
link="$proj/.kama/deps/geo"
# Normalized to the same spelling as $KAMA_STORE before comparing. On Windows the view entry is a junction
# (mklink /J) and readlink hands back the msys spelling `/tmp/…` of a store that kama created — correctly —
# at `C:/msys64/tmp/…`. Same directory, two names; without this the case below rejects a passing result.
target=$(readlink "$link" 2>/dev/null || true)
# `if`, not `[ -n … ] && …`: under `set -e` a trailing test that comes out false is the script's exit
# status, so an empty $target (readlink on a Windows junction can give one) killed this guard with no
# message at all rather than reaching the case below.
if [ -n "$target" ]; then target=$(kama_native_path "$target"); fi
case "$target" in
    "$KAMA_STORE"/geo-*) : ;;   # view symlink points into the content-addressed store
    *) echo "check-packages: FAIL — .kama/deps/geo does not link into the store (got '$target')" >&2; exit 1 ;;
esac

# ...and the built program actually resolves the dep through the view and returns 30.
if "$KAMA" build "$proj/kama.json" -o "$tmp/app" >"$tmp/build.out" 2>&1; then
    if "$tmp/app"; then rc=0; else rc=$?; fi
    if [ "$rc" != 30 ]; then echo "check-packages: FAIL — app returned $rc, expected 30" >&2; exit 1; fi
else
    echo "check-packages: FAIL — build of the consumer failed:" >&2; sed 's/^/  /' "$tmp/build.out" >&2; exit 1
fi

# 2. re-install → byte-identical lock (reproducibility + store dedup) -----------------------------------
cp "$lock" "$tmp/lock.first"
if ! "$KAMA" pkg install "$proj/kama.json" >/dev/null 2>&1; then
    echo "check-packages: FAIL — second install (store populated) errored" >&2; exit 1
fi
if ! cmp -s "$tmp/lock.first" "$lock"; then
    echo "check-packages: FAIL — kama.lock is not byte-identical across installs (non-reproducible)" >&2
    diff "$tmp/lock.first" "$lock" >&2 || true; exit 1
fi

# 3 & 4. url tarball dep: trust-on-first-use, then a tamper (wrong integrity) hard-fails ----------------
pkgsrc="$tmp/geo2"
mkdir -p "$pkgsrc"
cat > "$pkgsrc/geo2.kama" <<'KAMA'
export { area2 };
fn int32 area2() { return 42; }
KAMA
tar -czf "$tmp/geo2.tgz" -C "$tmp" geo2       # wrapper dir geo2/ -> stripped by --strip-components=1

proj2="$tmp/proj2"
mkdir -p "$proj2/src"
cat > "$proj2/kama.json" <<JSON
{ "name": "c2", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "geo2": { "url": "$furl/geo2.tgz" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$proj2/src/main.kama" <<'KAMA'
import { geo2::area2 };
fn uint8 main() { return cast<uint8>(area2()); }   // 42
KAMA
# 3. no integrity in the manifest -> TOFU: install succeeds and records the computed hash.
if ! "$KAMA" pkg install "$proj2/kama.json" >"$tmp/url.out" 2>&1; then
    echo "check-packages: FAIL — url (trust-on-first-use) install errored:" >&2; sed 's/^/  /' "$tmp/url.out" >&2; exit 1
fi
if ! grep -q '"integrity": "sha256-' "$proj2/kama.lock"; then
    echo "check-packages: FAIL — url TOFU did not record a computed integrity in kama.lock" >&2; exit 1
fi
# Nothing kama stages may outlive the command: the download beside the store entry, the signature beside a
# registry's tarball. Windows kept every one until 0.9.455 — its `rmdir /s /q` cannot delete a FILE (KR-99).
no_tmp_left() {
    if ls -A "$1" | grep -q '^\.tmp-'; then
        echo "check-packages: FAIL — $2 left a temp file behind in $1:" >&2; ls -A "$1" | sed 's/^/  /' >&2; exit 1
    fi
}
no_tmp_left "$KAMA_STORE" "a url install"

# 4. tamper: pin a WRONG integrity -> install must fail non-zero and not populate the store.
proj3="$tmp/proj3"
mkdir -p "$proj3/src"
cat > "$proj3/kama.json" <<JSON
{ "name": "c3", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "geo2": { "url": "$furl/geo2.tgz", "integrity": "sha256-0000000000000000000000000000000000000000000000000000000000000000" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$proj3/src/main.kama" <<'KAMA'
fn uint8 main() { return 0; }
KAMA
if "$KAMA" pkg install "$proj3/kama.json" >"$tmp/tamper.out" 2>&1; then
    echo "check-packages: FAIL — install accepted a tampered tarball (wrong integrity)" >&2; exit 1
fi
if ! grep -qi "integrity mismatch" "$tmp/tamper.out"; then
    echo "check-packages: FAIL — integrity failure, but not with the expected diagnostic:" >&2
    sed 's/^/  /' "$tmp/tamper.out" >&2; exit 1
fi
no_tmp_left "$KAMA_STORE" "a refused url install"

# 4b. Windows: a url tarball unpacks into a store spelled the way Windows spells it, whatever `tar` stands first on
#     PATH. The store is under `HOME`, `C:\Users\…` there, and msys2's and Git's GNU tar read a backslash in
#     `-C <dir>` as an escape (`\t` a TAB, `\b` a backspace), so the folder it was told to fill did not exist and
#     every first install of a registry package failed ("Cannot open: No such file or directory"), up to 0.9.733;
#     bsdtar, first on PATH from PowerShell, refused GNU's `--force-local`. kama runs Windows' own
#     `System32\tar.exe` by its path, so a failing `tar.cmd` put first on PATH here must never run. The store's
#     parent folders do not exist yet either: they are created through the backslashes, which `makeDirs` once split
#     on `/` alone ("cannot create store at …").
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*)
    projw="$tmp/projw"; mkdir -p "$projw/src"
    cp "$proj2/kama.json" "$projw/kama.json"; cp "$proj2/src/main.kama" "$projw/src/main.kama"
    mkdir -p "$tmp/badtar"; printf '@echo the tar on PATH ran 1>&2\r\n@exit /b 9\r\n' > "$tmp/badtar/tar.cmd"
    wstore="$(cygpath -w "$tmp")\\tstore\\b1"   # `\t` and `\b`: the two escapes the failure turned into characters
    if ! PATH="$tmp/badtar:$PATH" KAMA_STORE="$wstore" "$KAMA" pkg install "$projw/kama.json" >"$tmp/wtar.out" 2>&1; then
        echo "check-packages: FAIL — a url install into a backslash-spelled store, with a failing tar first on PATH, errored:" >&2
        sed 's/^/  /' "$tmp/wtar.out" >&2; exit 1
    fi
    ls -d "$tmp/tstore/b1"/geo2-* >/dev/null 2>&1 \
        || { echo "check-packages: FAIL — the backslash-spelled store holds no geo2 entry:" >&2; ls -la "$tmp/tstore/b1" >&2 || true; exit 1; }
    no_tmp_left "$tmp/tstore/b1" "a url install into a backslash-spelled store"
    ;;
esac

# 4c. a package holds regular files only (KR-260). The store's tree hash used to follow a link: `x -> /` walked
#     the installer's whole disk, and a link to a file outside the package read that file into the hash, so the
#     store identity depended on the installing machine. A url tarball and a git checkout holding a link are
#     refused by name, and the store gains nothing. POSIX only: msys2's `ln -s` copies.
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) : ;; *)
    echo outside > "$tmp/outside-secret"
    before=$(ls "$KAMA_STORE" | wc -l)
    for lk in root:/ file:"$tmp/outside-secret" up:..; do
        lname=${lk%%:*}; ltarget=${lk#*:}
        mkdir -p "$tmp/lk-$lname/lk$lname"; printf 'export { f };\nfn int32 f() { return 1; }\n' > "$tmp/lk-$lname/lk$lname/f.kama"
        ln -s "$ltarget" "$tmp/lk-$lname/lk$lname/x"
        tar -czf "$tmp/lk$lname.tgz" -C "$tmp/lk-$lname" "lk$lname"
        mkdir -p "$tmp/plk$lname/src"; printf 'fn uint8 main() { return 0ui8; }\n' > "$tmp/plk$lname/src/main.kama"
        printf '{ "name": "plk%s", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "lk%s": { "url": "%s/lk%s.tgz" } }, "modules": { ".": { "visibility": "internal" } } }\n' \
            "$lname" "$lname" "$furl" "$lname" > "$tmp/plk$lname/kama.json"
        if "$KAMA" pkg install "$tmp/plk$lname/kama.json" >"$tmp/lk$lname.out" 2>&1; then
            echo "check-packages: FAIL — install accepted a tarball holding a link (x -> $ltarget)" >&2; exit 1
        fi
        grep -q "holds x, which is not a regular file" "$tmp/lk$lname.out" \
            || { echo "check-packages: FAIL — a link in a tarball was refused, but not by name:" >&2; sed 's/^/  /' "$tmp/lk$lname.out" >&2; exit 1; }
    done
    lg="$tmp/lk-git"; mkdir -p "$lg/src"
    printf '{ "name": "lkgit", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$lg/kama.json"
    printf 'export { g };\nfn int32 g() { return 2; }\n' > "$lg/src/g.kama"
    ln -s g.kama "$lg/src/alias.kama"
    git -C "$lg" init -q; git -C "$lg" -c user.email=t@t -c user.name=t add -A
    git -C "$lg" -c user.email=t@t -c user.name=t commit -qm init; git -C "$lg" tag v1.0.0
    mkdir -p "$tmp/plkgit/src"; printf 'fn uint8 main() { return 0ui8; }\n' > "$tmp/plkgit/src/main.kama"
    printf '{ "name": "plkgit", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "lkgit": { "git": "file://%s", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }\n' \
        "$lg" > "$tmp/plkgit/kama.json"
    if "$KAMA" pkg install "$tmp/plkgit/kama.json" >"$tmp/lkgit.out" 2>&1; then
        echo "check-packages: FAIL — install accepted a git dependency that tracks a link" >&2; exit 1
    fi
    grep -q "holds src/alias.kama, which is not a regular file" "$tmp/lkgit.out" \
        || { echo "check-packages: FAIL — a git dependency's link was refused, but not by name:" >&2; sed 's/^/  /' "$tmp/lkgit.out" >&2; exit 1; }
    [ "$(ls "$KAMA_STORE" | wc -l)" = "$before" ] \
        || { echo "check-packages: FAIL — a refused install left a store entry:" >&2; ls -la "$KAMA_STORE" >&2; exit 1; }
    no_tmp_left "$KAMA_STORE" "a refused install of a package holding a link" ;;
esac

# ---- M2.2: resolver + parseLock + dev-deps + pkg add/remove/update ------------------------------------
export GIT_AUTHOR_NAME=t GIT_AUTHOR_EMAIL=t@t GIT_COMMITTER_NAME=t GIT_COMMITTER_EMAIL=t@t
run() { if "$@"; then RC=0; else RC=$?; fi; }   # capture a program's exit code without tripping `set -e`

# a dev-only helper package, and a middle package that deps on geo (prod) + testkit (DEV).
tk="$tmp/testkit"; mkdir -p "$tk/src"
printf '{ "name": "testkit", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$tk/kama.json"
printf 'export { helper };\nfn int32 helper() { return 7; }\n' > "$tk/src/testkit.kama"
git -C "$tk" init -q; git -C "$tk" add -A; git -C "$tk" commit -qm init; git -C "$tk" tag v1.0.0

mid="$tmp/mid"; mkdir -p "$mid/src"
cat > "$mid/kama.json" <<J
{ "name": "mid", "version": "1.0.0", "kind": "library",
  "dependencies":     { "geo":     { "git": "file://$geo", "rev": "v1.0.0" } },
  "dev-dependencies": { "testkit": { "git": "file://$tk",  "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "public" } } }
J
printf 'import { geo::area };\nexport { boxed };\nfn int32 boxed() { return area() + 5; }\n' > "$mid/src/mid.kama"
git -C "$mid" init -q; git -C "$mid" add -A; git -C "$mid" commit -qm init; git -C "$mid" tag v1.0.0

# 5. transitive: consumer -> mid -> geo. mid's OWN dev-dep (testkit) must NOT propagate.
t5="$tmp/t5"; mkdir -p "$t5/src"
cat > "$t5/kama.json" <<J
{ "name": "t5", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "mid": { "git": "file://$mid", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { mid::boxed };\nfn uint8 main() { return cast<uint8>(boxed()); }\n' > "$t5/src/main.kama"   # 35
if ! "$KAMA" pkg install "$t5/kama.json" >"$tmp/t5.out" 2>&1; then
    echo "check-packages: FAIL — transitive install errored:" >&2; sed 's/^/  /' "$tmp/t5.out" >&2; exit 1; fi
if ! grep -q '"mid"' "$t5/kama.lock" || ! grep -q '"geo"' "$t5/kama.lock" \
   || ! grep -q '"dependencies": \["geo"\]' "$t5/kama.lock"; then
    echo "check-packages: FAIL — transitive lock missing mid/geo or the mid->geo edge:" >&2; sed 's/^/  /' "$t5/kama.lock" >&2; exit 1; fi
if grep -q 'testkit' "$t5/kama.lock"; then
    echo "check-packages: FAIL — a fetched package's dev-dependency leaked transitively" >&2; exit 1; fi
if "$KAMA" build "$t5/kama.json" -o "$tmp/a5" >"$tmp/b5.out" 2>&1; then run "$tmp/a5"
    [ "$RC" = 35 ] || { echo "check-packages: FAIL — transitive app returned $RC, expected 35" >&2; exit 1; }
else echo "check-packages: FAIL — transitive build failed:" >&2; sed 's/^/  /' "$tmp/b5.out" >&2; exit 1; fi

# 6. raw-commit-sha pin: --depth 1 --branch can't ride a sha, so this exercises the init+fetch path.
sha=$(git -C "$geo" rev-parse 'v1.0.0^{commit}')
t6="$tmp/t6"; mkdir -p "$t6"
cat > "$t6/kama.json" <<J
{ "name": "t6", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "geo": { "git": "file://$geo", "rev": "$sha" } }, "modules": { ".": { "visibility": "internal" } } }
J
if ! "$KAMA" pkg install "$t6/kama.json" >"$tmp/t6.out" 2>&1; then
    echo "check-packages: FAIL — sha-pinned install errored:" >&2; sed 's/^/  /' "$tmp/t6.out" >&2; exit 1; fi
if ! grep -q "\"commit\": \"$sha\"" "$t6/kama.lock"; then
    echo "check-packages: FAIL — sha pin did not record commit $sha:" >&2; sed 's/^/  /' "$t6/kama.lock" >&2; exit 1; fi

# 7. lock-honoring: (a) source gone, warm store -> offline re-install, byte-identical lock; (b) cold store,
#    lock kept -> re-fetch by the pinned commit, same tree, byte-identical lock.
cp "$t6/kama.lock" "$tmp/t6.lock"
mv "$geo" "$geo.hidden"                       # source unreachable; the store still holds the tree
if ! "$KAMA" pkg install "$t6/kama.json" >/dev/null 2>&1 || ! cmp -s "$tmp/t6.lock" "$t6/kama.lock"; then
    echo "check-packages: FAIL — warm-store offline re-install not reproducible" >&2; mv "$geo.hidden" "$geo"; exit 1; fi
mv "$geo.hidden" "$geo"
kama_rm_tree "$KAMA_STORE"                          # cold store, lock kept -> must re-fetch by the pinned commit
if ! "$KAMA" pkg install "$t6/kama.json" >"$tmp/t6b.out" 2>&1 || ! cmp -s "$tmp/t6.lock" "$t6/kama.lock"; then
    echo "check-packages: FAIL — cold-store re-fetch by pinned commit not reproducible:" >&2; sed 's/^/  /' "$tmp/t6b.out" >&2; exit 1; fi

# 8. dev-dependency boundary: dev view separate; prod build can't import it; --dev build can (any opt level).
t8="$tmp/t8"; mkdir -p "$t8/src"
cat > "$t8/kama.json" <<J
{ "name": "t8", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dev-dependencies": { "testkit": { "git": "file://$tk", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { testkit::helper };\nfn uint8 main() { return cast<uint8>(helper()); }\n' > "$t8/src/main.kama"   # 7
if ! "$KAMA" pkg install "$t8/kama.json" >"$tmp/t8.out" 2>&1; then
    echo "check-packages: FAIL — dev-dep install errored:" >&2; sed 's/^/  /' "$tmp/t8.out" >&2; exit 1; fi
[ -e "$t8/.kama/dev-deps/testkit" ] || { echo "check-packages: FAIL — dev-dep not linked into .kama/dev-deps" >&2; exit 1; }
[ -e "$t8/.kama/deps/testkit" ]     && { echo "check-packages: FAIL — dev-dep leaked into the prod view" >&2; exit 1; }
grep -q '"dev": true' "$t8/kama.lock" || { echo "check-packages: FAIL — lock did not tag the dev-dep" >&2; sed 's/^/  /' "$t8/kama.lock" >&2; exit 1; }
if "$KAMA" build "$t8/kama.json" -o "$tmp/a8" >"$tmp/e8" 2>&1; then
    echo "check-packages: FAIL — a prod build imported a dev-dependency" >&2; exit 1; fi
grep -q 'is a dev-dependency in .*only `kama test` and a `--dev` build resolve' "$tmp/e8" || { echo "check-packages: FAIL — prod build failed with the wrong error:" >&2; sed 's/^/  /' "$tmp/e8" >&2; exit 1; }
if "$KAMA" build "$t8/kama.json" --dev -o "$tmp/a8" >"$tmp/e8b" 2>&1; then run "$tmp/a8"
    [ "$RC" = 7 ] || { echo "check-packages: FAIL — --dev app returned $RC, expected 7" >&2; exit 1; }
else echo "check-packages: FAIL — --dev build could not import the dev-dependency:" >&2; sed 's/^/  /' "$tmp/e8b" >&2; exit 1; fi

# 9. pkg add / remove round-trip: mutate kama.json while byte-preserving the rest (name/version/flags).
t9="$tmp/t9"; mkdir -p "$t9"
cat > "$t9/kama.json" <<'J'
{
  "name": "t9",
  "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "flags": { "FANCY": { "default": true } },
  "modules": { ".": { "visibility": "internal" } }
}
J
if ! ( cd "$t9" && "$KAMA" pkg add kama.json geo --git "file://$geo" --rev v1.0.0 ) >"$tmp/add.out" 2>&1; then
    echo "check-packages: FAIL — pkg add errored:" >&2; sed 's/^/  /' "$tmp/add.out" >&2; exit 1; fi
grep -q '"FANCY"' "$t9/kama.json" && grep -q '"geo"' "$t9/kama.json" && [ -f "$t9/kama.lock" ] \
    || { echo "check-packages: FAIL — pkg add did not preserve flags / write the dep / lock:" >&2; sed 's/^/  /' "$t9/kama.json" >&2; exit 1; }
if ! ( cd "$t9" && "$KAMA" pkg remove kama.json geo ) >"$tmp/rm.out" 2>&1; then
    echo "check-packages: FAIL — pkg remove errored:" >&2; sed 's/^/  /' "$tmp/rm.out" >&2; exit 1; fi
if grep -q '"geo"' "$t9/kama.json"; then echo "check-packages: FAIL — pkg remove left the dep behind" >&2; exit 1; fi
grep -q '"FANCY"' "$t9/kama.json" && grep -q '"name": "t9"' "$t9/kama.json" \
    || { echo "check-packages: FAIL — pkg remove damaged the manifest:" >&2; sed 's/^/  /' "$t9/kama.json" >&2; exit 1; }

# 10. conflict hard-fail: two packages require the same name at different revs (no reconciliation yet).
git -C "$geo" tag geo-alt v1.0.0
for m in midA midB; do
    d="$tmp/$m"; mkdir -p "$d/src"
    printf 'namespace %s;\nexport{v};\nfn int32 v(){return 1;}\n' "$m" > "$d/src/$m.kama"
done
cat > "$tmp/midA/kama.json" <<J
{ "name": "midA", "kind": "executable", "entry": "src/main.kama", "dependencies": { "geo": { "git": "file://$geo", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
cat > "$tmp/midB/kama.json" <<J
{ "name": "midB", "kind": "executable", "entry": "src/main.kama", "dependencies": { "geo": { "git": "file://$geo", "rev": "geo-alt" } }, "modules": { ".": { "visibility": "internal" } } }
J
for m in midA midB; do d="$tmp/$m"; git -C "$d" init -q; git -C "$d" add -A; git -C "$d" commit -qm i; git -C "$d" tag v1.0.0; done
t10="$tmp/t10"; mkdir -p "$t10"
cat > "$t10/kama.json" <<J
{ "name": "t10", "kind": "executable", "entry": "src/main.kama", "dependencies": { "midA": { "git": "file://$tmp/midA", "rev": "v1.0.0" }, "midB": { "git": "file://$tmp/midB", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
if "$KAMA" pkg install "$t10/kama.json" >"$tmp/e10" 2>&1; then
    echo "check-packages: FAIL — a dependency conflict was not detected" >&2; exit 1; fi
grep -qi "conflict" "$tmp/e10" || { echo "check-packages: FAIL — conflict not reported clearly:" >&2; sed 's/^/  /' "$tmp/e10" >&2; exit 1; }

# 11. kama run: a project with an `entry` + a git dep. `run <kama.json>` builds the project and execs it,
#     FORWARDING the exit code — from inside the project or by naming its manifest from anywhere else.
#
#     And the third assertion is the mode split itself: naming the SOURCE FILE is a loose run, which
#     applies no manifest and therefore has no dependency view, so the import cannot resolve. That is the
#     point of the spelling rather than a shortcoming of it — "just these files" has to mean it.
t11="$tmp/t11"; mkdir -p "$t11/src"
cat > "$t11/kama.json" <<J
{ "name": "t11", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "dependencies": { "geo": { "git": "file://$geo", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { geo::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$t11/src/app.kama"   # 30
if ! "$KAMA" pkg install "$t11/kama.json" >"$tmp/t11.out" 2>&1; then
    echo "check-packages: FAIL — run project install errored:" >&2; sed 's/^/  /' "$tmp/t11.out" >&2; exit 1; fi
if ( cd "$t11" && "$KAMA" run kama.json ) >"$tmp/r11.out" 2>&1; then RC=0; else RC=$?; fi
[ "$RC" = 30 ] || { echo "check-packages: FAIL — kama run kama.json returned $RC, expected 30" >&2; sed 's/^/  /' "$tmp/r11.out" >&2; exit 1; }
if "$KAMA" run "$t11/kama.json" >"$tmp/r11b.out" 2>&1; then RC=0; else RC=$?; fi
[ "$RC" = 30 ] || { echo "check-packages: FAIL — kama run <path>/kama.json from outside returned $RC, expected 30" >&2; sed 's/^/  /' "$tmp/r11b.out" >&2; exit 1; }
if ( cd "$t11" && "$KAMA" run src/app.kama ) >"$tmp/r11c.out" 2>&1; then
    echo "check-packages: FAIL — a LOOSE run resolved a dependency; it applies no manifest" >&2
    sed 's/^/  /' "$tmp/r11c.out" >&2; exit 1; fi
grep -q "cannot resolve module 'geo'" "$tmp/r11c.out" || {
    echo "check-packages: FAIL — a loose run failed, but not for the reason claimed:" >&2
    sed 's/^/  /' "$tmp/r11c.out" >&2; exit 1; }

# 12. kama run + the --dev boundary: a dev-dep-importing entry runs under --dev and FAILS to resolve without.
t12="$tmp/t12"; mkdir -p "$t12/src"
cat > "$t12/kama.json" <<J
{ "name": "t12", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "dev-dependencies": { "testkit": { "git": "file://$tk", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { testkit::helper };\nfn uint8 main() { return cast<uint8>(helper()); }\n' > "$t12/src/app.kama"   # 7
if ! "$KAMA" pkg install "$t12/kama.json" >"$tmp/t12.out" 2>&1; then
    echo "check-packages: FAIL — run --dev install errored:" >&2; sed 's/^/  /' "$tmp/t12.out" >&2; exit 1; fi
if ( cd "$t12" && "$KAMA" run kama.json --dev ) >"$tmp/r12.out" 2>&1; then RC=0; else RC=$?; fi
[ "$RC" = 7 ] || { echo "check-packages: FAIL — kama run --dev returned $RC, expected 7" >&2; sed 's/^/  /' "$tmp/r12.out" >&2; exit 1; }
if ( cd "$t12" && "$KAMA" run kama.json ) >"$tmp/r12b.out" 2>&1; then
    echo "check-packages: FAIL — kama run (no --dev) imported a dev-dependency" >&2; exit 1; fi
grep -qi "cannot resolve module" "$tmp/r12b.out" || { echo "check-packages: FAIL — run (no --dev) failed with the wrong error:" >&2; sed 's/^/  /' "$tmp/r12b.out" >&2; exit 1; }

# 13. kama run of a bare-metal target is a clean error, not a confusing downstream failure: it emits a freestanding
#     object, with nothing to run. (A wasm build runs in a browser: tools/check-wasm-run.sh.)
if ( cd "$t11" && "$KAMA" run kama.json --target embedded ) >"$tmp/r13.out" 2>&1; then
    echo "check-packages: FAIL — kama run --target embedded was not rejected" >&2; exit 1; fi
grep -qi "bare-metal" "$tmp/r13.out" || { echo "check-packages: FAIL — run --target embedded error unclear:" >&2; sed 's/^/  /' "$tmp/r13.out" >&2; exit 1; }

# 14. `kama run` naming a project that cannot answer → a clear error at each step of the way: no manifest
#     there at all, then a manifest whose `source` root is missing, then an executable that never said
#     which file holds its `main`. The last is what gives `entry` a consumer on the BUILD path: it used to
#     be discovered at the link, as `Undefined symbols: _main`.
t14="$tmp/t14"; mkdir -p "$t14"
if ( cd "$t14" && "$KAMA" run kama.json ) >"$tmp/r14a.out" 2>&1; then
    echo "check-packages: FAIL — kama run naming an absent manifest was not rejected" >&2; exit 1; fi
grep -qi "kama.json does not exist" "$tmp/r14a.out" || { echo "check-packages: FAIL — absent-manifest run error unclear:" >&2; sed 's/^/  /' "$tmp/r14a.out" >&2; exit 1; }
printf '{ "name": "t14", "version": "0.1.0", "kind": "executable", "modules": { ".": { "visibility": "internal" } } }\n' > "$t14/kama.json"
if ( cd "$t14" && "$KAMA" run kama.json ) >"$tmp/r14b.out" 2>&1; then
    echo "check-packages: FAIL — kama run with no source root was not rejected" >&2; exit 1; fi
grep -qF 'does not exist' "$tmp/r14b.out" || { echo "check-packages: FAIL — missing-source run error unclear:" >&2; sed 's/^/  /' "$tmp/r14b.out" >&2; exit 1; }
mkdir -p "$t14/src"; printf 'fn uint8 main() { return 1; }\n' > "$t14/src/main.kama"
if ( cd "$t14" && "$KAMA" run kama.json ) >"$tmp/r14c.out" 2>&1; then
    echo "check-packages: FAIL — kama run with no \"entry\" was not rejected" >&2; exit 1; fi
grep -qF 'no "entry"' "$tmp/r14c.out" || { echo "check-packages: FAIL — no-entry run error unclear:" >&2; sed 's/^/  /' "$tmp/r14c.out" >&2; exit 1; }

# 14b. The pre-1.0 `main` spelling MOVED to tools/check-manifest.sh. It stopped being a `kama run` fact
#      when the manifest reader started rejecting the key by name — every command reports it now, so it
#      belongs with the rest of the schema rejections rather than here among the run-command cases.

# ---- M3.0: SemVer version ranges (git+version, no rev) -----------------------------------------------
# A single repo tagged across several versions; each tagged commit returns a version-distinguishable value
# from area() so the built program's EXIT CODE proves which tag the resolver selected. A pre-release
# (v1.3.0-rc1) and a non-SemVer alias (nightly) must be ignored — never selected.
gv="$tmp/gv-src"; mkdir -p "$gv/src"
printf '{ "name": "gv", "version": "0.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$gv/kama.json"
git -C "$gv" init -q
gvtag() {   # $1 = return value baked into area(); $2 = tag name
    printf 'export { area };\nfn int32 area() { return %s; }\n' "$1" > "$gv/src/gv.kama"
    git -C "$gv" add -A; git -C "$gv" commit -qm "$2"; git -C "$gv" tag "$2"
}
gvtag 100 v1.0.0
gvtag 110 v1.1.0
gvtag 120 v1.2.0
gvtag 130 v1.3.0-rc1        # pre-release: not a candidate
gvtag 200 v2.0.0
git -C "$gv" tag nightly    # non-SemVer alias on the newest commit: not a candidate

CRDIR=""
check_range() {   # $1 = range, $2 = expected exit code, $3 = unique suffix
    d="$tmp/cr$3"; mkdir -p "$d/src"; CRDIR="$d"
    cat > "$d/kama.json" <<J
{ "name": "cr$3", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "gv": { "git": "file://$gv", "version": "$1" } }, "modules": { ".": { "visibility": "internal" } } }
J
    printf 'import { gv::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$d/src/main.kama"
    if ! "$KAMA" pkg install "$d/kama.json" >"$tmp/cr$3.out" 2>&1; then
        echo "check-packages: FAIL — range '$1' install errored:" >&2; sed 's/^/  /' "$tmp/cr$3.out" >&2; exit 1; fi
    if "$KAMA" build "$d/kama.json" -o "$tmp/crapp$3" >"$tmp/crb$3.out" 2>&1; then run "$tmp/crapp$3"
        [ "$RC" = "$2" ] || { echo "check-packages: FAIL — range '$1' selected the wrong version (app returned $RC, expected $2)" >&2; exit 1; }
    else echo "check-packages: FAIL — range '$1' consumer build failed:" >&2; sed 's/^/  /' "$tmp/crb$3.out" >&2; exit 1; fi
}

# 15. highest-satisfying selection across caret / tilde / comparator / wildcard.
check_range "^1.0.0" 120 15a     # >=1.0.0 <2.0.0 -> 1.2.0 (NOT the 1.3.0-rc1 pre-release, NOT 2.0.0)
grep -q '"version": "1.2.0"' "$CRDIR/kama.lock" \
    || { echo "check-packages: FAIL — ^1.0.0 did not record the resolved concrete version in the lock:" >&2; sed 's/^/  /' "$CRDIR/kama.lock" >&2; exit 1; }
grep -q '"rev": "v1.2.0"' "$CRDIR/kama.lock" \
    || { echo "check-packages: FAIL — ^1.0.0 lock did not pin the selected tag v1.2.0:" >&2; sed 's/^/  /' "$CRDIR/kama.lock" >&2; exit 1; }
check_range "~1.1.0" 110 15b     # >=1.1.0 <1.2.0 -> 1.1.0
check_range "<2.0.0" 120 15c     # comparator upper bound -> 1.2.0
check_range "*"      200 15d     # wildcard -> the absolute highest, 2.0.0

# 16. range INTERSECTION across two requestors (compatible): root wants >=1.1.0, midv wants ^1.0.0 ->
#     >=1.1.0 <2.0.0 -> a single flat gv at 1.2.0.
midv="$tmp/midv"; mkdir -p "$midv/src"
cat > "$midv/kama.json" <<J
{ "name": "midv", "kind": "library", "dependencies": { "gv": { "git": "file://$gv", "version": "^1.0.0" } }, "modules": { ".": { "visibility": "public" } } }
J
printf 'import { gv::area };\nexport { mv };\nfn int32 mv() { return area(); }\n' > "$midv/src/midv.kama"
git -C "$midv" init -q; git -C "$midv" add -A; git -C "$midv" commit -qm init; git -C "$midv" tag v1.0.0
t16="$tmp/t16"; mkdir -p "$t16/src"
cat > "$t16/kama.json" <<J
{ "name": "t16", "kind": "executable", "entry": "src/main.kama", "dependencies": {
    "gv":   { "git": "file://$gv",   "version": ">=1.1.0" },
    "midv": { "git": "file://$midv", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { gv::area, midv::mv };\nfn uint8 main() { return cast<uint8>(area() + mv()*0); }\n' > "$t16/src/main.kama"
if ! "$KAMA" pkg install "$t16/kama.json" >"$tmp/t16.out" 2>&1; then
    echo "check-packages: FAIL — intersection install errored:" >&2; sed 's/^/  /' "$tmp/t16.out" >&2; exit 1; fi
grep -q '"version": "1.2.0"' "$t16/kama.lock" \
    || { echo "check-packages: FAIL — range intersection did not resolve gv to 1.2.0:" >&2; sed 's/^/  /' "$t16/kama.lock" >&2; exit 1; }
if "$KAMA" build "$t16/kama.json" -o "$tmp/a16" >"$tmp/b16.out" 2>&1; then run "$tmp/a16"
    [ "$RC" = 120 ] || { echo "check-packages: FAIL — intersection app returned $RC, expected 120" >&2; exit 1; }
else echo "check-packages: FAIL — intersection build failed:" >&2; sed 's/^/  /' "$tmp/b16.out" >&2; exit 1; fi

# 16b. intersection forcing a DOWNGRADE: root picks 1.2.0 for <=1.2.0, then midlo's <=1.1.0 tightens it ->
#      the resolver re-resolves to 1.1.0 (the restart-with-seeded-constraint path).
midlo="$tmp/midlo"; mkdir -p "$midlo/src"
cat > "$midlo/kama.json" <<J
{ "name": "midlo", "kind": "library", "dependencies": { "gv": { "git": "file://$gv", "version": "<=1.1.0" } }, "modules": { ".": { "visibility": "public" } } }
J
printf 'import { gv::area };\nexport { ml };\nfn int32 ml() { return area(); }\n' > "$midlo/src/midlo.kama"
git -C "$midlo" init -q; git -C "$midlo" add -A; git -C "$midlo" commit -qm init; git -C "$midlo" tag v1.0.0
t16b="$tmp/t16b"; mkdir -p "$t16b/src"
cat > "$t16b/kama.json" <<J
{ "name": "t16b", "kind": "executable", "entry": "src/main.kama", "dependencies": {
    "gv":    { "git": "file://$gv",    "version": "<=1.2.0" },
    "midlo": { "git": "file://$midlo", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { gv::area, midlo::ml };\nfn uint8 main() { return cast<uint8>(area() + ml()*0); }\n' > "$t16b/src/main.kama"
if ! "$KAMA" pkg install "$t16b/kama.json" >"$tmp/t16b.out" 2>&1; then
    echo "check-packages: FAIL — downgrade install errored:" >&2; sed 's/^/  /' "$tmp/t16b.out" >&2; exit 1; fi
grep -q '"version": "1.1.0"' "$t16b/kama.lock" \
    || { echo "check-packages: FAIL — a tighter transitive range did not downgrade gv to 1.1.0:" >&2; sed 's/^/  /' "$t16b/kama.lock" >&2; exit 1; }
if "$KAMA" build "$t16b/kama.json" -o "$tmp/a16b" >"$tmp/b16b.out" 2>&1; then run "$tmp/a16b"
    [ "$RC" = 110 ] || { echo "check-packages: FAIL — downgrade app returned $RC, expected 110" >&2; exit 1; }
else echo "check-packages: FAIL — downgrade build failed:" >&2; sed 's/^/  /' "$tmp/b16b.out" >&2; exit 1; fi

# 17. DISJOINT ranges -> hard fail naming both requestors: midhi needs >=1.2.0, midlo2 needs <1.2.0.
for m in midhi:'>=1.2.0' midlo2:'<1.2.0'; do
    name=${m%%:*}; rng=${m#*:}; d="$tmp/$name"; mkdir -p "$d/src"
    cat > "$d/kama.json" <<J
{ "name": "$name", "kind": "executable", "entry": "src/main.kama", "dependencies": { "gv": { "git": "file://$gv", "version": "$rng" } }, "modules": { ".": { "visibility": "internal" } } }
J
    printf 'namespace %s;\nimport { gv::area };\nexport { v };\nfn int32 v() { return area(); }\n' "$name" > "$d/src/$name.kama"
    git -C "$d" init -q; git -C "$d" add -A; git -C "$d" commit -qm init; git -C "$d" tag v1.0.0
done
t17="$tmp/t17"; mkdir -p "$t17"
cat > "$t17/kama.json" <<J
{ "name": "t17", "kind": "executable", "entry": "src/main.kama", "dependencies": {
    "midhi":  { "git": "file://$tmp/midhi",  "rev": "v1.0.0" },
    "midlo2": { "git": "file://$tmp/midlo2", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
if "$KAMA" pkg install "$t17/kama.json" >"$tmp/e17" 2>&1; then
    echo "check-packages: FAIL — disjoint version ranges were not detected as a conflict" >&2; exit 1; fi
grep -qi "conflict" "$tmp/e17" || { echo "check-packages: FAIL — disjoint conflict not reported clearly:" >&2; sed 's/^/  /' "$tmp/e17" >&2; exit 1; }
grep -q '>=1.2.0' "$tmp/e17" && grep -q '<1.2.0' "$tmp/e17" \
    || { echo "check-packages: FAIL — disjoint conflict did not name both ranges:" >&2; sed 's/^/  /' "$tmp/e17" >&2; exit 1; }

# 18. offline byte-identical re-install: a range dep reuses the locked concrete version WITHOUT ls-remote.
off="$tmp/off"; mkdir -p "$off/src"
cat > "$off/kama.json" <<J
{ "name": "off", "kind": "executable", "entry": "src/main.kama", "dependencies": { "gv": { "git": "file://$gv", "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
J
printf 'import { gv::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$off/src/main.kama"
if ! "$KAMA" pkg install "$off/kama.json" >"$tmp/off.out" 2>&1; then
    echo "check-packages: FAIL — range offline setup install errored:" >&2; sed 's/^/  /' "$tmp/off.out" >&2; exit 1; fi
cp "$off/kama.lock" "$tmp/off.lock"
mv "$gv" "$gv.hidden"                          # repo unreachable — a warm store + lock must resolve offline
if ! "$KAMA" pkg install "$off/kama.json" >"$tmp/offb.out" 2>&1 || ! cmp -s "$tmp/off.lock" "$off/kama.lock"; then
    echo "check-packages: FAIL — range offline re-install not reproducible (lock changed or ls-remote hit):" >&2
    sed 's/^/  /' "$tmp/offb.out" >&2; diff "$tmp/off.lock" "$off/kama.lock" >&2 || true; mv "$gv.hidden" "$gv"; exit 1; fi
mv "$gv.hidden" "$gv"

# ==== M3.1a: registry protocol + `kama publish` (network-free, a file:// dir registry) ================
# `kama publish` writes a static registry (<name>/index.json + <name>/<version>.tar.gz); a registry dep
# (a bare `version` range + a `registry` base) resolves the highest version FROM the index and reduces to
# a url dep for the fetch. Everything runs against a `file://` dir — nothing needs a live host.
# Native-spelled, unlike the git repos above, because a `file://` REGISTRY is a plain directory: kama
# strips the scheme and uses the rest as a path (registryDirFromArg), then hands that same path to tar.
# Left as `/tmp/…`, native kama resolved it against the current drive (`C:\tmp\…`) while msys2's tar read
# it as `C:\msys64\tmp\…`, so publish created the staging directory in one place and tar looked in another.
# The git URLs must stay POSIX for the opposite reason — msys2's git resolves `/tmp/…` itself.
reg="$(kama_native_path "$tmp")/reg"; mkdir -p "$reg"
# `kama publish` ships exactly the files git tracks, and refuses a directory that is not a git work tree or has
# uncommitted changes (KR-100) — so every package below is committed before it is published. Quiet, because
# `mkcf` returns its directory on stdout; `--allow-empty`, because a re-publish may change nothing.
commit_all() { git -C "$1" init -q && git -C "$1" add -A && git -C "$1" commit -qm pub --allow-empty >/dev/null; }

# publish two versions of `rg` (area() returns a version-distinguishing value) by dogfooding `kama publish`.
pub_rg() {   # pub_rg <version> <area-return>
    d="$tmp/rg-src-$1"; mkdir -p "$d/src"
    printf '{ "name": "rg", "version": "%s", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' "$1" > "$d/kama.json"
    printf 'export { area };\nfn int32 area() { return %s; }\n' "$2" > "$d/src/rg.kama"
    commit_all "$d"
    ( cd "$d" && "$KAMA" publish kama.json --registry "file://$reg" )
}
# 19. publish → index + tarball + integrity; a second publish of the same version FAILS (immutability).
if ! pub_rg 1.0.0 10 >"$tmp/pub.out" 2>&1; then echo "check-packages: FAIL — publish 1.0.0 errored:" >&2; sed 's/^/  /' "$tmp/pub.out" >&2; exit 1; fi
if ! pub_rg 1.2.0 12 >>"$tmp/pub.out" 2>&1; then echo "check-packages: FAIL — publish 1.2.0 errored:" >&2; sed 's/^/  /' "$tmp/pub.out" >&2; exit 1; fi
[ -f "$reg/rg/index.json" ] && [ -f "$reg/rg/1.0.0.tar.gz" ] && [ -f "$reg/rg/1.2.0.tar.gz" ] \
    || { echo "check-packages: FAIL — publish did not populate the registry (index/tarballs)" >&2; ls -R "$reg" >&2; exit 1; }
grep -q '"integrity": "sha256-' "$reg/rg/index.json" \
    || { echo "check-packages: FAIL — index.json has no integrity" >&2; cat "$reg/rg/index.json" >&2; exit 1; }
if pub_rg 1.2.0 99 >"$tmp/repub.out" 2>&1; then echo "check-packages: FAIL — republishing 1.2.0 was allowed (immutability):" >&2; sed 's/^/  /' "$tmp/repub.out" >&2; exit 1; fi
grep -qi "immutable" "$tmp/repub.out" || { echo "check-packages: FAIL — republish rejection message unclear:" >&2; sed 's/^/  /' "$tmp/repub.out" >&2; exit 1; }

# a consumer with a registry dep + a caret range resolves the HIGHEST version (1.2.0), fetches into the
# store, links the view, records source:"registry" + version + integrity, and the built program runs (=12).
rc1="$tmp/rc1"; mkdir -p "$rc1/src"
cat > "$rc1/kama.json" <<JSON
{ "name": "rc1", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "rg": { "version": "^1.0.0", "registry": "file://$reg" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { rg::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$rc1/src/main.kama"
if ! "$KAMA" pkg install "$rc1/kama.json" >"$tmp/rc1.out" 2>&1; then echo "check-packages: FAIL — registry install errored:" >&2; sed 's/^/  /' "$tmp/rc1.out" >&2; exit 1; fi
# a two-part range (`^1.0`) is refused, and the message names the three-part form — "an invalid version range"
# alone left the reader to guess what was wrong with `^1.0`.
rcr="$tmp/rc-range"; mkdir -p "$rcr/src"; cp "$rc1/src/main.kama" "$rcr/src/"
sed 's/"\^1\.0\.0"/"^1.0"/' "$rc1/kama.json" > "$rcr/kama.json"
if "$KAMA" pkg install "$rcr/kama.json" >"$tmp/rcr.out" 2>&1; then echo "check-packages: FAIL — a two-part range installed" >&2; exit 1; fi
grep -q "invalid version range \"\^1\.0\".*all three MAJOR.MINOR.PATCH parts" "$tmp/rcr.out" \
    || { echo "check-packages: FAIL — two-part range refusal does not name the three-part form:" >&2; sed 's/^/  /' "$tmp/rcr.out" >&2; exit 1; }
lock="$rc1/kama.lock"
grep -q '"source": "registry"' "$lock" && grep -q '"version": "1.2.0"' "$lock" && grep -q '"integrity": "sha256-' "$lock" \
    || { echo "check-packages: FAIL — registry lock missing source/version/integrity:" >&2; sed 's/^/  /' "$lock" >&2; exit 1; }
case "$(kama_native_path "$(readlink "$rc1/.kama/deps/rg" 2>/dev/null || echo /nonexistent)")" in
    "$KAMA_STORE"/rg-*) : ;;
    *) echo "check-packages: FAIL — .kama/deps/rg does not link into the store" >&2; exit 1 ;;
esac
if "$KAMA" build "$rc1/kama.json" -o "$tmp/rcapp" >"$tmp/rc1b.out" 2>&1; then
    if "$tmp/rcapp"; then rrc=0; else rrc=$?; rc=$rrc; fi
    [ "$rc" = 12 ] || { echo "check-packages: FAIL — registry consumer returned $rc, expected 12 (highest = 1.2.0)" >&2; exit 1; }
else echo "check-packages: FAIL — build of the registry consumer failed:" >&2; sed 's/^/  /' "$tmp/rc1b.out" >&2; exit 1; fi

# 20. transitive from a registry: `hi` (registry) depends on `rg` (registry); a consumer of `hi` resolves
# both from the fetched manifest (child deps read from the tarball, exactly like a url dep).
hi="$tmp/hi-src"; mkdir -p "$hi/src"
cat > "$hi/kama.json" <<JSON
{ "name": "hi", "version": "1.0.0", "kind": "library",
  "dependencies": { "rg": { "version": "^1.0.0", "registry": "file://$reg" } }, "modules": { ".": { "visibility": "public" } } }
JSON
printf 'import { rg::area };\nexport { total };\nfn int32 total() { return area() + 8; }\n' > "$hi/src/hi.kama"
commit_all "$hi"
"$KAMA" pkg install "$hi/kama.json" >"$tmp/hiin.out" 2>&1 \
    || { echo "check-packages: FAIL — installing hi's own dependency errored:" >&2; sed 's/^/  /' "$tmp/hiin.out" >&2; exit 1; }   # publish checks a package against it
if ! ( cd "$hi" && "$KAMA" publish kama.json --registry "file://$reg" ) >"$tmp/hipub.out" 2>&1; then echo "check-packages: FAIL — publish hi errored:" >&2; sed 's/^/  /' "$tmp/hipub.out" >&2; exit 1; fi
rc2="$tmp/rc2"; mkdir -p "$rc2/src"
cat > "$rc2/kama.json" <<JSON
{ "name": "rc2", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "hi": { "version": "^1.0.0", "registry": "file://$reg" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { hi::total };\nfn uint8 main() { return cast<uint8>(total()); }\n' > "$rc2/src/main.kama"
if ! "$KAMA" pkg install "$rc2/kama.json" >"$tmp/rc2.out" 2>&1; then echo "check-packages: FAIL — transitive registry install errored:" >&2; sed 's/^/  /' "$tmp/rc2.out" >&2; exit 1; fi
grep -q '"hi"' "$rc2/kama.lock" && grep -q '"rg"' "$rc2/kama.lock" \
    || { echo "check-packages: FAIL — transitive registry install did not resolve both hi and rg:" >&2; sed 's/^/  /' "$rc2/kama.lock" >&2; exit 1; }
if "$KAMA" build "$rc2/kama.json" -o "$tmp/rc2app" >"$tmp/rc2b.out" 2>&1; then
    if "$tmp/rc2app"; then rc=0; else rc=$?; fi
    [ "$rc" = 20 ] || { echo "check-packages: FAIL — transitive consumer returned $rc, expected 20 (12 + 8)" >&2; exit 1; }
else echo "check-packages: FAIL — build of the transitive consumer failed:" >&2; sed 's/^/  /' "$tmp/rc2b.out" >&2; exit 1; fi

# 21. offline byte-identical re-install: remove the registry dir; a warm store + lock resolves with NO
# index fetch (the registry-dep analog of the git-range offline path).
cp "$rc2/kama.lock" "$tmp/rc2.lock"
mv "$reg" "$reg.hidden"                         # registry unreachable — the lock + warm store must suffice
if ! "$KAMA" pkg install "$rc2/kama.json" >"$tmp/rc2off.out" 2>&1 || ! cmp -s "$tmp/rc2.lock" "$rc2/kama.lock"; then
    echo "check-packages: FAIL — registry offline re-install not reproducible (lock changed or index hit):" >&2
    sed 's/^/  /' "$tmp/rc2off.out" >&2; diff "$tmp/rc2.lock" "$rc2/kama.lock" >&2 || true; mv "$reg.hidden" "$reg"; exit 1; fi
mv "$reg.hidden" "$reg"

# ==== M3.1b: scopes + `registries` config + dependency-confusion guard =================================
# A scoped `@acme/foo` imports under its BARE last segment (`foo`) unless its consumer names it otherwise; the scope selects which registry
# routes the fetch (via `registries` config). The lock pins content identity (the integrity), not the URI.

# 22. scoped routing + opt-out-of-default. Publish `@acme/sc` to a scope registry; a consumer routes
# `@acme` to it (and drops the default), imports it as `sc`, builds, and runs.
areg="$(kama_native_path "$tmp")/areg"; mkdir -p "$areg"
sc="$tmp/sc-src"; mkdir -p "$sc/src"
printf '{ "name": "@acme/sc", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$sc/kama.json"
printf 'export { val };\nfn int32 val() { return 7; }\n' > "$sc/src/sc.kama"
commit_all "$sc"
if ! ( cd "$sc" && "$KAMA" publish kama.json --registry "file://$areg" ) >"$tmp/scpub.out" 2>&1; then echo "check-packages: FAIL — publish @acme/sc errored:" >&2; sed 's/^/  /' "$tmp/scpub.out" >&2; exit 1; fi
[ -f "$areg/@acme/sc/index.json" ] || { echo "check-packages: FAIL — scoped publish path wrong (no @acme/sc/index.json)" >&2; find "$areg" >&2; exit 1; }
scp="$tmp/scp"; mkdir -p "$scp/src"
cat > "$scp/kama.json" <<JSON
{ "name": "scp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "registries": { "default": false, "@acme": "file://$areg" },
  "dependencies": { "@acme/sc": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { sc::val };\nfn uint8 main() { return cast<uint8>(val()); }\n' > "$scp/src/main.kama"
if ! "$KAMA" pkg install "$scp/kama.json" >"$tmp/scp.out" 2>&1; then echo "check-packages: FAIL — scoped install errored:" >&2; sed 's/^/  /' "$tmp/scp.out" >&2; exit 1; fi
[ -L "$scp/.kama/deps/@acme/sc" ] || { echo "check-packages: FAIL — the view does not hold @acme/sc by its full name (.kama/deps/@acme/sc, KR-291)" >&2; find "$scp/.kama/deps" >&2; exit 1; }
mkdir -p "$tmp/scc"
if "$KAMA" build "$scp/kama.json" -o "$tmp/scc/scapp" --keep-c >"$tmp/scb.out" 2>&1; then
    if "$tmp/scc/scapp"; then rc=0; else rc=$?; fi
    [ "$rc" = 7 ] || { echo "check-packages: FAIL — scoped consumer returned $rc, expected 7" >&2; exit 1; }
else echo "check-packages: FAIL — build of the scoped consumer failed:" >&2; sed 's/^/  /' "$tmp/scb.out" >&2; exit 1; fi
# A scoped package's C names carry its scope (KR-291): `@acme/sc`'s `val` is `kS_acme__sc__val`, so another
# scope's `sc` could never share it, and `kama demangle` reads it back as the package's full name.
scc=$(kama_kept_c "$tmp/scc/scapp")   # the build's own directory, where --keep-c keeps the C (KR-586)
grep -q 'kS_acme__sc__val' "$scc"/*.c "$scc"/*.h 2>/dev/null \
    || { echo "check-packages: FAIL — @acme/sc's val is not kS_acme__sc__val in the emitted C:" >&2; grep -oh '[A-Za-z_]*val\b' "$scc"/*.c | sort -u | head -5 >&2; exit 1; }
dm=$("$KAMA" demangle "$scp/kama.json" -- kS_acme__sc__val 2>&1) || true
[ "$dm" = "@acme/sc::val" ] || { echo "check-packages: FAIL — kS_acme__sc__val demangled to \`$dm\`, expected \`@acme/sc::val\`" >&2; exit 1; }
# opt-out: an UNSCOPED name with `default:false` and no source is unresolvable (a clean hard error).
opo="$tmp/opo"; mkdir -p "$opo"
cat > "$opo/kama.json" <<JSON
{ "name": "opo", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "registries": { "default": false },
  "dependencies": { "sc": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$opo/kama.json" >"$tmp/opo.out" 2>&1; then echo "check-packages: FAIL — opt-out did not make an unscoped dep unresolvable" >&2; exit 1; fi
grep -qi "no registry configured" "$tmp/opo.out" || { echo "check-packages: FAIL — opt-out error message unclear:" >&2; sed 's/^/  /' "$tmp/opo.out" >&2; exit 1; }

# 23. re-pointable scope + the confusion guard. `cf` published with the SAME bytes to two registries and
# DIFFERENT bytes (same version) to a third. Re-pointing to the same-bytes mirror re-resolves with an
# unchanged integrity; re-pointing to the different-bytes mirror is a hard error.
# Native-spelled: these three are REGISTRIES (see the note at `reg=` above), not git repos.
ntmp=$(kama_native_path "$tmp")
ra="$ntmp/cf-a"; rb="$ntmp/cf-b"; rc_="$ntmp/cf-c"; mkdir -p "$ra" "$rb" "$rc_"
mkcf() { d="$tmp/cf-src-$1"; mkdir -p "$d/src"; printf '{ "name": "cf", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$d/kama.json"; printf 'export { val };\nfn int32 val() { return %s; }\n' "$2" > "$d/src/cf.kama"; commit_all "$d"; echo "$d"; }
csame=$(mkcf same 3); cdiff=$(mkcf diff 4)
( cd "$csame" && "$KAMA" publish kama.json --registry "file://$ra" ) >/dev/null 2>&1
( cd "$csame" && "$KAMA" publish kama.json --registry "file://$rb" ) >/dev/null 2>&1
( cd "$cdiff" && "$KAMA" publish kama.json --registry "file://$rc_" ) >/dev/null 2>&1
cfp="$tmp/cfp"; mkdir -p "$cfp"
cfjson() { cat > "$cfp/kama.json" <<JSON
{ "name": "cfp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "registries": { "default": "file://$1" },
  "dependencies": { "cf": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
}
cfjson "$ra"; "$KAMA" pkg install "$cfp/kama.json" >/dev/null 2>&1
int_a=$(grep -o 'sha256-[0-9a-f]*' "$cfp/kama.lock" | head -1)
cfjson "$rb"
if ! "$KAMA" pkg install "$cfp/kama.json" >"$tmp/cfb.out" 2>&1; then echo "check-packages: FAIL — re-point to same-bytes mirror errored:" >&2; sed 's/^/  /' "$tmp/cfb.out" >&2; exit 1; fi
int_b=$(grep -o 'sha256-[0-9a-f]*' "$cfp/kama.lock" | head -1)
[ "$int_a" = "$int_b" ] || { echo "check-packages: FAIL — re-point to same bytes changed the integrity ($int_a -> $int_b)" >&2; exit 1; }
cfjson "$rc_"
if "$KAMA" pkg install "$cfp/kama.json" >"$tmp/cfc.out" 2>&1; then echo "check-packages: FAIL — confusion guard let a different-bytes mirror install" >&2; exit 1; fi
grep -qi "confusion" "$tmp/cfc.out" || { echo "check-packages: FAIL — confusion-guard message unclear:" >&2; sed 's/^/  /' "$tmp/cfc.out" >&2; exit 1; }

# 24. import-name collision: two DIFFERENT scopes exposing the same bare name to ONE consumer -> a hard error that
# names the fix, a local name with `package` (KR-291; the KR-291 section below covers what that fix builds).
creg="$(kama_native_path "$tmp")/creg"; mkdir -p "$creg"
for scp2 in acme other; do d="$tmp/col-$scp2"; mkdir -p "$d/src"; printf '{ "name": "@%s/cn", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' "$scp2" > "$d/kama.json"; printf 'export { val };\nfn int32 val() { return 1; }\n' > "$d/src/cn.kama"; commit_all "$d"; ( cd "$d" && "$KAMA" publish kama.json --registry "file://$creg" ) >/dev/null 2>&1; done
colp="$tmp/colp"; mkdir -p "$colp"
cat > "$colp/kama.json" <<JSON
{ "name": "colp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "registries": { "default": false, "@acme": "file://$creg", "@other": "file://$creg" },
  "dependencies": { "@acme/cn": { "version": "^1.0.0" }, "@other/cn": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$colp/kama.json" >"$tmp/colp.out" 2>&1; then echo "check-packages: FAIL — import-name collision was not rejected" >&2; exit 1; fi
grep -qi "collision" "$tmp/colp.out" || { echo "check-packages: FAIL — collision message unclear:" >&2; sed 's/^/  /' "$tmp/colp.out" >&2; exit 1; }
# ...and a refused install leaves the view it found (KR-218): through 0.9.692 it returned with `.kama/deps/cn` half-linked,
# and `kama build` built that tree without a word. Install the one dependency, then refuse the pair: the view is unchanged.
[ ! -e "$colp/.kama/deps" ] || { echo "check-packages: FAIL — a refused install left a view behind:" >&2; ls -la "$colp/.kama" >&2; exit 1; }
cat > "$colp/kama.json" <<JSON
{ "name": "colp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "registries": { "default": false, "@acme": "file://$creg", "@other": "file://$creg" },
  "dependencies": { "@acme/cn": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
"$KAMA" pkg install "$colp/kama.json" >"$tmp/colp1.out" 2>&1 || { echo "check-packages: FAIL — the one-dependency install failed:" >&2; sed 's/^/  /' "$tmp/colp1.out" >&2; exit 1; }
view_before=$(ls -lR "$colp/.kama/deps" | sed 1d)
# The collision is now one consumer's, refused as its manifest is read — so this one sits in a path dependency,
# reached once the install has begun staging the view.
colmid="$tmp/colmid"; mkdir -p "$colmid/src"
printf '{ "name": "colmid", "version": "0.1.0", "kind": "library", "dependencies": { "@acme/cn": { "version": "^1.0.0" }, "@other/cn": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "public" } } }\n' > "$colmid/kama.json"
printf 'export { m };\nfn int32 m() { return 1; }\n' > "$colmid/src/colmid.kama"
cat > "$colp/kama.json" <<JSON
{ "name": "colp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "registries": { "default": false, "@acme": "file://$creg", "@other": "file://$creg" },
  "dependencies": { "@acme/cn": { "version": "^1.0.0" }, "colmid": { "path": "../colmid" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$colp/kama.json" >"$tmp/colp2.out" 2>&1; then echo "check-packages: FAIL — import-name collision was not rejected over an existing view" >&2; exit 1; fi
grep -qi "collision" "$tmp/colp2.out" || { echo "check-packages: FAIL — a dependency's own collision was not named:" >&2; sed 's/^/  /' "$tmp/colp2.out" >&2; exit 1; }
[ "$(ls -lR "$colp/.kama/deps" | sed 1d)" = "$view_before" ] || { echo "check-packages: FAIL — a refused install changed the view it found" >&2; ls -l "$colp/.kama/deps" >&2; exit 1; }
for st in deps.staging dev-deps.staging; do [ ! -e "$colp/.kama/$st" ] || { echo "check-packages: FAIL — a refused install left .kama/$st behind" >&2; exit 1; }; done
# An application named like a dependency's module (KR-218): its root module would shadow that dependency in every
# module that imports it. Refused at install, naming the project's own name...
appn="$tmp/appn"; mkdir -p "$appn/src"; printf 'fn uint8 main() { return 0; }\n' > "$appn/src/main.kama"
cat > "$appn/kama.json" <<JSON
{ "name": "cn", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "registries": { "default": false, "@acme": "file://$creg" },
  "dependencies": { "@acme/cn": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$appn/kama.json" >"$tmp/appn.out" 2>&1; then echo "check-packages: FAIL — a project named like its dependency's module installed" >&2; exit 1; fi
grep -q "this project's own name" "$tmp/appn.out" || { echo "check-packages: FAIL — the project-name clash did not say so:" >&2; sed 's/^/  /' "$tmp/appn.out" >&2; exit 1; }
[ ! -e "$appn/.kama/deps" ] || { echo "check-packages: FAIL — the refused install left a view behind" >&2; exit 1; }
# ...and refused at build over a view already on disk (an older install, or a project renamed since).
mkdir -p "$appn/.kama" && cp -R "$colp/.kama/deps" "$appn/.kama/deps"
if "$KAMA" build "$appn/kama.json" -o "$tmp/appn-bin" >"$tmp/appn-b.out" 2>&1; then echo "check-packages: FAIL — a project named like an installed dependency built" >&2; exit 1; fi
grep -q "this project's own name" "$tmp/appn-b.out" || { echo "check-packages: FAIL — the build did not name the clash:" >&2; sed 's/^/  /' "$tmp/appn-b.out" >&2; exit 1; }

# ==== KR-100: publish ships exactly the files git tracks =================================================
# Publish used to tar the DIRECTORY, so a gitignored `.env` landed in a tarball the registry keeps forever — and
# on macOS every file gained a hidden AppleDouble `._` twin. Members are read with Python's tarfile, NEVER
# `tar -t`: macOS's tar hides the `._` entries it writes itself, which is exactly how they went unseen. Without
# python3 the exit-code cases still run and the member-set assertions are skipped.
kreg="$(kama_native_path "$tmp")/kreg"; mkdir -p "$kreg"
kfail() { echo "check-packages: FAIL — $1" >&2; if [ -n "${2:-}" ]; then sed 's/^/  /' "$2" >&2; fi; exit 1; }
kpub() { kd=$1; shift; ( cd "$kd" && "$KAMA" publish kama.json "$@" ); }
kpkg() {   # kpkg <dir> <name> <version>: a one-file library, not yet committed
    mkdir -p "$1/src"
    printf '{ "name": "%s", "version": "%s", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' "$2" "$3" > "$1/kama.json"
    printf 'export { v };\nfn int32 v() { return 1; }\n' > "$1/src/$2.kama"
}
# kmembers <tgz> <expected, one per line>: the tarball's FILES, wrapper directory peeled, must be exactly these.
# Bytes, not print(): a native Windows python — mingw's, which UCRT64's PATH puts ahead of msys2's own — writes
# each "\n" as "\r\n", and the list then differs from the expected one by nothing anyone can see.
if command -v python3 >/dev/null 2>&1; then KPY=1; KRNOTE="exact member sets via tarfile"; else KPY=; KRNOTE="member sets skipped (no python3)"; fi
kmembers() {
    [ -n "$KPY" ] || return 0
    got=$(python3 -c 'import sys,tarfile; sys.stdout.buffer.write("\n".join(sorted(m.name.split("/",1)[1] for m in tarfile.open(sys.argv[1]) if not m.isdir())).encode())' "$1")
    [ "$got" = "$2" ] || { printf 'check-packages: FAIL — %s holds the wrong files\n  expected:\n%s\n  got:\n%s\n' "$1" "$2" "$got" >&2; exit 1; }
}

# 26a. outside a git work tree: refused, and nothing reaches the registry. The ceiling keeps an enclosing
# repository (a TMPDIR inside one) from turning this into a pass.
ng="$tmp/kr-nogit"; kpkg "$ng" ng 1.0.0
if GIT_CEILING_DIRECTORIES="$tmp" kpub "$ng" --registry "file://$kreg" >"$tmp/ng.out" 2>&1; then kfail "publish outside git was allowed" "$tmp/ng.out"; fi
grep -q "not in a git work tree" "$tmp/ng.out" || kfail "outside-git refusal message unclear" "$tmp/ng.out"
[ ! -e "$kreg/ng" ] || kfail "a refused publish still wrote into the registry"

# 26b. the leak as measured: a gitignored `.env` and an untracked (not ignored) file are NOT shipped, and the
# untracked file does not count as a dirty tree either. The index names the commit the tarball is.
lk="$tmp/kr-leak"; kpkg "$lk" lk 1.0.0
printf '.env\n.env.local\n' > "$lk/.gitignore"
echo 'API_TOKEN=supersecret' > "$lk/.env"; echo 'X=1' > "$lk/.env.local"
commit_all "$lk"
echo notes > "$lk/notes.txt"
kpub "$lk" --registry "file://$kreg" >"$tmp/lk.out" 2>&1 || kfail "publish of a clean git package errored" "$tmp/lk.out"
kmembers "$kreg/lk/1.0.0.tar.gz" ".gitignore
kama.json
src/lk.kama"
if gzip -dc "$kreg/lk/1.0.0.tar.gz" | grep -q supersecret; then kfail "the gitignored .env is in the tarball"; fi
grep -q "\"revision\": \"git:$(git -C "$lk" rev-parse HEAD)\"" "$kreg/lk/index.json" \
    || kfail "the index entry does not record the published commit" "$kreg/lk/index.json"

# 26c. a dirty tree is refused — a modified tracked file, and a staged-but-uncommitted one — and naming the
# file. The version is bumped so immutability cannot be the reason for the refusal.
sed 's/1\.0\.0/1.0.1/' "$lk/kama.json" > "$tmp/kj" && mv "$tmp/kj" "$lk/kama.json"
echo '// edit' >> "$lk/src/lk.kama"
if kpub "$lk" --registry "file://$kreg" >"$tmp/dirty.out" 2>&1; then kfail "publish of a modified tracked file was allowed" "$tmp/dirty.out"; fi
grep -q "uncommitted changes" "$tmp/dirty.out" && grep -q "src/lk.kama" "$tmp/dirty.out" || kfail "dirty-tree refusal message unclear" "$tmp/dirty.out"
git -C "$lk" add -A
if kpub "$lk" --registry "file://$kreg" >"$tmp/staged.out" 2>&1; then kfail "publish of a staged, uncommitted change was allowed" "$tmp/staged.out"; fi
grep -q "uncommitted changes" "$tmp/staged.out" || kfail "staged-change refusal message unclear" "$tmp/staged.out"
git -C "$lk" commit -qm edit
kpub "$lk" --registry "file://$kreg" >"$tmp/lk2.out" 2>&1 || kfail "publish after committing errored" "$tmp/lk2.out"

# 26d/e. a package in a SUBDIRECTORY of a larger repository. Before it is added its manifest is untracked:
# refused. Once committed it ships only its own files, rooted at itself — and not the files it tracks that no
# package ships (a root `kama.lock`, a build-output tree).
mono="$tmp/kr-mono"; mkdir -p "$mono/other"; echo top > "$mono/top.txt"; echo x > "$mono/other/x.kama"
git -C "$mono" init -q; git -C "$mono" add -A; git -C "$mono" commit -qm top
kpkg "$mono/pkgs/p" p 1.0.0
if kpub "$mono/pkgs/p" --registry "file://$kreg" >"$tmp/mono1.out" 2>&1; then kfail "publish with an untracked kama.json was allowed" "$tmp/mono1.out"; fi
grep -q "is not tracked by git" "$tmp/mono1.out" || kfail "untracked-manifest refusal message unclear" "$tmp/mono1.out"
mkdir -p "$mono/pkgs/p/out"; echo junk > "$mono/pkgs/p/out/junk.txt"; echo '{}' > "$mono/pkgs/p/kama.lock"
git -C "$mono" add -A; git -C "$mono" commit -qm p
kpub "$mono/pkgs/p" --registry "file://$kreg" >"$tmp/mono2.out" 2>&1 || kfail "publish of a subdirectory package errored" "$tmp/mono2.out"
kmembers "$kreg/p/1.0.0.tar.gz" "kama.json
src/p.kama"

# 26f. submodules: a checked-out one ships its tracked files (and not an untracked stray inside it). One that is
# not checked out is refused: `status` cannot see it, and it would ship as an empty directory — the package
# missing the files its commit names. `protocol.file.allow`: git refuses a local-path submodule by default.
subr="$tmp/kr-subrepo"; mkdir -p "$subr"; echo 'int vendored;' > "$subr/lib.c"; commit_all "$subr"
sp="$tmp/kr-sp"; kpkg "$sp" sp 1.0.0
git -C "$sp" init -q
git -C "$sp" -c protocol.file.allow=always submodule add -q "$subr" vendor/sub >"$tmp/spadd.out" 2>&1 || kfail "could not add a submodule" "$tmp/spadd.out"
git -C "$sp" add -A; git -C "$sp" commit -qm sp
echo stray > "$sp/vendor/sub/stray.txt"
kpub "$sp" --registry "file://$kreg" >"$tmp/sp.out" 2>&1 || kfail "publish with a checked-out submodule errored" "$tmp/sp.out"
kmembers "$kreg/sp/1.0.0.tar.gz" ".gitmodules
kama.json
src/sp.kama
vendor/sub/lib.c"
sp2="$tmp/kr-sp2"; git clone -q "$sp" "$sp2"   # no --recurse-submodules: vendor/sub is not checked out
sed 's/1\.0\.0/1.0.1/' "$sp2/kama.json" > "$tmp/kj" && mv "$tmp/kj" "$sp2/kama.json"; git -C "$sp2" commit -qam v
if kpub "$sp2" --registry "file://$kreg" >"$tmp/sp2.out" 2>&1; then kfail "publish with a submodule not checked out was allowed" "$tmp/sp2.out"; fi
grep -q "is not checked out" "$tmp/sp2.out" || kfail "submodule refusal message unclear" "$tmp/sp2.out"

# 26g. the COMMITTED bytes ship, not the checkout's: a clone with core.autocrlf=true has CRLF on disk (Git for
# Windows installs that way) and a clean status, and publishes the byte-identical tarball the LF checkout
# does. The `\r` count proves the clone really converted — otherwise this case would pass vacuously.
eo="$tmp/kr-eol"; kpkg "$eo" eo 1.0.0; commit_all "$eo"
eo2="$tmp/kr-eol-crlf"; git clone -q -c core.autocrlf=true "$eo" "$eo2"
[ "$(tr -cd '\r' < "$eo2/src/eo.kama" | wc -c | tr -d ' ')" -gt 0 ] || kfail "the autocrlf clone has no CRLF on disk — this case proves nothing"
kreg2="$(kama_native_path "$tmp")/kreg2"; mkdir -p "$kreg2"
kpub "$eo" --registry "file://$kreg" >"$tmp/eo.out" 2>&1 || kfail "publish of the LF checkout errored" "$tmp/eo.out"
kpub "$eo2" --registry "file://$kreg2" >"$tmp/eo2.out" 2>&1 || kfail "publish of the CRLF checkout errored" "$tmp/eo2.out"
cmp -s "$kreg/eo/1.0.0.tar.gz" "$kreg2/eo/1.0.0.tar.gz" || kfail "a CRLF checkout of the same commit published different bytes"

# 26h. a file stored through a git filter (Git LFS) is refused: its committed bytes are a pointer, not the
# file. The attribute alone decides — git-lfs need not be installed for the shape to be caught.
lf="$tmp/kr-lfs"; kpkg "$lf" lf 1.0.0
printf '*.bin filter=lfs diff=lfs merge=lfs -text\n' > "$lf/.gitattributes"; printf 'bytes' > "$lf/asset.bin"
commit_all "$lf"
if kpub "$lf" --registry "file://$kreg" >"$tmp/lf.out" 2>&1; then kfail "a file under the lfs filter was published" "$tmp/lf.out"; fi
grep -q "asset.bin. is stored through the git filter .lfs." "$tmp/lf.out" || kfail "filter refusal message unclear" "$tmp/lf.out"

# 26i. ONE commit, ONE sha256, on every machine and every leg. The archive is written by kama itself
# (src/kama.archive.cpp) — owner, time, modes, order and the deflate stream fixed — so this integrity is a
# constant. A change here means every rebuild of an already-published version stops matching its index
# entry: change the writer only on purpose, and then this number with it. Both the chmod and `--chmod=+x`:
# the index carries the mode where core.fileMode=false (Windows) ignores the disk, and the disk has to
# agree where it does not, or the tree is dirty.
gd="$tmp/kr-golden"; kpkg "$gd" golden 1.0.0
mkdir -p "$gd/tools" "$gd/docs/a_directory_name_long_enough_to_need/a_pax_path_record_in_the_tar"
printf '#!/bin/sh\necho golden\n' > "$gd/tools/run.sh"; chmod +x "$gd/tools/run.sh"
printf '# notes\n' > "$gd/docs/a_directory_name_long_enough_to_need/a_pax_path_record_in_the_tar/notes.md"
git -C "$gd" init -q; git -C "$gd" add -A; git -C "$gd" add --chmod=+x tools/run.sh; git -C "$gd" commit -qm golden
kpub "$gd" --registry "file://$kreg" >"$tmp/gd.out" 2>&1 || kfail "publish of the golden package errored" "$tmp/gd.out"
KR_GOLDEN=sha256-b85797ac9a226307c038ac914eef5a38d7e3e1c9f85ff5ba6b8f07534e4e18c0
grep -q "\"integrity\": \"$KR_GOLDEN\"" "$kreg/golden/index.json" \
    || kfail "the golden package's integrity moved — the archive writer's bytes changed (expected $KR_GOLDEN)" "$kreg/golden/index.json"

# 26i'. std can rebuild it. The same tarball, read through `TarReader` over `GzipReader` and written back through `TarWriter` over `GzipWriter` at
# `DeflateLevel::Frozen`, is the same bytes (KR-5, ruling 7): two independent encoders agreeing to the byte, which is why `Frozen` costs no second
# promise, and what lets `kama publish` move onto std when the compiler self-hosts.
cat > "$tmp/gdrt.kama" <<'KREOF'
import { std::archive::tar::TarReader, std::archive::tar::TarWriter, std::archive::tar::TarHeader, std::archive::tar::TarEndMarker, std::compress::gzip::GzipReader,
         std::compress::gzip::GzipWriter, std::compress::gzip::GzipMembers, std::compress::deflate::DeflateLevel, std::collections::DynamicArray,
         std::collections::FixedArray, std::collections::View, std::fs::readFile, std::fs::writeFile, std::io::Writer, std::io::BufReader, std::io::SliceReader,
         std::io::IoError };
type resource Sink implements Writer {
    DynamicArray<uint8> got;
    public ctor make() { this.got = DynamicArray.empty(); }
    public fn Result<isize, IoError> write(View<const uint8> bytes) {
        for (isize k = 0; k < bytes.length(); k = k + 1) { this.got.add(item: bytes[k]); }
        return Result::Ok(value: bytes.length());
    }
    public fn Result<Unit, IoError> flush() { return Result::Ok(value: Unit::Unit); }
    public give fn DynamicArray<uint8> bytes() { return give this.got; }
}
fn uint8 main() {
    DynamicArray<uint8> gz = match (readFile(path: "in.tar.gz")) { case Ok(value: b): give b; case Err(error: e): { return 1; } };
    GzipReader<SliceReader> g = GzipReader.make(source: BufReader.make(inner: SliceReader.fromBytes(bytes: give gz)), limit: 1000000000ui64, members: GzipMembers::All);
    TarReader<GzipReader<SliceReader>> r = TarReader.make(source: give g, endMarker: TarEndMarker::Required);
    TarWriter<GzipWriter<Sink>> w = TarWriter.make(sink: GzipWriter.make(sink: Sink.make(), level: DeflateLevel::Frozen));
    FixedArray<uint8> buf = FixedArray.make(size: 4096);
    while (true) {
        Optional<TarHeader> next = match (r.next()) { case Ok(value: o): give o; case Err(error: e): { return 2; } };
        bool done = false;
        match (give next) {
            case None: { done = true; }
            case Some(value: h): {
                match (w.begin(header: h)) { case Ok(value: _): { } case Err(error: e): { return 3; } };
                while (true) {
                    isize n = match (r.read(into: buf.viewMut())) { case Ok(value: k): k; case Err(error: e): { return 4; } };
                    if (n == 0) { break; }
                    match (w.write(bytes: buf.view().slice(from: 0, count: n))) { case Ok(value: m): { } case Err(error: e): { return 5; } };
                }
            }
        };
        if (done) { break; }
    }
    GzipWriter<Sink> gw = match (give w.finish()) { case Ok(value: x): give x; case Err(error: u): { return 6; } };
    DynamicArray<uint8> again = match (give gw.finish()) {
        case Ok(value: s): { Sink d = give s; := give d.bytes(); }
        case Err(error: u): { return 7; }
    };
    match (writeFile(path: "out.tar.gz", bytes: again)) { case Ok(value: k): { } case Err(error: e): { return 8; } };
    return 0;
}
KREOF
"$KAMA" build "$tmp/gdrt.kama" -o "$tmp/gdrt" >"$tmp/gdrt.log" 2>&1 || kfail "std's round trip of the golden tarball does not build" "$tmp/gdrt.log"
gdtgz=$(find "$kreg/golden" -name '*.tar.gz' | head -1)
[ -n "$gdtgz" ] || kfail "the golden package left no tarball in the registry"
mkdir -p "$tmp/gdrt.d"; cp "$gdtgz" "$tmp/gdrt.d/in.tar.gz"
( cd "$tmp/gdrt.d" && "$tmp/gdrt" ) >"$tmp/gdrt.log" 2>&1 || kfail "std's round trip of the golden tarball failed" "$tmp/gdrt.log"
cmp -s "$tmp/gdrt.d/in.tar.gz" "$tmp/gdrt.d/out.tar.gz" || kfail "std rewrote the golden tarball to different bytes: \`Frozen\`'s promise is broken"

# 26j. a tracked symlink is refused by name, at publish and at --dry-run: a package holds regular files only (KR-260),
# Go's rule. It shipped as a link through 0.9.783, which git on Windows checks out as a text file, so the package built
# differently there. Leaving it out with `publish.exclude` publishes. POSIX only: msys2's `ln -s` copies.
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) : ;; *)
    sl="$tmp/kr-link"; kpkg "$sl" sl 1.0.0; ln -s src/sl.kama "$sl/alias.kama"; commit_all "$sl"
    if kpub "$sl" --registry "file://$kreg" >"$tmp/sl.out" 2>&1; then kfail "publish accepted a tracked symlink" "$tmp/sl.out"; fi
    grep -q '^    alias.kama$' "$tmp/sl.out" && grep -q 'a package holds regular files only' "$tmp/sl.out" \
        || kfail "a tracked symlink was refused, but not by name" "$tmp/sl.out"
    [ ! -e "$kreg/sl/1.0.0.tar.gz" ] || kfail "a refused publish left an archive in the registry"
    if kpub "$sl" --dry-run >"$tmp/sld.out" 2>&1; then kfail "--dry-run accepted a tracked symlink" "$tmp/sld.out"; fi
    grep -q '^    alias.kama$' "$tmp/sld.out" || kfail "--dry-run did not name the tracked symlink" "$tmp/sld.out"
    printf '{ "name": "sl", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } }, "kama": ">=0.9.453", "publish": { "exclude": ["alias.kama"] } }\n' > "$sl/kama.json"
    git -C "$sl" commit -qam exclude
    kpub "$sl" --registry "file://$kreg" >"$tmp/sle.out" 2>&1 || kfail "publish with the link left out by publish.exclude errored" "$tmp/sle.out" ;;
esac

# 26k. the secret backstop: a secret-shaped file git TRACKS is refused, every one named, with the advice to rotate
# it. The list is the registry's own (tools/check.py in cosmic-canopy/kama-registry). A template ships, and
# doing what the message says — `git rm --cached` — is enough to publish.
sk="$tmp/kr-secret"; kpkg "$sk" sk 1.0.0; mkdir -p "$sk/config" "$sk/certs"
for f in .env config/.env.production certs/server.pem id_ed25519; do echo 'SECRET=x' > "$sk/$f"; done
echo 'SECRET=' > "$sk/.env.example"
commit_all "$sk"
if kpub "$sk" --registry "file://$kreg" >"$tmp/sk.out" 2>&1; then kfail "tracked secret-shaped files were published" "$tmp/sk.out"; fi
for f in .env config/.env.production certs/server.pem id_ed25519; do
    grep -qx "    $f" "$tmp/sk.out" || kfail "the secret refusal does not name $f" "$tmp/sk.out"
done
grep -q "rotate" "$tmp/sk.out" || kfail "the secret refusal does not say to rotate" "$tmp/sk.out"
if grep -q "env.example" "$tmp/sk.out"; then kfail "the template .env.example was taken for a secret" "$tmp/sk.out"; fi
git -C "$sk" rm -q --cached .env config/.env.production certs/server.pem id_ed25519; git -C "$sk" commit -qm untrack
kpub "$sk" --registry "file://$kreg" >"$tmp/sk2.out" 2>&1 || kfail "publish after untracking the secrets errored" "$tmp/sk2.out"
kmembers "$kreg/sk/1.0.0.tar.gz" ".env.example
kama.json
src/sk.kama"

# 26l. publish.exclude narrows the tracked set. An entry naming nothing is refused (with the trailing-`/` hint
# when it named a directory), and so is naming kama.json. The backstop judges what SHIPS: with the fixture key
# still in, it refuses; with it excluded, the package publishes — only its sources.
ex="$tmp/kr-exclude"; kpkg "$ex" ex 1.0.0; mkdir -p "$ex/tools" "$ex/tests/tls"
echo gen > "$ex/tools/gen.sh"; echo notes > "$ex/NOTES.md"; echo fixture > "$ex/tests/tls/server.key"
exjson() {
    printf '{ "name": "ex", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } }, "kama": ">=0.9.453", "publish": { "exclude": [%s] } }\n' "$1" > "$ex/kama.json"
    commit_all "$ex"
    if kpub "$ex" --registry "file://$kreg" >"$tmp/ex.out" 2>&1; then return 0; else return 1; fi
}
if exjson '"tool/"'; then kfail "an exclude entry naming nothing was accepted" "$tmp/ex.out"; fi
grep -q 'entry "tool/" matches no tracked file' "$tmp/ex.out" || kfail "no-match refusal unclear" "$tmp/ex.out"
if exjson '"tools"'; then kfail "a directory entry without its trailing / was accepted" "$tmp/ex.out"; fi
grep -q 'a directory needs a trailing `/`: "tools/"' "$tmp/ex.out" || kfail "directory hint missing" "$tmp/ex.out"
if exjson '"kama.json"'; then kfail "excluding kama.json was accepted" "$tmp/ex.out"; fi
grep -q "names kama.json" "$tmp/ex.out" || kfail "kama.json refusal unclear" "$tmp/ex.out"
if exjson '"tools/", "NOTES.md"'; then kfail "the unexcluded fixture key shipped" "$tmp/ex.out"; fi
grep -qx "    tests/tls/server.key" "$tmp/ex.out" || kfail "the backstop did not name the fixture key" "$tmp/ex.out"
exjson '"tools/", "NOTES.md", "tests/tls/"' || kfail "publish with every extra excluded errored" "$tmp/ex.out"
kmembers "$kreg/ex/1.0.0.tar.gz" "kama.json
src/ex.kama"

# 26m. --dry-run: every refusal and the archive, nothing written. It needs no --registry; given one, the registry
# is byte-for-byte unchanged, and an already-published version is refused just as a real publish would. The
# list is the shipped files, and the integrity it prints is the one the real publish then records.
dr="$tmp/kr-dry"; kpkg "$dr" dr 1.0.0; commit_all "$dr"
kpub "$dr" --dry-run >"$tmp/dr.out" 2>"$tmp/dr.err" || kfail "--dry-run without a registry errored" "$tmp/dr.err"
[ "$(cat "$tmp/dr.out")" = "kama.json
src/dr.kama" ] || kfail "--dry-run did not list exactly the files that ship" "$tmp/dr.out"
dint=$(grep -o 'sha256-[0-9a-f]*' "$tmp/dr.err") || kfail "--dry-run printed no integrity" "$tmp/dr.err"
kregsum() { ( cd "$kreg" && find . -type f -exec cksum {} + | sort ); }
before=$(kregsum)
kpub "$dr" --dry-run --registry "file://$kreg" >/dev/null 2>"$tmp/dr2.err" || kfail "--dry-run with a registry errored" "$tmp/dr2.err"
[ "$(kregsum)" = "$before" ] || kfail "--dry-run wrote into the registry"
kpub "$dr" --registry "file://$kreg" >/dev/null 2>&1 || kfail "the real publish after --dry-run errored"
grep -q "\"integrity\": \"$dint\"" "$kreg/dr/index.json" || kfail "the real publish recorded a different integrity than --dry-run printed ($dint)" "$kreg/dr/index.json"
if kpub "$dr" --dry-run --registry "file://$kreg" >/dev/null 2>"$tmp/dr3.err"; then kfail "--dry-run passed a version that is already published"; fi
grep -qi "immutable" "$tmp/dr3.err" || kfail "--dry-run immutability refusal unclear" "$tmp/dr3.err"
echo '// edit' >> "$dr/src/dr.kama"
if kpub "$dr" --dry-run >"$tmp/dr4.out" 2>"$tmp/dr4.err"; then kfail "--dry-run hid the dirty-tree refusal"; fi
grep -q "uncommitted changes" "$tmp/dr4.err" || kfail "--dry-run dirty refusal unclear" "$tmp/dr4.err"
# 26c2. ...but a dry run still answers "what would ship?" (KR-146): the files from git's index, the reason the
# tree is not publishable as it stands, and no integrity — there is no committed archive to hash. Also before
# the FIRST commit, where it used to answer only "the repository has no commit yet".
grep -qx "src/dr.kama" "$tmp/dr4.out" || kfail "--dry-run of a dirty tree listed no files" "$tmp/dr4.out"
if grep -q 'sha256-' "$tmp/dr4.err"; then kfail "--dry-run of a dirty tree printed an integrity" "$tmp/dr4.err"; fi
nc="$tmp/kr-nocommit"; kpkg "$nc" nc 1.0.0
git -C "$nc" init -q; git -C "$nc" add -A
if kpub "$nc" --dry-run >"$tmp/nc.out" 2>"$tmp/nc.err"; then kfail "--dry-run before the first commit reported a publishable tree"; fi
[ "$(cat "$tmp/nc.out")" = "kama.json
src/nc.kama" ] || kfail "--dry-run before the first commit did not list the staged files" "$tmp/nc.out"
grep -q "no commit yet" "$tmp/nc.err" || kfail "--dry-run before the first commit does not say why it stops" "$tmp/nc.err"

# 26m2. a `path` dependency is refused at publish. The resolver refuses one below a fetched package, so a
# version published with it could never be installed — and versions are permanent. Refused on --dry-run too, and
# named with the fix. A `path` DEV-dependency ships: nobody follows a fetched package's dev-dependencies.
pd="$tmp/kr-pathdep"; kpkg "$pd" pd 1.0.0
printf '{ "name": "pd", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } }, "dependencies": { "depa": { "path": "../dep" } } }\n' > "$pd/kama.json"
commit_all "$pd"
if kpub "$pd" --registry "file://$kreg" >/dev/null 2>"$tmp/pd.err"; then kfail "a path dependency was published"; fi
grep -q "dependency 'depa' is a \`path\` dependency" "$tmp/pd.err" || kfail "path-dependency refusal unclear" "$tmp/pd.err"
grep -q "overrides" "$tmp/pd.err" || kfail "path-dependency refusal does not name the fix" "$tmp/pd.err"
[ ! -e "$kreg/pd" ] || kfail "a refused publish wrote into the registry"
if kpub "$pd" --dry-run >/dev/null 2>"$tmp/pd2.err"; then kfail "--dry-run passed a path dependency"; fi
printf '{ "name": "pd", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } }, "dev-dependencies": { "depa": { "path": "../dep" } } }\n' > "$pd/kama.json"
git -C "$pd" commit -qam dev >/dev/null
kpub "$pd" --registry "file://$kreg" >/dev/null 2>"$tmp/pd3.err" || kfail "a path DEV-dependency was refused" "$tmp/pd3.err"

# 26n. the committed bytes ship EXACTLY, a CR before an LF and a Ctrl-Z (0x1A) included. Those are the two a
# text-mode read changes — Windows' CRT folds CRLF to LF and stops at 0x1A — so this, not the golden above (LF
# text only), holds publish's binary read of `git cat-file --batch`. `-text` keeps any git config from
# converting the file, and the blob is checked for the bytes, or this would prove nothing. The member is read
# with `tar -O` through the POSIX spelling of the path: GNU tar takes the `C:` of a native one for a host.
cz="$tmp/kr-cz"; kpkg "$cz" cz 1.0.0
printf 'raw.bin -text\n' > "$cz/.gitattributes"; printf 'a\r\nb\032c\r\n' > "$cz/raw.bin"; commit_all "$cz"
[ "$(git -C "$cz" cat-file blob HEAD:raw.bin | tr -cd '\r\032' | wc -c | tr -d ' ')" -eq 3 ] \
    || kfail "the committed raw.bin holds no CR/Ctrl-Z bytes — this case proves nothing"
kpub "$cz" --registry "file://$kreg" >"$tmp/cz.out" 2>&1 || kfail "publish of committed CR and Ctrl-Z bytes errored" "$tmp/cz.out"
tar -xzOf "$tmp/kreg/cz/1.0.0.tar.gz" cz/raw.bin > "$tmp/cz.got" || kfail "raw.bin could not be read back out of the tarball"
git -C "$cz" cat-file blob HEAD:raw.bin | cmp -s - "$tmp/cz.got" \
    || kfail "the published raw.bin is not the committed bytes — a CR or the Ctrl-Z did not survive the read"

# 26o. a package is checked before it is published, as the files that would ship: a program that installs one does not
# analyse the bodies it never reaches, so only the publisher can be told of a broken one. Refused on --dry-run too, with
# the project's own path and line, and nothing reaches the registry.
bb="$tmp/kr-broken"; kpkg "$bb" bb 1.0.0
printf 'export { v, w };\nfn int32 v() { return 1; }\nfn int32 w() { return "text"; }\n' > "$bb/src/bb.kama"; commit_all "$bb"
if kpub "$bb" --registry "file://$kreg" >"$tmp/bb.out" 2>&1; then kfail "a package that does not pass its own check was published" "$tmp/bb.out"; fi
grep -q "/kr-broken/src/bb\.kama:3:.*error" "$tmp/bb.out" || kfail "the refusal does not name the project's own file and line" "$tmp/bb.out"
grep -q "does not pass \`kama check\`" "$tmp/bb.out" || kfail "the refusal does not say what failed" "$tmp/bb.out"
if grep -q "kama-publish-check-" "$tmp/bb.out"; then kfail "the refusal names the folder the package was unpacked in" "$tmp/bb.out"; fi
[ ! -e "$kreg/bb" ] || kfail "a refused publish wrote into the registry"
if kpub "$bb" --dry-run >/dev/null 2>"$tmp/bb2.err"; then kfail "--dry-run passed a package that does not pass its own check"; fi
# ...a module file git does not track is in the project's folder, whose check passes, and not in the package.
um="$tmp/kr-untracked-module"; kpkg "$um" um 1.0.0
printf 'import { helper };\nexport { v };\nfn int32 v() { return helper(); }\n' > "$um/src/um.kama"; commit_all "$um"
printf 'export { helper };\nfn int32 helper() { return 1; }\n' > "$um/src/helper.kama"
"$KAMA" check "$um/kama.json" >"$tmp/um0.out" 2>&1 || kfail "the project's own check failed, so this case proves nothing" "$tmp/um0.out"
if kpub "$um" --registry "file://$kreg" >"$tmp/um.out" 2>&1; then kfail "a package missing a module file git does not track was published" "$tmp/um.out"; fi
grep -q "a file git does not track is not there" "$tmp/um.out" || kfail "the refusal does not say why the project's own check passes" "$tmp/um.out"
git -C "$um" add -A; git -C "$um" commit -qm helper
kpub "$um" --registry "file://$kreg" >"$tmp/um2.out" 2>&1 || kfail "publish after committing the module file errored" "$tmp/um2.out"
# ...a dependency is read as its consumers will get it: installed, and not the local copy an override stands in with.
ov="$tmp/kr-override"; mkdir -p "$ov/src"
printf '{ "name": "ov", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } }, "dependencies": { "um": { "version": "^1.0.0", "registry": "file://%s" } } }\n' "$kreg" > "$ov/kama.json"
printf 'import { um::v };\nexport { t };\nfn int32 t() { return v(); }\n' > "$ov/src/ov.kama"
printf '.kama/\nkama.lock\nkama.local.json\n' > "$ov/.gitignore"; commit_all "$ov"
if kpub "$ov" --registry "file://$kreg" >"$tmp/ov0.out" 2>&1; then kfail "a package whose dependencies are not installed was published" "$tmp/ov0.out"; fi
grep -q "run \`kama pkg install" "$tmp/ov0.out" || kfail "the refusal does not say to install the dependencies" "$tmp/ov0.out"
printf '{ "overrides": { "um": { "path": "../kr-untracked-module" } } }\n' > "$ov/kama.local.json"
"$KAMA" pkg install "$ov/kama.json" >"$tmp/ov1.out" 2>&1 || kfail "installing over an override errored" "$tmp/ov1.out"
if kpub "$ov" --registry "file://$kreg" >"$tmp/ov2.out" 2>&1; then kfail "a package was checked against an override's local copy" "$tmp/ov2.out"; fi
grep -q "dependency 'um' is installed from .*/kr-untracked-module, a local copy" "$tmp/ov2.out" || kfail "the override refusal is unclear" "$tmp/ov2.out"
[ ! -e "$kreg/ov" ] || kfail "a refused publish wrote into the registry"
rm "$ov/kama.local.json"; "$KAMA" pkg install "$ov/kama.json" >"$tmp/ov3.out" 2>&1 || kfail "installing without the override errored" "$tmp/ov3.out"
kpub "$ov" --registry "file://$kreg" >"$tmp/ov4.out" 2>&1 || kfail "publish against the installed dependency errored" "$tmp/ov4.out"
[ -f "$ov/.kama/deps/um/kama.json" ] || kfail "the check took the project's installed dependencies with it"

# 26p. a mistake the program's type argument makes in a fetched package's generic is reported at the program's line, with
# the package's as a note: nobody edits the store. A `path` dependency is the author's own, so its own line stays.
gn="$tmp/kr-generic"; mkdir -p "$gn/src"
printf '{ "name": "gn", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$gn/kama.json"
printf 'export { small };\nfn int32 small<T: value>(T x) {\n    comptime assert(cond: sizeof(T) <= 4, msg: "small() takes at most 4 bytes");\n    return 1;\n}\n' > "$gn/src/gn.kama"
commit_all "$gn"
kpub "$gn" --registry "file://$kreg" >"$tmp/gn.out" 2>&1 || kfail "publish of a generic nobody instantiates errored" "$tmp/gn.out"
ga="$tmp/kr-generic-app"; mkdir -p "$ga/src"
printf 'import { gn::small };\nfn uint8 main() {\n    int64 big = 3;\n    return cast<uint8>(small(x: big));\n}\n' > "$ga/src/main.kama"
gapp() { printf '{ "name": "ga", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } }, "dependencies": { "gn": %s } }\n' "$1" > "$ga/kama.json"
    "$KAMA" pkg install "$ga/kama.json" >"$tmp/ga.out" 2>&1 || kfail "installing the generic's package errored" "$tmp/ga.out"
    if "$KAMA" check "$ga/kama.json" >"$tmp/ga.out" 2>&1; then kfail "the generic's assert did not fire" "$tmp/ga.out"; fi; }
gapp "{ \"version\": \"^1.0.0\", \"registry\": \"file://$kreg\" }"
grep -q "src/main\.kama:4:.*small() takes at most 4 bytes.*instantiated here; raised at .*gn/src/gn\.kama:3" "$tmp/ga.out" \
    || kfail "a mistake in a fetched package's generic is not reported at the program's line" "$tmp/ga.out"
gapp '{ "path": "../kr-generic" }'
grep -q "gn/src/gn\.kama:3:.*small() takes at most 4 bytes" "$tmp/ga.out" \
    || kfail "a mistake in a \`path\` dependency's generic is not reported in it" "$tmp/ga.out"
if grep -q "instantiated here" "$tmp/ga.out"; then kfail "a \`path\` dependency was taken for a fetched package" "$tmp/ga.out"; fi

# 26q. a fetched package's function is written, and judged, once the program reaches it: called through another, held in a
# table, and not otherwise. From git, since publish refuses this package. A `path` dependency is judged whole.
fb="$tmp/kr-fetched"; kpkg "$fb" fb 1.0.0
cat > "$fb/src/fb.kama" <<'KREOF'
import { std::collections::DynamicArray };
export { good, viaBad, Speaks, Quiet, Loud, Shape, Circle, Tally };
fn int32 bad() { return "text"; } fn int32 viaBad() { return bad(); }
fn int32 good() { return helper() + 1; }
fn int32 helper() { return 41; }
type contract Speaks for value { const fn int32 say(); }
type value Quiet implements Speaks { public ctor of() {} public const fn int32 say() { return good(); } }
type value Loud implements Speaks { public ctor of() {} public const fn int32 say() { return missing(); } }
@generate(Serializable, Deserializable)
type virtual(maxDepth: 1) resource Shape {
    @field int32 side;
    public ctor make(int32 side) { this.side = side; }
    public const fn int32 area() { return this.extra(); }
    protected virtual const fn int32 extra() { return this.side; }
}
type final resource Circle extends Shape {
    @field int32 r;
    public ctor make(int32 r) { this.base = Shape.make(side: 1); this.r = r; }
    protected override const fn int32 extra() { return this.r; }
}
type resource Tally {
    DynamicArray<int32> all;
    public ctor make() { this.all = DynamicArray.empty(); }
    public fn void add(int32 by) { this.all.add(item: by); }
    public const fn int32 total() { return this.all[0]; }
}
KREOF
commit_all "$fb"; fbrev=$(git -C "$fb" rev-parse HEAD)
fa="$tmp/kr-fetched-app"; mkdir -p "$fa/src"
fapp() { printf 'import { fb::good, fb::viaBad, fb::Speaks, fb::Quiet, fb::Loud };\nfn int32 heard(const Speaks s) { return s.say(); }\nfn uint8 main() { %s }\n' "$1" > "$fa/src/main.kama"; }
fdep() { printf '{ "name": "fa", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } }, "dependencies": { "fb": %s } }\n' "$1" > "$fa/kama.json"
    "$KAMA" pkg install "$fa/kama.json" >"$tmp/fa.out" 2>&1 || kfail "installing the package errored" "$tmp/fa.out"; }
fdep "{ \"git\": \"file://$fb\", \"rev\": \"$fbrev\" }"
fapp 'Quiet q = Quiet.of(); return cast<uint8>(good() + heard(s: q) - 42);'
"$KAMA" check "$fa/kama.json" >"$tmp/fa.out" 2>&1 || kfail "a function of a fetched package's that nothing reaches was judged" "$tmp/fa.out"
for mode in "" --release; do
    "$KAMA" build "$fa/kama.json" $mode -o "$tmp/fa-bin" >"$tmp/fa.out" 2>&1 || kfail "the program that reaches none of it does not build ${mode:-in debug}" "$tmp/fa.out"
    "$tmp/fa-bin" && frc=0 || frc=$?; [ "$frc" = 42 ] || kfail "the program answered $frc, not 42 (${mode:-debug})"
done
# ...and so is a body whose C the program calls by a name of the compiler's own: a hierarchy's reader and its merge, through
# the frame that names the class, and a method's twin for a box the frame holds (`add`, called on nothing else).
cat > "$fa/src/main.kama" <<'KREOF'
import { fb::Shape, fb::Circle, fb::Tally, std::serialization::text::json::deserializeJsonBuffer, std::serialization::text::json::mergeJsonBuffer };
@generate(Serializable, Deserializable)
type resource Holder {
    @field Owned<Shape> one;
    public ctor make(Owned<Shape> one) { this.one = give one; }
    public const fn int32 area() { return this.one.area(); }
}
fn uint8 main() {
    Owned<Tally> t = new Tally.make();
    t.add(by: 2);
    Shared<Tally> held = Shared.from(owned: give t);
    match (deserializeJsonBuffer::<Holder>(src: "{\"one\":{\"type\":\"Circle\",\"value\":{\"side\":1,\"r\":7}}}", strict: true)) {
        case Ok(value: h): {
            int32 read = h.area();
            Holder into = give h;
            if (!mergeJsonBuffer(src: "{\"one\":{\"type\":\"Circle\",\"value\":{\"r\":33}}}", into: into, strict: true).isOk()) { return 1; }
            return cast<uint8>(read + into.area() + held.total());
        }
        case Err(error: e): { return 2; }
    };
}
KREOF
"$KAMA" build "$fa/kama.json" -o "$tmp/fa-bin" >"$tmp/fa.out" 2>&1 || kfail "a body reached under a name of the compiler's own was left out" "$tmp/fa.out"
"$tmp/fa-bin" && frc=0 || frc=$?; [ "$frc" = 42 ] || kfail "the program that reads and merges the package's hierarchy answered $frc, not 42"
fapp 'return cast<uint8>(viaBad());'
if "$KAMA" check "$fa/kama.json" >"$tmp/fa.out" 2>&1; then kfail "a broken function reached through another was not judged" "$tmp/fa.out"; fi
grep -q "fb/src/fb\.kama:3:" "$tmp/fa.out" || kfail "the mistake is not reported where it is" "$tmp/fa.out"
fapp 'Loud l = Loud.of(); return cast<uint8>(heard(s: l));'
if "$KAMA" check "$fa/kama.json" >"$tmp/fa.out" 2>&1; then kfail "a broken method a table holds was not judged" "$tmp/fa.out"; fi
grep -q "fb/src/fb\.kama:8:" "$tmp/fa.out" || kfail "the table's mistake is not reported where it is" "$tmp/fa.out"
fdep '{ "path": "../kr-fetched" }'; fapp 'return cast<uint8>(good());'
if "$KAMA" check "$fa/kama.json" >"$tmp/fa.out" 2>&1; then kfail "a \`path\` dependency was not judged whole" "$tmp/fa.out"; fi

# 24b. THE HOSTED REGISTRY'S SHAPE, over HTTP. Every registry case above uses a `file://` base, so the fetch the
# live registry depends on never ran here. Production is two origins: registry.kama-lang.org (Pages) serves each
# `index.json`, and its `_redirects` 302s every other path to dl.kama-lang.org (R2), so an index's `tarball` stays
# relative and the lock records only the registry's URL (provisioning/pages/main.tf). That makes curl's `-L`
# LOAD-BEARING: drop it and every real install fails while every `file://` case passes. So this serves case 19's
# own tree the same way — an index origin that redirects tarballs to a second origin — and asserts the redirect
# was actually taken, the same version and integrity resolve, and the program builds and runs.
# Plain HTTP on loopback, not https: a self-signed cert would test curl's trust store, not kama. SKIPPED, with a
# NOTE and a PASS-line mention, where python3 is absent (msys2 ships without it).
HTTPNOTE=""
if command -v python3 >/dev/null 2>&1; then
    cat > "$tmp/regserve.py" <<'PY'
import functools, http.server, sys, threading
root = sys.argv[1]
files = functools.partial(http.server.SimpleHTTPRequestHandler, directory=root)
dl = http.server.ThreadingHTTPServer(("127.0.0.1", 0), files)          # the tarball origin (R2's role)
class Index(http.server.SimpleHTTPRequestHandler):                     # the index origin (Pages' role)
    def __init__(self, *a, **k): super().__init__(*a, directory=root, **k)
    def do_GET(self):
        if self.path.endswith("/index.json"): return super().do_GET()
        self.send_response(302)
        self.send_header("Location", "http://127.0.0.1:%d%s" % (dl.server_address[1], self.path))
        self.send_header("Content-Length", "0"); self.end_headers()
idx = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Index)
threading.Thread(target=dl.serve_forever, daemon=True).start()
print(idx.server_address[1], dl.server_address[1], flush=True)         # port 0: the OS picks, no race with the parallel guards
idx.serve_forever()
PY
    python3 "$tmp/regserve.py" "$reg" >"$tmp/regserve.port" 2>"$tmp/regserve.log" &
    hpid=$!
    # Up to 30 s: the loop leaves the moment the server answers, so a generous cap only matters on a loaded box.
    i=0; while [ ! -s "$tmp/regserve.port" ] && [ "$i" -lt 600 ]; do sleep 0.05; i=$((i + 1)); done
    hport=$(cut -d' ' -f1 "$tmp/regserve.port"); dport=$(cut -d' ' -f2 "$tmp/regserve.port")
    [ -n "$hport" ] || { kill "$hpid" 2>/dev/null; echo "check-packages: FAIL — the loopback registry never came up" >&2; cat "$tmp/regserve.log" >&2; exit 1; }
    hc="$tmp/hc"; mkdir -p "$hc/src"
    cat > "$hc/kama.json" <<JSON
{ "name": "hc", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "registries": { "default": "http://127.0.0.1:$hport" },
  "dependencies": { "rg": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
    printf 'import { rg::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$hc/src/main.kama"
    if "$KAMA" pkg install "$hc/kama.json" >"$tmp/hc.out" 2>&1; then hrc=0; else hrc=1; fi
    kill "$hpid" 2>/dev/null || true; wait "$hpid" 2>/dev/null || true
    [ "$hrc" -eq 0 ] || { echo "check-packages: FAIL — install from an http registry (index + redirected tarball) failed:" >&2; sed 's/^/  /' "$tmp/hc.out" >&2; sed 's/^/  server: /' "$tmp/regserve.log" >&2; exit 1; }
    # The redirect must have HAPPENED, or this case proves nothing about `-L`: a 302 for the tarball at the index
    # origin, then a 200 for the same path at the tarball origin.
    grep -q '"GET /rg/1\.2\.0\.tar\.gz HTTP/1\.[01]" 302' "$tmp/regserve.log" \
        || { echo "check-packages: FAIL — the tarball was not redirected (the case no longer mirrors the hosted registry):" >&2; cat "$tmp/regserve.log" >&2; exit 1; }
    grep -q '"GET /rg/1\.2\.0\.tar\.gz HTTP/1\.[01]" 200' "$tmp/regserve.log" \
        || { echo "check-packages: FAIL — the redirected tarball was never fetched from the second origin:" >&2; cat "$tmp/regserve.log" >&2; exit 1; }
    grep -q '"version": "1.2.0"' "$hc/kama.lock" \
        || { echo "check-packages: FAIL — the http registry did not resolve the highest version" >&2; cat "$hc/kama.lock" >&2; exit 1; }
    # One artifact, one hash: the same integrity case 19 published, whichever transport carried it.
    want=$(sed -n 's/.*"integrity": "\(sha256-[^"]*\)".*/\1/p' "$reg/rg/index.json" | head -1)
    grep -q "\"integrity\": \"$want\"" "$hc/kama.lock" \
        || { echo "check-packages: FAIL — the http install pinned a different integrity than was published ($want)" >&2; cat "$hc/kama.lock" >&2; exit 1; }
    "$KAMA" build "$hc/kama.json" -o "$tmp/hc.bin" >"$tmp/hcb.out" 2>&1 \
        || { echo "check-packages: FAIL — the http-registry consumer did not build:" >&2; sed 's/^/  /' "$tmp/hcb.out" >&2; exit 1; }
    if "$tmp/hc.bin"; then hx=0; else hx=$?; fi   # `set -e`: the exit code IS the assertion
    [ "$hx" -eq 12 ] || { echo "check-packages: FAIL — the http-registry program returned $hx, want 12 (rg 1.2.0)" >&2; exit 1; }
    HTTPNOTE="http registry with a redirected tarball origin"
else
    echo "check-packages: NOTE — python3 absent, skipping the http-registry case"
    HTTPNOTE="http registry skipped (no python3)"
fi

# ==== M3.2a: sign-on-publish / verify-on-install (SSHSIG via ssh-keygen -Y) ============================
# `kama publish --key` signs the tarball; the index carries the signature + signer key. `--verify` on
# install enforces (a present signature must verify; a missing one is an error); the default is warn-only.
if command -v ssh-keygen >/dev/null 2>&1; then
    sreg="$(kama_native_path "$tmp")/sreg"; mkdir -p "$sreg"
    ssh-keygen -t ed25519 -f "$tmp/pubkey" -N "" -q
    sg="$tmp/sg-src"; mkdir -p "$sg/src"
    printf '{ "name": "sg", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$sg/kama.json"
    printf 'export { val };\nfn int32 val() { return 5; }\n' > "$sg/src/sg.kama"
    commit_all "$sg"
    if ! ( cd "$sg" && "$KAMA" publish kama.json --registry "file://$sreg" --key "$tmp/pubkey" ) >"$tmp/sgpub.out" 2>&1; then
        echo "check-packages: FAIL — signed publish errored:" >&2; sed 's/^/  /' "$tmp/sgpub.out" >&2; exit 1; fi
    grep -q '"signature"' "$sreg/sg/index.json" && grep -q '"key"' "$sreg/sg/index.json" \
        || { echo "check-packages: FAIL — signed publish did not record signature+key in the index" >&2; exit 1; }
    no_tmp_left "$sreg" "a signed publish"
    sgp="$tmp/sgp"; mkdir -p "$sgp/src"
    cat > "$sgp/kama.json" <<JSON
{ "name": "sgp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "sg": { "version": "^1.0.0", "registry": "file://$sreg" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
    printf 'import { sg::val };\nfn uint8 main() { return cast<uint8>(val()); }\n' > "$sgp/src/main.kama"
    # 25a. --verify install of a signed package passes.
    if ! "$KAMA" pkg install "$sgp/kama.json" --verify >"$tmp/sv.out" 2>&1; then
        echo "check-packages: FAIL — --verify install of a signed package errored:" >&2; sed 's/^/  /' "$tmp/sv.out" >&2; exit 1; fi
    no_tmp_left "$KAMA_STORE" "a verified registry install"
    # 25b. tamper the signature blob in the index → --verify FAILS (cold store forces a re-fetch+re-verify).
    kama_rm_tree "$KAMA_STORE" "$sgp/kama.lock" "$sgp/.kama"
    awk '{ if (!done && index($0,"BEGIN SSH SIGNATURE")>0) { done=1 } print }' "$sreg/sg/index.json" >/dev/null
    # flip a character inside the armored signature body (the line after the BEGIN marker)
    sed 's/\(BEGIN SSH SIGNATURE-----\\n\)./\1Z/' "$sreg/sg/index.json" > "$tmp/idx.bad" && mv "$tmp/idx.bad" "$sreg/sg/index.json"
    if "$KAMA" pkg install "$sgp/kama.json" --verify >"$tmp/svbad.out" 2>&1; then
        echo "check-packages: FAIL — --verify accepted a tampered signature:" >&2; sed 's/^/  /' "$tmp/svbad.out" >&2; exit 1; fi
    grep -qi "signature verification failed" "$tmp/svbad.out" || { echo "check-packages: FAIL — tampered-signature message unclear:" >&2; sed 's/^/  /' "$tmp/svbad.out" >&2; exit 1; }
    # 25c. the same tampered signature WITHOUT --verify is warn-only: install succeeds, a warning is printed.
    kama_rm_tree "$KAMA_STORE" "$sgp/kama.lock" "$sgp/.kama"
    if ! "$KAMA" pkg install "$sgp/kama.json" >"$tmp/svwarn.out" 2>&1; then
        echo "check-packages: FAIL — warn-only install (bad sig, no --verify) errored:" >&2; sed 's/^/  /' "$tmp/svwarn.out" >&2; exit 1; fi
    grep -qi "signature check failed" "$tmp/svwarn.out" || { echo "check-packages: FAIL — warn-only did not warn on a bad signature:" >&2; sed 's/^/  /' "$tmp/svwarn.out" >&2; exit 1; }
    SIGNOTE="signed publish/verify/tamper/warn-only, no .sig left behind"
else
    echo "check-packages: NOTE — ssh-keygen absent, skipping M3.2a signing cases"
    SIGNOTE="signing skipped (no ssh-keygen)"
fi

# ---- M5.3: kama.local.json local overrides -----------------------------------------------------------
# 26. dep path-override (patch-style): a git dep is redirected to a LOCAL dir for this dev only. The
#     committed kama.lock stays BYTE-IDENTICAL (the override is never locked → CI-safe), the view relinks
#     to the local dir, and the build compiles the local code (77) rather than the published one (30).
ogeo="$tmp/ogeo-src"; mkdir -p "$ogeo/src"
printf '{ "name": "ogeo", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$ogeo/kama.json"
printf 'export { area };\nfn int32 area() { return 30; }\n' > "$ogeo/src/ogeo.kama"
git -C "$ogeo" init -q
git -C "$ogeo" -c user.email=t@t -c user.name=t add -A
git -C "$ogeo" -c user.email=t@t -c user.name=t commit -qm init
git -C "$ogeo" tag v1.0.0
ovp="$tmp/ovp"; mkdir -p "$ovp/src"
cat > "$ovp/kama.json" <<JSON
{ "name": "ovc", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "ogeo": { "git": "file://$ogeo", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { ogeo::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$ovp/src/main.kama"
if ! "$KAMA" pkg install "$ovp/kama.json" >"$tmp/ov1.out" 2>&1; then
    echo "check-packages: FAIL — override base install errored:" >&2; sed 's/^/  /' "$tmp/ov1.out" >&2; exit 1; fi
cp "$ovp/kama.lock" "$tmp/ov.lock.canon"
oloc="$tmp/ogeo-local"; mkdir -p "$oloc/src"
printf '{ "name": "ogeo", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$oloc/kama.json"
printf 'export { area };\nfn int32 area() { return 77; }\n' > "$oloc/src/ogeo.kama"
cat > "$ovp/kama.local.json" <<JSON
{ "overrides": { "ogeo": { "path": "../ogeo-local" } } }
JSON
if ! "$KAMA" pkg install "$ovp/kama.json" >"$tmp/ov2.out" 2>&1; then
    echo "check-packages: FAIL — override install errored:" >&2; sed 's/^/  /' "$tmp/ov2.out" >&2; exit 1; fi
if ! cmp -s "$tmp/ov.lock.canon" "$ovp/kama.lock"; then
    echo "check-packages: FAIL — a dep override perturbed kama.lock (must stay canonical):" >&2
    diff "$tmp/ov.lock.canon" "$ovp/kama.lock" >&2 || true; exit 1; fi
case "$(readlink "$ovp/.kama/deps/ogeo" 2>/dev/null || true)" in
    *ogeo-local) : ;;
    *) echo "check-packages: FAIL — override did not relink the view to the local dir" >&2; exit 1 ;;
esac
if "$KAMA" build "$ovp/kama.json" -o "$tmp/ovapp" >"$tmp/ovb.out" 2>&1; then
    if "$tmp/ovapp"; then orc=0; else orc=$?; fi
    [ "$orc" = 77 ] || { echo "check-packages: FAIL — override app returned $orc, expected 77 (local code)" >&2; exit 1; }
else echo "check-packages: FAIL — build against the override failed:" >&2; sed 's/^/  /' "$tmp/ovb.out" >&2; exit 1; fi
# override of a name in no package of the graph → hard error (KR-517: anywhere in the graph is fine)
cat > "$ovp/kama.local.json" <<JSON
{ "overrides": { "nope": { "path": "../ogeo-local" } } }
JSON
if "$KAMA" pkg install "$ovp/kama.json" >"$tmp/ovbad.out" 2>&1; then
    echo "check-packages: FAIL — override of a non-dependency was accepted" >&2; exit 1; fi
grep -q "in no package of this program.s dependency graph" "$tmp/ovbad.out" \
    || { echo "check-packages: FAIL — non-dependency override message unclear:" >&2; sed 's/^/  /' "$tmp/ovbad.out" >&2; exit 1; }

# 27. registries local override: kama.json drops every default (`"default": false`, the built-in official
#     registry included), so the registry dep does not resolve; a kama.local.json `registries.default`
#     supplies the base and it does — proving the local override is consulted, and replaces a `false`.
#     (Reuses the `rg` package published to $reg above.) Hermetic: nothing here may reach the built-in
#     default, which is a live host.
rp="$tmp/rp"; mkdir -p "$rp/src"
cat > "$rp/kama.json" <<JSON
{ "name": "rpc", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "registries": { "default": false },
  "dependencies": { "rg": { "version": "^1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { rg::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$rp/src/main.kama"
if "$KAMA" pkg install "$rp/kama.json" >"$tmp/rp0.out" 2>&1; then
    echo "check-packages: FAIL — registry dep resolved with every default dropped" >&2; exit 1; fi
grep -qi "no registry configured" "$tmp/rp0.out" \
    || { echo "check-packages: FAIL — dropped-default refusal unclear:" >&2; sed 's/^/  /' "$tmp/rp0.out" >&2; exit 1; }
cat > "$rp/kama.local.json" <<JSON
{ "registries": { "default": "file://$reg" } }
JSON
if ! "$KAMA" pkg install "$rp/kama.json" >"$tmp/rp1.out" 2>&1; then
    echo "check-packages: FAIL — kama.local.json registries override did not resolve the dep:" >&2; sed 's/^/  /' "$tmp/rp1.out" >&2; exit 1; fi
grep -q '"source": "registry"' "$rp/kama.lock" \
    || { echo "check-packages: FAIL — registries-override install did not lock a registry source:" >&2; sed 's/^/  /' "$rp/kama.lock" >&2; exit 1; }

# 27b. KR-160: an override STANDS IN for a version no registry has yet. `hi` is published at 1.0.0 only; the app
#     needs ^9.9.0, the version being developed in a local checkout. Without an override the install says no
#     registry version satisfies it; with one whose own version satisfies it, the override is installed like a
#     path dependency — its registry dependency `rg` followed — and the lock holds `rg` but neither `hi` nor
#     anything machine-local. An override whose version does not satisfy the requirement is refused, naming
#     it. The override path is ABSOLUTE (KR-158): it used to be joined onto the project and never found.
sti="$tmp/sti"; mkdir -p "$sti/src"
cat > "$sti/kama.json" <<JSON
{ "name": "stiapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "hi": { "version": "^9.9.0", "registry": "file://$reg" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { hi::total };\nfn uint8 main() { return cast<uint8>(total()); }\n' > "$sti/src/main.kama"
if "$KAMA" pkg install "$sti/kama.json" >"$tmp/sti0.out" 2>&1; then
    echo "check-packages: FAIL — an unpublished version resolved with no override" >&2; exit 1; fi
grep -q 'no registry version satisfies "^9.9.0"' "$tmp/sti0.out" \
    || { echo "check-packages: FAIL — the unpublished-version refusal is unclear:" >&2; sed 's/^/  /' "$tmp/sti0.out" >&2; exit 1; }
hil="$(kama_native_path "$tmp")/hi-local"; mkdir -p "$hil/src"
cat > "$hil/kama.json" <<JSON
{ "name": "hi", "version": "9.9.0", "kind": "library",
  "dependencies": { "rg": { "version": "^1.0.0", "registry": "file://$reg" } }, "modules": { ".": { "visibility": "public" } } }
JSON
printf 'import { rg::area };\nexport { total };\nfn int32 total() { return area() + 100; }\n' > "$hil/src/hi.kama"
printf '{ "overrides": { "hi": { "path": "%s" } } }\n' "$hil" > "$sti/kama.local.json"
"$KAMA" pkg install "$sti/kama.json" >"$tmp/sti1.out" 2>&1 \
    || { echo "check-packages: FAIL — an override did not stand in for an unpublished version:" >&2; sed 's/^/  /' "$tmp/sti1.out" >&2; exit 1; }
grep -q '"rg"' "$sti/kama.lock" \
    || { echo "check-packages: FAIL — the stand-in's own dependency was not followed into the lock:" >&2; sed 's/^/  /' "$sti/kama.lock" >&2; exit 1; }
if grep -q '"hi"\|hi-local' "$sti/kama.lock"; then
    echo "check-packages: FAIL — the stand-in override reached kama.lock:" >&2; sed 's/^/  /' "$sti/kama.lock" >&2; exit 1; fi
"$KAMA" build "$sti/kama.json" -o "$tmp/stiapp" >"$tmp/sti2.out" 2>&1 \
    || { echo "check-packages: FAIL — the build against the stand-in failed:" >&2; sed 's/^/  /' "$tmp/sti2.out" >&2; exit 1; }
if "$tmp/stiapp"; then src=0; else src=$?; fi
[ "$src" = 112 ] || { echo "check-packages: FAIL — the stand-in app returned $src, expected 112 (local hi over rg 1.2.0)" >&2; exit 1; }
sed 's/"9.9.0"/"9.8.0"/' "$hil/kama.json" > "$hil/kama.json.new" && mv "$hil/kama.json.new" "$hil/kama.json"
if "$KAMA" pkg install "$sti/kama.json" >"$tmp/sti3.out" 2>&1; then
    echo "check-packages: FAIL — an override whose version misses the requirement stood in" >&2; exit 1; fi
grep -q 'is version 9.8.0, which does not satisfy it either' "$tmp/sti3.out" \
    || { echo "check-packages: FAIL — the unsatisfying-override refusal is unclear:" >&2; sed 's/^/  /' "$tmp/sti3.out" >&2; exit 1; }

# 27c. KR-517: an override reaches the package WHEREVER it sits in the program's graph. `tapp` depends on `mid` by
#     path and `mid` on `rg` ^1.0.0 from the registry, and `tapp` never names `rg`; its kama.local.json points `rg`
#     at a local copy. The install relinks the view, the lock stays byte-identical, and the build runs the local
#     code. The override must be that package, at a version every range on the name admits, a drop-in as much as a
#     stand-in, and the refusal names the dependent whose range it misses. A name in no package is refused, the
#     override
#     opens no import edge, and a transitive dev-dependency's override lands in `.kama/dev-deps`. Through
#     0.9.1133 the program had to declare `rg` itself ("not a dependency of this project"), and a drop-in was
#     never version-checked: a 2.0.0 copy replaced a `^1.0.0` dependency without a word.
ko="$(kama_native_path "$tmp")/ko"
ko_fail() { echo "check-packages: FAIL — KR-517: $1" >&2; if [ -n "${2:-}" ]; then sed 's/^/  /' "$2" >&2; fi; exit 1; }
ko_rg() {    # ko_rg <dir> <version|-> <area-return>: a local copy of `rg`; `-` writes no version
    mkdir -p "$1/src"
    if [ "$2" = - ]; then v=""; else v="\"version\": \"$2\", "; fi
    printf '{ "name": "rg", %s"kind": "library", "modules": { ".": { "visibility": "public" } } }\n' "$v" > "$1/kama.json"
    printf 'export { area };\nfn int32 area() { return %s; }\n' "$3" > "$1/src/rg.kama"
}
ko_mid() {   # ko_mid <dir> <name> <rg range>: a library reached by path, calling `rg`
    mkdir -p "$1/src"
    printf '{ "name": "%s", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },\n  "dependencies": { "rg": { "version": "%s", "registry": "file://%s" } } }\n' "$2" "$3" "$reg" > "$1/kama.json"
    printf 'import { rg::area };\nexport { mval };\nfn int32 mval() { return area() + 1; }\n' > "$1/src/$2.kama"
}
ko_app() {   # ko_app <dir> <deps json> [dev-deps json] [module]: an executable returning <module>'s mval()
    mkdir -p "$1/src"
    printf '{ "name": "%s", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",\n  "modules": { ".": { "visibility": "internal" } }, "dependencies": { %s }, "dev-dependencies": { %s } }\n' \
        "$(basename "$1")" "$2" "${3:-}" > "$1/kama.json"
    printf 'import { %s::mval };\nfn uint8 main() { return cast<uint8>(mval()); }\n' "${4:-mid}" > "$1/src/main.kama"
}
ko_run() {   # ko_run <manifest> <label> <expected status>: build and run
    "$KAMA" build "$1" -o "$tmp/ko-$2" >"$tmp/ko-$2.out" 2>&1 || ko_fail "the build of $2 failed:" "$tmp/ko-$2.out"
    if "$tmp/ko-$2"; then krc=0; else krc=$?; fi
    [ "$krc" = "$3" ] || ko_fail "$2 returned $krc, expected $3"
}
ko_link() {  # ko_link <view link> <dir it must name>: compared by its last component, as junctions spell it variously
    case "$(kama_native_path "$(readlink "$1" 2>/dev/null || echo /none)")" in
        */"$(basename "$2")") : ;;
        *) ko_fail "$1 links to '$(readlink "$1" 2>/dev/null)', expected $2" ;;
    esac
}
ko_mid "$ko/mid" mid "^1.0.0"
ko_rg "$ko/rg-local" 1.2.0 50
ko_app "$ko/tapp" '"mid": { "path": "../mid" }'
"$KAMA" pkg install "$ko/tapp/kama.json" >"$tmp/ko0.out" 2>&1 || ko_fail "the install with no override errored:" "$tmp/ko0.out"
cp "$ko/tapp/kama.lock" "$tmp/ko.lock.canon"
printf '{ "overrides": { "rg": { "path": "../rg-local" } } }\n' > "$ko/tapp/kama.local.json"
"$KAMA" pkg install "$ko/tapp/kama.json" >"$tmp/ko1.out" 2>&1 \
    || ko_fail "an override of a package the program reaches through \`mid\` was refused:" "$tmp/ko1.out"
cmp -s "$tmp/ko.lock.canon" "$ko/tapp/kama.lock" || ko_fail "the override changed kama.lock:" "$ko/tapp/kama.lock"
ko_link "$ko/tapp/.kama/deps/rg" "$ko/rg-local"
ko_run "$ko/tapp/kama.json" tapp 51
# No new edge: `tapp` does not declare `rg`, so it may not import it, override or not.
printf 'import { rg::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$ko/tapp/src/main.kama"
if "$KAMA" build "$ko/tapp/kama.json" -o "$tmp/ko-edge" >"$tmp/ko-edge.out" 2>&1; then
    ko_fail "the override let \`tapp\` import \`rg\`, which it does not declare"; fi
grep -q "imports module 'rg', but its own package" "$tmp/ko-edge.out" || ko_fail "the undeclared import's refusal is unclear:" "$tmp/ko-edge.out"
printf 'import { mid::mval };\nfn uint8 main() { return cast<uint8>(mval()); }\n' > "$ko/tapp/src/main.kama"
# A drop-in whose version misses the range is refused, naming the dependent; so is one with no version.
ko_rg "$ko/rg-local" 2.0.0 50
if "$KAMA" pkg install "$ko/tapp/kama.json" >"$tmp/ko2.out" 2>&1; then ko_fail "a 2.0.0 override replaced \`mid\`'s ^1.0.0"; fi
grep -q 'is version 2.0.0, which does not satisfy "^1.0.0" (required by mid)' "$tmp/ko2.out" \
    || ko_fail "the drop-in's version refusal is unclear:" "$tmp/ko2.out"
ko_rg "$ko/rg-local" - 50
if "$KAMA" pkg install "$ko/tapp/kama.json" >"$tmp/ko3.out" 2>&1; then ko_fail "an override with no version was taken"; fi
grep -q 'declares no version' "$tmp/ko3.out" || ko_fail "the versionless override's refusal is unclear:" "$tmp/ko3.out"
# It must be that package: a directory holding another is refused.
printf '{ "overrides": { "rg": { "path": "../mid" } } }\n' > "$ko/tapp/kama.local.json"
if "$KAMA" pkg install "$ko/tapp/kama.json" >"$tmp/ko3b.out" 2>&1; then ko_fail "an override naming another package was taken"; fi
grep -q "which is the package 'mid'" "$tmp/ko3b.out" || ko_fail "the wrong-package refusal is unclear:" "$tmp/ko3b.out"
printf '{ "overrides": { "rg": { "path": "../rg-local" } } }\n' > "$ko/tapp/kama.local.json"
# The same holds where the program declares the name itself, which 0.9.1133 took without a check.
ko_rg "$ko/rg-local" 2.0.0 50
ko_app "$ko/tdecl" "\"mid\": { \"path\": \"../mid\" }, \"rg\": { \"version\": \"^1.0.0\", \"registry\": \"file://$reg\" }"
printf '{ "overrides": { "rg": { "path": "../rg-local" } } }\n' > "$ko/tdecl/kama.local.json"
if "$KAMA" pkg install "$ko/tdecl/kama.json" >"$tmp/ko4.out" 2>&1; then ko_fail "a 2.0.0 override replaced the program's own ^1.0.0"; fi
grep -q 'is version 2.0.0, which does not satisfy "^1.0.0"' "$tmp/ko4.out" || ko_fail "the declared drop-in's refusal is unclear:" "$tmp/ko4.out"
ko_rg "$ko/rg-local" 1.2.0 50
# A name in no package of the graph is refused.
printf '{ "overrides": { "nope": { "path": "../rg-local" } } }\n' > "$ko/tapp/kama.local.json"
if "$KAMA" pkg install "$ko/tapp/kama.json" >"$tmp/ko5.out" 2>&1; then ko_fail "an override of a name in no package was taken"; fi
grep -q "override 'nope' in kama.local.json is in no package of this program's dependency graph" "$tmp/ko5.out" \
    || ko_fail "the unknown-name refusal is unclear:" "$tmp/ko5.out"
# A transitive STAND-IN: `mid2` needs ^1.5.0, which no registry has; a local 1.5.0 stands in and stays out of the
# lock. With a second dependent `mid3` needing ^1.6.0, the same override is refused, naming `mid3`.
ko_mid "$ko/mid2" mid2 "^1.5.0"
ko_mid "$ko/mid3" mid3 "^1.6.0"
ko_rg "$ko/rg-next" 1.5.0 70
ko_app "$ko/tnext" '"mid2": { "path": "../mid2" }' '' mid2
if "$KAMA" pkg install "$ko/tnext/kama.json" >"$tmp/ko6.out" 2>&1; then ko_fail "an unpublished ^1.5.0 resolved with no override"; fi
printf '{ "overrides": { "rg": { "path": "../rg-next" } } }\n' > "$ko/tnext/kama.local.json"
"$KAMA" pkg install "$ko/tnext/kama.json" >"$tmp/ko7.out" 2>&1 || ko_fail "the override did not stand in for \`mid2\`'s ^1.5.0:" "$tmp/ko7.out"
# `mid2`'s own edge names `rg`, which is true; what must not be there is an entry for it, or the local path.
if grep -q '"rg": {\|rg-next' "$ko/tnext/kama.lock"; then ko_fail "the stand-in reached kama.lock:" "$ko/tnext/kama.lock"; fi
ko_run "$ko/tnext/kama.json" tnext 71
ko_app "$ko/tboth" '"mid2": { "path": "../mid2" }, "mid3": { "path": "../mid3" }' '' mid2
printf '{ "overrides": { "rg": { "path": "../rg-next" } } }\n' > "$ko/tboth/kama.local.json"
if "$KAMA" pkg install "$ko/tboth/kama.json" >"$tmp/ko8.out" 2>&1; then ko_fail "a 1.5.0 stand-in satisfied \`mid3\`'s ^1.6.0"; fi
grep -q 'version 1.5.0, which does not satisfy' "$tmp/ko8.out" && grep -q 'mid3' "$tmp/ko8.out" \
    || ko_fail "the stand-in's refusal does not name \`mid3\`:" "$tmp/ko8.out"
# A transitive dev-dependency's override relinks the dev view.
ko_app "$ko/tdev" '' '"mid": { "path": "../mid" }'
printf 'fn uint8 main() { return 0; }\n' > "$ko/tdev/src/main.kama"
printf '{ "overrides": { "rg": { "path": "../rg-local" } } }\n' > "$ko/tdev/kama.local.json"
"$KAMA" pkg install "$ko/tdev/kama.json" >"$tmp/ko9.out" 2>&1 || ko_fail "the transitive dev-dependency's override was refused:" "$tmp/ko9.out"
ko_link "$ko/tdev/.kama/dev-deps/rg" "$ko/rg-local"

# 27d. KR-517: a workspace's overrides, in a machine-local `kama_workspace.local.json` (paths relative to it). They
#     reach every project the workspace LISTS, installed through the workspace or on its own; a member's own
#     kama.local.json wins name by name; a project the workspace does not list is not reached. A name in no
#     member's graph is refused by the workspace install, and skipped by a member's own. The file holds
#     `overrides` only.
kw="$ko/ws"
mkdir -p "$kw"
printf '{ "projects": { "apps/*": { "optional": false } } }\n' > "$kw/kama_workspace.json"
ko_app "$kw/apps/w1" '"mid": { "path": "../../../mid" }'
ko_app "$kw/apps/w2" '"mid": { "path": "../../../mid" }'
ko_app "$kw/loose" '"mid": { "path": "../../mid" }'
"$KAMA" pkg install "$kw/kama_workspace.json" >"$tmp/kw0.out" 2>&1 || ko_fail "the workspace install with no override errored:" "$tmp/kw0.out"
cp "$kw/apps/w1/kama.lock" "$tmp/kw.lock.canon"
printf '{ "overrides": { "rg": { "path": "../rg-local" } } }\n' > "$kw/kama_workspace.local.json"
ko_rg "$ko/rg-mine" 1.2.1 60
printf '{ "overrides": { "rg": { "path": "../../../rg-mine" } } }\n' > "$kw/apps/w2/kama.local.json"
"$KAMA" pkg install "$kw/kama_workspace.json" >"$tmp/kw1.out" 2>&1 || ko_fail "the workspace's override was refused:" "$tmp/kw1.out"
cmp -s "$tmp/kw.lock.canon" "$kw/apps/w1/kama.lock" || ko_fail "the workspace's override changed w1's kama.lock:" "$kw/apps/w1/kama.lock"
ko_link "$kw/apps/w1/.kama/deps/rg" "$ko/rg-local"
ko_link "$kw/apps/w2/.kama/deps/rg" "$ko/rg-mine"
ko_run "$kw/apps/w1/kama.json" w1 51
ko_run "$kw/apps/w2/kama.json" w2 61
kama_rm_tree "$kw/apps/w1/.kama"
"$KAMA" pkg install "$kw/apps/w1/kama.json" >"$tmp/kw2.out" 2>&1 || ko_fail "w1 installed on its own errored:" "$tmp/kw2.out"
ko_link "$kw/apps/w1/.kama/deps/rg" "$ko/rg-local"
"$KAMA" pkg install "$kw/loose/kama.json" >"$tmp/kw3.out" 2>&1 || ko_fail "the unlisted project's install errored:" "$tmp/kw3.out"
case "$(kama_native_path "$(readlink "$kw/loose/.kama/deps/rg" 2>/dev/null || echo /none)")" in
    "$KAMA_STORE"/rg-*) : ;;
    *) ko_fail "the workspace's override reached a project it does not list" ;;
esac
# A project listed from outside the workspace's folder takes them through the workspace's install. Through 0.10.39 a project
# looked for its workspace in the folders above it alone, so this one was given the release, or was refused for want of one.
ko_app "$ko/outside" '"mid": { "path": "../mid" }'
printf '{ "projects": { "apps/*": { "optional": false }, "../outside": { "optional": false } } }\n' > "$kw/kama_workspace.json"
"$KAMA" pkg install "$kw/kama_workspace.json" >"$tmp/kw7.out" 2>&1 || ko_fail "the workspace with a project outside it errored:" "$tmp/kw7.out"
ko_link "$ko/outside/.kama/deps/rg" "$ko/rg-local"
ko_link "$kw/apps/w1/.kama/deps/rg" "$ko/rg-local"
ko_link "$kw/apps/w2/.kama/deps/rg" "$ko/rg-mine"
printf '{ "projects": { "apps/*": { "optional": false } } }\n' > "$kw/kama_workspace.json"
printf '{ "overrides": { "rg": { "path": "../rg-local" }, "nope": { "path": "../rg-local" } } }\n' > "$kw/kama_workspace.local.json"
if "$KAMA" pkg install "$kw/kama_workspace.json" >"$tmp/kw4.out" 2>&1; then ko_fail "the workspace took an override of a name in no member"; fi
grep -q "override 'nope' in kama_workspace.local.json is in no member's dependency graph" "$tmp/kw4.out" \
    || ko_fail "the workspace's unknown-name refusal is unclear:" "$tmp/kw4.out"
"$KAMA" pkg install "$kw/apps/w1/kama.json" >"$tmp/kw5.out" 2>&1 || ko_fail "a member refused a workspace override meant for another:" "$tmp/kw5.out"
printf '{ "registries": { "default": false } }\n' > "$kw/kama_workspace.local.json"
if "$KAMA" pkg install "$kw/kama_workspace.json" >"$tmp/kw6.out" 2>&1; then ko_fail "kama_workspace.local.json took \`registries\`"; fi
grep -q 'kama_workspace.local.json, which holds only `overrides`' "$tmp/kw6.out" || ko_fail "the workspace file's key refusal is unclear:" "$tmp/kw6.out"

# 27e. KR-836: an overridden package is its checkout, version and dependencies both, and kama.lock does not move for it.
#     `mid` 0.2.0 is published asking for `low` ^0.1.1, which is 0.1.1 there; `extra` is published at 1.0.0. Each program asks
#     for `mid` and overrides it with a checkout that has moved on. Through 0.10.26 the checkout's `kama.json` was read only
#     where no release satisfied the range: `new` could not build (`extra` "is not installed — run `kama pkg install`", which
#     changed nothing), and `both` was refused for the range the published `mid` states.
kv="$ko/v"; vreg="$kv/reg"; mkdir -p "$vreg"
kv_dep() { printf '"%s": { "version": "%s", "registry": "file://%s" }' "$1" "$2" "$vreg"; }
kv_lib() {   # kv_lib <dir> <name> <version> <deps json> <imports> <result>: a library whose <name>_v() is <result>
    mkdir -p "$1/src"
    printf '{ "name": "%s", "version": "%s", "kind": "library", "modules": { ".": { "visibility": "public" } }, "dependencies": { %s } }\n' "$2" "$3" "$4" > "$1/kama.json"
    printf '%s\nexport { %s_v };\nfn int32 %s_v() { return %s; }\n' "$5" "$2" "$2" "$6" > "$1/src/$2.kama"
}
kv_pub() {   # kv_pub <dir>
    printf '.kama/\n' > "$1/.gitignore"
    { "$KAMA" pkg install "$1/kama.json" && commit_all "$1" && kpub "$1" --registry "file://$vreg"; } >"$tmp/kv-pub.out" 2>&1 \
        || ko_fail "publishing $1 failed:" "$tmp/kv-pub.out"
}
kv_app() {   # kv_app <name> <deps json> <overrides json>: a program returning mid_v(), installed with no override, then with them
    mkdir -p "$kv/$1/src"
    printf '{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "modules": { ".": { "visibility": "internal" } }, "dependencies": { %s } }\n' "$2" > "$kv/$1/kama.json"
    printf 'import { mid::mid_v };\nfn uint8 main() { return cast<uint8>(mid_v()); }\n' > "$kv/$1/src/main.kama"
    if [ "${4:-}" != unpublished ]; then
        kv_install "$1"; cp "$kv/$1/kama.lock" "$tmp/kv-$1.lock"
    fi
    printf '{ "overrides": { %s } }\n' "$3" > "$kv/$1/kama.local.json"
}
kv_install() { "$KAMA" pkg "${2:-install}" "$kv/$1/kama.json" ${3:+"$3"} >"$tmp/kv-$1.out" 2>&1 || ko_fail "\`pkg ${2:-install}\` of \`$1\` was refused:" "$tmp/kv-$1.out"; }
kv_same()    { cmp -s "$tmp/kv-$1.lock" "$kv/$1/kama.lock" || ko_fail "the overrides of \`$1\` changed its kama.lock:" "$kv/$1/kama.lock"; }
kv_says()    { grep -q "$2" "$tmp/kv-$1.out" || ko_fail "the install of \`$1\` does not say: $2" "$tmp/kv-$1.out"; }
kv_lib "$kv/low1"   low   0.1.1 "" "" 10;   kv_pub "$kv/low1"
kv_lib "$kv/extra1" extra 1.0.0 "" "" 30;   kv_pub "$kv/extra1"
kv_lib "$kv/mid1"   mid   0.2.0 "$(kv_dep low '^0.1.1')" 'import { low::low_v };' 'low_v() + 1'; kv_pub "$kv/mid1"
kv_lib "$kv/low2"   low   0.2.0 "" "" 20
kv_lib "$kv/midnew" mid   0.2.0 "$(kv_dep low '^0.1.1'), $(kv_dep extra '^1.0.0')" 'import { extra::extra_v };' 'extra_v() + 1'
kv_lib "$kv/midtwo" mid   0.2.0 "$(kv_dep low '^0.2.0')" 'import { low::low_v };' 'low_v() + 1'
kv_lib "$kv/midnot" mid   0.2.0 "" "" 7
kv_lib "$kv/fresh"  fresh 0.1.0 "" "" 40
kv_lib "$kv/midfre" mid   0.2.0 "$(kv_dep fresh '^0.1.0')" 'import { fresh::fresh_v };' 'fresh_v() + 1'
kv_mid() { printf '"mid": { "path": "../%s" }' "$1"; }
# A dependency the checkout added is fetched, and pinned for this machine alone.
kv_app new "$(kv_dep mid '^0.2.0')" "$(kv_mid midnew)"
kv_install new; kv_same new; kv_says new "'extra' 1.0.0 is here for an override alone (local, not locked)"
ko_run "$kv/new/kama.json" new 31
grep -q '"extra"' "$kv/new/.kama/local.lock" || ko_fail "the pin of \`extra\` is not in .kama/local.lock"
# The pin holds when a newer release appears and when no registry answers, and \`pkg update\` is what moves it.
kv_lib "$kv/extra2" extra 1.1.0 "" "" 35; kv_pub "$kv/extra2"
kv_install new; kv_same new; kv_says new "'extra' 1.0.0 is here"
mv "$vreg" "$vreg.gone"; kv_install new; mv "$vreg.gone" "$vreg"; kv_same new
kv_install new update extra; kv_same new; kv_says new "'extra' 1.1.0 is here"; ko_run "$kv/new/kama.json" new2 36
if "$KAMA" pkg update "$kv/new/kama.json" nope >"$tmp/kv-nope.out" 2>&1; then ko_fail "\`pkg update\` took a name in neither lock"; fi
# With the override gone, so are its pins, and the published \`mid\` is back.
rm "$kv/new/kama.local.json"; kv_install new; kv_same new; ko_run "$kv/new/kama.json" new3 11
[ ! -e "$kv/new/.kama/local.lock" ] || ko_fail "a local pin outlived the override it was for"
# Two checkouts that moved together are judged by what they ask, not by what their releases did.
kv_app both "$(kv_dep mid '^0.2.0')" "$(kv_mid midtwo), \"low\": { \"path\": \"../low2\" }"
kv_install both; kv_same both; ko_run "$kv/both/kama.json" both 21
# A dependency the checkout dropped is not in the view; an override of it is no misspelling.
kv_app less "$(kv_dep mid '^0.2.0')" "$(kv_mid midnot), \"low\": { \"path\": \"../low2\" }"
kv_install less; kv_same less; kv_says less "override 'low' in kama.local.json is not used"; ko_run "$kv/less/kama.json" less 7
[ ! -e "$kv/less/.kama/deps/low" ] || ko_fail "a dependency the checkout dropped is still linked"
# A new package that is published nowhere, asked for by a checkout alone.
kv_app first "$(kv_dep mid '^0.2.0')" "$(kv_mid midfre), \"fresh\": { \"path\": \"../fresh\" }"
kv_install first; kv_same first; ko_run "$kv/first/kama.json" first 41
# The published packages have no answer at all: the program asks for \`low\` ^0.2.0, which is unpublished, and the published
# \`mid\` for ^0.1.1. Both checkouts stand in and neither is locked; with no override the install is refused, as in CI.
kv_app ahead "$(kv_dep mid '^0.2.0'), $(kv_dep low '^0.2.0')" "$(kv_mid midtwo), \"low\": { \"path\": \"../low2\" }" unpublished
kv_install ahead; ko_run "$kv/ahead/kama.json" ahead 21
if grep -q '"mid": {\|"low": {' "$kv/ahead/kama.lock"; then ko_fail "a checkout that stands in reached kama.lock:" "$kv/ahead/kama.lock"; fi
# ...and where a checkout is what cannot be satisfied, the refusal names who asks, and changes neither lock nor view.
kv_lib "$kv/low2" low 0.3.0 "" "" 20; rm "$kv/both/kama.lock"
if "$KAMA" pkg install "$kv/both/kama.json" >"$tmp/kv-both.out" 2>&1; then ko_fail "a 0.3.0 checkout satisfied \`mid\`'s ^0.2.0"; fi
kv_says both 'is version 0.3.0, which does not satisfy "^0.2.0" (required by mid)'
[ ! -e "$kv/both/kama.lock" ] || ko_fail "a refused install wrote a kama.lock"
ko_link "$kv/both/.kama/deps/mid" "$kv/midtwo"

# KR-158, in `kama.json` itself: an absolute `path` dependency is used as written.
abp="$tmp/abp"; mkdir -p "$abp/src"
cat > "$abp/kama.json" <<JSON
{ "name": "abpapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "ogeo": { "path": "$(kama_native_path "$ogeo")" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { ogeo::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$abp/src/main.kama"
"$KAMA" pkg install "$abp/kama.json" >"$tmp/abp.out" 2>&1 \
    || { echo "check-packages: FAIL — an absolute path dependency did not install:" >&2; sed 's/^/  /' "$tmp/abp.out" >&2; exit 1; }
"$KAMA" build "$abp/kama.json" -o "$tmp/abpapp" >"$tmp/abpb.out" 2>&1 \
    || { echo "check-packages: FAIL — the build through an absolute path dependency failed:" >&2; sed 's/^/  /' "$tmp/abpb.out" >&2; exit 1; }
if "$tmp/abpapp"; then arc=0; else arc=$?; fi
[ "$arc" = 30 ] || { echo "check-packages: FAIL — the absolute-path app returned $arc, expected 30" >&2; exit 1; }

# 27a. a DEPENDENCY written for a newer compiler: its manifest carries a key this one has never heard of,
#     under a `kama` range this one misses. The install says to update rather than naming the key alone —
#     the shape 0.9.440 met with a package that used `publish` (it said only "unknown key", at a store path).
fut="$tmp/fut"; mkdir -p "$fut/src"
printf '{ "name": "fut", "version": "1.0.0", "kind": "library", "kama": ">=99.0.0", "futurekey": true }\n' > "$fut/kama.json"
printf 'export { v };\nfn int32 v() { return 1; }\n' > "$fut/src/fut.kama"
tar -czf "$tmp/fut.tgz" -C "$tmp" fut
fc="$tmp/futc"; mkdir -p "$fc/src"
cat > "$fc/kama.json" <<JSON
{ "name": "futc", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "fut": { "url": "$furl/fut.tgz" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'fn uint8 main() { return 0; }\n' > "$fc/src/main.kama"
if "$KAMA" pkg install "$fc/kama.json" >"$tmp/fut.out" 2>&1; then echo "check-packages: FAIL — a dependency needing kama >=99 installed" >&2; exit 1; fi
grep -q "needs kama >=99.0.0" "$tmp/fut.out" && grep -q 'could not read: unknown key `futurekey`' "$tmp/fut.out" \
    || { echo "check-packages: FAIL — a too-new dependency's refusal does not say to update:" >&2; sed 's/^/  /' "$tmp/fut.out" >&2; exit 1; }

# 27b. with NOTHING configured, a registry dep resolves through the built-in official registry. Proven without
#     the network: a `curl` on PATH that fails at once, so the install reports which index it asked for. POSIX
#     only — on Windows the driver spawns through cmd.exe, which would not run a shell-script `curl`.
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) : ;; *)
    shim="$tmp/nocurl"; mkdir -p "$shim"; printf '#!/bin/sh\nexit 22\n' > "$shim/curl"; chmod +x "$shim/curl"
    dd="$tmp/dflt"; mkdir -p "$dd/src"
    cat > "$dd/kama.json" <<JSON
{ "name": "dflt", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "@kama/sodium": { "version": "^0.4.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
    printf 'fn uint8 main() { return 0; }\n' > "$dd/src/main.kama"
    if PATH="$shim:$PATH" "$KAMA" pkg install "$dd/kama.json" >"$tmp/dflt.out" 2>&1; then
        echo "check-packages: FAIL — an install with a failing curl succeeded" >&2; exit 1; fi
    grep -q "https://registry.kama-lang.org/@kama/sodium/index.json" "$tmp/dflt.out" \
        || { echo "check-packages: FAIL — an unconfigured registry dep did not go to the built-in official registry:" >&2; sed 's/^/  /' "$tmp/dflt.out" >&2; exit 1; } ;;
esac

# ---- workspace-internal dependencies -----------------------------------------------------------------
# The five-file workspace from docs/packages.md § Workspaces: a root `kama_workspace.json` composing two
# libraries and an app. `libs/net` declares the sibling it imports, which is what makes it extractable.
# The root file carries no name and no version: a workspace is not a project.
ws="$tmp/acme"
mkdir -p "$ws/libs/config/src" "$ws/libs/net/src" "$ws/apps/server/src"
cat > "$ws/kama_workspace.json" <<'JSON'
{ "projects": { "libs/*": { "optional": false }, "apps/server": { "optional": false } } }
JSON
cat > "$ws/libs/config/kama.json" <<'JSON'
{ "name": "config", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$ws/libs/config/src/config.kama" <<'KAMA'
export { Config };

type value Config {
    public int32 port;
    public ctor of(int32 port) { this.port = port; }
}
KAMA
cat > "$ws/libs/net/kama.json" <<'JSON'
{ "name": "net", "version": "0.1.0", "kind": "library",
  "dependencies": { "config": { "path": "../config" } }, "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$ws/libs/net/src/net.kama" <<'KAMA'
import { config::Config };
export { listenPort };

fn int32 listenPort() { Config c = Config.of(port: 8); return c.port; }
KAMA
# The app declares only what IT imports. `config` therefore reaches the resolver for the first time as a
# TRANSITIVE request from `net` — a non-root requestor, which is the case the top-level-only rule refused.
cat > "$ws/apps/server/kama.json" <<'JSON'
{ "name": "server", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "net": { "path": "../../libs/net" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { net::listenPort };\nfn uint8 main() { return cast<uint8>(listenPort()); }\n' > "$ws/apps/server/src/main.kama"

# 28. a workspace member may declare the sibling it imports, and that path dep resolves transitively.
if ! "$KAMA" pkg install "$ws/apps/server/kama.json" >"$tmp/ws0.out" 2>&1; then
    echo "check-packages: FAIL — workspace-internal path dep rejected:" >&2; sed 's/^/  /' "$tmp/ws0.out" >&2; exit 1; fi
"$KAMA" run "$ws/apps/server/kama.json" >/dev/null 2>&1 && wsrc=0 || wsrc=$?
[ "$wsrc" = 8 ] || { echo "check-packages: FAIL — workspace app exited $wsrc, expected 8" >&2; exit 1; }

# 29. THE MILESTONE — the sub-project is EXTRACTABLE: it builds on its own, from its own directory, with
#     no ancestor manifest in play. Before workspace-internal path deps it could not declare `config` at
#     all, so it built where it sat and nowhere else.
if ! "$KAMA" pkg install "$ws/libs/net/kama.json" >"$tmp/ws1.out" 2>&1; then
    echo "check-packages: FAIL — sub-project could not install standalone:" >&2; sed 's/^/  /' "$tmp/ws1.out" >&2; exit 1; fi
if ! "$KAMA" check "$ws/libs/net/kama.json" >"$tmp/ws2.out" 2>&1; then
    echo "check-packages: FAIL — sub-project does not build standalone (not extractable):" >&2; sed 's/^/  /' "$tmp/ws2.out" >&2; exit 1; fi

# 30. the app may ALSO declare `config`, and it spells the same directory differently (`../../libs/config`
#     vs net's `../config`). Paths are relative to the manifest that declared them, so the two must
#     canonicalize to one package and dedup — comparing the spellings reports "require different sources".
cat > "$ws/apps/server/kama.json" <<'JSON'
{ "name": "server", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "config": { "path": "../../libs/config" },
                    "net":    { "path": "../../libs/net" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if ! "$KAMA" pkg install "$ws/apps/server/kama.json" >"$tmp/ws5.out" 2>&1; then
    echo "check-packages: FAIL — two spellings of one sibling directory conflicted:" >&2; sed 's/^/  /' "$tmp/ws5.out" >&2; exit 1; fi

# 31. a member may NOT reach outside the workspace — that path is not carried by anything, so it is not
#     reproducible. The declaration is the gate, not adjacency.
mkdir -p "$tmp/stray/lib/src"
cat > "$tmp/stray/lib/kama.json" <<'JSON'
{ "name": "stray", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
printf 'export { v };\nfn int32 v() { return 1; }\n' > "$tmp/stray/lib/src/stray.kama"
cp "$ws/libs/net/kama.json" "$tmp/net-manifest.bak"
cat > "$ws/libs/net/kama.json" <<'JSON'
{ "name": "net", "version": "0.1.0", "kind": "library",
  "dependencies": { "config": { "path": "../config" },
                    "stray":  { "path": "../../../stray/lib" } }, "modules": { ".": { "visibility": "public" } } }
JSON
if "$KAMA" pkg install "$ws/apps/server/kama.json" >"$tmp/ws3.out" 2>&1; then
    echo "check-packages: FAIL — a path dep escaping the workspace was accepted" >&2; exit 1; fi
grep -q "only allowed at the top level" "$tmp/ws3.out" \
    || { echo "check-packages: FAIL — workspace-escape message unclear:" >&2; sed 's/^/  /' "$tmp/ws3.out" >&2; exit 1; }
cp "$tmp/net-manifest.bak" "$ws/libs/net/kama.json"

# 32. and without a workspace file DECLARING the members, the very same sibling dep is refused — proving
#     the gate is the declaration and not mere directory adjacency. (The app is back to declaring only
#     `net`, so `config` is again a first-encounter transitive request.)
cat > "$ws/apps/server/kama.json" <<'JSON'
{ "name": "server", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "net": { "path": "../../libs/net" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
mv "$ws/kama_workspace.json" "$tmp/ws-root.bak"
if "$KAMA" pkg install "$ws/apps/server/kama.json" >"$tmp/ws4.out" 2>&1; then
    echo "check-packages: FAIL — sibling path dep accepted with no declared workspace" >&2; exit 1; fi
mv "$tmp/ws-root.bak" "$ws/kama_workspace.json"

# 33. per-package import checking: `libs/net` imports `config` while declaring nothing, and only the app
#     declares it. That builds where it sits and nowhere else, so the BUILD FAILS and names the exact line
#     to add. A hard error — a guarantee nobody is forced to honor is not a guarantee.
cat > "$ws/apps/server/kama.json" <<'JSON'
{ "name": "server", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "config": { "path": "../../libs/config" },
                    "net":    { "path": "../../libs/net" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$ws/libs/net/kama.json" <<'JSON'
{ "name": "net", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
"$KAMA" pkg install "$ws/apps/server/kama.json" >/dev/null 2>&1
if "$KAMA" run "$ws/apps/server/kama.json" >"$tmp/ws6.out" 2>&1; then
    echo "check-packages: FAIL — a free-riding sub-project still built:" >&2; sed 's/^/  /' "$tmp/ws6.out" >&2; exit 1; fi
grep -q "error:.*does not declare it" "$tmp/ws6.out" \
    || { echo "check-packages: FAIL — no error for a free-riding sub-project:" >&2; sed 's/^/  /' "$tmp/ws6.out" >&2; exit 1; }
grep -q '"config": { "path": "../config" }' "$tmp/ws6.out" \
    || { echo "check-packages: FAIL — error did not name the line to add:" >&2; sed 's/^/  /' "$tmp/ws6.out" >&2; exit 1; }

# 33b. the editor must NOT be held to it. `kama query` mirrors the LSP, and refusing to analyze would
#      strip cross-module hover/definitions over a *manifest* problem when the code itself resolves fine.
if ! "$KAMA" query "$ws/libs/net/kama.json" "$ws/libs/net/src/net.kama" --symbols >"$tmp/ws6q.out" 2>&1; then
    echo "check-packages: FAIL — the query/LSP path must degrade to a warning, not refuse:" >&2; sed 's/^/  /' "$tmp/ws6q.out" >&2; exit 1; fi

# 34. and applying exactly the line it named makes it build — the remedy the diagnostic gives is one the
#     resolver actually accepts (which it did not, before workspace-internal path deps).
cp "$tmp/net-manifest.bak" "$ws/libs/net/kama.json"
"$KAMA" pkg install "$ws/apps/server/kama.json" >/dev/null 2>&1
"$KAMA" run "$ws/apps/server/kama.json" >"$tmp/ws7.out" 2>&1 && frrc=0 || frrc=$?
[ "$frrc" = 8 ] || { echo "check-packages: FAIL — declared workspace build exited $frrc, expected 8:" >&2; sed 's/^/  /' "$tmp/ws7.out" >&2; exit 1; }
if grep -q "does not declare it" "$tmp/ws7.out"; then
    echo "check-packages: FAIL — still reported after declaring the dependency:" >&2; sed 's/^/  /' "$tmp/ws7.out" >&2; exit 1; fi

# 35. a FETCHED package that free-rides must NOT be warned about. Its sources live in the
#     content-addressed store, where the manifest is not the user's to edit and editing it would break
#     the tree hash naming its store entry — and a path dep out of a fetched package is refused anyway.
#     So the diagnostic would instruct a destructive action nobody can act on. (`geo` is the git package
#     built at the top of this file; here a second copy imports `mathx` without declaring it.)
fr="$tmp/frdep"; mkdir -p "$fr/geosrc/src" "$fr/mathx/src" "$fr/app/src"
cat > "$fr/mathx/kama.json" <<'JSON'
{ "name": "mathx", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
printf 'export { two };\nfn int32 two() { return 2; }\n' > "$fr/mathx/src/mathx.kama"
cat > "$fr/geosrc/kama.json" <<'JSON'
{ "name": "geodep", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
printf 'import { mathx::two };\nexport { area };\nfn int32 area() { return two(); }\n' > "$fr/geosrc/src/geodep.kama"
( cd "$fr/geosrc" && git init -q . && git add -A \
  && git -c user.email=t@t -c user.name=t commit -qm x && git tag v1.0.0 ) >/dev/null 2>&1
cat > "$fr/app/kama.json" <<JSON
{ "name": "frapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "geodep": { "git": "file://$fr/geosrc", "rev": "v1.0.0" },
                    "mathx":  { "path": "../mathx" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { geodep::area };\nfn uint8 main() { return cast<uint8>(area()); }\n' > "$fr/app/src/main.kama"
if ! "$KAMA" pkg install "$fr/app/kama.json" >"$tmp/fr0.out" 2>&1; then
    echo "check-packages: FAIL — fetched free-rider fixture did not install:" >&2; sed 's/^/  /' "$tmp/fr0.out" >&2; exit 1; fi
"$KAMA" run "$fr/app/kama.json" >"$tmp/fr1.out" 2>&1 && frdrc=0 || frdrc=$?
[ "$frdrc" = 2 ] || { echo "check-packages: FAIL — fetched free-rider build exited $frdrc, expected 2:" >&2; sed 's/^/  /' "$tmp/fr1.out" >&2; exit 1; }
if grep -q "does not declare it" "$tmp/fr1.out"; then
    echo "check-packages: FAIL — told the user to edit a package inside the store:" >&2; sed 's/^/  /' "$tmp/fr1.out" >&2; exit 1; fi

# 36. ACCEPTANCE — every member of the workspace builds on its own, from its own directory, with no
#     workspace file in play. That is what "extractable" means, and it is mechanically checkable: walk
#     the members and install + check each where it stands. (`libs/config` has no
#     dependencies, `libs/net` has one sibling, `apps/server` has two — all three must stand alone.)
for member in "$ws/libs/config" "$ws/libs/net" "$ws/apps/server"; do
    if ! "$KAMA" pkg install "$member/kama.json" >"$tmp/acc.out" 2>&1; then
        echo "check-packages: FAIL — $member does not install standalone:" >&2; sed 's/^/  /' "$tmp/acc.out" >&2; exit 1; fi
    # Checked BY ITS MANIFEST, which is also what makes this an extractability claim at all: naming the
    # source files would be a loose check, applying no manifest and resolving no dependency — it would
    # pass or fail for reasons having nothing to do with whether the member stands alone.
    if ! "$KAMA" check "$member/kama.json" >"$tmp/acc.out" 2>&1; then
        echo "check-packages: FAIL — $member does not build standalone (not extractable):" >&2; sed 's/^/  /' "$tmp/acc.out" >&2; exit 1; fi
    if grep -q "does not declare it" "$tmp/acc.out"; then
        echo "check-packages: FAIL — $member free-rides on an ancestor manifest:" >&2; sed 's/^/  /' "$tmp/acc.out" >&2; exit 1; fi
done

# 37. two packages claiming the SAME (type, contract) conformance can no longer be written. A conformance is
#     program-wide, so a duplicate was visible under the whole-program view — but visible is not fixable: an
#     application owning neither package could not build at all. Since 0.9.511 an adapter lives only in its
#     contract's own module (the user's ruling, 2026-10-01), so the app's claim below is refused where it is
#     written, and the error says which module may adapt `int32` to `Marker`.
dc="$tmp/dupconf"; mkdir -p "$dc/lib/src" "$dc/app/src"
cat > "$dc/lib/kama.json" <<'JSON'
{ "name": "marklib", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
cat > "$dc/lib/src/marklib.kama" <<'EOF'
export { Marker, viaMarker };
type contract Marker for value, intrinsic { fn int32 mark(); }
type adapter <int32> implements Marker { public fn int32 mark() { return 1; } }
fn int32 viaMarker<T: Marker>(ref T v) { return v.mark(); }
EOF
cat > "$dc/app/kama.json" <<JSON
{ "name": "dupapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "marklib": { "path": "../lib" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$dc/app/src/main.kama" <<'EOF'
import { marklib::Marker, marklib::viaMarker };
type adapter <int32> implements Marker { public fn int32 mark() { return 2; } }
fn uint8 main() { int32 x = 5; return cast<uint8>(viaMarker(v: ref x)); }
EOF
"$KAMA" pkg install "$dc/app/kama.json" >/dev/null 2>&1
if "$KAMA" run "$dc/app/kama.json" >"$tmp/dup.out" 2>&1; then
    echo "check-packages: FAIL — a package adapted a type it does not own to a contract it does not own, and it built:" >&2; sed 's/^/  /' "$tmp/dup.out" >&2; exit 1; fi
grep -q "belongs in module \`marklib\`" "$tmp/dup.out" \
    || { echo "check-packages: FAIL — a foreign adapter was not refused with the contract's home:" >&2; sed 's/^/  /' "$tmp/dup.out" >&2; exit 1; }
if grep -q "already implements" "$tmp/dup.out"; then
    echo "check-packages: FAIL — the refused adapter still registered (a second, duplicate-conformance error):" >&2; sed 's/^/  /' "$tmp/dup.out" >&2; exit 1; fi

# 37b. a duplicate WITHIN the contract's own module is still a duplicate.
cat > "$dc/app/src/main.kama" <<'EOF'
type contract Solo for value { fn int32 solo(); }
type adapter <int32> implements Solo { public fn int32 solo() { return 1; } }
type adapter <int32> implements Solo { public fn int32 solo() { return 2; } }
fn uint8 main() { return 0; }
EOF
if "$KAMA" run "$dc/app/kama.json" >"$tmp/dup2.out" 2>&1; then
    echo "check-packages: FAIL — a duplicate conformance in one package still built:" >&2; sed 's/^/  /' "$tmp/dup2.out" >&2; exit 1; fi
grep -q "already implements" "$tmp/dup2.out" \
    || { echo "check-packages: FAIL — no duplicate-conformance error within one package:" >&2; sed 's/^/  /' "$tmp/dup2.out" >&2; exit 1; }

# 38. BUILD FROM OUTSIDE THE PROJECT. Manifest discovery used to check the input file's own directory and
#     then the CWD, with no walk up — while owningPackageDir, twenty lines below it, had walked all along.
#     That was survivable while a project's .kama files sat beside its kama.json, and stopped being
#     survivable when `kama seed` put every project's code in src/:
#
#         kama build proj/src/app.kama        # from proj/'s PARENT
#
#     found no manifest, so (a) dependencies did not resolve, and (b) — silently, which is worse — the
#     project was treated as manifest-LESS and the binary was written next to the source in proj/src/
#     instead of under proj/out/. Both halves are checked here, because fixing only the first would leave
#     a build that resolves its dependencies and then litters the source tree anyway.
#
#     The OPERAND RULE is what settles this now, and it settles it by construction rather than by getting
#     a walk right: the manifest is named, so there is no directory to guess from and the answer cannot
#     depend on where the shell is standing. These three assertions are kept because they are the ones
#     that would notice if that ever stopped being true.
out="$tmp/outside"; mkdir -p "$out"
"$KAMA" seed "$out/dep" --kind library >/dev/null 2>&1 \
    || { echo "check-packages: FAIL — could not seed the outside-build library" >&2; exit 1; }
"$KAMA" seed "$out/app" >/dev/null 2>&1 \
    || { echo "check-packages: FAIL — could not seed the outside-build app" >&2; exit 1; }
cat > "$out/app/kama.json" <<'JSON'
{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "dependencies": { "dep": { "path": "../dep" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
cat > "$out/app/src/app.kama" <<'EOF'
import { dep::answer };
fn uint8 main() { return cast<uint8>(answer()); }
EOF
"$KAMA" pkg install "$out/app/kama.json" >"$tmp/out.out" 2>&1 \
    || { echo "check-packages: FAIL — outside-build fixture did not install:" >&2; sed 's/^/  /' "$tmp/out.out" >&2; exit 1; }

# (a) the dependency resolves when the build is driven from outside the project.
( cd "$out" && "$KAMA" build app/kama.json >"$tmp/out.out" 2>&1 ) \
    || { echo "check-packages: FAIL — a build from OUTSIDE the project cannot see its dependencies:" >&2
         sed 's/^/  /' "$tmp/out.out" >&2; exit 1; }

# (b) the output went to the project's out/, not next to the source. src/ must hold sources only —
#     the same invariant tools/check-clean-tree.sh holds for a manifest-less build.
_stray=$(ls "$out/app/src" | grep -v '\.kama$' || true)
[ -z "$_stray" ] \
    || { echo "check-packages: FAIL — a build from outside wrote into the project's src/: $_stray" >&2; exit 1; }
# `app$EXE`: Windows names the binary app.exe, and `-name app` matches filenames, not stems — so the
# assertion looked like a build that had written its output somewhere else entirely. It was invisible
# until case 35 above stopped exiting first and this case became reachable at all.
case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) EXE=".exe" ;;
    *)                    EXE=""     ;;
esac
[ -n "$(find "$out/app/out" -name "app$EXE" -type f -print -quit 2>/dev/null)" ] \
    || { echo "check-packages: FAIL — a build from outside did not use the project's out/ root" >&2; exit 1; }

# (c) a file's OWN project wins over the directory the shell happens to be standing in. Sitting inside
#     `dep`, building app's entry must still use APP's manifest — otherwise the walk would have merely
#     traded one wrong answer for another.
( cd "$out/dep" && "$KAMA" build ../app/kama.json >"$tmp/out.out" 2>&1 ) \
    || { echo "check-packages: FAIL — building app from inside a SIBLING project failed:" >&2
         sed 's/^/  /' "$tmp/out.out" >&2; exit 1; }
grep -q "app/out/" "$tmp/out.out" \
    || { echo "check-packages: FAIL — used the CWD's manifest instead of the input file's own project:" >&2
         sed 's/^/  /' "$tmp/out.out" >&2; exit 1; }

# ---- a MULTI-MODULE library, consumed as a dependency ------------------------------------------------
# A library whose own files import across its own modules built standalone and then failed the moment
# anything depended on it. The free-ride rule below — a sibling must declare what it imports, or it
# builds where it sits and fails alone — never exempted a package importing ITSELF, and a file reaching
# across its own package's modules spells its own package name. It only fired when CONSUMED, because
# that is when the library's sources arrive through the dependency view rather than the file's own
# directory; standalone, the whole block is skipped. The suggested remedy was a package depending on
# itself, and the diagnostic's premise ("this package will not build on its own") was disproved by the
# command before it.
#
# ⚠️ Nothing could have caught it: `tests/mod_dir_module.d` has the multi-module shape but is an
# EXECUTABLE, so nothing ever consumes it. It takes two packages, which is why this lives here rather
# than in a `.d` fixture. Found porting a real project.
mm="$tmp/mm"
mkdir -p "$mm/lib/src/a" "$mm/lib/src/b" "$mm/app/src"
cat > "$mm/lib/kama.json" <<'JSON'
{ "name": "mmlib", "version": "0.1.0", "kind": "library",
  "modules": { ".": { "visibility": "public" }, "a": { "visibility": "public" },
               "b": { "visibility": "public" } } }
JSON
printf 'export { av };\nfn int32 av() { return 1; }\n'                                  > "$mm/lib/src/a/a.kama"
printf 'import { mmlib::a::av };\nexport { bv };\nfn int32 bv() { return av() + 1; }\n' > "$mm/lib/src/b/b.kama"
printf 'export { root };\nfn int32 root() { return 0; }\n'                              > "$mm/lib/src/mmlib.kama"
cat > "$mm/app/kama.json" <<'JSON'
{ "name": "mmapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "mmlib": { "path": "../lib" } } }
JSON
printf 'import { mmlib::b::bv };\nfn uint8 main() { return cast<uint8>(bv()); }\n' > "$mm/app/src/app.kama"

"$KAMA" build "$mm/lib/kama.json" >"$tmp/mm.out" 2>&1     || { echo "check-packages: FAIL — the multi-module library does not build standalone:" >&2
         sed 's/^/  /' "$tmp/mm.out" >&2; exit 1; }
"$KAMA" pkg install "$mm/app/kama.json" >/dev/null 2>&1
"$KAMA" build "$mm/app/kama.json" >"$tmp/mm.out" 2>&1     || { echo "check-packages: FAIL — the SAME library fails when consumed as a dependency." >&2
         echo "                 A package importing its own modules is not a free-ride; the" >&2
         echo "                 undeclared-import rule must exempt a package's own name." >&2
         sed 's/^/  /' "$tmp/mm.out" >&2; exit 1; }
mmbin=$(sed -n 's/^kama: built //p' "$tmp/mm.out" | tail -1)
# ⚠️ `set -e` is on and this binary EXITS 2 on SUCCESS (it returns bv()). Capture the code in an `if`,
# never as a bare `cmd; [ "$?" -eq 2 ]` — that form kills the guard at the very assertion it is making.
mmrc=0
if [ -n "$mmbin" ]; then
    "$mmbin" >/dev/null 2>&1 || mmrc=$?
fi
[ "$mmrc" -eq 2 ] \
    || { echo "check-packages: FAIL — the consumed multi-module library computed the wrong answer" >&2
         echo "                 (expected 2 from bv() = av() + 1, got $mmrc)" >&2; exit 1; }

# ...and the rule it relaxes must STILL fire. `mmmid` imports `mmlib` without declaring it, while the
# app declares both — the genuine free-ride, which builds here and would fail standalone. Exempting a
# package's OWN name must not exempt anyone else's.
mkdir -p "$mm/mid/src"
cat > "$mm/mid/kama.json" <<'JSON'
{ "name": "mmmid", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
printf 'import { mmlib::b::bv };\nexport { mv };\nfn int32 mv() { return bv() + 1; }\n' > "$mm/mid/src/mmmid.kama"
cat > "$mm/app/kama.json" <<'JSON'
{ "name": "mmapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "mmlib": { "path": "../lib" }, "mmmid": { "path": "../mid" } } }
JSON
printf 'import { mmmid::mv };\nfn uint8 main() { return cast<uint8>(mv()); }\n' > "$mm/app/src/app.kama"
"$KAMA" pkg install "$mm/app/kama.json" >/dev/null 2>&1
if "$KAMA" build "$mm/app/kama.json" >"$tmp/mm.out" 2>&1; then
    echo 'check-packages: FAIL — a genuine free-ride was ACCEPTED. mmmid imports mmlib without' >&2
    echo '                 declaring it, so it cannot build on its own; the self-import exemption must' >&2
    echo '                 cover a package OWN name and nothing else.' >&2; exit 1
fi
grep -q "does not declare it" "$tmp/mm.out" \
    || { echo "check-packages: FAIL — the free-ride was rejected for the wrong reason:" >&2
         sed 's/^/  /' "$tmp/mm.out" >&2; exit 1; }


# ---- the output is named for the PROJECT, and dep links are RELATIVE ---------------------------------
# The default output took the stem of the alphabetically FIRST source file, ignoring `name` and
# `entry` entirely. A project named `tests` with `entry: src/main.kama` built a binary called
# `engine_test`, and adding a file that sorted earlier silently RENAMED the shipped executable — a
# published artifact changing name because someone added `assets.kama`. Libraries had it too.
# A Windows program is `<name>.exe`, named by kama on both ABIs since 0.9.1074.
nmexe=; case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) nmexe='\.exe' ;; esac
nm="$tmp/nm"
mkdir -p "$nm/src"
cat > "$nm/kama.json" <<'JSON'
{ "name": "namedproj", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'export { hv };\nfn int32 hv() { return 3; }\n'                    > "$nm/src/zz_last.kama"
printf 'import { namedproj::hv };\nfn uint8 main() { return cast<uint8>(hv()); }\n'    > "$nm/src/main.kama"
"$KAMA" build "$nm/kama.json" >"$tmp/nm.out" 2>&1 \
    || { echo "check-packages: FAIL — the named project does not build:" >&2
         sed 's/^/  /' "$tmp/nm.out" >&2; exit 1; }
grep -q "/namedproj$nmexe\$" "$tmp/nm.out" \
    || { echo "check-packages: FAIL — the output is not named for the project (expected .../namedproj):" >&2
         sed 's/^/  /' "$tmp/nm.out" >&2; exit 1; }
# ...and a file that sorts BEFORE the entry must not rename it. This is the regression itself.
printf 'export { av };\nfn int32 av() { return 0; }\n' > "$nm/src/aaa_first.kama"
kama_rm_tree "$nm/out"
"$KAMA" build "$nm/kama.json" >"$tmp/nm.out" 2>&1 \
    || { echo "check-packages: FAIL — rebuild after adding a source failed:" >&2
         sed 's/^/  /' "$tmp/nm.out" >&2; exit 1; }
grep -q "/namedproj$nmexe\$" "$tmp/nm.out" \
    || { echo "check-packages: FAIL — adding an alphabetically-EARLIER source renamed the output." >&2
         echo "                 The binary is named for the project, not for whichever file sorts first." >&2
         sed 's/^/  /' "$tmp/nm.out" >&2; exit 1; }

# A path dependency's view link must be RELATIVE, so one resolved tree is valid under every mount
# point at once (host and container share this repo). An absolute link dangles the moment the tree moves
# (the case after this one says what a dangling link reports). The STORE stays absolute — it is
# machine-global and does not travel with the tree — which the git/registry cases above already cover.
rl="$tmp/rl"
mkdir -p "$rl/dep/src" "$rl/app/src"
cat > "$rl/dep/kama.json" <<'JSON'
{ "name": "rldep", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }
JSON
printf 'export { dv };\nfn int32 dv() { return 4; }\n' > "$rl/dep/src/rldep.kama"
cat > "$rl/app/kama.json" <<'JSON'
{ "name": "rlapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "rldep": { "path": "../dep" } } }
JSON
printf 'import { rldep::dv };\nfn uint8 main() { return cast<uint8>(dv()); }\n' > "$rl/app/src/app.kama"
"$KAMA" pkg install "$rl/app/kama.json" >/dev/null 2>&1
# ⚠️ Windows is exempt from the RELATIVE half, and the exemption is the platform's rather than kama's:
# `linkDir` materializes the view with `mklink /J`, a directory JUNCTION, and a junction's reparse point
# stores an absolute path by definition. The relative alternative is a directory SYMLINK, which needs
# SeCreateSymbolicLinkPrivilege — Developer Mode or elevation — and so cannot be what an ordinary
# `pkg install` depends on. A resolved tree therefore does not survive a move there, and this case
# asserts what does hold: the link is made, and the tree builds where it was resolved.
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) relocatable=0 ;; *) relocatable=1 ;; esac
if [ "$relocatable" = 1 ]; then
    lnk=$(readlink "$rl/app/.kama/deps/rldep" || true)
    case "$lnk" in
        /*) echo "check-packages: FAIL — a path dependency was linked ABSOLUTELY ($lnk)." >&2
            echo "                 A resolved tree must be relocatable: relative links are correct under" >&2
            echo "                 every mount point at once, absolute ones dangle on the first move." >&2; exit 1 ;;
        "") echo "check-packages: FAIL — no dependency link at $rl/app/.kama/deps/rldep" >&2; exit 1 ;;
    esac
    # The real assertion is not the string — it is that the tree still builds somewhere else.
    mv "$rl" "$tmp/rl-moved"
    rlbuild="$tmp/rl-moved/app/kama.json"; rlwhere="after being MOVED"
else
    [ -d "$rl/app/.kama/deps/rldep" ] \
        || { echo "check-packages: FAIL — no dependency link at $rl/app/.kama/deps/rldep" >&2; exit 1; }
    rlbuild="$rl/app/kama.json"; rlwhere="through its path-dependency link"
fi
"$KAMA" build "$rlbuild" >"$tmp/rl.out" 2>&1 \
    || { echo "check-packages: FAIL — the resolved tree does not build $rlwhere:" >&2
         sed 's/^/  /' "$tmp/rl.out" >&2; exit 1; }

# A view link whose target is gone: the tree was resolved on another machine or mount (`pkg install` on a host,
# the build in a container — a registry package links into that machine's store), or a path dependency's folder
# moved. Until 0.9.556 this said "kama.json declares no dependency named …", blaming a manifest that does declare
# it; the note names the link and where it points. A declared dependency with no link at all is "not installed".
dl="$tmp/dl"
mkdir -p "$dl/dep/src" "$dl/dep2/src" "$dl/app/src"
for d in dldep dldep2; do
    dir="$dl/${d#dl}"
    printf '{ "name": "%s", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' "$d" > "$dir/kama.json"
    printf 'export { %s_v };\nfn int32 %s_v() { return 4; }\n' "$d" "$d" > "$dir/src/$d.kama"
done
cat > "$dl/app/kama.json" <<'JSON'
{ "name": "dlapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "dldep": { "path": "../dep" } } }
JSON
printf 'import { dldep::dldep_v };\nfn uint8 main() { return cast<uint8>(dldep_v()); }\n' > "$dl/app/src/app.kama"
"$KAMA" pkg install "$dl/app/kama.json" >"$tmp/dl.out" 2>&1 \
    || { echo "check-packages: FAIL — the dangling-link project did not install:" >&2; sed 's/^/  /' "$tmp/dl.out" >&2; exit 1; }
mv "$dl/dep" "$dl/dep-gone"
if "$KAMA" build "$dl/app/kama.json" >"$tmp/dl.out" 2>&1; then
    echo "check-packages: FAIL — a build through a dangling dependency link succeeded" >&2; exit 1; fi
grep -q '\.kama/deps/dldep links to .*dep, which does not exist here' "$tmp/dl.out" \
    || { echo "check-packages: FAIL — a dangling dependency link was not named as one:" >&2
         sed 's/^/  /' "$tmp/dl.out" >&2; exit 1; }
mv "$dl/dep-gone" "$dl/dep"
# ...and a dependency added to the manifest after the last install: declared, but no link.
cat > "$dl/app/kama.json" <<'JSON'
{ "name": "dlapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "dldep": { "path": "../dep" }, "dldep2": { "path": "../dep2" } } }
JSON
printf 'import { dldep::dldep_v, dldep2::dldep2_v };\nfn uint8 main() { return cast<uint8>(dldep_v() + dldep2_v()); }\n' > "$dl/app/src/app.kama"
if "$KAMA" build "$dl/app/kama.json" >"$tmp/dl.out" 2>&1; then
    echo "check-packages: FAIL — a build importing an uninstalled dependency succeeded" >&2; exit 1; fi
grep -q 'declares `dldep2`, but it is not installed' "$tmp/dl.out" \
    || { echo "check-packages: FAIL — a declared but uninstalled dependency was not reported as one:" >&2
         sed 's/^/  /' "$tmp/dl.out" >&2; exit 1; }
# KR-159: the hint is the command that works — `kama pkg install` alone refuses ("name the project"), so a hint
# without the manifest sent the reader to a second error. Here it names the manifest, and running exactly that
# command, from where the build was run, installs what was missing. Native-spelled: an absolute path reaches kama as
# Windows spells it (`C:/msys64/tmp/…`), and the hint repeats what kama was given.
grep -qF "run \`kama pkg install $(kama_native_path "$dl")/app/kama.json\`" "$tmp/dl.out" \
    || { echo "check-packages: FAIL — the not-installed hint does not name the manifest:" >&2; sed 's/^/  /' "$tmp/dl.out" >&2; exit 1; }
# A project never installed at all, built by a RELATIVE path from its parent: the hint keeps that spelling.
mkdir -p "$tmp/hint/proj/src"
printf '{ "name": "hintapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "modules": { ".": { "visibility": "internal" } }, "dependencies": { "dldep": { "path": "../../dl/dep" } } }\n' > "$tmp/hint/proj/kama.json"
printf 'import { dldep::dldep_v };\nfn uint8 main() { return cast<uint8>(dldep_v()); }\n' > "$tmp/hint/proj/src/app.kama"
if ( cd "$tmp/hint" && "$KAMA" build proj/kama.json -o "$tmp/hint/app" ) >"$tmp/hint.out" 2>&1; then
    echo "check-packages: FAIL — a project with no installed dependencies built" >&2; exit 1; fi
hcmd=$(sed -n 's/.*run `\(kama pkg install [^`]*\)`.*/\1/p' "$tmp/hint.out" | head -1)
[ "$hcmd" = "kama pkg install proj/kama.json" ] \
    || { echo "check-packages: FAIL — the missing-deps hint is \"$hcmd\", not the manifest as spelled:" >&2; sed 's/^/  /' "$tmp/hint.out" >&2; exit 1; }
( cd "$tmp/hint" && "$KAMA" pkg install proj/kama.json ) >"$tmp/hint2.out" 2>&1 \
    || { echo "check-packages: FAIL — the hinted command did not install:" >&2; sed 's/^/  /' "$tmp/hint2.out" >&2; exit 1; }
( cd "$tmp/hint" && "$KAMA" build proj/kama.json -o "$tmp/hint/app" ) >"$tmp/hint3.out" 2>&1 \
    || { echo "check-packages: FAIL — the build after the hinted install failed:" >&2; sed 's/^/  /' "$tmp/hint3.out" >&2; exit 1; }

# A module an INSTALLED dependency does not list is that module's note, never the install's. Through 0.9.1256 an
# installed `@um/umlib` imported as `umlib::missing::m_v` said "declares `umlib`, but it is not installed — run `kama pkg
# install`", and installing again changed nothing: the note asked only whether the manifest declared the dependency.
# A dependency's manifest is read as the project's own is: a module it does not list (its folder there or not), a
# module it lists whose folder is missing, and the same through a dependency's own dependency.
um="$tmp/um"
mkdir -p "$um/base/src" "$um/lib/src/one" "$um/lib/src/missing" "$um/app/src"
# A workspace over the three, since a path dependency of a dependency is allowed only between workspace members.
printf '{ "projects": { "base": { "optional": false }, "lib": { "optional": false }, "app": { "optional": false } } }\n' > "$um/kama_workspace.json"
printf '{ "name": "@um/umbase", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$um/base/kama.json"
printf 'export { base_v };\nfn int32 base_v() { return 1; }\n' > "$um/base/src/umbase.kama"
cat > "$um/lib/kama.json" <<'JSON'
{ "name": "@um/umlib", "version": "0.1.0", "kind": "library",
  "modules": { ".": { "visibility": "public" }, "one": { "visibility": "public" }, "gone": { "visibility": "public" } },
  "dependencies": { "@um/umbase": { "path": "../base" } } }
JSON
printf 'import { umbase::base_v };\nexport { lib_v };\nfn int32 lib_v() { return base_v(); }\n' > "$um/lib/src/umlib.kama"
printf 'export { one_v };\nfn int32 one_v() { return 3; }\n' > "$um/lib/src/one/one.kama"
printf 'export { m_v };\nfn int32 m_v() { return 5; }\n' > "$um/lib/src/missing/m.kama"   # a folder nobody listed
cat > "$um/app/kama.json" <<'JSON'
{ "name": "umapp", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama",
  "modules": { ".": { "visibility": "internal" } },
  "dependencies": { "@um/umlib": { "path": "../lib" } } }
JSON
um_app() { printf '%s\nfn uint8 main() { return cast<uint8>(%s); }\n' "$1" "$2" > "$um/app/src/app.kama"; }
um_app 'import { umlib::lib_v, umlib::one::one_v };' 'lib_v() + one_v()'
"$KAMA" pkg install "$um/app/kama.json" >"$tmp/um.out" 2>&1 \
    || { echo "check-packages: FAIL — the unlisted-module project did not install:" >&2; sed 's/^/  /' "$tmp/um.out" >&2; exit 1; }
"$KAMA" build "$um/app/kama.json" -o "$um/app/app" >"$tmp/um.out" 2>&1 \
    || { echo "check-packages: FAIL — the unlisted-module project does not build before any case:" >&2; sed 's/^/  /' "$tmp/um.out" >&2; exit 1; }
um_case() {   # <what> <the note expected>: the build fails, says the note, and never says "not installed"
    if "$KAMA" build "$um/app/kama.json" -o "$um/app/app" >"$tmp/um.out" 2>&1; then
        echo "check-packages: FAIL — $1 built" >&2; exit 1; fi
    grep -qF "$2" "$tmp/um.out" && ! grep -q 'not installed' "$tmp/um.out" \
        || { echo "check-packages: FAIL — $1 was not named (wanted: $2):" >&2; sed 's/^/  /' "$tmp/um.out" >&2; exit 1; }
}
um_app 'import { umlib::missing::m_v };' 'm_v()'
um_case "a module an installed dependency does not list" 'lists no module `umlib::missing`'
um_app 'import { umlib::gone::g_v };' 'g_v()'
um_case "a module an installed dependency lists, whose folder is missing" 'lists `umlib::gone`, but its folder src/gone does not exist'
um_app 'import { umlib::lib_v };' 'lib_v()'
printf 'import { umbase::hidden::h_v };\nexport { lib_v };\nfn int32 lib_v() { return h_v(); }\n' > "$um/lib/src/umlib.kama"
um_case "a module a dependency's own dependency does not list" 'lists no module `umbase::hidden`'


# ---- `kama`: the compiler-version range a package declares (docs/packages.md § What compiler a package needs)
# A PATH dependency whose manifest asks for a compiler that does not exist: `pkg install` must refuse it
# by name, naming both versions, and leave no view behind; the same package asking for a floor this
# compiler clears installs and builds. The manifest-shape half (a range that does not parse, a non-string)
# is check-manifest.sh's.
kr="$tmp/kreq-src"; mkdir -p "$kr/src"
printf 'export { one };\nfn int32 one() { return 1; }\n' > "$kr/src/kreq.kama"
kc="$tmp/kreq-app"; mkdir -p "$kc/src"
printf '{ "name": "kreqapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { "kreq": { "path": "../kreq-src" } }, "modules": { ".": { "visibility": "internal" } } }\n' > "$kc/kama.json"
printf 'import { kreq::one };\nfn uint8 main() { return cast<uint8>(one()); }\n' > "$kc/src/main.kama"
printf '{ "name": "kreq", "version": "0.1.0", "kind": "library", "kama": ">=99.0.0", "modules": { ".": { "visibility": "public" } } }\n' > "$kr/kama.json"
if "$KAMA" pkg install "$kc/kama.json" >"$tmp/kreq.out" 2>&1; then
    echo "check-packages: FAIL — a dependency needing kama >=99.0.0 was installed" >&2; exit 1; fi
grep -q "needs kama >=99.0.0" "$tmp/kreq.out" \
    || { echo "check-packages: FAIL — the refusal did not name the requirement:" >&2; sed 's/^/  /' "$tmp/kreq.out" >&2; exit 1; }
[ -e "$kc/.kama/deps/kreq" ] && { echo "check-packages: FAIL — the refused dependency was linked into the view anyway" >&2; exit 1; }
printf '{ "name": "kreq", "version": "0.1.0", "kind": "library", "kama": ">=0.0.1", "modules": { ".": { "visibility": "public" } } }\n' > "$kr/kama.json"
if ! "$KAMA" pkg install "$kc/kama.json" >"$tmp/kreq.out" 2>&1; then
    echo "check-packages: FAIL — a dependency needing kama >=0.0.1 did not install:" >&2; sed 's/^/  /' "$tmp/kreq.out" >&2; exit 1; fi
if "$KAMA" build "$kc/kama.json" -o "$tmp/kreqapp" >"$tmp/kreqb.out" 2>&1; then run "$tmp/kreqapp"
    [ "$RC" = "1" ] || { echo "check-packages: FAIL — the kama-range consumer returned $RC, expected 1" >&2; exit 1; }
else echo "check-packages: FAIL — the kama-range consumer did not build:" >&2; sed 's/^/  /' "$tmp/kreqb.out" >&2; exit 1; fi
# ...and the BUILD-time half: the view is installed, then the dependency's manifest is edited in place
# (a `path` dep is its own store) to need more than this compiler — the build must refuse, install did not run.
printf '{ "name": "kreq", "version": "0.1.0", "kind": "library", "kama": ">=99.0.0", "modules": { ".": { "visibility": "public" } } }\n' > "$kr/kama.json"
if "$KAMA" build "$kc/kama.json" -o "$tmp/kreqapp2" >"$tmp/kreqb2.out" 2>&1; then
    echo "check-packages: FAIL — a build against a dependency needing kama >=99.0.0 succeeded" >&2; exit 1; fi
grep -q "needs kama >=99.0.0" "$tmp/kreqb2.out" \
    || { echo "check-packages: FAIL — the build refusal did not name the requirement:" >&2; sed 's/^/  /' "$tmp/kreqb2.out" >&2; exit 1; }

# ---- registry metadata, the catalog and `kama pkg search` (docs/packages.md § What a registry shows, § Searching)
# 39a. `description`/`repository`/`keywords`/`license` reach the version's index entry; `catalog.json` lists every
# package's HIGHEST version, sorted by name, and is rebuilt on each publish (a second version moves the entry).
mreg="$(kama_native_path "$tmp")/mreg"; mkdir -p "$mreg"
pub_meta() {   # pub_meta <dir> <manifest-json>
    mkdir -p "$1/src"; printf '%s\n' "$2" > "$1/kama.json"
    printf 'export { v };\nfn int32 v() { return 1; }\n' > "$1/src/$(basename "$1").kama"
    commit_all "$1"
    ( cd "$1" && "$KAMA" publish kama.json --registry "file://$mreg" )
}
geo1='{ "name": "@m/geo", "version": "1.0.0", "kind": "library", "kama": ">=0.9.523", "license": "MIT", "description": "Points and polygons", "repository": "https://example.com/geo", "keywords": ["geometry", "math"], "modules": { ".": { "visibility": "public" } } }'
pub_meta "$tmp/m-geo" "$geo1" >"$tmp/meta.out" 2>&1 \
    || { echo "check-packages: FAIL — publishing with registry metadata errored:" >&2; sed 's/^/  /' "$tmp/meta.out" >&2; exit 1; }
grep -q '"description": "Points and polygons", "repository": "https://example.com/geo", "keywords": \["geometry", "math"\]' "$mreg/@m/geo/index.json" \
    || { echo "check-packages: FAIL — the index entry does not carry the metadata:" >&2; sed 's/^/  /' "$mreg/@m/geo/index.json" >&2; exit 1; }
grep -q '"license": "MIT"' "$mreg/@m/geo/index.json" || { echo "check-packages: FAIL — the index entry lost \`license\`" >&2; exit 1; }
pub_meta "$tmp/m-plain" '{ "name": "plain", "version": "0.1.0", "kind": "library", "description": "a helper for geo things", "kama": ">=0.9.523", "modules": { ".": { "visibility": "public" } } }' >>"$tmp/meta.out" 2>&1 \
    || { echo "check-packages: FAIL — publishing \`plain\` errored:" >&2; sed 's/^/  /' "$tmp/meta.out" >&2; exit 1; }
sed -i.bak 's/"version": "1.0.0"/"version": "1.1.0"/; s/Points and polygons/Points, polygons and areas/' "$tmp/m-geo/kama.json" && rm -f "$tmp/m-geo/kama.json.bak"
git -C "$tmp/m-geo" commit -qam v11 >/dev/null
( cd "$tmp/m-geo" && "$KAMA" publish kama.json --registry "file://$mreg" ) >>"$tmp/meta.out" 2>&1 \
    || { echo "check-packages: FAIL — publishing @m/geo 1.1.0 errored:" >&2; sed 's/^/  /' "$tmp/meta.out" >&2; exit 1; }
cat > "$tmp/catalog.want" <<'CAT'
{
  "packages": [
    { "name": "@m/geo", "version": "1.1.0", "license": "MIT", "description": "Points, polygons and areas", "repository": "https://example.com/geo", "keywords": ["geometry", "math"] },
    { "name": "plain", "version": "0.1.0", "description": "a helper for geo things" }
  ]
}
CAT
cmp -s "$tmp/catalog.want" "$mreg/catalog.json" \
    || { echo "check-packages: FAIL — catalog.json is not the highest version of each package, sorted:" >&2; diff "$tmp/catalog.want" "$mreg/catalog.json" >&2; exit 1; }

# 39b. a key newer than the package's `kama` floor is refused at publish, and at --dry-run, writing nothing.
cp "$mreg/@m/geo/index.json" "$tmp/geo.index.before"
sed -i.bak 's/"kama": ">=0.9.523"/"kama": ">=0.9.500"/; s/"version": "1.1.0"/"version": "1.2.0"/' "$tmp/m-geo/kama.json" && rm -f "$tmp/m-geo/kama.json.bak"
git -C "$tmp/m-geo" commit -qam v12 >/dev/null
for mode in "--registry file://$mreg" "--dry-run"; do
    if ( cd "$tmp/m-geo" && "$KAMA" publish kama.json $mode ) >"$tmp/floor.out" 2>&1; then
        echo "check-packages: FAIL — publish ($mode) accepted \`description\` under a \`kama\` floor of >=0.9.500" >&2; exit 1; fi
    grep -q 'is new in kama 0.9.523' "$tmp/floor.out" && grep -q '">=0.9.523"' "$tmp/floor.out" \
        || { echo "check-packages: FAIL — the floor refusal ($mode) did not name the key's release and the fix:" >&2; sed 's/^/  /' "$tmp/floor.out" >&2; exit 1; }
done
cmp -s "$tmp/geo.index.before" "$mreg/@m/geo/index.json" || { echo "check-packages: FAIL — a refused publish changed the index" >&2; exit 1; }

# 39c. each key is held to its shape wherever the manifest is read (`kama check` here, before any publish).
badmeta() {   # badmeta <json-fragment> <expected-message-part>
    d="$tmp/m-bad"; mkdir -p "$d/src"
    printf '{ "name": "bad", "version": "0.1.0", "kind": "library", "kama": ">=0.9.523", %s, "modules": { ".": { "visibility": "public" } } }\n' "$1" > "$d/kama.json"
    printf 'export { v };\nfn int32 v() { return 1; }\n' > "$d/src/bad.kama"
    if "$KAMA" check "$d/kama.json" >"$tmp/bad.out" 2>&1; then echo "check-packages: FAIL — accepted $1" >&2; exit 1; fi
    grep -qF -- "$2" "$tmp/bad.out" || { echo "check-packages: FAIL — refusing $1 did not say \"$2\":" >&2; sed 's/^/  /' "$tmp/bad.out" >&2; exit 1; }
}
long=$(printf 'x%.0s' $(seq 1 201))
badmeta '"description": "two\nlines"'                         'no line breaks'
badmeta '"description": " padded"'                            'a space at its start or end'
badmeta "\"description\": \"$long\""                          'the limit is 200'
badmeta '"repository": "http://example.com/x"'                'must be an `https://` URL'
badmeta '"repository": "javascript:alert(1)"'                 'must be an `https://` URL'
badmeta '"keywords": ["SQL"]'                                 'starting with a letter'
badmeta '"keywords": ["a", "b", "c", "d", "e", "f"]'          'the limit is 5'
badmeta '"keywords": ["sql", "sql"]'                          'listed twice'
badmeta '"keywords": []'                                      '`keywords` is empty'

# 39d. `kama pkg search`: every word must match (name, description or keyword, ignoring case); the name itself
# ranks above a description mention; nothing matching exits 1; a registry with no catalog says so.
if ! "$KAMA" pkg search GEO --registry "file://$mreg" >"$tmp/search.out" 2>&1; then
    echo "check-packages: FAIL — pkg search geo found nothing:" >&2; sed 's/^/  /' "$tmp/search.out" >&2; exit 1; fi
[ "$(sed -n 1p "$tmp/search.out" | awk '{print $1, $2}')" = "@m/geo 1.1.0" ] && [ "$(sed -n 2p "$tmp/search.out" | awk '{print $1}')" = "plain" ] \
    || { echo "check-packages: FAIL — pkg search geo: the name match must rank above the description match:" >&2; sed 's/^/  /' "$tmp/search.out" >&2; exit 1; }
"$KAMA" pkg search math --registry "file://$mreg" 2>&1 | grep -q '^@m/geo ' || { echo "check-packages: FAIL — pkg search did not match a keyword" >&2; exit 1; }
if "$KAMA" pkg search geometry helper --registry "file://$mreg" >"$tmp/search.out" 2>&1; then
    echo "check-packages: FAIL — pkg search matched a package missing one of the words:" >&2; sed 's/^/  /' "$tmp/search.out" >&2; exit 1; fi
grep -q 'no package matches "geometry helper"' "$tmp/search.out" || { echo "check-packages: FAIL — an empty search did not say so:" >&2; sed 's/^/  /' "$tmp/search.out" >&2; exit 1; }
nocat="$(kama_native_path "$tmp")/nocat"; mkdir -p "$nocat"
if "$KAMA" pkg search geo --registry "file://$nocat" >"$tmp/search.out" 2>&1; then
    echo "check-packages: FAIL — pkg search against a registry with no catalog succeeded" >&2; exit 1; fi
grep -q 'keeps no catalog' "$tmp/search.out" || { echo "check-packages: FAIL — a catalog-less registry was not explained:" >&2; sed 's/^/  /' "$tmp/search.out" >&2; exit 1; }

# 40. a lock that pins a registry package BELOW its newest match, reached
# both directly and through a path dependency, is kept. The second requestor saw the newer version as the highest in
# the merged range and restarted resolution; every restart took the lock's version again — "did not converge".
kreg="$(kama_native_path "$tmp")/kreg"; mkdir -p "$kreg"
pub_sod() {   # pub_sod <version> <ver()-return>
    d="$tmp/sod-$1"; mkdir -p "$d/src"
    printf '{ "name": "sod", "version": "%s", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' "$1" > "$d/kama.json"
    printf 'export { ver };\nfn int32 ver() { return %s; }\n' "$2" > "$d/src/sod.kama"
    commit_all "$d"
    ( cd "$d" && "$KAMA" publish kama.json --registry "file://$kreg" )
}
pub_sod 0.5.0 50 >"$tmp/kb39.out" 2>&1 || { echo "check-packages: FAIL — publishing sod 0.5.0 errored:" >&2; sed 's/^/  /' "$tmp/kb39.out" >&2; exit 1; }
kb="$tmp/kb39b"; mkdir -p "$kb/src"
cat > "$kb/kama.json" <<JSON
{ "name": "kb", "version": "0.1.0", "kind": "library",
  "dependencies": { "sod": { "version": "^0.5.0", "registry": "file://$kreg" } }, "modules": { ".": { "visibility": "public" } } }
JSON
printf 'import { sod::ver };\nexport { viaB };\nfn int32 viaB() { return ver(); }\n' > "$kb/src/kb.kama"
ka="$tmp/kb39a"; mkdir -p "$ka/src"
cat > "$ka/kama.json" <<JSON
{ "name": "ka", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "kb": { "path": "../kb39b" }, "sod": { "version": "^0.5.0", "registry": "file://$kreg" } },
  "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { kb::viaB, sod::ver };\nfn uint8 main() { return cast<uint8>(viaB() + ver()); }\n' > "$ka/src/main.kama"
"$KAMA" pkg install "$ka/kama.json" >"$tmp/kb39.out" 2>&1 \
    || { echo "check-packages: FAIL — the first install (sod 0.5.0 only) errored:" >&2; sed 's/^/  /' "$tmp/kb39.out" >&2; exit 1; }
grep -q '"version": "0.5.0"' "$ka/kama.lock" || { echo "check-packages: FAIL — the lock did not pin sod 0.5.0:" >&2; sed 's/^/  /' "$ka/kama.lock" >&2; exit 1; }
pub_sod 0.5.1 51 >"$tmp/kb39.out" 2>&1 || { echo "check-packages: FAIL — publishing sod 0.5.1 errored:" >&2; sed 's/^/  /' "$tmp/kb39.out" >&2; exit 1; }
"$KAMA" pkg install "$ka/kama.json" >"$tmp/kb39.out" 2>&1 \
    || { echo "check-packages: FAIL — re-install with the lock below the newest match errored:" >&2; sed 's/^/  /' "$tmp/kb39.out" >&2; exit 1; }
grep -q '"version": "0.5.0"' "$ka/kama.lock" || { echo "check-packages: FAIL — the lock's sod 0.5.0 was not kept:" >&2; sed 's/^/  /' "$ka/kama.lock" >&2; exit 1; }
"$KAMA" build "$ka/kama.json" -o "$tmp/kb39app" >"$tmp/kb39b.out" 2>&1 \
    || { echo "check-packages: FAIL — the resolved tree did not build:" >&2; sed 's/^/  /' "$tmp/kb39b.out" >&2; exit 1; }
run "$tmp/kb39app"; [ "$RC" = 100 ] || { echo "check-packages: FAIL — the app returned $RC, expected 100 (both paths see sod 0.5.0)" >&2; exit 1; }

# 41. a path dependency between two workspace members is judged by the workspace holding the package that
#     DECLARED it, not by the one being built. A project outside the workspace path-depends on member `net`,
#     and `net`'s own `../util` comes with it — the workspace carries both. It used to be judged against the
#     outside project's workspace (none) and refused, which forced a consumer to copy the sources instead.
xws="$tmp/xws"; mkdir -p "$xws/libs/util/src" "$xws/libs/net/src" "$tmp/xout/src"
printf '{ "projects": { "libs/*": { "optional": false } } }\n' > "$xws/kama_workspace.json"
printf '{ "name": "util", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$xws/libs/util/kama.json"
printf 'export { v };\nfn int32 v() { return 7; }\n' > "$xws/libs/util/src/util.kama"
cat > "$xws/libs/net/kama.json" <<'JSON'
{ "name": "net", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } },
  "dependencies": { "util": { "path": "../util" } } }
JSON
printf 'import { util::v };\nexport { u };\nfn int32 u() { return v(); }\n' > "$xws/libs/net/src/net.kama"
cat > "$tmp/xout/kama.json" <<'JSON'
{ "name": "xout", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "net": { "path": "../xws/libs/net" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
printf 'import { net::u };\nfn uint8 main() { return cast<uint8>(u()); }\n' > "$tmp/xout/src/main.kama"
"$KAMA" pkg install "$tmp/xout/kama.json" >"$tmp/xws.out" 2>&1 \
    || { echo "check-packages: FAIL — a member's sibling dep, consumed from outside its workspace, was refused:" >&2; sed 's/^/  /' "$tmp/xws.out" >&2; exit 1; }
"$KAMA" build "$tmp/xout/kama.json" -o "$tmp/xoutapp" >"$tmp/xws.out" 2>&1 \
    || { echo "check-packages: FAIL — the outside consumer did not build:" >&2; sed 's/^/  /' "$tmp/xws.out" >&2; exit 1; }
run "$tmp/xoutapp"; [ "$RC" = 7 ] || { echo "check-packages: FAIL — the outside consumer returned $RC, expected 7" >&2; exit 1; }
# ...and with no workspace over `net`, its `../util` is a bare path, and the refusal says which two were not listed.
mv "$xws/kama_workspace.json" "$tmp/xws-root.bak"
if "$KAMA" pkg install "$tmp/xout/kama.json" >"$tmp/xws.out" 2>&1; then
    echo "check-packages: FAIL — a transitive path dep with no workspace over it was accepted" >&2; exit 1; fi
grep -qF 'no kama_workspace.json lists both `net` and its `../util`' "$tmp/xws.out" \
    || { echo "check-packages: FAIL — the refusal did not name the unlisted pair:" >&2; sed 's/^/  /' "$tmp/xws.out" >&2; exit 1; }
mv "$tmp/xws-root.bak" "$xws/kama_workspace.json"
# ...and a FETCHED package's path dep is refused whatever surrounds it: the store carries only the package.
xg="$tmp/xws-git"; mkdir -p "$xg/src"; cp "$xws/libs/net/kama.json" "$xg/kama.json"; cp "$xws/libs/net/src/net.kama" "$xg/src/"
( cd "$xg" && git init -q . && git add -A && git -c user.email=t@t -c user.name=t commit -qm x && git tag v1.0.0 ) >/dev/null 2>&1
cat > "$tmp/xout/kama.json" <<JSON
{ "name": "xout", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "net": { "git": "file://$xg", "rev": "v1.0.0" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$tmp/xout/kama.json" >"$tmp/xws.out" 2>&1; then
    echo "check-packages: FAIL — a fetched package's path dep was accepted" >&2; exit 1; fi
grep -qF '`net` was fetched, and a fetched package cannot reference a local path' "$tmp/xws.out" \
    || { echo "check-packages: FAIL — the fetched refusal did not say so:" >&2; sed 's/^/  /' "$tmp/xws.out" >&2; exit 1; }

# KR-111: a dependency KEY is the name a build finds the package by, so it must be the package's own — a key that
# differed installed silently and then failed every build ("declares `shapes`, but it is not installed"). And a
# reserved key could never be imported at all: `"core": {…}` installed, and `import core::v` found the floor module.
knl="$tmp/kn-lib"; mkdir -p "$knl/src"
printf '{ "name": "knlib", "version": "0.1.0", "kind": "library", "modules": { ".": { "visibility": "public" } } }\n' > "$knl/kama.json"
printf 'export { v };\nfn int32 v() { return 3; }\n' > "$knl/src/knlib.kama"
kn="$tmp/kn-app"; mkdir -p "$kn/src"; printf 'fn uint8 main() { return 0; }\n' > "$kn/src/main.kama"
cat > "$kn/kama.json" <<JSON
{ "name": "knapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "shapes": { "path": "../kn-lib" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$kn/kama.json" >"$tmp/kn.out" 2>&1; then
    echo "check-packages: FAIL — a dependency key that is not the package's name was accepted" >&2; exit 1; fi
grep -qF "dependency 'shapes' (required by" "$tmp/kn.out" && grep -qF "is the package 'knlib'" "$tmp/kn.out" \
    || { echo "check-packages: FAIL — the key refusal did not name both names:" >&2; sed 's/^/  /' "$tmp/kn.out" >&2; exit 1; }
grep -qF '"shapes": { "package": "knlib"' "$tmp/kn.out" \
    || { echo "check-packages: FAIL — the key refusal did not offer the local-name spelling (KR-291):" >&2; sed 's/^/  /' "$tmp/kn.out" >&2; exit 1; }
for rk in core std; do
cat > "$kn/kama.json" <<JSON
{ "name": "knapp", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama",
  "dependencies": { "$rk": { "path": "../kn-lib" } }, "modules": { ".": { "visibility": "internal" } } }
JSON
if "$KAMA" pkg install "$kn/kama.json" >"$tmp/kn.out" 2>&1; then
    echo "check-packages: FAIL — a dependency keyed \`$rk\` was accepted" >&2; exit 1; fi
grep -qF "dependency '$rk': \`$rk\` is reserved" "$tmp/kn.out" \
    || { echo "check-packages: FAIL — the reserved key \`$rk\` was not refused by name:" >&2; sed 's/^/  /' "$tmp/kn.out" >&2; exit 1; }
done

# ==== KR-291: a consumer names its dependency, and a package's full name is its identity ==================
# Two scopes' `net` (and an unscoped one), as path dependencies of one workspace: a path dependency between two
# packages is allowed only between members of one. Each consumer's manifest says which package its `net` means.
al="$tmp/alias"; mkdir -p "$al/libs" "$al/apps"
printf '{ "projects": { "libs/*": { "optional": false }, "apps/*": { "optional": false } } }\n' > "$al/kama_workspace.json"
alib() {   # alib <dir> <name> <deps-json> <file> <body>  — a library whose root module is <file>
    mkdir -p "$al/libs/$1/src"
    printf '{ "name": "%s", "version": "1.0.0", "kind": "library", "dependencies": { %s }, "modules": { ".": { "visibility": "public" } } }\n' "$2" "$3" > "$al/libs/$1/kama.json"
    printf '%s\n' "$5" > "$al/libs/$1/src/$4.kama"
}
aapp() {   # aapp <dir> <name> <deps-json> <main body>
    mkdir -p "$al/apps/$1/src"
    printf '{ "name": "%s", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "dependencies": { %s }, "modules": { ".": { "visibility": "internal" } } }\n' "$2" "$3" > "$al/apps/$1/kama.json"
    printf '%s\n' "$4" > "$al/apps/$1/src/main.kama"
}
arun() {   # arun <dir> <expected stdout> — install, build (keeping the C), run
    d="$al/apps/$1"
    "$KAMA" pkg install "$d/kama.json" >"$tmp/al-$1.i" 2>&1 \
        || { echo "check-packages: FAIL — KR-291 $1: install refused:" >&2; sed 's/^/  /' "$tmp/al-$1.i" >&2; exit 1; }
    mkdir -p "$d/c"
    "$KAMA" build "$d/kama.json" -o "$d/c/app" --keep-c >"$tmp/al-$1.b" 2>&1 \
        || { echo "check-packages: FAIL — KR-291 $1: build failed:" >&2; sed 's/^/  /' "$tmp/al-$1.b" >&2; exit 1; }
    got=$("$d/c/app" 2>&1 | tr -d '\r') || true
    [ "$got" = "$2" ] || { echo "check-packages: FAIL — KR-291 $1 printed \`$got\`, expected \`$2\`" >&2; exit 1; }
}
arefuse() {   # arefuse <dir> <needle> <what> — install refuses with exit 2, saying <needle>
    if "$KAMA" pkg install "$al/apps/$1/kama.json" >"$tmp/al-$1.r" 2>&1; then
        echo "check-packages: FAIL — KR-291: $3 installed" >&2; exit 1; fi
    grep -qF -- "$2" "$tmp/al-$1.r" \
        || { echo "check-packages: FAIL — KR-291: $3 was refused without \"$2\":" >&2; sed 's/^/  /' "$tmp/al-$1.r" >&2; exit 1; }
}
N='"path": "../../libs/north"'; S='"path": "../../libs/south"'
alib north '@north/net' '' net 'export { who };
fn string who() { return "north"; }'
alib south '@south/net' '' net 'export { who };
fn string who() { return "south"; }'
alib unet net '' net 'export { who };
fn string who() { return "plain"; }'
alib mid mid "\"@north/net\": { \"path\": \"../north\" }" mid 'import { net::who };
export { midwho };
fn string midwho() { return who(); }'
alib wrap wrap '"net": { "path": "../unet" }' wrap 'import { net::who };
export { wrapwho };
fn string wrapwho() { return who(); }'
mkdir -p "$al/libs/acmelib/src/a"
printf '{ "name": "@acme/lib", "version": "1.0.0", "kind": "library", "modules": { ".": { "visibility": "public" }, "a": { "visibility": "public" } } }\n' > "$al/libs/acmelib/kama.json"
printf 'import { lib::a::av };\nexport { lv };\nfn string lv() { return av() + "!"; }\n' > "$al/libs/acmelib/src/lib.kama"
printf 'export { av };\nfn string av() { return "a"; }\n' > "$al/libs/acmelib/src/a/a.kama"

# 42. A local name: `nnet` is `@north/net` in this project alone. The view and the lock hold the package by its full
# name, never the local one, and its C names carry the scope.
aapp a42 a42 "\"nnet\": { \"package\": \"@north/net\", $N }" 'import { core::println, nnet::who };
fn uint8 main() { println(s: who()); return 0; }'
arun a42 north
[ -L "$al/apps/a42/.kama/deps/@north/net" ] || [ -d "$al/apps/a42/.kama/deps/@north/net" ] \
    || { echo "check-packages: FAIL — KR-291: the view does not hold @north/net at .kama/deps/@north/net:" >&2; find "$al/apps/a42/.kama" -maxdepth 3 >&2; exit 1; }
grep -qF '"@north/net"' "$al/apps/a42/kama.lock" && ! grep -qF '"nnet"' "$al/apps/a42/kama.lock" \
    || { echo "check-packages: FAIL — KR-291: the lock does not hold the package by its full name:" >&2; cat "$al/apps/a42/kama.lock" >&2; exit 1; }
grep -q 'kS_north__net__who' "$(kama_kept_c "$al/apps/a42/c/app")"/*.c \
    || { echo "check-packages: FAIL — KR-291: @north/net's who is not kS_north__net__who" >&2; exit 1; }
# 43. Two scopes' `net` in one consumer, one of them under a local name.
aapp a43 a43 "\"@north/net\": { $N }, \"snet\": { \"package\": \"@south/net\", $S }" 'import { core::println, net::who, snet::who as swho };
fn uint8 main() { println(s: who() + " " + swho()); return 0; }'
arun a43 'north south'
# 44. A library deeper in the graph keeps its own names: `mid` imports `net` as `@north/net` while this project's
# `net` is `@south/net`, and each resolves through its own manifest.
aapp a44 a44 "\"@south/net\": { $S }, \"mid\": { \"path\": \"../../libs/mid\" }" 'import { core::println, net::who, mid::midwho };
fn uint8 main() { println(s: who() + " " + midwho()); return 0; }'
arun a44 'south north'
# 45. One module, two spellings: `@acme/lib`'s own files say `lib::a`, this project says `mylib::a`, and both are the
# module `@acme/lib::a` — compiled once, so nothing in it is declared twice.
aapp a45 a45 '"mylib": { "package": "@acme/lib", "path": "../../libs/acmelib" }' 'import { core::println, mylib::lv, mylib::a::av };
fn uint8 main() { println(s: lv() + av()); return 0; }'
arun a45 'a!a'
# 46. What a consumer's manifest refuses (decision 3), each naming the fix.
aapp r1 r1 "\"@north/net\": { $N }, \"@south/net\": { $S }" 'fn uint8 main() { return 0; }'
arefuse r1 'import-name collision on `net`' "two scopes' net under one local name"
grep -qF '"package": "@south/net"' "$tmp/al-r1.r" || { echo "check-packages: FAIL — KR-291: the collision does not offer \`package\`" >&2; exit 1; }
aapp net net "\"@north/net\": { $N }" 'fn uint8 main() { return 0; }'
arefuse net "which is this project's own name" "a dependency under the project's own name"
grep -qF '"package": "@north/net"' "$tmp/al-net.r" || { echo "check-packages: FAIL — KR-291: the own-name refusal does not offer \`package\`" >&2; exit 1; }
aapp r3 r3 "\"net\": { \"package\": \"@north/net\", $N }" 'fn uint8 main() { return 0; }'
arefuse r3 'drop `package`' "a \`package\` its key already says"
aapp r4 r4 "\"n-net\": { \"package\": \"@north/net\", $N }" 'fn uint8 main() { return 0; }'
arefuse r4 'not one an `import` can spell' "a local name no import can spell"
aapp r5 r5 "\"nnet\": { \"package\": \"@south/net\", $N }" 'fn uint8 main() { return 0; }'
arefuse r5 "names the package '@south/net', but what it points at is the package '@north/net'" "a \`package\` the path does not hold"
aapp r6 r6 "\"nnet\": { \"package\": \"@north/net\", $N }, \"@north/net\": { $N }" 'fn uint8 main() { return 0; }'
arefuse r6 'are both the package `@north/net`' "one package under two names"
aapp r7 r7 "\"onet\": { \"package\": \"@my-org/net\", $N }" 'fn uint8 main() { return 0; }'
arefuse r7 'Try "@my_org"' "a \`package\` whose scope is not an identifier"
aapp r8 r8 "\"@north/net\": { $N }" 'fn uint8 main() { return 0; }'
printf '{ "overrides": { "@north/net": { "package": "@south/net", %s } } }\n' "$S" > "$al/apps/r8/kama.local.json"
arefuse r8 'takes no `package`' "\`package\` in an override"
# 47. What stays refused graph-wide is one IDENTITY twice. A scoped `@north/net` under a project `net` is another
# package (its C names are kS_north__net__…), so it installs; an unscoped `net` anywhere under it is refused, at
# install and at build over a view already on disk.
aapp n47 net '"mid": { "path": "../../libs/mid" }' 'import { core::println, mid::midwho };
fn uint8 main() { println(s: midwho()); return 0; }'
arun n47 north
aapp u47 net '"wrap": { "path": "../../libs/wrap" }' 'fn uint8 main() { return 0; }'
arefuse u47 "has this project's own name" "an unscoped dependency named as the project"
aapp o47 o47 '"wrap": { "path": "../../libs/wrap" }' 'fn uint8 main() { return 0; }'
"$KAMA" pkg install "$al/apps/o47/kama.json" >"$tmp/al-o47.i" 2>&1 || { echo "check-packages: FAIL — KR-291: o47 did not install" >&2; sed 's/^/  /' "$tmp/al-o47.i" >&2; exit 1; }
mkdir -p "$al/apps/u47/.kama" && cp -R "$al/apps/o47/.kama/deps" "$al/apps/u47/.kama/deps"
if "$KAMA" build "$al/apps/u47/kama.json" -o "$tmp/u47-bin" >"$tmp/al-u47.b" 2>&1; then echo "check-packages: FAIL — KR-291: a view holding this project's own package built" >&2; exit 1; fi
grep -qF "which is this project's own name" "$tmp/al-u47.b" || { echo "check-packages: FAIL — KR-291: the build did not name the clash:" >&2; sed 's/^/  /' "$tmp/al-u47.b" >&2; exit 1; }
# 48. A view an older kama laid out by import name is refused by name, and a fresh install replaces it — leaving the
# path dependency's own sources intact, junctions and all (Windows removes a view with `rmdir /s /q`).
kama_rm_tree "$al/apps/a42/.kama/deps" && mkdir -p "$al/apps/a42/.kama/deps" && cp -R "$al/libs/north" "$al/apps/a42/.kama/deps/net"
if "$KAMA" build "$al/apps/a42/kama.json" -o "$al/apps/a42/c/app" >"$tmp/al-stale.b" 2>&1; then echo "check-packages: FAIL — KR-291: a stale view built" >&2; exit 1; fi
grep -qF "is the package '@north/net', so this view is out of date" "$tmp/al-stale.b" && grep -qF 'kama pkg install' "$tmp/al-stale.b" \
    || { echo "check-packages: FAIL — KR-291: the stale view was not named as such:" >&2; sed 's/^/  /' "$tmp/al-stale.b" >&2; exit 1; }
arun a42 north
arun a42 north
[ -f "$al/libs/north/src/net.kama" ] || { echo "check-packages: FAIL — KR-291: reinstalling over a scoped view removed the path dependency's sources" >&2; exit 1; }
# 49. The commands speak local names: `pkg update` takes the key, and `pkg add --package` writes one.
cp "$al/apps/a42/kama.lock" "$tmp/a42.lock"
"$KAMA" pkg update "$al/apps/a42/kama.json" nnet >"$tmp/al-up.out" 2>&1 || { echo "check-packages: FAIL — KR-291: pkg update nnet:" >&2; sed 's/^/  /' "$tmp/al-up.out" >&2; exit 1; }
cmp -s "$tmp/a42.lock" "$al/apps/a42/kama.lock" || { echo "check-packages: FAIL — KR-291: pkg update by a local name changed the lock" >&2; exit 1; }
aapp a49 a49 "\"@south/net\": { $S }" 'fn uint8 main() { return 0; }'
"$KAMA" pkg add "$al/apps/a49/kama.json" nnet --path ../../libs/north --package @north/net >"$tmp/al-add.out" 2>&1 \
    || { echo "check-packages: FAIL — KR-291: pkg add --package:" >&2; sed 's/^/  /' "$tmp/al-add.out" >&2; exit 1; }
grep -qF '"nnet": { "package": "@north/net", "path": "../../libs/north" }' "$al/apps/a49/kama.json" \
    || { echo "check-packages: FAIL — KR-291: pkg add --package did not write the entry:" >&2; cat "$al/apps/a49/kama.json" >&2; exit 1; }
# 50. An override names the package by its identity, whatever the consumer calls it, and leaves the lock alone.
mkdir -p "$al/libs/north2/src"; cp "$al/libs/north/kama.json" "$al/libs/north2/kama.json"
printf 'export { who };\nfn string who() { return "north2"; }\n' > "$al/libs/north2/src/net.kama"
printf '{ "overrides": { "@north/net": { "path": "../../libs/north2" } } }\n' > "$al/apps/a42/kama.local.json"
arun a42 north2
cmp -s "$tmp/a42.lock" "$al/apps/a42/kama.lock" || { echo "check-packages: FAIL — KR-291: an override changed the lock" >&2; exit 1; }

echo "check-packages: PASS (store+integrity+tamper, no download left behind, Windows' own tar into a backslash-spelled store whatever tar PATH holds; transitive BFS; sha pin; lock-honoring offline/cold re-fetch; dev-dep --dev boundary; pkg add/remove round-trip; conflict rejected; kama run entry/forward-exit/no bare metal; SemVer range select/intersect/downgrade/disjoint/offline; registry publish/immutability/resolve/transitive/offline/two-part-range-names-the-form; KR-100 publish ships the git-tracked files (outside-git/dirty/staged/untracked-manifest refused, ignored .env absent, subdirectory package, submodule shipped/not-checked-out refused, CRLF checkout = identical bytes, lfs filter refused, golden sha256 pinned, committed CR/Ctrl-Z bytes exact, a symlink refused by name, revision recorded; secret backstop names each + template ships; publish.exclude file/dir/no-match/dir-hint/kama.json/fixture-key; --dry-run lists/prints-the-real-integrity/writes-nothing/still-refuses; a path dependency refused at publish and --dry-run, a path dev-dependency ships; $KRNOTE); scopes/registries-config/opt-out/re-point/confusion-guard/collision (a refused install leaves the view it found; a project named like its dependency refused at install and at build); kama.local.json dep-override/lock-canonical/registries-override(replaces default:false)/stand-in for an unpublished version (never locked, its deps followed, a missing version refused)/absolute override and dependency paths/KR-517 an override anywhere in the graph (a drop-in and a stand-in through a path dependency, the lock untouched, every range on the name and the package itself checked, the dev view, no new import edge) and kama_workspace.local.json (every listed member, alone or through the workspace, its own file winning, an unlisted project untouched, a name in no member refused, overrides only); built-in default = registry.kama-lang.org (curl shim, no network) + unreachable index says so; too-new dependency says update; workspace sibling-dep/extractable/spelling-dedup/escape-refused/undeclared-tree-refused/free-ride-is-an-ERROR(lenient in the query/LSP path)-then-fixed; store-package-not-blamed; MULTI-MODULE library consumed as a dep (self-import is not a free-ride) + the free-ride still caught; output named for the PROJECT (not the first source file); path-dep links RELATIVE so a resolved tree survives a move (Windows junctions exempt — see the case); a dangling dep link named with its target, a declared-but-uninstalled dep and a dev-dep outside --dev each said as such (not blamed on the manifest), a module an installed dependency does not list (or lists with no folder) named from its own manifest, directly and through a dependency's own, the install hint the command that works, the manifest as spelled; ACCEPTANCE every member builds standalone; build-from-OUTSIDE resolves deps + uses the project out/ + prefers the input file's own project; a foreign adapter is refused for its contract's home (no cross-package duplicate can be written); $SIGNOTE; $HTTPNOTE; 'kama' range refused at install and at build, satisfied one builds; registry metadata in the index entry + catalog rebuilt per publish, newer-than-floor keys refused at publish/--dry-run, each key's shape, 'pkg search' all-words/rank/none/no-catalog; a lock below the newest match, reached directly and through a path dep, kept; a member's sibling dep consumed from OUTSIDE its workspace, refused without one, refused from a fetched package; a dependency key that is not the package's name, and a reserved 'core'/'std' key, refused by name; KR-291 a local name with 'package', two scopes' net in one consumer, a deeper library keeping its own names, one module under two spellings, each consumer's collision refused naming the fix, one identity twice refused at install and at build, a stale bare-name view refused, pkg update/add by local name, an override by identity)"
