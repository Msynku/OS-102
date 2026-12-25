"""Run actual scheduler code on the host; requires clang or gcc."""
from pathlib import Path
import shutil, subprocess, tempfile
import sys
r = Path(__file__).resolve().parents[1]
cc = shutil.which("clang") or shutil.which("gcc")
if not cc: raise SystemExit("Install clang or gcc first")
with tempfile.TemporaryDirectory() as d:
    out = Path(d) / "scheduler_test.exe"
    inc = ["libs", "kern/process", "kern/trap", "kern/mm", "kern/sync", "kern/debug", "kern/schedule"]
    cmd = [cc, "-D__riscv_xlen=64", "-fno-builtin"] + ["-I"+str(r/p) for p in inc]
    test = "tests/challenge_bench.c" if "--challenge" in sys.argv else "tests/scheduler_host.c"
    cmd += [str(r/p) for p in [test, "kern/schedule/default_sched.c", "kern/schedule/default_sched_stride.c", "kern/schedule/challenge_sched.c"]]
    subprocess.run(cmd + ["-o", str(out)], check=True)
    subprocess.run([str(out)], check=True)
