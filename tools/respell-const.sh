#!/bin/sh
# respell-const.sh — rewrite a project's kama sources from the read-only second types to `const` as a type
# argument (KR-532). Run it once over a package or project when moving to the compiler that removed the old
# names: every old name it rewrites is a compile error there, and the error names the new spelling.
#
#   sh tools/respell-const.sh <dir-or-file>…
#
# It rewrites `*.kama` files in place, and lists every other file that still names an old type, for a hand
# edit: in prose the old name often means the whole family, which no mechanical rule can tell.
#
#   UnsafeConstPtr<T>    ->  UnsafePtr<const T>
#   UnsafeConstPtr       ->  UnsafePtr<const void>    (bare: C's `const void*`)
#
# Idempotent, so running it twice is harmless. POSIX sh and sed (GNU, BSD/macOS and busybox alike).
set -eu

[ $# -gt 0 ] || { echo "usage: sh tools/respell-const.sh <dir-or-file>…" >&2; exit 2; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# A name is matched only between non-identifier characters. Each rule loops (`t`), because one match consumes the
# character the next nested one needs before it (`UnsafeConstPtr<UnsafeConstPtr<int8>>`). The generic form goes
# first: once it is rewritten, any old name left is the bare one.
cat > "$tmp/rules.sed" <<'EOF'
s/^UnsafeConstPtr[[:space:]]*</UnsafePtr<const /
:generic
s/\([^A-Za-z0-9_]\)UnsafeConstPtr[[:space:]]*</\1UnsafePtr<const /
t generic
s/^UnsafeConstPtr$/UnsafePtr<const void>/
s/^UnsafeConstPtr\([^A-Za-z0-9_]\)/UnsafePtr<const void>\1/
s/\([^A-Za-z0-9_]\)UnsafeConstPtr$/\1UnsafePtr<const void>/
:bare
s/\([^A-Za-z0-9_]\)UnsafeConstPtr\([^A-Za-z0-9_]\)/\1UnsafePtr<const void>\2/
t bare
EOF

OLD='UnsafeConstPtr'
changed=0
for root in "$@"; do
    find "$root" \( -name .git -o -name out -o -name node_modules \) -prune -o -type f -name '*.kama' -print
done > "$tmp/files"
while IFS= read -r f; do
    grep -q "$OLD" "$f" || continue
    # A bare name in a comment is prose, which usually means the whole family (`UnsafePtr<const T>`), not C's
    # `const void*`: it is rewritten like code, and the line listed to be read.
    grep -nE "//.*(^|[^A-Za-z0-9_])$OLD([^A-Za-z0-9_<[:space:]]|$)" "$f" | sed "s|^|check by hand: $f:|" || true
    sed -f "$tmp/rules.sed" "$f" > "$tmp/out"
    cmp -s "$tmp/out" "$f" && continue
    cat "$tmp/out" > "$f"   # keeps the file's own mode
    echo "respelled: $f"
    changed=$((changed + 1))
done < "$tmp/files"

for root in "$@"; do
    find "$root" \( -name .git -o -name out -o -name node_modules \) -prune -o -type f ! -name '*.kama' -print
done | while IFS= read -r f; do
    grep -l "$OLD" "$f" 2>/dev/null | sed 's/^/edit by hand: /' || true
done

echo "respell-const: $changed file(s) respelled"
