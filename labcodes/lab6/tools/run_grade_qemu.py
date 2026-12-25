"""Bounded QEMU runner for Lab6 grading; no debugger dependency."""
import pathlib
import subprocess
import sys
import time


def run(qemu, output, timeout):
    output = pathlib.Path(output)
    output.write_bytes(b"")
    error = pathlib.Path(".qemu.err")
    args = [qemu, "-machine", "virt", "-nographic", "-bios", "default",
            "-device", "loader,file=bin/ucore.img,addr=0x80200000",
            "-serial", "file:" + str(output), "-monitor", "none", "-no-reboot"]
    proc = None
    success = False
    reason = "timeout before kernel completion"
    try:
        with error.open("wb") as err:
            proc = subprocess.Popen(args, stdout=err, stderr=subprocess.STDOUT)
            deadline = time.monotonic() + timeout
            while time.monotonic() < deadline:
                data = output.read_bytes()
                if b"init check memory pass." in data:
                    success = True
                    break
                if b"panic at" in data or b"kernel panic" in data:
                    reason = "kernel/user panic; see serial output"
                    break
                if proc.poll() is not None:
                    reason = "QEMU exited with status %s" % proc.returncode
                    break
                time.sleep(0.1)
    except OSError as exc:
        reason = str(exc)
    finally:
        if proc is not None and proc.poll() is None:
            proc.terminate()
            try:
                proc.wait(timeout=3)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait()
    if not success:
        print("[QEMU] " + reason, file=sys.stderr)
        print(error.read_text(errors="replace") if error.exists() else "", file=sys.stderr)
        print(output.read_text(errors="replace")[-12000:], file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(run(sys.argv[1], sys.argv[2], float(sys.argv[3])))
