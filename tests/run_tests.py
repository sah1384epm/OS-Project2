import ctypes, os, random, re, shutil, subprocess, sys, tempfile, traceback

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BIN = os.path.join(ROOT, "os_project2")
SHIM = os.path.join(ROOT, "build", "forkshim.so")
TIMEOUT = 120
FAILS = []

try:
    ctypes.CDLL(None).prctl(36, 1, 0, 0, 0)
except Exception:
    pass

TOKEN = re.compile(r'^[+-]?([0-9]+(\.[0-9]*)?|\.[0-9]+)([eE][+-]?[0-9]+)?$')

def ref_row(x, W):
    n = len(x)
    mask = [0] * n
    if n >= 50:
        s = sorted(x)
        L, U = s[(n - 1) // 50], s[(49 * (n - 1) + 49) // 50]
        mask = [1 if (v < L or v > U) else 0 for v in x]
    a, b = min(x), max(x)
    y = [0.0 if a == b else (v - a) / (b - a) for v in x]
    chunks = []
    for j in range(n // W):
        v = y[j * W:(j + 1) * W]
        m = mask[j * W:(j + 1) * W]
        out = []
        for i in range(W):
            if not m[i]:
                out.append(v[i]); continue
            l = next((k for k in range(i - 1, -1, -1) if not m[k]), None)
            r = next((k for k in range(i + 1, W) if not m[k]), None)
            if l is not None and r is not None: out.append((v[l] + v[r]) / 2)
            elif l is not None: out.append(v[l])
            elif r is not None: out.append(v[r])
            else: out.append(0.0)
        chunks.append(out)
    return chunks

def reference(text, W):
    res = []
    for line in text.split("\n"):
        toks = line.split()
        if toks:
            res.append(ref_row([float(t) for t in toks], W))
    return res

def compare(actual, rows):
    lines = actual.split("\n")
    assert lines and lines[-1] == "", "output must end with newline"
    lines.pop()
    it = iter(lines)
    for seq, chunks in enumerate(rows):
        assert next(it, None) == f"ROW {seq} {len(chunks)}", f"bad ROW record for row {seq}"
        for j, c in enumerate(chunks):
            f = next(it, "").split(" ")
            assert f[0] == "CHUNK" and f[1] == str(j), f"bad CHUNK header row {seq} chunk {j}"
            assert len(f) - 2 == len(c), f"wrong value count row {seq} chunk {j}"
            for tok, want in zip(f[2:], c):
                assert re.fullmatch(r"-?\d+\.\d{6}", tok), f"bad number format {tok!r}"
                assert abs(float(tok) - want) <= 1e-6, f"value {tok} != {want}"
    assert next(it, None) is None, "extra records in output"

def children_leaked():
    me, out = os.getpid(), []
    for d in os.listdir("/proc"):
        if d.isdigit():
            try:
                with open(f"/proc/{d}/stat") as f:
                    rest = f.read().rsplit(")", 1)[1].split()
                if int(rest[1]) == me:
                    out.append(int(d))
            except (OSError, IndexError):
                pass
    return out

def run(args, cwd, env=None, timeout=TIMEOUT, popen_env=None):
    e = dict(os.environ)
    if env: e.update(env)
    p = subprocess.Popen([BIN] + args, cwd=cwd, env=e, stdout=subprocess.PIPE,
                         stderr=subprocess.PIPE, text=True)
    if popen_env is not None:
        pass
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        p.kill(); p.communicate()
        raise AssertionError(f"TIMEOUT (hang) for args {args}")
    leaked = children_leaked()
    for pid in leaked:
        try: os.kill(pid, 9); os.waitpid(pid, 0)
        except OSError: pass
    assert not leaked, f"leaked/zombie child processes: {leaked}"
    return p.returncode, out, err

def run_shim(args, cwd, env, timeout=TIMEOUT):
    launcher = ("import os,sys; os.environ['FORKSHIM_MAIN_PID']=str(os.getpid()); "
                "os.execv(sys.argv[1], sys.argv[1:])")
    e = dict(os.environ); e.update(env); e["LD_PRELOAD"] = SHIM
    p = subprocess.Popen([sys.executable, "-c", launcher, BIN] + args, cwd=cwd, env=e,
                         stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        out, err = p.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        p.kill(); p.communicate()
        raise AssertionError(f"TIMEOUT (hang) with shim, args {args}")
    leaked = children_leaked()
    for pid in leaked:
        try: os.kill(pid, 9); os.waitpid(pid, 0)
        except OSError: pass
    assert not leaked, f"leaked/zombie child processes: {leaked}"
    return p.returncode, out, err, p.pid

class Env:
    def __enter__(self):
        self.d = tempfile.mkdtemp(prefix="os2test_")
        return self
    def __exit__(self, *a):
        shutil.rmtree(self.d, ignore_errors=True)
    def write(self, name, text):
        p = os.path.join(self.d, name)
        with open(p, "w") as f: f.write(text)
        return p
    def out(self):
        with open(os.path.join(self.d, "output.txt")) as f: return f.read()
    def exists(self, name): return os.path.exists(os.path.join(self.d, name))
    def leftovers(self): return [n for n in os.listdir(self.d) if "tmp" in n]

def fmt(rows, rnd=None):
    return "\n".join(" ".join(repr(v) if isinstance(v, float) else str(v) for v in r) for r in rows) + "\n"

def e2e(text, W, C=None, env=None):
    with Env() as e:
        e.write("in.txt", text)
        args = ["in.txt", str(W)] + ([str(C)] if C else [])
        rc, _, err = run(args, e.d, env)
        assert rc == 0, f"exit {rc}: {err}"
        compare(e.out(), reference(text, W))
        assert not e.leftovers(), "temp file left behind"

def rand_row(n, rng, lo=-50, hi=50):
    return " ".join(f"{rng.uniform(lo, hi):.4f}" for _ in range(n))

def must_fail(text, needle=None, args=None, name="in.txt"):
    with Env() as e:
        e.write("output.txt", "OLD\n")
        e.write("in.txt", text)
        rc, _, err = run(args or [name, "4", "2"], e.d)
        assert rc != 0, "expected non-zero exit"
        assert e.out() == "OLD\n", "previous output.txt was modified"
        assert not e.leftovers(), "temp file left behind"
        if needle: assert re.search(needle, err), f"stderr lacks {needle!r}: {err!r}"

def t1_valid_invalid():
    for txt in ["", "\n\n", "  \t \n\n   \n"]:
        with Env() as e:
            e.write("in.txt", txt)
            rc, _, err = run(["in.txt", "4"], e.d)
            assert rc == 0 and e.out() == "", err
    e2e("1 2 3\n\n   \n5 5 5 5 5 5 5 5\n", 4, 2)
    e2e("1 2 3 4\n-0.5\t1.2e-3  .5 5. +7 -1E2 1e0\n", 2)
    e2e("1 2 3 4 5 6", 2)
    for bad in ["abc", "1 NaN", "Infinity 1", "x10", "10x", "1e", "--1", "1,5", "0x10",
                "1e101", "-1e101", "1e400", "1e-400", "1.2.3", "+", "."]:
        must_fail(f"1 2\n3 {bad} 4\n", r"line 2\b")
    must_fail("1 2\n\n\n  \n1 zz\n", r"line 5\b")
    must_fail(" ".join(["1"] * 100001) + "\n", r"line 1\b")
    e2e(" ".join(["2"] * 100000) + "\n", 44100)
    e2e("1e100 -1e100 0\n", 2)
    for args in [[], ["in.txt", "4", "2", "9"], ["in.txt", "1"], ["in.txt", "44101"], ["in.txt", "abc"],
                 ["in.txt", "0"], ["in.txt", "-5"], ["in.txt", "4.0"], ["in.txt", "4", "0"],
                 ["in.txt", "4", "5"], ["in.txt", "4", " 3"], ["in.txt", "+4"], ["in.txt", "4", "x"],
                 [""], ["missing_file.txt"], ["."]]:
        with Env() as e:
            e.write("in.txt", "1 2 3 4\n")
            rc, _, _ = run(args, e.d)
            assert rc != 0, f"args {args} should fail"
            assert not e.exists("output.txt")
    with Env() as e:
        e.write("in.txt", "1 2 3 4\n")
        assert run(["in.txt", "2"], e.d)[0] == 0
    with Env() as e:
        e.write("my data.dat", "1 2 3 4\n")
        assert run(["my data.dat", "2"], e.d)[0] == 0
        sub = os.path.join(e.d, "sub"); os.mkdir(sub)
        shutil.move(os.path.join(e.d, "my data.dat"), sub)
        assert run([os.path.join(sub, "my data.dat"), "2"], e.d)[0] == 0

def t2_outliers():
    rng = random.Random(2)
    for n in (1, 49, 50, 51, 100, 101, 149, 150, 1000):
        e2e(rand_row(n, rng) + "\n", 8, 3)
    e2e(" ".join(str(i) for i in range(100)) + "\n", 100, 1)
    e2e(" ".join(str(i) for i in range(50)) + "\n", 10, 4)
    e2e(" ".join(["7"] * 120) + "\n", 20)
    e2e(" ".join(["1", "2", "3"] * 40) + "\n", 6)
    e2e(" ".join(str(v) for v in [500] + list(range(1, 99)) + [-500]) + "\n", 20, 4)

def t3_normalization():
    e2e("5 5 5 5 5\n", 2)
    e2e("-3 -2 -1 0 1 2 3 4\n", 4)
    e2e("-10 -20 -30 -40\n", 2)
    e2e("1 2 3 4 100\n", 2)
    e2e("0 1 2 3 -100\n", 4)
    rng = random.Random(3)
    row = [rng.uniform(0, 1) for _ in range(100)]; row[3] = 1000; row[7] = -1000
    e2e(" ".join(map(repr, row)) + "\n", 10)
    e2e("1e100 -1e100 3 4\n", 2)

def t4_window_bounds():
    for W in (2, 8):
        for n in (1, W - 1, W, W + 1, 2 * W - 1, 2 * W, 2 * W + 1, 3 * W):
            if n >= 1:
                e2e(" ".join(str(i * i % 17) for i in range(n)) + "\n", W, 2)
    with Env() as e:
        e.write("in.txt", "1 2 3\n4 5\n")
        log = os.path.join(e.d, "log")
        rc, _, err, _ = run_shim(["in.txt", "8", "4"], e.d, {"FORKSHIM_LOG": log})
        assert rc == 0 and e.out() == "ROW 0 0\nROW 1 0\n", e.out()
        assert open(log).read().count("F ") == 3, "workers created for K=0"
    e2e("1 2 3\n" + " ".join(map(str, range(20))) + "\n7\n", 8, 2)

def t5_correction():
    row = [5.0] * 100
    for i in (0, 1, 2, 99):
        row[i] = 1000.0 + i
    e2e(" ".join(map(repr, row)) + "\n", 100)
    row = [float(i % 10) for i in range(100)]; row[0] = -900.0; row[50] = 900.0
    e2e(" ".join(map(repr, row)) + "\n", 50, 2)
    rng = random.Random(5)
    e2e("\n".join(" ".join(f"{rng.choice([0, 0, 0, 1, 1000, -1000]) + rng.random():.3f}" for _ in range(300))
                  for _ in range(4)) + "\n", 30, 4)

def analyse(log, main_pid):
    forks, waits = {}, {}
    order = []
    for line in open(log):
        k, a, b = line.split()
        order.append((k, int(a), int(b)))
        (forks if k == "F" else waits).setdefault(int(a), []).append(int(b))
    maxout = {}
    cur = {}
    for k, a, b in order:
        cur[a] = cur.get(a, 0) + (1 if k == "F" else -1)
        maxout[a] = max(maxout.get(a, 0), cur[a])
    return forks, waits, maxout

def t6_workers():
    rng = random.Random(6)
    rows = [rand_row(n, rng, 0, 1) for n in (50, 3, 64, 70, 8)]
    text = "\n".join(rows) + "\n"
    for C in (1, 2, 3, 4):
        with Env() as e:
            e.write("in.txt", text)
            log = os.path.join(e.d, "log")
            rc, _, err, mpid = run_shim(["in.txt", "4", str(C)], e.d, {"FORKSHIM_LOG": log})
            assert rc == 0, err
            compare(e.out(), reference(text, 4))
            forks, waits, maxout = analyse(log, mpid)
            K = sum(len(r.split()) // 4 for r in rows)
            assert len(forks[mpid]) == 3, "main must fork exactly 3 stages"
            others = [p for p in forks if p != mpid]
            assert len(others) == 1, "only Stage 3 may fork workers"
            s3 = others[0]
            assert s3 in forks[mpid]
            assert len(forks[s3]) == K, f"expected exactly {K} workers, got {len(forks[s3])}"
            assert sorted(waits[s3]) == sorted(forks[s3]), "every worker must be waited exactly once"
            assert maxout[s3] <= C, f"more than C={C} unreaped workers ({maxout[s3]})"
            assert maxout[s3] == min(C, 16), f"workers not run in parallel (max outstanding {maxout[s3]})"
    with Env() as e:
        e.write("in.txt", text)
        rc, _, err, _ = run_shim(["in.txt", "4", "4"], e.d, {"FORKSHIM_JITTER_US": "20000"})
        assert rc == 0, err
        compare(e.out(), reference(text, 4))

def t7_large():
    rng = random.Random(7)
    text = "\n".join(rand_row(n, rng, -1e6, 1e6) for n in (100000, 99999, 88200, 44101)) + "\n"
    for W, C in ((44100, 4), (44100, 1), (10000, 2), (50000 // 3, 3)):
        e2e(text, W, C)
    e2e(" ".join(["0.5"] * 100000) + "\n", 44100)

def t8_failures():
    must_fail("1 2 3\n4 x 6\n", r"line 2\b")
    must_fail("", None, ["does_not_exist.txt", "4"])
    must_fail("1 2 3\n", None, ["."])
    for stage in (1, 2, 3):
        with Env() as e:
            e.write("output.txt", "OLD\n")
            e.write("in.txt", "\n".join(" ".join(str(i % 13) for i in range(200)) for _ in range(50)) + "\n")
            rc, _, err, _ = run_shim(["in.txt", "10", "3"], e.d, {"FORKSHIM_FAIL_STAGE": str(stage)})
            assert rc != 0, f"stage {stage} death must fail the run"
            assert e.out() == "OLD\n" and not e.leftovers()
    for n in (1, 2, 5):
        with Env() as e:
            e.write("output.txt", "OLD\n")
            e.write("in.txt", " ".join(str(i) for i in range(80)) + "\n")
            rc, _, err, _ = run_shim(["in.txt", "8", "4"], e.d, {"FORKSHIM_FAIL_WORKER": str(n)})
            assert rc != 0 and e.out() == "OLD\n" and not e.leftovers(), err
    with Env() as e:
        e.write("in.txt", "1 2 3 4\n")
        os.mkdir(os.path.join(e.d, "output.txt"))
        rc, _, _ = run(["in.txt", "2"], e.d)
        assert rc != 0 and not e.leftovers()
    with Env() as e:
        e.write("output.txt", "OLD\n"); e.write("in.txt", "1 2\n")
        assert run(["in.txt", "2"], e.d)[0] == 0 and e.out().startswith("ROW 0 1")

def sample_file():
    p = os.path.join(ROOT, "tests", "sample_input.txt")
    return p if os.path.exists(p) else None

def t9_sample():
    p = sample_file()
    if not p:
        return
    text = open(p).read()
    with Env() as e:
        e.write("in.txt", text)
        rc, _, err = run(["in.txt"], e.d)
        assert rc == 0, err
        compare(e.out(), reference(text, 44100))

def t10_experiments():
    for name in ("exp1_fork_memory", "exp2_lost_eof", "exp3_big_pipe"):
        r = subprocess.run([os.path.join(ROOT, "build", name)], capture_output=True, text=True, timeout=30)
        assert r.returncode == 0, name

TESTS = [t1_valid_invalid, t2_outliers, t3_normalization, t4_window_bounds, t5_correction,
         t6_workers, t7_large, t8_failures, t9_sample, t10_experiments]

if __name__ == "__main__":
    if not os.path.exists(BIN):
        print("os_project2 not built (run make)"); sys.exit(1)
    for t in TESTS:
        try:
            t()
            print(f"PASS {t.__name__}")
        except Exception:
            FAILS.append(t.__name__)
            print(f"FAIL {t.__name__}")
            traceback.print_exc()
    if FAILS:
        print("FAILED:", ", ".join(FAILS)); sys.exit(1)
    print("all end-to-end tests passed")
