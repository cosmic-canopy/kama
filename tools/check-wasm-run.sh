#!/bin/sh
# check-wasm-run.sh — `kama run --target WASM` runs the page in a browser (KR-377).
#
# The run builds into a temp directory of its own with a pre-js linked in, serves it on 127.0.0.1, opens it in a
# browser with a fresh profile, prints what the program prints and exits with its status. None of that is a fixture:
# the suite's browser fixtures run THROUGH it, so they would all fail together without saying which promise broke.
# Checked here, each on its own:
#   - the program's lines, in order, on the stream it wrote them to; its `-- args`; its status; 20,000 lines in time;
#   - `--scale` reaches the page's devicePixelRatio, and `--window` the size of its window, a program that can ask for
#     input's too (its Chromium page is made over the protocol), and the page keeps its size from its load;
#   - what the project's `browser` and `--chromium-arg`/`--firefox-pref` tell the browser reaches it, the latter last;
#   - a headless page gets a WebGPU adapter in Firefox wherever kama's pick finds the GPU's;
#   - a headless page may start an AudioContext with no gesture, since no user exists to make one;
#   - a project's `shellFile` page keeps its own hooks beside the runner's, and its `navigator.webdriver` is false;
#   - a program that asks `std::app::runner` for input gets it, trusted, in order, each answer waking its loop on demand,
#     in a debug and a release (Closure) build, with `main` on the page and in a worker (a program that spawns); a
#     wheel's place rounds to the pixel on every browser; an unknown key code and a wheel's fractional delta are refused
#     before anything is made; and what a browser cannot make (Firefox: a pen) is refused with its reason (KR-378, KR-484);
#   - an abort ends the run with 134, after emscripten's `Aborted(…)` line;
#   - a build whose memory is shared (a thread form, or a setting the manifest forces) is served cross-origin isolated,
#     and any other build is not, as its deployment would be;
#   - a run leaves nothing: no browser process, no profile, no run directory, none of the browser's own temporary
#     files (Chrome on Linux leaves a `com.google.Chrome.XXXXXX` in $TMPDIR), and no page in the project's `out/`,
#     where the run keeps only what its build made (KR-433). Run from a shell a snap browser takes no signal from
#     (VS Code's terminal on Ubuntu), this is what holds the service manager delivering the signal the kernel refused;
#     CI's runners are unconfined, and never need it;
#   - a program built as a module (`MODULARIZE`, under a name of its own or not, and `EXPORT_ES6`) is started by kama's page;
#   - a page `kama build` wrote runs as it is (`kama run app.html`, KR-768): the same lines, args and status, its shell's
#     hooks, isolation and input, a debug and a release one, and its folder the same bytes after; an option of a build, a
#     second operand, and a page the runner's script cannot reach (`SINGLE_FILE`, a module) are refused by name;
#   - a run ended by a signal ends its browser, and on POSIX exits 143 and removes its directory;
#   - a browser that never asks for the page ends the run within 60 s, by name, with status 2;
#   - the refusals: a `$KAMA_BROWSER` that names nothing, and `--headless` on a run that is not a browser's.
# It runs Firefox as well as the browser kama picks, wherever Firefox is on PATH, so a leg with it checks its flags.
# On a Mac the wasm leg's container has Linux's browsers, so `./dev` also runs this guard on the Mac's own (dev's
# mac_browser_guard), and so does CI's macOS leg.
#
# check-legs: wasm
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
. "$ROOT/tools/kama-bin.sh"
fail() { echo "check-wasm-run: FAIL — $*" >&2; exit 1; }
command -v "${EMCC:-emcc}" >/dev/null 2>&1 || fail "no emcc: this guard belongs to the wasm leg"

tmp=$(mktemp -d)
trap 'kama_rm_tree "$tmp"' EXIT
# Every run's directory lands in this TMPDIR, so "the run left nothing" is "it is empty", and the browser processes a
# run started are the ones whose command line names it.
mkdir "$tmp/runs"
TMPDIR=$(kama_native_path "$tmp/runs"); export TMPDIR
tag=$(basename "$tmp")
case "$(uname -s)" in MINGW*|MSYS*|CYGWIN*) windows=1 ;; *) windows=0 ;; esac
# A run's time limit, so a run that hangs fails by name: timeout(1) where the host has it, and on macOS, which has none,
# perl's alarm sending the same TERM (the runner ends its browser on it) and answering timeout's 124.
if command -v timeout >/dev/null 2>&1; then TO="timeout 300"
else
    TO=limit300
    limit300() {
        perl -e 'my $p = fork; if (!$p) { exec @ARGV or exit 127 }
                 my $t = 0; $SIG{ALRM} = sub { $t = 1; kill "TERM", $p }; alarm 300; waitpid $p, 0;
                 exit($t ? 124 : ($? & 127) ? 128 + ($? & 127) : $? >> 8)' "$@"
    }
fi

# proj NAME [EXTRA-MANIFEST-KEYS]: a project around $tmp/NAME.kama.
proj() {
    mkdir -p "$tmp/$1/src"
    mv "$tmp/$1.kama" "$tmp/$1/src/main.kama"
    if [ -f "$tmp/shell.html" ]; then cp "$tmp/shell.html" "$tmp/$1/"; fi   # a shellFile lives inside its project
    printf '{ "name": "%s", "version": "0.1.0", "kind": "executable", "entry": "src/main.kama", "source": "src",
  "modules": { ".": { "visibility": "internal" } }%s }\n' "$1" "${2:-}" > "$tmp/$1/kama.json"
}
# A snap browser's run directory, its profile in it, is the snap's own `~/snap/<snap>/common/kama-run-<kama's pid>`,
# since the snap cannot reach this TMPDIR, so what it leaves running names kama's pid and not $tag. On Linux the runs
# that may start one go through $krun, which records kama's pid (`exec` keeps it) for survivors(). The list exists on
# every host, empty off Linux: survivors() reads it, and under `set -e` a missing one ended the guard there, silently.
krun=$KAMA; : >"$tmp/pids"
if [ "$(uname -s)" = Linux ]; then
    krun=$tmp/krun
    printf '#!/bin/sh\necho $$ >>"%s"\nexec "%s" "$@"\n' "$tmp/pids" "$KAMA" >"$krun"; chmod +x "$krun"
fi
# run NAME [ARGS…]: `kama run` the project headless; sets $st, leaves its streams in $tmp/NAME.out / .err.
run() {
    n=$1; shift
    st=0
    $TO "$krun" run "$tmp/$n/kama.json" --target WASM --headless -- "$@" >"$tmp/$n.out" 2>"$tmp/$n.err" || st=$?
}
# Processes still running that a run started: their command lines name its TMPDIR, or a snap's run directory.
survivors() {
    if [ "$windows" = 1 ]; then
        powershell.exe -NoProfile -Command "@(Get-CimInstance Win32_Process | Where-Object { \$_.CommandLine -like '*$tag*' -and \$_.Name -ne 'powershell.exe' }).Count" | tr -d '\r'
    else
        { echo "$tag"; sed 's,.*,kama-run-&/,' "$tmp/pids" 2>/dev/null; } >"$tmp/names"
        ps -eo args | grep -Ff "$tmp/names" | grep -cv grep || true
    fi
}
left() {
    [ -z "$(ls -A "$tmp/runs")" ] || { sed 's/^/  /' "$tmp/$2.err" >&2; find "$tmp/runs" | head -20 | sed 's/^/  /' >&2
                                       fail "$1 left this in the temp directory: $(ls -A "$tmp/runs")"; }
    # The runner removes its directory itself; the driver's removal after it is a backstop that hid a runner failing
    # every time (Windows, after Firefox), so the runner's own word that it could not is a failure here too.
    ! grep -q "was not removed" "$tmp/$2.err" || fail "$1: $(grep 'was not removed' "$tmp/$2.err")"
    # A project's run builds in its `out/` (KR-433), but the page it links carries the runner's pre-js, so it is the
    # run's own and never lands there.
    pg=$(find "$tmp/$2/out" \( -name '*.html' -o -name '*.js' -o -name '*.wasm' \) -print 2>/dev/null | head -3 | tr '\n' ' ')
    [ -z "$pg" ] || fail "$1 linked its page into $2/out: $pg"
    s=$(survivors); [ "$s" = 0 ] || fail "$1 left $s browser process(es) running"
}

cat > "$tmp/lines.kama" <<'EOF'
import { core::println, core::eprintln, core::env::args };
fn uint8 main() {
    println(s: "one");
    eprintln(s: "two");
    println(s: "three");
    foreach (string a in args()) { println(s: "arg=" + a); }
    return 7;
}
EOF
proj lines

# Lines, args and status, through every browser that can be named. With no browser here the leg cannot check what it
# does not have; kama's own search decides that.
run lines "x y" "a&b=c"
if [ "$st" = 2 ] && grep -q "none was found" "$tmp/lines.err"; then
    echo "check-wasm-run: OK (skipped: no browser — $(head -1 "$tmp/lines.err"))"; exit 0
fi
expect_lines() {
    [ "$st" = 7 ] || { sed 's/^/  /' "$tmp/lines.err" >&2; fail "$1: \`return 7\` ran to status $st"; }
    printf 'one\nthree\narg=x y\narg=a&b=c\n' | cmp -s - "$tmp/lines.out" \
        || { sed 's/^/  | /' "$tmp/lines.out" >&2; fail "$1: stdout is not the program's lines and args, in order"; }
    grep -qx "two" "$tmp/lines.err" || fail "$1: the line written to stderr did not arrive there"
    left "$1" lines
}
expect_lines "the browser kama picks"

# The page `kama build` wrote, run as it is: nothing is compiled, and nothing in its folder is written.
mkdir "$tmp/built"
folder() { find "$tmp/built" -type f -exec cksum {} + | sort; }
page() {   # page NAME [BUILD-OPTIONS…]: builds NAME's page into $tmp/built
    n=$1; shift
    "$KAMA" build "$tmp/$n/kama.json" --target WASM "$@" -o "$tmp/built/$n.html" >"$tmp/$n.err" 2>&1 \
        || { sed 's/^/  /' "$tmp/$n.err" >&2; fail "$n's page did not build"; }
    folder >"$tmp/built.was"
}
open() {   # open NAME [ARGS…]: runs that page, as `run` runs a project
    n=$1; shift
    st=0
    $TO "$krun" run "$tmp/built/$n.html" --headless -- "$@" >"$tmp/$n.out" 2>"$tmp/$n.err" || st=$?
    folder | cmp -s - "$tmp/built.was" || fail "running $n's built page changed the folder it is in"
}
page lines; open lines "x y" "a&b=c"
expect_lines "a page already built"
# Its name, and its folder's, may be any: each file of the page is named after it, built again too. On Windows through
# 0.10.33 a page with such a name loaded a `kama-out-<pid>.js`, a new one each build, and the second build in such a
# folder wrote an `APPLIC~1.wasm`, the short name of the file the first had made.
odd="$tmp/日本"; mkdir "$odd"
for name in application "日本 語"; do
    for i in 1 2; do
        "$KAMA" build "$tmp/lines/kama.json" --target WASM -o "$odd/$name.html" >"$tmp/lines.err" 2>&1 \
            || { sed 's/^/  /' "$tmp/lines.err" >&2; fail "a page named $name did not build into $odd"; }
    done
    had=$(cd "$odd" && ls | tr '\n' '|')
    [ "$had" = "$name.html|$name.js|$name.wasm|" ] || fail "a page named $name, built twice, is these files: $had"
    st=0; $TO "$krun" run "$odd/$name.html" --headless -- "x y" "a&b=c" >"$tmp/lines.out" 2>"$tmp/lines.err" || st=$?
    expect_lines "a built page named $name"
    rm "$odd"/*
done

# `--scale` and `--window`, each said to the browser its own way (a Chromium flag; Firefox's pref and size options): the
# page sees the device scale exactly, and a window 200x100 larger gives the page exactly 200x100 more, whatever frame
# the browser draws around it. The page reports both from its own onExit.
printf 'fn uint8 main() { return 0; }\n' > "$tmp/measure.kama"
proj measure ', "shellFile": "measure.html"'
cat > "$tmp/measure/measure.html" <<'EOF'
<!doctype html><meta charset=utf-8><body><script>
var Module = { onExit: function (c) { Module.printErr('dpr=' + devicePixelRatio + ' size=' + innerWidth + ' ' + innerHeight); } };
</script>{{{ SCRIPT }}}</body>
EOF
mp=measure    # the project measure() runs: `measure`, or `told`, whose manifest tells the browser its scale (below)
measure() {   # measure LABEL KAMA-RUN-OPTIONS…: sets $dpr, $mw, $mh
    l=$1; shift
    st=0
    $TO "$krun" run "$tmp/$mp/kama.json" --target WASM --headless "$@" >"$tmp/$mp.out" 2>"$tmp/$mp.err" || st=$?
    m=$(grep '^dpr=' "$tmp/$mp.err") \
        || { sed 's/^/  /' "$tmp/$mp.err" >&2; fail "$l: the page measured nothing with $* (status $st)"; }
    dpr=${m#dpr=}; dpr=${dpr%% *}; set -- ${m#* size=}; mw=$1; mh=$2
}
expect_scale() {
    measure "$1" --scale 1.5;          [ "$dpr" = 1.5 ] || fail "$1: --scale 1.5 gave the page a devicePixelRatio of $dpr"
    measure "$1" --window 800x600;     w1=$mw; h1=$mh
    measure "$1" --window 1000x700
    [ $((mw - w1)) = 200 ] && [ $((mh - h1)) = 100 ] \
        || fail "$1: --window 800x600 gave the page ${w1}x$h1 and 1000x700 gave ${mw}x$mh, not 200x100 more"
    left "$1, measuring" "$mp"
}
expect_scale "the browser kama picks"
# The same for a program that can ask for input, whose browser is attached: Chromium's page is then made over the
# protocol, not named on its command line (macOS refuses pointer lock to that one), and must keep the scale and size the
# browser was started with.
cat > "$tmp/asks.kama" <<'EOF'
import { std::app::runner::input, std::collections::DynamicArray };
fn uint8 main() {
    match (input(steps: DynamicArray.empty())) { case Ok(value: r): { } case Err(error: e): { return 9; } };
    return 0;
}
EOF
proj asks ', "shellFile": "measure.html"'
cp "$tmp/measure/measure.html" "$tmp/asks/"
mp=asks; expect_scale "the browser kama picks, a program that can ask"; mp=measure
# What the project and the command line tell the browser (`browser` in kama.json; `--chromium-arg`, `--firefox-pref`):
# each family's own way of setting the device scale, given to both at once, so whichever browser runs shows its own and
# the other's goes nowhere. The manifest says 3 and the command line 2, which comes after it and wins. A string pref
# takes a quoted value: Firefox drops a value of another type in silence.
printf 'fn uint8 main() { return 0; }\n' > "$tmp/told.kama"
proj told ', "shellFile": "measure.html", "browser": { "chromiumArgs": ["--force-device-scale-factor=3"],
  "firefoxPrefs": { "layout.css.devPixelsPerPx": "3" } }'
cp "$tmp/measure/measure.html" "$tmp/told/"
expect_told() {
    measure "$1" --chromium-arg --force-device-scale-factor=2 --firefox-pref 'layout.css.devPixelsPerPx="2"'
    [ "$dpr" = 2 ] || fail "$1: --chromium-arg and --firefox-pref gave the page a devicePixelRatio of $dpr, not 2"
    mp=told
    measure "$1";           [ "$dpr" = 3 ] || fail "$1: the manifest's \`browser\` gave the page a devicePixelRatio of $dpr, not 3"
    measure "$1" --chromium-arg --force-device-scale-factor=2 --firefox-pref 'layout.css.devPixelsPerPx="2"'
    [ "$dpr" = 2 ] || fail "$1: the command line did not win over the manifest's \`browser\` (a devicePixelRatio of $dpr)"
    left "$1, told by the manifest" told
    mp=measure
}
expect_told "the browser kama picks"
browsers="kama's pick"

# A page keeps its size from its load. Chrome for Testing drew an infobar over the page about 200 ms after load (the
# container's Chromium two), each 56 px, so a page laid out at load was resized under the program, and the measures above
# passed or failed by when they were taken. The page reads its size as it is parsed, before the bar came, holds the run
# a second, and says both (on 0.9.1125: 756x469, then 756x413, 5 of 5).
printf 'fn uint8 main() { return 0; }\n' > "$tmp/steady.kama"
proj steady ', "shellFile": "steady.html", "emSettings": { "DEFAULT_LIBRARY_FUNCS_TO_INCLUDE": ["$addRunDependency", "$removeRunDependency"] }'
cat > "$tmp/steady/steady.html" <<'EOF'
<!doctype html><meta charset=utf-8><script>var at = innerWidth + 'x' + innerHeight;</script><body><script>
var Module = { preRun: [function () {
  addRunDependency('steady');
  setTimeout(function () { Module.printErr('steady ' + at + ' ' + innerWidth + 'x' + innerHeight); removeRunDependency('steady'); }, 1000);
}] };
</script>{{{ SCRIPT }}}</body>
EOF
steady() {   # steady LABEL: the page's size a second after load is its size at load
    run steady
    m=$(sed -n 's/^steady //p' "$tmp/steady.err")
    [ -n "$m" ] || { sed 's/^/  /' "$tmp/steady.err" >&2; fail "$1: the steady page said nothing (status $st)"; }
    set -- "$1" $m
    [ "$2" = "$3" ] || fail "$1: the page was $2 at load and $3 a second later: the browser drew something over it"
    left "$1, holding its size" steady
}
steady "the browser kama picks"

# WebGPU: a headless page gets the adapter a visible one would. Headless Firefox starts no GPU process unless told to, and
# its page got no adapter where Chromium's headless page had one (Firefox 160 beside Edge 157, on an AMD GPU). It is
# asserted where kama's pick finds a hardware adapter: on a host without a GPU, Firefox finds none either way. The page
# holds main back until the browser has answered, and says what it found.
printf 'fn uint8 main() { return 0; }\n' > "$tmp/gpu.kama"
proj gpu ', "shellFile": "gpu.html", "emSettings": { "DEFAULT_LIBRARY_FUNCS_TO_INCLUDE": ["$addRunDependency", "$removeRunDependency"] }'
cat > "$tmp/gpu/gpu.html" <<'EOF'
<!doctype html><meta charset=utf-8><body><script>
var Module = { preRun: [function () {
  addRunDependency('gpu');
  var say = function (s) { Module.printErr('gpu=' + s); removeRunDependency('gpu'); };
  if (!navigator.gpu) return say('none');
  navigator.gpu.requestAdapter().then(function (a) {
    say(!a ? 'null' : (a.info && a.info.isFallbackAdapter) || a.isFallbackAdapter ? 'fallback' : 'hardware');
  }, function () { say('error'); });
}] };
</script>{{{ SCRIPT }}}</body>
EOF
gpu() {   # gpu LABEL: sets $g to none, null, fallback, hardware or error
    run gpu
    g=$(sed -n 's/^gpu=//p' "$tmp/gpu.err")
    [ -n "$g" ] || { sed 's/^/  /' "$tmp/gpu.err" >&2; fail "$1: the WebGPU page said nothing (status $st)"; }
    left "$1, asking for a WebGPU adapter" gpu
}
gpu "the browser kama picks"; pick_gpu=$g

# Audio: a headless page may start its sound with no gesture (KR-387). A browser holds an AudioContext suspended until the
# user makes one, and a headless run has no user, so an AudioWorklet program rendered 0 frames in headless Firefox 160
# until the runner allowed autoplay there. Firefox says its policy itself (`navigator.getAutoplayPolicy`), with or
# without an audio device; Chromium has no such call, so its page asks the context to run and reports where it got.
printf 'fn uint8 main() { return 0; }\n' > "$tmp/audio.kama"
proj audio ', "shellFile": "audio.html", "emSettings": { "DEFAULT_LIBRARY_FUNCS_TO_INCLUDE": ["$addRunDependency", "$removeRunDependency"] }'
cat > "$tmp/audio/audio.html" <<'EOF'
<!doctype html><meta charset=utf-8><body><script>
var Module = { preRun: [function () {
  addRunDependency('audio');
  var said = false, say = function (s) { if (said) return; said = true; Module.printErr('audio=' + s); removeRunDependency('audio'); };
  if (navigator.getAutoplayPolicy) return say('policy-' + navigator.getAutoplayPolicy('audiocontext'));
  var Ctx = window.AudioContext || window.webkitAudioContext;
  if (!Ctx) return say('none');
  var c = new Ctx();
  if (c.state === 'running') return say('running');
  c.resume().then(function () { say(c.state); }, function () { say('refused'); });
  setTimeout(function () { say(c.state); }, 5000);
}] };
</script>{{{ SCRIPT }}}</body>
EOF
audio() {   # audio LABEL: the page's sound may start
    run audio
    a=$(sed -n 's/^audio=//p' "$tmp/audio.err")
    [ -n "$a" ] || { sed 's/^/  /' "$tmp/audio.err" >&2; fail "$1: the audio page said nothing (status $st)"; }
    [ "$a" = running ] || [ "$a" = policy-allowed ] \
        || fail "$1: a headless page's AudioContext was not let start ($a), so no sound it makes could ever play"
    left "$1, starting an AudioContext" audio
}
audio "the browser kama picks"
webgpu="WebGPU compared in no browser (kama's pick: $pick_gpu)"

# Input the program asks for (KR-378). A program that reaches `std::app::runner` has its browser attached to the runner
# (the DevTools protocol on Chromium, WebDriver BiDi on Firefox), so its `navigator.webdriver` is true where the
# shellFile run's below is false, and each request's steps reach the page as the user's input: trusted, in order, and
# done before the answer is heard. The page prints each event it sees; the program, on demand, prints each answer, so
# every answer heard is the glue's wake. The two families differ only where docs/targets.md says no test may wait:
# Firefox makes no pen (its refusal's words are Firefox's), measures its first locked move from the pointer it
# re-centres (by the window's size), and keeps the lock on a made Escape, which reaches the page as a key.
# Built with `--define MAIN_IN_WORKER` the program spawns, so its build is threaded and `main` runs in a worker
# (PROXY_TO_PTHREAD), and every request goes through the worker; through 0.9.1095 the first answered NoRunner (KR-484).
# The program asks nothing for its first 2 s, so every request is made after the moment headless Firefox on macOS takes
# the page's focus away (1.15–1.47 s after load); through 0.9.1122 the click then focused nothing and pointer lock was
# refused, and without the wait every request was made before it and the guard passed.
cat > "$tmp/input.kama" <<'EOF'
import {
    core::println, std::app::App, std::app::Lifecycle, std::app::Pace, std::app::run, std::app::quit,
    std::app::requestTick, std::app::runner::input, std::app::runner::Step, std::app::runner::Pointer,
    std::app::runner::Button, std::app::runner::Request, std::collections::DynamicArray, std::time::Duration,
    std::time::Instant, std::time::monotonicNow,
};
fn void tap(ref DynamicArray<Step> s, string code) {
    s.add(item: Step::KeyDown(code: copy code));
    s.add(item: Step::KeyUp(code: copy code));
}
fn void click(ref DynamicArray<Step> s, Pointer p, float64 x, float64 y, Button b) {
    s.add(item: Step::Move(pointer: p, x: x, y: y));
    s.add(item: Step::Press(pointer: p, button: b));
    s.add(item: Step::Release(pointer: p, button: b));
}
fn string name(int32 n) {
    InlineArray<string>#(12) names = ["click", "key", "shift", "text", "wheel", "touch", "drag-out", "unknown",
                                      "fraction", "pen", "lock", "escape"];
    return copy names[n];
}
fn DynamicArray<Step> steps(int32 n) {
    DynamicArray<Step> s = DynamicArray.empty();
    Pointer finger = Pointer::Touch(id: 1);
    if (n == 0) { click(s: ref s, p: Pointer::Mouse, x: 200.0, y: 150.0, b: Button::Left); }
    else if (n == 1) { tap(s: ref s, code: "KeyA"); tap(s: ref s, code: "Escape"); }
    else if (n == 2) { s.add(item: Step::KeyDown(code: "ShiftLeft")); tap(s: ref s, code: "KeyA"); s.add(item: Step::KeyUp(code: "ShiftLeft")); }
    else if (n == 3) { s.add(item: Step::Text(text: "é")); }
    else if (n == 4) { s.add(item: Step::Wheel(x: 200.4, y: 150.6, dx: 0.0, dy: 120.0)); }   // placed at 200,151
    else if (n == 5) {
        s.add(item: Step::Move(pointer: finger, x: 100.0, y: 100.0));
        s.add(item: Step::Press(pointer: finger, button: Button::Left));
        s.add(item: Step::Move(pointer: finger, x: 150.0, y: 100.0));
        s.add(item: Step::Release(pointer: finger, button: Button::Left));
    } else if (n == 6) {
        s.add(item: Step::Move(pointer: Pointer::Mouse, x: 300.0, y: 150.0));
        s.add(item: Step::Press(pointer: Pointer::Mouse, button: Button::Left));
        s.add(item: Step::Move(pointer: Pointer::Mouse, x: 380.0, y: 150.0));
        s.add(item: Step::Move(pointer: Pointer::Mouse, x: 600.0, y: 150.0));
        s.add(item: Step::Release(pointer: Pointer::Mouse, button: Button::Left));
    } else if (n == 7) { tap(s: ref s, code: "KeyA"); s.add(item: Step::KeyDown(code: "CapsLock")); }
    else if (n == 8) { tap(s: ref s, code: "KeyA"); s.add(item: Step::Wheel(x: 200.0, y: 150.0, dx: 0.0, dy: 0.5)); }
    else if (n == 9) { click(s: ref s, p: Pointer::Pen, x: 60.0, y: 60.0, b: Button::Left); }
    else if (n == 10) {
        click(s: ref s, p: Pointer::Mouse, x: 200.0, y: 150.0, b: Button::Right);   // the page locks the pointer
        s.add(item: Step::Pause(duration: Duration.fromMillis(ms: 100i64)));
        s.add(item: Step::Move(pointer: Pointer::Mouse, x: 230.0, y: 160.0));
    } else { tap(s: ref s, code: "Escape"); s.add(item: Step::Pause(duration: Duration.fromMillis(ms: 100i64))); }
    return s;
}
type resource Driver implements App {
    int32 next;
    DynamicArray<Request> asked;
    Instant start;
    Instant deadline;
    public ctor make() {
        this.next = 0; this.asked = DynamicArray.empty();
        this.start = monotonicNow() + Duration.fromSecs(s: 2i64); this.deadline = monotonicNow() + Duration.fromSecs(s: 60i64);
    }
    public fn bool tick() {
        if (monotonicNow() >= this.deadline) { println(s: "nothing woke the loop"); quit(code: 70); }
        if (monotonicNow() < this.start) { requestTick(at: this.start); return true; }
        requestTick(at: this.deadline);
        while (true) {
            if (this.asked.length() == cast<isize>(this.next)) {
                if (this.next == 12) { quit(code: 0); return false; }
                println(s: "-> " + name(n: this.next));
                match (input(steps: steps(n: this.next))) {
                    case Ok(value: r): { this.asked.add(item: give r); }
                    case Err(error: e): { println(s: e.message()); quit(code: 9); return false; }
                };
                return true;
            }
            match (this.asked[cast<isize>(this.next)].status()) {
                case Pending: { return true; }
                case Done: { println(s: "== done"); }
                case Refused(reason: why): { println(s: "== refused: " + why); }
            };
            this.next = this.next + 1;
        }
    }
    public fn void lifecycle(Lifecycle event) { }
}
@compileFor(MAIN_IN_WORKER)
fn void spawned() { }
@compileFor(MAIN_IN_WORKER)
fn void threaded() { scope { spawn spawned(); } }   // any spawn makes the build threaded, so `main` runs in a worker
@compileFor(!MAIN_IN_WORKER)
fn void threaded() { }
fn uint8 main() { threaded(); run(app: new Driver.make(), pace: Pace::OnDemand); return 1; }
EOF
proj input ', "shellFile": "input.html", "flags": { "MAIN_IN_WORKER": {} }'
cat > "$tmp/input/input.html" <<'EOF'
<!doctype html><meta charset=utf-8>
<style>html, body { margin: 0; height: 100%; } canvas { display: block; width: 400px; height: 300px; touch-action: none; }</style>
<body><canvas id=canvas width=400 height=300 tabindex=-1></canvas><script>
var c = document.getElementById('canvas');
function say(s) { Module['print'](s); }
function on(t) { return t === c ? 'canvas' : t === document.body ? 'body' : String(t && t.nodeName || t).toLowerCase(); }
['pointerdown', 'pointerup', 'pointercancel', 'click'].forEach(function (t) {
  addEventListener(t, function (e) {
    if (e.button !== 0) return;   // the right button only locks the pointer
    say(t + ' ' + e.pointerType + ' ' + e.clientX + ',' + e.clientY + ' ' + on(e.target) + ' ' + e.isTrusted);
  }, true);
});
['keydown', 'keyup'].forEach(function (t) {
  addEventListener(t, function (e) { say(t + ' ' + JSON.stringify(e.key) + ' ' + e.code + ' shift=' + e.shiftKey + ' ' + e.isTrusted); }, true);
});
addEventListener('wheel', function (e) {
  say('wheel at ' + e.clientX + ',' + e.clientY + ' by ' + e.deltaX + ',' + e.deltaY + ' mode=' + e.deltaMode + ' ' + e.isTrusted);
}, true);
addEventListener('pointermove', function (e) { if (document.pointerLockElement) say('move-locked ' + e.movementX + ',' + e.movementY); }, true);
addEventListener('contextmenu', function (e) { e.preventDefault(); });
c.addEventListener('focus', function () { say('focus canvas'); });
c.addEventListener('pointerdown', function (e) { if (e.button === 2) c.requestPointerLock(); });
document.addEventListener('pointerlockchange', function () { say('lock ' + (document.pointerLockElement ? 'on' : 'off')); });
var Module = { canvas: c, preRun: [function () {
  say('webdriver=' + navigator.webdriver + ' ' + (/Firefox\//.test(navigator.userAgent) ? 'firefox' : 'chromium'));
}] };
</script>{{{ SCRIPT }}}</body>
EOF
cat > "$tmp/input.common" <<'EOF'
-> click
pointerdown mouse 200,150 canvas true
focus canvas
pointerup mouse 200,150 canvas true
click mouse 200,150 canvas true
== done
-> key
keydown "a" KeyA shift=false true
keyup "a" KeyA shift=false true
keydown "Escape" Escape shift=false true
keyup "Escape" Escape shift=false true
== done
-> shift
keydown "Shift" ShiftLeft shift=true true
keydown "A" KeyA shift=true true
keyup "A" KeyA shift=true true
keyup "Shift" ShiftLeft shift=false true
== done
-> text
keydown "é"  shift=false true
keyup "é"  shift=false true
== done
-> wheel
wheel at 200,151 by 0,120 mode=0 true
== done
-> touch
pointerdown touch 100,100 canvas true
pointerup touch 150,100 canvas true
== done
-> drag-out
pointerdown mouse 300,150 canvas true
pointerup mouse 600,150 body true
click mouse 600,150 body true
== done
-> unknown
== refused: no key has the code "CapsLock" (a W3C KeyboardEvent.code, on a US layout)
-> fraction
== refused: a wheel scrolls by whole pixels (WebDriver takes no fraction): dx 0, dy 0.5
-> pen
EOF
cat > "$tmp/input.chromium" <<'EOF'
pointerdown pen 60,60 canvas true
pointerup pen 60,60 canvas true
click pen 60,60 canvas true
== done
-> lock
lock on
move-locked 30,10
== done
-> escape
lock off
== done
EOF
cat > "$tmp/input.firefox" <<'EOF'
== refused: (Firefox's words for its missing pen)
-> lock
lock on
move-locked (from the pointer Firefox re-centred)
== done
-> escape
keydown "Escape" Escape shift=false true
keyup "Escape" Escape shift=false true
== done
EOF
# expect_input LABEL: the input project's run, against its browser family's expectation.
expect_input() {
    [ "$st" = 0 ] || { sed 's/^/  /' "$tmp/input.err" >&2; fail "$1: the input program ran to status $st"; }
    family=$(sed -n '1s/^webdriver=true //p' "$tmp/input.out")
    [ -n "$family" ] || fail "$1: the page of a program that can ask was not attached ($(head -1 "$tmp/input.out"))"
    printf 'webdriver=true %s\n' "$family" | cat - "$tmp/input.common" "$tmp/input.$family" > "$tmp/input.want"
    sed -e "s/^== refused: .*pen.*/== refused: (Firefox's words for its missing pen)/" \
        -e 's/^move-locked .*/move-locked (from the pointer Firefox re-centred)/' "$tmp/input.out" > "$tmp/input.got"
    [ "$family" = firefox ] || cp "$tmp/input.out" "$tmp/input.got"
    cmp -s "$tmp/input.want" "$tmp/input.got" \
        || { diff "$tmp/input.want" "$tmp/input.got" | sed 's/^/  /' >&2; fail "$1: the input the program asked for is not what the page saw (< wanted, > seen)"; }
    left "$1, making input" input
}
# run_input [OPTIONS…]: the input project's run with kama's OPTIONS, as `run` would leave it.
run_input() {
    st=0; $TO "$krun" run "$tmp/input/kama.json" --target WASM --headless "$@" >"$tmp/input.out" 2>"$tmp/input.err" || st=$?
}
run input
expect_input "the browser kama picks"
run_input --release
expect_input "the browser kama picks, a release build"
run_input --define MAIN_IN_WORKER
expect_input "the browser kama picks, \`main\` in a worker"
run_input --release --define MAIN_IN_WORKER
expect_input "the browser kama picks, \`main\` in a worker, a release build"
# Firefox too, when it is here: its command line is the other one the runner writes. The Chromium family's names add
# nothing to kama's pick, and one of them can fail for its install alone: GitHub's Ubuntu image links a downloaded
# Chromium build as `chromium`, which cannot start its sandbox where the kernel restricts user namespaces.
for b in firefox; do
    command -v "$b" >/dev/null 2>&1 || continue
    # In a subshell: `VAR=x func` may outlast the call in a POSIX shell, and the cases after this loop are kama's pick.
    # Timed, since a cold start is where a browser differs: headless Firefox on CI's Ubuntu image once took longer than
    # the runner's first limit (30 s) to ask for the page.
    t0=$(date +%s)
    ( KAMA_BROWSER=$b; export KAMA_BROWSER
      run lines "x y" "a&b=c"
      expect_lines "$b"
      open lines "x y" "a&b=c"
      expect_lines "$b, a page already built"
      expect_scale "$b"
      mp=asks; expect_scale "$b, a program that can ask"; mp=measure
      steady "$b"
      expect_told "$b"
      audio "$b"
      run input
      expect_input "$b"
      run_input --define MAIN_IN_WORKER
      expect_input "$b, \`main\` in a worker"
      if [ "$pick_gpu" = hardware ]; then
          gpu "$b"
          [ "$g" = hardware ] || [ "$g" = none ] \
              || fail "$b: a headless page got no WebGPU adapter ($g) where kama's pick got the GPU's"
      fi ) || exit 1
    browsers="$browsers, $b ($(( $(date +%s) - t0 )) s for its runs)"
    [ "$pick_gpu" != hardware ] || webgpu="a headless page's WebGPU adapter in $b as in kama's pick"
done

# Many lines, all of them in order, in time. Each line costs the page a little: emscripten's default page wrote every one
# into a textarea, copying all the text before it, and 20,000 took minutes (node: 570 ms). The time limit holds that down.
cat > "$tmp/many.kama" <<'EOF'
import { core::println, std::fmt::i32Str };
fn uint8 main() {
    int32 i = 0;
    while (i < 20000) { println(s: "line " + i32Str(v: i)); i = i + 1; }
    return 3;
}
EOF
proj many
run many
[ "$st" = 3 ] || fail "a program printing 20,000 lines ran to status $st (124: the time limit)"
seq 0 19999 | sed 's/^/line /' | cmp -s - "$tmp/many.out" || fail "a program's 20,000 lines did not all arrive, in order"
left "the 20,000-line run" many

# A shell page of the project's own keeps its hooks: its print still sees each line, and its onExit still runs, which
# reports what it saw and whether the page was cross-origin isolated.
cat > "$tmp/shell.html" <<'EOF'
<!doctype html><meta charset=utf-8><body><script>
var seen = 0;
var Module = { print: function (s) { seen++; },
               onExit: function (c) { Module.printErr('shell: ' + seen + ' line(s), status ' + c + ', isolated=' + self.crossOriginIsolated
                                                      + ', webdriver=' + navigator.webdriver); } };
</script>{{{ SCRIPT }}}</body>
EOF
cat > "$tmp/plain.kama" <<'EOF'
import { core::println };
fn uint8 main() { println(s: "plain"); return 5; }
EOF
proj plain ', "shellFile": "shell.html"'
run plain
grep -qx "shell: 1 line(s), status 5, isolated=false, webdriver=false" "$tmp/plain.err" \
    || { sed 's/^/  /' "$tmp/plain.err" >&2; fail "a shellFile page's own print and onExit did not both run, an unthreaded page was isolated, or a program that cannot ask for input ran under an automation protocol"; }
[ "$st" = 5 ] || fail "a shellFile project ran to status $st, not 5"
left "the shellFile run" plain

# Shared memory: a thread form makes the build threaded, and a manifest can share memory without one.
cat > "$tmp/threads.kama" <<'EOF'
import { core::println, std::collections::DynamicArray };
fn uint8 main() {
    DynamicArray<int32> p = DynamicArray.empty();
    p.add(item: 1); p.add(item: 2); p.add(item: 3);
    parallel_for (ref int32 e in p, chunks: 2) { e = e * 2; }
    println(s: "threads");
    return cast<uint8>(p[2]);
}
EOF
proj threads ', "shellFile": "shell.html"'
run threads
grep -qx "shell: 1 line(s), status 6, isolated=true, webdriver=false" "$tmp/threads.err" \
    || { sed 's/^/  /' "$tmp/threads.err" >&2; fail "a threaded build was not served cross-origin isolated (status $st)"; }
left "the threaded run" threads
cat > "$tmp/shared.kama" <<'EOF'
import { core::println };
fn uint8 main() { println(s: "shared"); return 4; }
EOF
proj shared ', "shellFile": "shell.html", "emSettings": { "SHARED_MEMORY": true }'
run shared
grep -qx "shell: 1 line(s), status 4, isolated=true, webdriver=false" "$tmp/shared.err" \
    || { sed 's/^/  /' "$tmp/shared.err" >&2; fail "a build sharing its memory through emSettings was not served isolated (status $st)"; }
left "the emSettings-shared run" shared

# A built page too: its shell's hooks beside the runner's, threads or none, and input for the program that can ask.
page plain --release; open plain
grep -qx "shell: 1 line(s), status 5, isolated=false, webdriver=false" "$tmp/plain.err" && [ "$st" = 5 ] \
    || { sed 's/^/  /' "$tmp/plain.err" >&2; fail "a built page with a shell of its own ran to status $st, or lost its hooks"; }
left "a built page with a shell of its own" plain
page threads --release; open threads
grep -qx "shell: 1 line(s), status 6, isolated=true, webdriver=false" "$tmp/threads.err" \
    || { sed 's/^/  /' "$tmp/threads.err" >&2; fail "a built page with threads was not served cross-origin isolated (status $st)"; }
left "a built page with threads" threads
page input; open input
expect_input "a page already built"

# A program built as a module is a function the page calls. Through 0.10.34 kama's own page did not, so nothing ever
# started, and the run waited for ever in silence.
cp "$tmp/lines/src/main.kama" "$tmp/module.kama"; proj module ', "emSettings": { "MODULARIZE": 1 }'
cp "$tmp/lines/src/main.kama" "$tmp/named.kama"; proj named ', "emSettings": { "MODULARIZE": 1, "EXPORT_NAME": "makeApp" }'
cp "$tmp/lines/src/main.kama" "$tmp/es6.kama"; proj es6 ', "emSettings": { "EXPORT_ES6": 1 }'
for m in module named es6; do
    run $m "x y" "a&b=c"
    cp "$tmp/$m.out" "$tmp/lines.out"; cp "$tmp/$m.err" "$tmp/lines.err"
    expect_lines "a program built as a module ($m)"
    left "a program built as a module ($m)" $m
done

# An abort: emscripten's line, then a native abort's status.
cat > "$tmp/trap.kama" <<'EOF'
fn uint8 main() {
    InlineArray<int32>#(2) a = [0; 2];
    int32 i = 2;
    return cast<uint8>(a[i]);
}
EOF
proj trap
run trap
[ "$st" = 134 ] || { sed 's/^/  /' "$tmp/trap.err" >&2; fail "a trapping program ran to status $st, not 134"; }
grep -q "^Aborted(" "$tmp/trap.err" || fail "an abort's status arrived without emscripten's Aborted(…) line before it"
left "the aborting run" trap

# A run ended by a signal ends its browser. On POSIX kama has become the runner, which exits 143 and removes its
# directory; on Windows a TerminateProcess leaves the runner no turn, and the job kama holds them in ends them all.
cat > "$tmp/forever.kama" <<'EOF'
import { core::println, std::app::App, std::app::Lifecycle, std::app::run, std::app::Pace };
type resource Forever implements App {
    public ctor make() { }
    public fn bool tick() { return true; }
    public fn void lifecycle(Lifecycle event) { }
}
fn uint8 main() { println(s: "forever"); Owned<App> app = new Forever.make(); run(app: give app, pace: Pace::EveryRefresh); return 0; }
EOF
proj forever
"$KAMA" run "$tmp/forever/kama.json" --target WASM --headless >"$tmp/forever.out" 2>"$tmp/forever.err" &
pid=$!
i=0
until grep -q forever "$tmp/forever.out" 2>/dev/null; do
    i=$((i + 1)); [ "$i" -lt 600 ] || { kill -9 "$pid" 2>/dev/null; fail "the never-ending program printed nothing in 60 s"; }
    sleep 0.1
done
kill -TERM "$pid"
st=0; wait "$pid" || st=$?
sleep 2
s=$(survivors); [ "$s" = 0 ] || fail "a run ended by SIGTERM left $s process(es) running"
if [ "$windows" = 0 ]; then
    [ "$st" = 143 ] || fail "a run ended by SIGTERM exited $st, not 143"
    [ -z "$(ls -A "$tmp/runs")" ] || fail "a run ended by SIGTERM left its run directory behind"
fi
kama_rm_tree "$tmp/runs"/*

# A browser that starts and never asks for the page ends the run within 60 s, naming it, instead of leaving the run to
# wait silently for a harness's limit (an unzipped Chrome for Testing lost its first navigation this way). The stand-in
# browser takes any arguments and sleeps.
cat > "$tmp/mute.kama" <<'EOF'
import { std::time::sleep, std::time::Duration };
fn uint8 main() { sleep(d: Duration.fromSecs(s: 600)); return 0; }
EOF
"$KAMA" build "$tmp/mute.kama" -o "$tmp/mute" >/dev/null 2>"$tmp/mute.err" || { sed 's/^/  /' "$tmp/mute.err" >&2; fail "the stand-in browser did not build"; }
mute="$tmp/mute"; [ "$windows" = 1 ] && mute=$(kama_native_path "$tmp/mute.exe")
st=0; $TO env KAMA_BROWSER="$mute" "$KAMA" run "$tmp/lines/kama.json" --target WASM --headless >/dev/null 2>"$tmp/mute.run" || st=$?
[ "$st" = 2 ] && grep -q "never asked for the page" "$tmp/mute.run" \
    || { sed 's/^/  /' "$tmp/mute.run" >&2; fail "a browser that never asked for the page did not end the run by name (status $st)"; }
sleep 1
s=$(survivors); [ "$s" = 0 ] || fail "a browser that never asked for the page was left running ($s process(es))"
kama_rm_tree "$tmp/runs"/*

# The refusals, before anything is built.
st=0; KAMA_BROWSER="$tmp/no-such-browser" "$KAMA" run "$tmp/lines/kama.json" --target WASM 2>"$tmp/r1.err" >/dev/null || st=$?
[ "$st" = 2 ] && grep -q 'KAMA_BROWSER' "$tmp/r1.err" || fail "a \$KAMA_BROWSER naming nothing was not refused by name (status $st)"
printf 'fn uint8 main() { return 0; }\n' > "$tmp/native.kama"
st=0; "$KAMA" run "$tmp/native.kama" --headless 2>"$tmp/r2.err" >/dev/null || st=$?
[ "$st" = 2 ] && grep -q -- '--headless' "$tmp/r2.err" || fail "--headless on a native run was not refused (status $st)"
st=0; "$KAMA" run "$tmp/native.kama" --scale 1.5 2>"$tmp/r3.err" >/dev/null || st=$?
[ "$st" = 2 ] && grep -q -- '--scale' "$tmp/r3.err" || fail "--scale on a native run was not refused (status $st)"
st=0; "$KAMA" run "$tmp/lines/kama.json" --target WASM --window 1280 2>"$tmp/r4.err" >/dev/null || st=$?
[ "$st" = 2 ] && grep -q 'WIDTHxHEIGHT' "$tmp/r4.err" || fail "--window 1280 was not refused as WIDTHxHEIGHT (status $st)"
st=0; "$KAMA" run "$tmp/native.kama" --chromium-arg --mute-audio 2>"$tmp/r5.err" >/dev/null || st=$?
[ "$st" = 2 ] && grep -q -- '--chromium-arg' "$tmp/r5.err" || fail "--chromium-arg on a native run was not refused (status $st)"
st=0; "$KAMA" run "$tmp/lines/kama.json" --target WASM --firefox-pref layout.css.devPixelsPerPx=1.5 2>"$tmp/r6.err" >/dev/null || st=$?
[ "$st" = 2 ] && grep -q "'\"1.5\"'" "$tmp/r6.err" || fail "--firefox-pref with a fraction was not refused naming its string spelling (status $st)"
printf 'fn uint8 main() { return 0; }\n' > "$tmp/fraction.kama"
proj fraction ', "browser": { "firefoxPrefs": { "layout.css.devPixelsPerPx": 1.5 } }'
st=0; "$KAMA" run "$tmp/fraction/kama.json" --target WASM 2>"$tmp/r7.err" >/dev/null || st=$?
[ "$st" != 0 ] && grep -q 'as "1.5"' "$tmp/r7.err" || fail "a manifest pref of 1.5 was not refused naming its string spelling (status $st)"

# A page already built: what belongs to its build, a second operand, and a page that gives the runner's script no place.
built() {   # built WANT WHAT OPERANDS-AND-OPTIONS…: refused, with WANT in the message
    want=$1; what=$2; shift 2
    st=0; $TO "$KAMA" run "$@" --headless 2>"$tmp/r8.err" >/dev/null || st=$?
    [ "$st" = 2 ] && grep -q -- "$want" "$tmp/r8.err" \
        || { sed 's/^/  /' "$tmp/r8.err" >&2; fail "$what was not refused by name (status $st)"; }
}
built 'so --release has nothing to act on' "--release on a page already built" "$tmp/built/lines.html" --release
built 'does not exist' "a page that is not there" "$tmp/built/none.html"
built 'runs alone' "a page beside a project" "$tmp/built/lines.html" "$tmp/lines/kama.json"
cp "$tmp/native.kama" "$tmp/single.kama"; proj single ', "emSettings": { "SINGLE_FILE": 1 }'; page single
built 'does not load a single.js' "a SINGLE_FILE page" "$tmp/built/single.html"
page module; page es6
built 'was built as a module' "a module's page" "$tmp/built/module.html"
built 'was built as a module' "an ES6 module's page" "$tmp/built/es6.html"
[ -z "$(ls -A "$tmp/runs")" ] || fail "a refused page left a run directory behind"

echo "check-wasm-run: OK (lines, args, status, a page already built, --scale, --window, what the project and command line tell the browser and the input a program asks for, through $browsers; $webgpu; audio with no gesture; a shellFile keeps its hooks; isolation only for shared memory; abort 134; nothing left; SIGTERM; a page never asked for; refusals)"
