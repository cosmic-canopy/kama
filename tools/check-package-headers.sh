#!/bin/sh
# Whose headers a package's C reads (KR-807), beyond what one program can show (tests/package_own_headers.d,
# tests/xfail/program_headers_*.d): what the build SAYS when a package's C asks for a header only the project has, that an
# edit of the file a project gives through `programHeaders` is built, and that a package's own entry gives nothing to a
# program that depends on it.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
WORK=$(mktemp -d)
trap 'kama_rm_tree "$WORK"' EXIT
fail=0
bad() { echo "check-package-headers: FAIL — $1" >&2; [ ! -f "$WORK/log" ] || sed 's/^/    /' "$WORK/log" | head -12 >&2; fail=1; }
ok()  { echo "  ok: $1"; }

# lib <dir> <name> <more manifest keys>: a package whose C is written by the caller, in <dir>/csrc/<name>.c
lib() {
    mkdir -p "$1/src" "$1/csrc"
    printf '{ "name": "%s", "version": "0.1.0", "kind": "library", "source": "src", "csources": ["csrc/%s.c"],%s\n  "modules": { ".": { "visibility": "public" } } }\n' "$2" "$2" "$3" > "$1/kama.json"
    printf 'export { %sWidth };\n\nextern "%s_api.h";\nextern fn int32 %s_width();\nunsafe fn int32 %sWidth() { return %s_width(); }\n' "$2" "$2" "$2" "$2" "$2" > "$1/src/$2.kama"
    printf 'int %s_width(void);\n' "$2" > "$1/csrc/$2_api.h"
}
# app <dir> <dependencies JSON> <package>: a program that exits with what the package's C answers
app() {
    mkdir -p "$1/src"
    printf '{ "name": "app", "version": "0.1.0", "kind": "executable", "entry": "src/app.kama", "source": "src", "dependencies": { %s },\n  "modules": { ".": { "visibility": "internal" } } }\n' "$2" > "$1/kama.json"
    printf 'import { %s::%sWidth };\n\nfn uint8 main() { return cast<uint8>(%sWidth()); }\n' "$3" "$3" "$3" > "$1/src/app.kama"
    "$KAMA" pkg install "$1/kama.json" >"$WORK/log" 2>&1 || bad "pkg install failed in $1"
}
build() { ( cd "$1" && "$KAMA" build kama.json -o app ) >"$WORK/log" 2>&1; }
says()  { tr -s '\n ' ' ' < "$WORK/log" | grep -qF -- "$1"; }

# 1. A package that included the project's header through 0.9.1517 no longer builds, and is told what became of it.
D="$WORK/inc"; lib "$D/panel" panel ''
printf '#include "panel_api.h"\n#include "panel_conf.h"\nint panel_width(void) { return PANEL_W; }\n' > "$D/panel/csrc/panel.c"
app "$D" '"panel": { "path": "panel" }' panel
printf '#define PANEL_W 40\n' > "$D/src/panel_conf.h"
if build "$D"; then bad "a package's C read the project's header"
elif says "the C of \`panel\` includes \`panel_conf.h\`, and is not given this project's 'src/panel_conf.h'" && says 'programHeaders'
then ok "an include only the project could answer names the project's file, and \`programHeaders\`"
else bad "the note about the project's header is not said"; fi

# 2. ...and one that asks with `__has_include` builds, takes its other way, and says so.
printf '#include "panel_api.h"\n#if __has_include("panel_conf.h")\n#include "panel_conf.h"\n#else\n#define PANEL_W 7\n#endif\nint panel_width(void) { return PANEL_W; }\n' > "$D/panel/csrc/panel.c"
if ! build "$D"; then bad "a package that asks for a header did not build"
elif says "the C of \`panel\` asks whether there is a \`panel_conf.h\`, and is not given this project's 'src/panel_conf.h'"
then ok "a \`__has_include\` only the project could answer says the same"
else bad "the note about a header asked for is not said"; fi
rc=0; "$D/app" || rc=$?; [ "$rc" = 7 ] || bad "the package's C answers $rc, not its own 7"

# 3. The file a project gives is read, and an edit of it is built.
D="$WORK/given"; lib "$D/panel" panel ' "programHeaders": { "panel_conf.h": { "required": true, "about": "the width" } },'
printf '#include "panel_api.h"\n#include "panel_conf.h"\nint panel_width(void) { return PANEL_W; }\n' > "$D/panel/csrc/panel.c"
mkdir -p "$D/config"; printf '#define PANEL_W 40\n' > "$D/config/mine.h"
app "$D" '"panel": { "path": "panel", "programHeaders": { "panel_conf.h": "config/mine.h" } }' panel
for want in 40 41; do
    printf '#define PANEL_W %s\n' "$want" > "$D/config/mine.h"
    build "$D" || bad "the program that gives the header did not build"
    rc=0; "$D/app" || rc=$?
    if [ "$rc" = "$want" ]; then ok "the package's C reads the file the project names ($rc)"; else bad "the package's C answers $rc, not $want"; fi
done

# 4. A package gives another its header for a build of itself. In a program it gives none: the program is asked, and is
#    told where to say it when the package comes in through the other one.
D="$WORK/through"; lib "$D/libs/panel" panel ' "programHeaders": { "panel_conf.h": { "required": true } },'
cp "$WORK/given/panel/csrc/panel.c" "$D/libs/panel/csrc/panel.c"
lib "$D/libs/deck" deck ' "dependencies": { "panel": { "path": "../panel", "programHeaders": { "panel_conf.h": "config/deck.h" } } },'
mkdir -p "$D/libs/deck/config" "$D/app/config"; printf '#define PANEL_W 3\n' > "$D/libs/deck/config/deck.h"; printf '#define PANEL_W 5\n' > "$D/app/config/mine.h"
printf '#include "deck_api.h"\nint deck_width(void) { return 1; }\n' > "$D/libs/deck/csrc/deck.c"
printf 'import { panel::panelWidth };\nexport { deckWidth };\n\nfn int32 deckWidth() { return panelWidth(); }\n' > "$D/libs/deck/src/deck.kama"
printf '{ "projects": { "app": { "optional": false }, "libs/*": { "optional": false } } }\n' > "$D/kama_workspace.json"
app "$D/app" '"deck": { "path": "../libs/deck" }' deck
if build "$D/app"; then bad "a dependency's own entry gave another package its header"
elif says 'needs the header `panel_conf.h` from the program' && says "add it to this project's own \`dependencies\`"
then ok "a package's own entry counts for nothing here, and the refusal says where to give the file"
else bad "the refusal does not say where to give the file"; fi
app "$D/app" '"deck": { "path": "../libs/deck" }, "panel": { "path": "../libs/panel", "programHeaders": { "panel_conf.h": "config/mine.h" } }' deck
build "$D/app" || bad "the program that names the file did not build"
rc=0; "$D/app/app" || rc=$?; [ "$rc" = 5 ] && ok "...and the program's file is the one read ($rc)" || bad "the package's C answers $rc, not the program's 5"

[ "$fail" = 0 ] || exit 1
echo "check-package-headers: PASS (a package's C reads its own headers, and the program's only by name)"
