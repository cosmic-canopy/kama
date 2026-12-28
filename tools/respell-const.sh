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
#   UnsafeConstPtr<T>                  ->  UnsafePtr<const T>
#   UnsafeConstPtr                     ->  UnsafePtr<const void>    (bare: C's `const void*`)
#   ConstView<T>, ConstView::<T>       ->  View<const T>, View::<const T>
#   ConstViewHalves<T>                 ->  ViewHalves<const T>
#   ConstViewHalves::Halves            ->  ViewHalves::Halves      (the same case, named through the type)
#   std::collections::ConstView        ->  std::collections::View   (an import's entry; a repeat it makes goes)
#   std::collections::ConstViewHalves  ->  std::collections::ViewHalves
#   IteratorMut<T>, IteratorConst<T>   ->  RefIterator<T>, RefIterator<const T>
#   DequeIterMut, DequeIterConst<T>    ->  DequeRefIter, DequeRefIter<const T>    (and each other collection's pair)
#   FixedArrayIter, FixedArrayIterMut  ->  ViewIter, ViewRefIter   (a `FixedArray` hands out `View`'s)
#
# A bare `ConstView` anywhere else is left and listed: a program may declare its own type of that name, and an
# import that renames std's (`std::collections::ConstView as Span`) has no one-line answer, since `Span<T>` then
# means `View<const T>`.
#
# Idempotent, so running it twice is harmless. POSIX sh, sed and awk (GNU, BSD/macOS and busybox alike).
set -eu

[ $# -gt 0 ] || { echo "usage: sh tools/respell-const.sh <dir-or-file>…" >&2; exit 2; }

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# A name is matched only between non-identifier characters. Each rule loops (`t`), because one match consumes the
# character the next nested one needs before it (`UnsafeConstPtr<UnsafeConstPtr<int8>>`). The generic forms go
# first: once they are rewritten, any old name left is a bare one, and a qualified generic
# (`std::collections::ConstView<T>`) has kept its `const`.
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
s/^ConstViewHalves[[:space:]]*</ViewHalves<const /
s/^ConstViewHalves::</ViewHalves::<const /
s/^ConstView[[:space:]]*</View<const /
s/^ConstView::</View::<const /
:views
s/\([^A-Za-z0-9_]\)ConstViewHalves[[:space:]]*</\1ViewHalves<const /
t views
s/\([^A-Za-z0-9_]\)ConstViewHalves::</\1ViewHalves::<const /
t views
s/\([^A-Za-z0-9_]\)ConstView[[:space:]]*</\1View<const /
t views
s/\([^A-Za-z0-9_]\)ConstView::</\1View::<const /
t views
s/^ConstViewHalves::\([A-Za-z_]\)/ViewHalves::\1/
:cases
s/\([^A-Za-z0-9_]\)ConstViewHalves::\([A-Za-z_]\)/\1ViewHalves::\2/
t cases
:entry
s/std::collections::ConstViewHalves\([[:space:]]*[,};]\)/std::collections::ViewHalves\1/
t entry
s/std::collections::ConstViewHalves[[:space:]]*$/std::collections::ViewHalves/
s/std::collections::ConstView\([[:space:]]*[,};]\)/std::collections::View\1/
t entry
s/std::collections::ConstView[[:space:]]*$/std::collections::View/
EOF

# The iterators by place: each pair is one type, read-only at a `const` element.
cat > "$tmp/iters.awk" <<'EOF'
BEGIN {
    n = split("View DynamicArray InlineDynamicArray Deque MapValue SlotMapValue SortedMapValue", of, " ")
    for (i = 1; i <= n; i++) now[of[i] "IterMut"] = now[of[i] "IterConst"] = of[i] "RefIter"
    now["FixedArrayIterMut"] = now["FixedArrayIterConst"] = "ViewRefIter"; now["FixedArrayIter"] = "ViewIter"
    now["IteratorMut"] = now["IteratorConst"] = "RefIterator"
}
{
    out = ""; rest = $0
    while (match(rest, /[A-Za-z_][A-Za-z0-9_]*/)) {
        w = substr(rest, RSTART, RLENGTH); out = out substr(rest, 1, RSTART - 1); rest = substr(rest, RSTART + RLENGTH)
        if (!(w in now)) { out = out w; continue }
        if (w !~ /Const$/ || !match(rest, /^(::)?[ \t]*</)) { out = out now[w]; continue }
        head = substr(rest, 1, RLENGTH); rest = substr(rest, RLENGTH + 1)
        if (w == "SortedMapValueIterConst") {   # `<K, V, A>`: the element is the second argument
            if (!match(rest, /^[^<>,]*,[ \t]*/)) { out = out w head; continue }   # left, and listed
            head = head substr(rest, 1, RLENGTH); rest = substr(rest, RLENGTH + 1)
        }
        out = out now[w] head "const "
    }
    print out rest
}
EOF

# An import block names each symbol once, so the entry the rename makes beside one already there goes, with the
# comma before it: `{ std::collections::View, std::collections::ConstView }` is `{ std::collections::View }`. A block
# may span lines.
cat > "$tmp/dedupe.awk" <<'EOF'
function lastcomma(s,   i) { for (i = length(s); i > 0; i--) if (substr(s, i, 1) == ",") return i; return 0 }
function dedupe(b,   names, n, i, name, pat, out, rest, c) {
    n = split("View ViewHalves ViewIter ViewRefIter DynamicArrayRefIter InlineDynamicArrayRefIter DequeRefIter MapValueRefIter " \
              "SlotMapValueRefIter SortedMapValueRefIter", names, " ")
    for (i = 1; i <= n; i++) {
        name = "std::collections::" names[i]
        pat = name "[ \t\n]*[,}]"
        if (!match(b, pat)) continue
        out = substr(b, 1, RSTART + length(name) - 1)
        rest = substr(b, RSTART + length(name))
        while (match(rest, pat)) {
            c = lastcomma(substr(rest, 1, RSTART - 1))
            rest = substr(rest, 1, c - 1) substr(rest, RSTART + length(name))
        }
        b = out rest
    }
    return b
}
inblock { block = block "\n" $0; if (index($0, "}")) { print dedupe(block); inblock = 0 } ; next }
/^[ \t]*import[ \t]*\{/ { block = $0; if (index($0, "}")) print dedupe(block); else inblock = 1; next }
{ print }
END { if (inblock) print block }
EOF

OLD='UnsafeConstPtr|ConstView|IteratorMut|IteratorConst|(View|Array|Deque|MapValue)Iter(Mut|Const)|FixedArrayIter'
changed=0
for root in "$@"; do
    find "$root" \( -name .git -o -name out -o -name node_modules \) -prune -o -type f -name '*.kama' -print
done > "$tmp/files"
while IFS= read -r f; do
    grep -qE "$OLD" "$f" || continue
    # A bare name in a comment is prose, which usually means the whole family (`UnsafePtr<const T>`), not C's
    # `const void*`: it is rewritten like code, and the line listed to be read.
    grep -nE "//.*(^|[^A-Za-z0-9_])UnsafeConstPtr([^A-Za-z0-9_<[:space:]]|$)" "$f" | sed "s|^|check by hand: $f:|" || true
    sed -f "$tmp/rules.sed" "$f" | awk -f "$tmp/iters.awk" | awk -f "$tmp/dedupe.awk" > "$tmp/out"
    # What is left of `ConstView` is bare: a program's own type of that name, a renaming import, or prose.
    grep -nE "(^|[^A-Za-z0-9_])(ConstView|SortedMapValueIterConst)" "$tmp/out" | sed "s|^|check by hand: $f:|" || true
    cmp -s "$tmp/out" "$f" && continue
    cat "$tmp/out" > "$f"   # keeps the file's own mode
    echo "respelled: $f"
    changed=$((changed + 1))
done < "$tmp/files"

for root in "$@"; do
    find "$root" \( -name .git -o -name out -o -name node_modules \) -prune -o -type f ! -name '*.kama' -print
done | while IFS= read -r f; do
    grep -lE "$OLD" "$f" 2>/dev/null | sed 's/^/edit by hand: /' || true
done

echo "respell-const: $changed file(s) respelled"
