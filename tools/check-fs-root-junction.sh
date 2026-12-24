#!/bin/sh
# check-fs-root-junction.sh — a `std::fs::Root` holds its rule against what only Windows has (KR-311).
#
# tests/fs_root.kama proves the rule with symbolic links, and Windows makes one only with a privilege (Developer
# Mode, or elevation), so on an ordinary Windows box that half of the fixture is skipped and nothing there meets a
# link at all. A junction needs no privilege, and it is the link Windows trees are actually full of (`kama pkg
# install` makes one per dependency). This builds a tree with three — one that points out of the root, one that
# points back into it, one a level down — and asks a `Root` every question through them:
#
#   - a junction is OUTSIDE wherever it points: its target is a full path, so nothing in it says the path stays
#     beneath the root. A read, a write, a stat, a listing and a root opened through one all answer `OutsideRoot`,
#     and the write makes no file outside;
#   - the junction ITSELF is a link to `symlinkStat`, is listed by `readDir`, and is something to a create-new;
#   - the names that are not names under a directory are outside too: a DOS device (`NUL`, `COM1`, in any
#     directory), an alternate stream, a drive path, a path from the drive's root;
#   - a name is cleaned as every Windows call cleans one (`nope\..\a` is `a`, a trailing dot is dropped, either
#     separator, any case);
#   - `root.stat` reports what `stat` reports for the same file: one file, read two ways;
#   - the calls that make, remove, rename and re-permission an entry refuse a junction on the way as an open does,
#     and nothing is made or removed past one. A junction AT the entry is the entry: `rename` moves it, `remove`
#     and `removeDir` take it away and leave what it names, and `removeDirAll` unlinks one, inside its tree or
#     named as the tree, and never enters it;
#   - `setPermissions` clears the old read-only attribute through the file's own handle;
#   - `std::fs::removeDirAll` of a path that is a junction removes the junction and leaves what it names (it once
#     listed the path by name, emptied the directory the junction pointed at, and answered `Ok`).
#
# The junction a level down is the one that takes the walk: the kernel refuses the whole open at the first link
# (`OBJ_DONT_REPARSE`), and only then is the name opened a component at a time to find which one it was.
#
# Windows only — the junction is Windows'. Everywhere else it SKIPS with exit 0, like check-windows-acl.
#
# check-legs: native
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

case "$(uname -s)" in
    MINGW*|MSYS*|CYGWIN*) ;;
    *) echo "SKIP check-fs-root-junction (Windows only: a junction is Windows')"; exit 0 ;;
esac
. "$ROOT/tools/kama-bin.sh"
tmp=$(mktemp -d)
w=$(cygpath -w "$tmp/tree")
# The junctions go first, as junctions (`rmdir` removes the link, never what it names). All three point inside
# `$tmp`, so even an `rm -rf` that followed one could reach nothing else.
cleanup() {
    cmd //c "rmdir $w\\root\\junc_out & rmdir $w\\root\\junc_in & rmdir $w\\root\\junc_moved & rmdir $w\\root\\d1\\junc_deep & rmdir $w\\root\\d1\\d2\\junc_tree & rmdir $w\\junc_free" > /dev/null 2>&1 || true
    cmd //c "attrib -R $w\\root\\a\\ro.txt" > /dev/null 2>&1 || true
    kama_rm_tree "$tmp"
}
trap cleanup EXIT
fail() { echo "check-fs-root-junction: FAIL — $*" >&2; exit 1; }

mkdir -p "$tmp/tree/root/a" "$tmp/tree/root/d1/d2"
printf 'inside' > "$tmp/tree/root/a/file.txt"
printf 'outside' > "$tmp/tree/outside.txt"
printf 'kept' > "$tmp/tree/root/a/ro.txt"
cmd //c "attrib +R $w\\root\\a\\ro.txt" > /dev/null || fail "attrib +R could not mark a file read-only in $w"
cmd //c "mklink /J $w\\root\\junc_out $w" > /dev/null || fail "mklink /J could not make a junction in $w"
cmd //c "mklink /J $w\\root\\junc_in $w\\root\\a" > /dev/null || fail "mklink /J could not make a junction in $w"
cmd //c "mklink /J $w\\root\\d1\\junc_deep $w\\root\\a" > /dev/null || fail "mklink /J could not make a junction in $w"
cmd //c "mklink /J $w\\root\\d1\\d2\\junc_tree $w\\root\\a" > /dev/null || fail "mklink /J could not make a junction in $w"
cmd //c "mklink /J $w\\junc_free $w\\root\\a" > /dev/null || fail "mklink /J could not make a junction in $w"

cat > "$tmp/app.kama" <<'KAMA'
import { std::fs::Root, std::fs::File, std::fs::OpenMode, std::fs::Metadata, std::fs::Permissions, std::fs::stat, std::fs::exists,
         std::fs::symlinkStat, std::fs::removeDirAll, std::io::IoError };

// -1 `OutsideRoot`, -2 `NotFound`, -3 `AlreadyExists`, -5 `InvalidFilename`, -9 any other.
fn int32 errCode(IoError e) {
    return match (e.kind()) { case OutsideRoot: -1; case NotFound: -2; case AlreadyExists: -3; case InvalidFilename: -5; case _: -9; };
}
// The length of what a read through the root finds (`inside` is 6 bytes, `outside` 7), or the code of what refused it.
fn int32 readLen(const ref Root r, const ref string path) {
    return match (r.openFile(path: path, mode: OpenMode::Read)) {
        case Ok(value: f): match (f.readAll()) { case Ok(value: b): cast<int32>(b.length()); case Err(error: e): -8; };
        case Err(error: e): errCode(e: e);
    };
}
fn int32 openAs(const ref Root r, const ref string path, OpenMode mode) {
    return match (r.openFile(path: path, mode: mode)) { case Ok(value: f): 0; case Err(error: e): errCode(e: e); };
}
// 1 a file, 2 a directory, 3 a link, or the code of what refused it.
fn int32 kindCode(Result<Metadata, IoError> m) {
    return match (m) { case Ok(value: d): d.isFile() ? 1 : d.isDir() ? 2 : d.isSymlink() ? 3 : 4; case Err(error: e): errCode(e: e); };
}
fn int32 countIn(const ref Root r, const ref string path) {
    return match (r.readDir(path: path)) { case Ok(value: names): cast<int32>(names.length()); case Err(error: e): errCode(e: e); };
}
fn int32 code(Result<Unit, IoError> r) { return match (r) { case Ok(value: u): 0; case Err(error: e): errCode(e: e); }; }
fn int32 put(const ref Root r, const ref string path) {
    return match (r.writeText(path: path, text: "x")) { case Ok(value: n): 0; case Err(error: e): errCode(e: e); };
}
fn int32 subRead(const ref Root r, const ref string path) {
    return match (r.openRoot(path: path)) { case Ok(value: s): readLen(r: s, path: "file.txt"); case Err(error: e): errCode(e: e); };
}

fn uint8 main() {
    Root root = match (Root.open(path: "tree/root")) { case Ok(value: r): give r; case Err(error: e): { return 1; } };
    // A name, cleaned as Windows cleans one.
    if (readLen(r: root, path: "a/file.txt") != 6 || readLen(r: root, path: "a\\file.txt") != 6) { return 2; }
    if (readLen(r: root, path: "A/FILE.TXT") != 6) { return 3; }
    if (readLen(r: root, path: "nope/../a/file.txt") != 6) { return 4; }
    if (readLen(r: root, path: "a/file.txt.") != 6) { return 5; }
    if (readLen(r: root, path: "a?b") != -5) { return 6; }   // a name no Windows file can hold (KR-593: was NotFound)
    if (kindCode(m: root.stat(path: "a/")) != 2 || readLen(r: root, path: "a/file.txt/") >= 0) { return 7; }
    // A junction, wherever it points and wherever it sits.
    if (readLen(r: root, path: "junc_out/outside.txt") != -1) { return 10; }
    if (readLen(r: root, path: "junc_in/file.txt") != -1) { return 11; }
    if (readLen(r: root, path: "d1/junc_deep/file.txt") != -1) { return 12; }
    if (readLen(r: root, path: "d1/d2/../junc_deep/file.txt") != -1) { return 13; }
    if (openAs(r: root, path: "junc_out/escaped.txt", mode: OpenMode::Write) != -1) { return 14; }
    if (exists(path: "tree/escaped.txt")) { return 15; }
    if (kindCode(m: root.stat(path: "junc_in")) != -1 || kindCode(m: root.stat(path: "junc_in/file.txt")) != -1) { return 16; }
    if (kindCode(m: root.symlinkStat(path: "junc_in/")) != -1) { return 17; }
    if (countIn(r: root, path: "junc_in") != -1 || subRead(r: root, path: "junc_in") != -1) { return 18; }
    // The junction itself.
    if (kindCode(m: root.symlinkStat(path: "junc_in")) != 3) { return 20; }
    if (countIn(r: root, path: ".") != 4) { return 21; }
    if (openAs(r: root, path: "junc_in", mode: OpenMode::CreateNew) != -3) { return 22; }
    if (subRead(r: root, path: "a") != 6) { return 23; }
    // What is no name under a directory.
    if (readLen(r: root, path: "NUL") != -1 || openAs(r: root, path: "a/nul", mode: OpenMode::Write) != -1) { return 30; }
    if (openAs(r: root, path: "COM1", mode: OpenMode::Write) != -1) { return 31; }
    // Neither became a file. (Asked of the listings: to Win32 the path `a\nul` IS the device, so `exists` says yes.)
    if (countIn(r: root, path: "a") != 2 || countIn(r: root, path: ".") != 4) { return 32; }
    if (readLen(r: root, path: "a/file.txt:stream") != -1) { return 33; }
    if (readLen(r: root, path: "C:\\Windows\\win.ini") != -1 || readLen(r: root, path: "\\Windows\\win.ini") != -1) { return 34; }
    // One file, read two ways.
    bool same = match (root.stat(path: "a/file.txt")) {
        case Ok(value: x): match (stat(path: "tree/root/a/file.txt")) {
            case Ok(value: y): x.id == y.id && x.size == y.size && x.modified == y.modified && x.changed == y.changed
                               && x.permissions == y.permissions;
            case Err(error: e): false;
        };
        case Err(error: e): false;
    };
    if (!same) { return 40; }
    bool sameDir = match (root.stat(path: "d1")) {
        case Ok(value: x): match (stat(path: "tree/root/d1")) {
            case Ok(value: y): x.id == y.id && x.modified == y.modified && x.permissions == y.permissions && x.isDir();
            case Err(error: e): false;
        };
        case Err(error: e): false;
    };
    if (!sameDir) { return 41; }

    // The entry calls: nothing is made, removed, moved or re-permissioned past a junction.
    Permissions priv = Permissions::OwnerRead | Permissions::OwnerWrite;
    if (code(r: root.createDir(path: "junc_out/made")) != -1 || code(r: root.createDir(path: "d1/junc_deep/made")) != -1) { return 50; }
    if (code(r: root.createDirAll(path: "junc_in/x/y")) != -1 || code(r: root.createDirWith(path: "junc_in/p", permissions: priv)) != -1) { return 51; }
    if (code(r: root.remove(path: "junc_out/outside.txt")) != -1 || code(r: root.removeDir(path: "d1/junc_deep/made")) != -1) { return 52; }
    if (code(r: root.rename(from: "a/file.txt", to: "junc_out/moved.txt")) != -1) { return 53; }
    if (code(r: root.rename(from: "junc_out/outside.txt", to: "a/in.txt")) != -1) { return 54; }
    if (code(r: root.hardLink(original: "a/file.txt", link: "junc_in/h.txt")) != -1) { return 55; }
    if (code(r: root.hardLink(original: "junc_out/outside.txt", link: "a/h.txt")) != -1) { return 56; }
    if (code(r: root.setPermissions(path: "junc_out/outside.txt", permissions: priv)) != -1) { return 57; }
    if (put(r: root, path: "junc_in/w.txt") != -1) { return 58; }
    match (root.openFileWith(path: "junc_in/s.txt", mode: OpenMode::Write, permissions: priv)) {
        case Ok(value: f): { return 59; }
        case Err(error: e): { if (errCode(e: e) != -1) { return 59; } }
    };
    if (code(r: root.createDir(path: "NUL")) != -1 || code(r: root.createDir(path: "a/con")) != -1) { return 60; }
    if (code(r: root.rename(from: "a/file.txt", to: "a/nul")) != -1 || code(r: root.remove(path: "a/file.txt:s")) != -1) { return 61; }
    if (countIn(r: root, path: "a") != 2 || readLen(r: root, path: "a/file.txt") != 6) { return 62; }
    // Within the root they work, both names resolved by the handle: a hard link, a rename over it, a directory.
    if (code(r: root.hardLink(original: "a/file.txt", link: "d1/d2/second.txt")) != 0 || readLen(r: root, path: "d1/d2/second.txt") != 6) { return 63; }
    if (put(r: root, path: "d1/x.txt") != 0 || code(r: root.rename(from: "d1/x.txt", to: "d1/d2/second.txt")) != 0) { return 64; }
    if (readLen(r: root, path: "d1/d2/second.txt") != 1 || readLen(r: root, path: "a/file.txt") != 6) { return 65; }
    // The old read-only attribute refuses a write whatever the access list says; `setPermissions` clears it.
    if (openAs(r: root, path: "a/ro.txt", mode: OpenMode::Append) == 0) { return 66; }
    if (code(r: root.setPermissions(path: "a/ro.txt", permissions: priv)) != 0) { return 67; }
    if (openAs(r: root, path: "a/ro.txt", mode: OpenMode::Append) != 0 || readLen(r: root, path: "a/ro.txt") != 4) { return 68; }
    // A junction AT the name is the entry: to `removeDir`, to `rename` and `remove`, and to a tree's removal, which
    // unlinks one named as the tree and one inside it, and leaves what each names.
    if (code(r: root.removeDir(path: "d1/junc_deep")) != 0 || readLen(r: root, path: "a/file.txt") != 6) { return 69; }
    if (code(r: root.removeDirAll(path: "d1")) != 0 || root.exists(path: "d1")) { return 70; }
    if (readLen(r: root, path: "a/file.txt") != 6 || countIn(r: root, path: "a") != 2) { return 71; }
    if (code(r: root.rename(from: "junc_in", to: "junc_moved")) != 0 || kindCode(m: root.symlinkStat(path: "junc_moved")) != 3) { return 72; }
    if (code(r: root.remove(path: "junc_moved")) != 0 || kindCode(m: root.symlinkStat(path: "junc_moved")) != -2) { return 73; }
    if (code(r: root.removeDirAll(path: "junc_out")) != 0 || kindCode(m: root.symlinkStat(path: "junc_out")) != -2) { return 74; }
    if (countIn(r: root, path: ".") != 1 || readLen(r: root, path: "a/file.txt") != 6) { return 75; }
    // The same by a plain path: a tree's removal aimed at a junction takes the junction.
    if (code(r: removeDirAll(path: "tree/junc_free")) != 0 || kindCode(m: symlinkStat(path: "tree/junc_free")) != -2) { return 76; }
    if (countIn(r: root, path: "a") != 2 || readLen(r: root, path: "a/file.txt") != 6) { return 77; }
    return 0;
}
KAMA

"$KAMA" build "$tmp/app.kama" -o "$tmp/out/app.exe" > "$tmp/build.log" 2>&1 || { cat "$tmp/build.log" >&2; fail "the program did not build"; }
rc=0
( cd "$tmp" && ./out/app.exe ) || rc=$?
[ "$rc" -eq 0 ] || fail "case $rc of the program answered wrong (the numbers are its \`return\`s; tools/check-fs-root-junction.sh)"
# The tree is as it was: nothing was written through a junction, and no device name became a file.
[ ! -e "$tmp/tree/escaped.txt" ] || fail "a write through a junction made a file outside the root"
[ "$(cat "$tmp/tree/outside.txt")" = outside ] || fail "the file outside the root changed"
[ "$(ls "$tmp/tree")" = "$(printf 'outside.txt\nroot')" ] || fail "an entry call made or moved something outside the root: $(ls "$tmp/tree" | tr '\n' ' ')"

echo "check-fs-root-junction: PASS (a junction is outside wherever it points, by the one open and by the walk; devices, streams and drive paths are outside; root.stat agrees with stat; the entry calls stop at a junction on the way and act on one at the name; a tree's removal unlinks a junction and leaves its target, through a root and by a plain path)"
