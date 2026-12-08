#!/usr/bin/env python3
"""run.py — build every arm of KR-3's pool benchmark and run them INTERLEAVED, one line per run into <out.tsv>.

Usage: bench/jobs/run.py <out.tsv> [rounds]     then: bench/jobs/summarize.py <out.tsv>
       SHAPES="tight frame phase-100us phase-1ms tasks-100us tasks-1ms nested nested-serial long two blocked"
                                     narrows the shapes (pool.c's arms also
                                     take nested-blocked, fib(34) beside a caller whose chunks sleep in the OS, and nested-two,
                                     two callers each running fib(34) at once: KR-363's); phase-* is `frame` carrying that
                                     much work at k=1, `tasks-*` the same phases as three tasks in one scope (k=3; the arms that
                                     write tasks join it: kama-job, rayon-join, omp-task), and `long` is `tight` carrying about a second a call (ROUNDS_1S). `two` is
                                     phase-100us on two callers at once, sharing one pool; `blocked` is phase-100us beside a
                                     caller whose hand-outs of one chunk per pool thread each sleep BLOCK_MS (2) in the OS.
       WORKERS="1 2 4 10 16"         narrows the chunks a hand-out makes. A pool has the core count's threads whatever k is, as a real
                                     one is sized for the machine rather than for one hand-out, so k above that is more chunks than
                                     threads; `parallel_for` starts k threads, which is what it costs today.
       KAMA_BASE=<compiler>          adds `kama-base`: jobs.kama built by that compiler, to A/B a change to the pool.
       KAMA_BASE_JOBS=<file>         the jobs.kama `kama-base` builds, when this one uses a form that compiler predates.
       SLOTS="kama pool-sleep ..."   narrows the arms. `kama` runs twice, the second as `kama#2`: its gap to itself is the noise
                                     floor. `kama-stack` and `kama-job-stack` are `kama` and `kama-job` stating `stack:`, each task
                                     on a stack made for it (KR-3 decision 8); with KAMA_BASE, `kama-base-stack` is the base's, which
                                     before 0.9.1090 kept a thread per chunk: what `parallel_for` cost before the pool. An arm whose
                                     toolchain is missing is left out with a line saying so.

Each round runs every arm on every config as a fresh process, in an order rotated by the round, so drift lands on every arm
alike. The child's user + system CPU comes from the OS, whatever language it is in: `extra` in the table is CPU beyond the one
core the frame's caller spins on, which is what a pool burns to stay fast.

Runs natively on macOS (kama, the C pool, Rayon), on Windows under msys2 (every arm, with UCRT64's rust and go; the CPU there is
the child's GetProcessTimes), and in the bench image for OpenMP and Go too (`bench/run jobs`).
"""
import os
import shutil
import subprocess
import sys
import tempfile
import time

try:
    import resource
except ImportError:  # Windows: no rusage, so a child's CPU comes from its process handle instead (`child_cpu`)
    resource = None
    import ctypes
    from ctypes import wintypes


def child_cpu(p):
    """A finished child's user + kernel CPU, from the handle Popen still holds, which keeps its times readable (Windows)."""
    t = [wintypes.FILETIME() for _ in range(4)]   # creation, exit, kernel, user
    if not ctypes.windll.kernel32.GetProcessTimes(wintypes.HANDLE(int(p._handle)), *[ctypes.byref(x) for x in t]):
        return ""
    return f"{sum(x.dwHighDateTime << 32 | x.dwLowDateTime for x in t[2:]) / 1e7:.4f}"   # 100 ns ticks

here = os.path.dirname(os.path.abspath(__file__))
root = os.path.dirname(os.path.dirname(here))
out = sys.argv[1]
rounds = int(sys.argv[2]) if len(sys.argv) > 2 else 7
RUN_LIMIT_S = 120   # the longest arm takes a few seconds; a run this long is hung
tmp = tempfile.mkdtemp()
kama = subprocess.check_output(["sh", "-c", f'ROOT="{root}"; . "$ROOT/tools/kama-bin.sh"; printf %s "$KAMA"'], text=True)
ncpu = os.cpu_count() or 1
exe = ".exe" if sys.platform == "win32" else ""   # cargo writes it, and go and the launch need it; cc and kama add their own

# arm -> (binary, extra environment)
arms = {}
subprocess.check_call([kama, "build", f"{here}/jobs.kama", "-o", f"{tmp}/kama", "--release"], stdout=subprocess.DEVNULL)
arms["kama"] = ("kama", {})
arms["kama-stack"] = ("kama", {"BENCH_STACK": "1"})
arms["kama-job"] = ("kama", {"BENCH_FORM": "job"})   # `spawn job`: three jobs in a scope, and nested's fork
arms["kama-job-stack"] = ("kama", {"BENCH_FORM": "job", "BENCH_STACK": "1"})
if os.environ.get("KAMA_BASE"):   # the same loop built by another compiler, for an A/B of a change to the pool: arm `kama-base`
    # KAMA_BASE_JOBS: the base's own jobs.kama, when this one uses a form the base compiler predates
    subprocess.check_call([os.environ["KAMA_BASE"], "build", os.environ.get("KAMA_BASE_JOBS", f"{here}/jobs.kama"), "-o", f"{tmp}/kama-base", "--release"],
                          stdout=subprocess.DEVNULL)
    arms["kama-base"] = ("kama-base", {})
    # Its loop stating `stack:`. A jobs.kama before 0.9.1090 read the knob as BENCH_THREAD, so the arm sets both.
    arms["kama-base-stack"] = ("kama-base", {"BENCH_STACK": "1", "BENCH_THREAD": "1"})

libs = ["-lpthread"] + (["-lsynchronization"] if sys.platform in ("win32", "msys", "cygwin") else [])
# The prototype is built by the C compiler kama builds with, clang, so the two compare as code and not as compilers: gcc turns
# one of fib's two recursive calls into a loop, and the gcc-built prototype took the nested shape in 3.4 ms on Linux arm64
# against 6.1 for the same C built by clang, which is what kama's 6.1 was.
cc = "clang" if shutil.which("clang") else "cc"
subprocess.check_call([cc, "-O3", "-DNDEBUG", f"{here}/pool.c", "-o", f"{tmp}/pool"] + libs)
for name, env in {
    "pool-sleep": {"POOL_SPIN_NS": "0"},
    "pool-50us": {"POOL_SPIN_NS": "50000"},
    "pool-2ms": {"POOL_SPIN_NS": "2000000"},
    "pool-any": {"POOL_SPIN_NS": "50000", "POOL_HELP": "any"},
    "pool-chain": {"POOL_SPIN_NS": "50000", "POOL_WAKE": "chain"},
    "pool-all": {"POOL_SPIN_NS": "50000", "POOL_WAKE": "all"},
    "pool-one": {"POOL_SPIN_NS": "50000", "POOL_WAKE": "one"},
    "pool-tree": {"POOL_SPIN_NS": "50000", "POOL_WAKE": "tree"},   # kama's wake until 0.9.898
    # KR-363's options, each with the nested shape started on the caller, as kama starts it: `pool-caller` is the rule as ruled
    # (D), `pool-A` takes any work at a wait inside its own chunk, `pool-Atree` only work its own hand-outs led to (A′), and the
    # `pool-C*` arms keep the threads working at the cores (C as filed, and every caller counted until it leaves).
    "pool-caller": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller"},
    "pool-A": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "nested"},
    "pool-Atree": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "tree"},
    "pool-Crun": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_STEP": "run"},
    "pool-Ccaller": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_STEP": "caller"},
    # Every thread waiting inside a chunk takes only work its own tree led to, a worker too: `0.9.904`'s fix, with A′.
    "pool-Iso": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "isolate"},
    "pool-IsoAll": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "isolate-all"},   # and the caller's top-level wait
    # As pool-Iso, and a waiting worker also takes another tree's work if it never waits in the OS.
    # Only a waiting worker is isolated; the caller waits, as decision 6 has it.
    "pool-IsoW": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "isolate-workers"},
    "pool-IsoWP": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "isolate-workers", "POOL_EXEMPT": "parks"},
    "pool-IsoParks": {"POOL_SPIN_NS": "50000", "BENCH_ROOT": "caller", "POOL_HELP": "isolate-parks"},
    "pool-smaller": {"POOL_SPIN_NS": "50000", "BENCH_POOL": str(max(ncpu - 1, 1))},   # what C aims at with two callers
}.items():
    arms[name] = ("pool", env)

if shutil.which("cargo"):
    target = f"{tmp}/cargo"
    env = dict(os.environ, CARGO_TARGET_DIR=target)
    if subprocess.call(["cargo", "build", "--release", "--offline", "-q"], cwd=f"{here}/rust", env=env, stderr=subprocess.DEVNULL):
        subprocess.check_call(["cargo", "build", "--release", "-q"], cwd=f"{here}/rust", env=env)
    shutil.copy(f"{target}/release/jobs{exe}", f"{tmp}/rayon{exe}")
    for how in ("outside", "inside", "scope", "join"):
        arms[f"rayon-{how}"] = ("rayon", {"BENCH_RAYON": how})
else:
    print("run.py: no Rayon arm (no cargo here)", file=sys.stderr)

if subprocess.call(["sh", "-c", f"echo 'int main(void){{return 0;}}' | gcc -x c -fopenmp - -o {tmp}/probe 2>/dev/null"]) == 0:
    subprocess.check_call(["gcc", "-O3", "-fopenmp", f"{here}/omp.c", "-o", f"{tmp}/omp"])
    arms["omp"] = ("omp", {})
    arms["omp-task"] = ("omp", {"BENCH_OMP": "task"})
else:
    print("run.py: no OpenMP arm (no gcc -fopenmp here)", file=sys.stderr)

if shutil.which("go"):
    subprocess.check_call(["go", "build", "-o", f"{tmp}/go{exe}", "."], cwd=f"{here}/go")
    arms["go"] = ("go", {})
else:
    print("run.py: no Go arm (no go here)", file=sys.stderr)

# The nested shape needs a form that forks inside a fork, which only these have. A stated stack is not measured there.
taskOnly = {"kama-job", "kama-job-stack", "rayon-join", "omp-task"}   # written as tasks, three of them: no other shape has a k they mean
nestable = {"kama", "kama-base", "kama-job", "pool-sleep", "pool-50us", "pool-tree", "pool-2ms", "pool-any", "rayon-outside", "pool-caller", "pool-A",
            "pool-Atree", "pool-Crun", "pool-Ccaller", "pool-Iso",
            "pool-IsoAll", "pool-IsoParks", "pool-IsoW", "pool-IsoWP"}
default = ["kama", "kama#2", "kama-job", "kama-job#2", "kama-stack", "kama-job-stack", "pool-sleep", "pool-50us", "pool-tree", "pool-2ms", "rayon-outside", "rayon-inside",
           "rayon-scope", "rayon-join", "omp", "omp-task", "go"]
slots = []
for s in os.environ.get("SLOTS", " ".join(default)).split():
    if s.split("#")[0] in arms:
        slots.append(s)
    elif "SLOTS" in os.environ:
        print(f"run.py: no {s} here", file=sys.stderr)

shapes = os.environ.get("SHAPES", "tight frame phase-100us phase-1ms tasks-100us tasks-1ms nested nested-serial long two blocked").split()
workers = [int(w) for w in os.environ.get("WORKERS", "1 2 4 10 16").split()]
# Rounds per element for a phase of that size at k=1 on the M4's performance cores: `ROUNDS_100US` and `ROUNDS_1MS` recalibrate
# for another machine. 1,024 elements, as the tight shape has.
phase_rounds = {"phase-100us": int(os.environ.get("ROUNDS_100US", "70")), "phase-1ms": int(os.environ.get("ROUNDS_1MS", "750"))}
rounds_1s = int(os.environ.get("ROUNDS_1S", "750000"))
# (BENCH_SHAPE, k, calls, elements, rounds, label, more environment)
configs = []
for shape in shapes:
    if shape == "nested":
        configs.append(("nested", ncpu, 7, 36, 0, "nested", {}))   # 7 runs of fib(36), forking down to fib(10)
        continue
    if shape == "nested-serial":   # the same fib(36) with no fork: each arm's own leaf, which `nested` is read against
        configs.append(("nested", ncpu, 3, 36, 0, "nested-serial", {"BENCH_LEAF": "99"}))
        continue
    if shape == "nested-two":   # two callers each running fib(34) 20 times at once: what isolation costs: pool.c only
        configs.append(("nested", ncpu, 20, 34, 0, "nested-two", {"BENCH_CALLERS": "2"}))
        continue
    if shape == "nested-blocked":   # 40 runs of fib(34) beside a caller whose two chunks at a time sleep BLOCK_MS: pool.c only
        more = {"BENCH_BLOCKERS": "2", "BENCH_BLOCK_MS": os.environ.get("BLOCK_MS", "2")}
        configs.append(("nested", ncpu, 40, 34, 0, "nested-blocked", more))
        continue
    if shape in ("tasks-100us", "tasks-1ms"):
        configs.append(("frame", 3, 720, 1024, phase_rounds[shape.replace("tasks", "phase")], shape, {}))
        continue
    for w in workers:
        if shape in phase_rounds:
            configs.append(("frame", w, 720, 1024, phase_rounds[shape], shape, {}))
        elif shape == "long":
            configs.append(("tight", w, 3, 1024, rounds_1s, shape, {}))
        elif shape == "two":
            configs.append(("frame", w, 720, 1024, phase_rounds["phase-100us"], shape, {"BENCH_CALLERS": "2"}))
        elif shape == "blocked":
            more = {"BENCH_BLOCKERS": str(ncpu), "BENCH_BLOCK_MS": os.environ.get("BLOCK_MS", "2")}
            configs.append(("frame", w, 720, 1024, phase_rounds["phase-100us"], shape, more))
        else:
            configs.append((shape, w, 2000 if shape == "tight" else 720, 1024, 0, shape, {}))

def run(slot, config):
    shape, w, calls, elems, work, label, more = config
    arm = slot.split("#")[0]
    binary, extra = arms[arm]
    env = dict(os.environ, BENCH_SHAPE=shape, BENCH_WORKERS=str(w), BENCH_POOL=str(ncpu), BENCH_CALLS=str(calls), BENCH_ELEMS=str(elems), BENCH_ROUNDS=str(work))
    env.update(extra)
    env.update(more)
    before = resource.getrusage(resource.RUSAGE_CHILDREN) if resource else None
    t0 = time.perf_counter()
    p = subprocess.Popen([f"{tmp}/{binary}"], env=env, stdout=subprocess.PIPE, text=True)
    try:
        row = p.communicate(timeout=RUN_LIMIT_S)[0].strip()
    except subprocess.TimeoutExpired:   # a hung arm costs one row, not the night: it is killed, said, and the round goes on
        p.kill()
        try:
            p.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            pass
        print(f"run.py: {slot} {label} k={w} passed {RUN_LIMIT_S} s and was killed; no row", file=sys.stderr)
        return None
    wall = time.perf_counter() - t0
    if p.returncode:
        raise subprocess.CalledProcessError(p.returncode, p.args)
    cpu = ""
    if resource:
        after = resource.getrusage(resource.RUSAGE_CHILDREN)
        cpu = f"{(after.ru_utime + after.ru_stime) - (before.ru_utime + before.ru_stime):.4f}"
    elif sys.platform == "win32":
        cpu = child_cpu(p)
    return f"{label}\t{row.split(chr(9), 1)[1]}\t{wall:.4f}\t{cpu}"

with open(out, "w") as f:
    f.write("round\tslot\tshape\tworkers\tcalls\telems\ttotal_ns\tp50_ns\tp99_ns\tcheck\twall_s\tcpu_s\n")
    for r in range(1, rounds + 1):
        for config in configs:
            k = (r - 1) % len(slots)
            for slot in slots[k:] + slots[:k]:
                if config[0] == "nested" and slot.split("#")[0] not in nestable:
                    continue
                if slot.split("#")[0] in taskOnly and config[0] != "nested" and not config[5].startswith("tasks-"):
                    continue
                if config[5] in ("nested-blocked", "nested-two") and not slot.startswith("pool"):
                    continue
                # libgomp on Windows deadlocks in `blocked`: omp.exe hung with its blocker thread, for 7 hours, 2026-11-14
                if config[5] == "blocked" and slot == "omp" and sys.platform == "win32":
                    continue
                row = run(slot, config)
                if row:
                    f.write(f"{r}\t{slot}\t{row}\n")
                    f.flush()
        print(f"round {r}/{rounds} done", file=sys.stderr)
shutil.rmtree(tmp)
