// kama run's side of a browser run (KR-377), linked with `--pre-js` into a `kama run` build only, never into a
// `kama build`, whose page is given it as the runner serves it (KR-768). It reports the program to the runner that served the page (src/webrun/runner.mjs): each line the
// program prints, then how it ended. The report needs no automation protocol, so any browser that runs the page runs
// the program; this is emrun's shape (emscripten's src/emrun_postjs.js). It also tells std::app::runner's glue that a
// runner is there to ask for input (KR-378), which a deployed page never has.
//
// Every hook ADDS to the page's own: a project's `shellFile` may define `Module.print`, `onExit` and the rest, and keeps
// them. A pre-js runs after the glue's `var Module = …` and before the glue reads `Module.arguments`, `print` and
// `printErr` (emscripten's src/shell.js), which is what lets it set the arguments and wrap the output.
(function () {
  // The page's main thread alone: under node there is no page, and a pthread's output reaches the main thread's hooks.
  if (!(globalThis.window && globalThis.document)) return;

  Module['kamaRunner'] = 1;   // std::app::runner's glue (lib/std/app/runner/kama_app_runner.js) asks only when set

  // `kama run -- a b`: the runner puts the arguments in the query, as emrun does (emscripten's src/emrun_prejs.js).
  if (location.search.length > 1)
    Module['arguments'] = location.search.slice(1).split('&').map(decodeURIComponent);

  // Under `kama test` a page is one process of the run: it says how its tests go through this, and at once, since a test
  // that never yields would hold a queued report back (KR-747; include/kama_test.h, src/webrun/test.js). Once the run is
  // over it asks for the next, which takes its place.
  var test = /^--kama-test=/.test((Module['arguments'] || [])[0] || '');
  if (test) Module['kamaTestSay'] = function (head, text) { queue.push(['say', head, text]); flush(true); };
  function then() {
    if (test) fetch('__kama_next').then(function (r) { return r.text(); }).then(function (u) { location.replace(u); });
  }

  // Lines go to the runner in batches: a post per line is a request per line, and a program printing 20,000 of them
  // queued 20,000 requests on one host and delivered ~20 a second. A program printing without yielding (a loop in
  // `main`) posts at most every 50 ms, so its output keeps arriving; one that yields has the rest posted on its next
  // turn. An asynchronous post may arrive before an earlier one, so each carries its sequence number and the runner
  // prints them in order. The end goes with whatever is queued, synchronously: the runner has every line before anything
  // that follows can tear the page down. Posts are relative, so they reach the runner under the path that served the page.
  // A report's keys are quoted: the runner reads them by name, and a release build's Closure renames an unquoted one.
  var seq = 0, queue = [], last = 0, scheduled = false, ended = false;
  function flush(sync) {
    scheduled = false;
    if (!queue.length) return;
    var x = new XMLHttpRequest();
    x.open('POST', '__kama_run', !sync);
    x.send(JSON.stringify({ 'seq': seq++, 'items': queue }));
    queue = [];
    last = performance.now();
  }
  function line(kind, text) {
    queue.push([kind, String(text)]);
    if (performance.now() - last > 50) flush(false);
    else if (!scheduled) { scheduled = true; setTimeout(function () { flush(false); }, 0); }
  }
  function end(kind, text) {
    if (ended) return;
    ended = true;
    queue.push([kind, String(text)]);
    flush(true);
    then();
  }

  var print = Module['print'], printErr = Module['printErr'], onExit = Module['onExit'], onAbort = Module['onAbort'];
  Module['print'] = function (s) { line('out', s); if (print) print(s); };
  Module['printErr'] = function (s) { line('err', s); if (printErr) printErr(s); };
  // The runtime flushes the program's last unterminated line before it calls onExit, so the status follows every line.
  Module['onExit'] = function (c) { if (onExit) onExit(c); end('exit', c | 0); };
  // emscripten calls onAbort BEFORE it prints `Aborted(…)` and throws, so the end waits a turn for that line. The
  // error the abort throws is not a second ending.
  Module['onAbort'] = function (w) {
    if (onAbort) onAbort(w);
    if (ended) return;
    ended = true;
    setTimeout(function () { queue.push(['abort', String(w)]); flush(true); then(); }, 0);
  };
  // An exception the program did not catch (a trap is `RuntimeError: unreachable`): emscripten ends the program with
  // status 1 and prints it under node, and in a page it is only thrown, so the runner prints it and ends with 1.
  // Firefox's `stack` is the calls alone, without what was thrown.
  function thrown(e) { return (e.stack.indexOf(e.message) < 0 ? e + '\n' : '') + e.stack; }
  addEventListener('error', function (e) { end('error', e.error && e.error.stack ? thrown(e.error) : e.message); });
  addEventListener('unhandledrejection', function (e) {
    end('error', e.reason && e.reason.stack ? thrown(e.reason) : 'Uncaught (in promise) ' + e.reason);
  });
  // The page closed before the program ended (its window closed, or the browser quit). A page going away may not post
  // synchronously, and a beacon is what it may send.
  addEventListener('pagehide', function () {
    if (ended) return;
    ended = true;
    queue.push(['closed', '']);
    navigator.sendBeacon('__kama_run', JSON.stringify({ 'seq': seq++, 'items': queue }));
  });
})();
