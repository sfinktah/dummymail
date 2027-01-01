"""Build the current source tree in disposable Linux directories."""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def snapshot(destination):
    # Ignore existing objects, binaries and local configuration. Windows
    # checkouts can contain CRLF even in scripts and Makefile recipes.
    for pattern in ("Makefile", "*.c", "*.h", "*.asm", "tests/*.c", "tests/*.h",
                    "tests/*.py", "tests/*.sh"):
        for source in ROOT.glob(pattern):
            target = destination / source.relative_to(ROOT)
            target.parent.mkdir(exist_ok=True)
            target.write_bytes(source.read_bytes().replace(b"\r\n", b"\n"))


def run_stage(stage, flags, *targets):
    with tempfile.TemporaryDirectory(prefix="dummymail-", dir="/tmp") as tmp:
        snapshot(Path(tmp))
        env = os.environ.copy()
        env["VENDOR_2TON"] = str(ROOT / "vendor" / "2ton")
        for name in ("MAKEFLAGS", "MAKEFILES", "PYTHONOPTIMIZE", "DEFS", "CPPFLAGS"):
            env.pop(name, None)
        if stage == "sanitized":
            env["ASAN_OPTIONS"] = "detect_stack_use_after_return=0:detect_leaks=1"
            env["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"

        def run(*args):
            print("+", *args, flush=True)
            subprocess.run(["timeout", "-k", "5s", "180s", *args],
                           cwd=tmp, env=env, check=True)

        run("make", "-s", "-j2", *flags, *targets)
        standard = ["python3", "-I", "tests/smtp_loopback.py", "./dummymail", "--standard"]
        if stage == "normal":
            run(*standard)
        elif stage == "privileged":
            run(".test-build/test_session")
            run(*standard)
            run("unshare", "--mount", "--propagation", "private",
                *standard, "--system-spool")
        elif stage == "rbl":
            run(".test-build/test_rbl")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", choices=("normal", "sanitized", "rbl", "privileged"))
    stage = parser.parse_args().stage
    if (os.geteuid() == 0) != (stage == "privileged"):
        parser.error("Run only the privileged stage as root. Use a regular user for the rest.")
    if stage == "privileged":
        run_stage(stage, [], "all", ".test-build/test_session")
    elif stage == "rbl":
        # The standalone RBL test owns its own loopback DNS server.
        for mode in ("-fsigned-char", "-funsigned-char"):
            run_stage(stage, ["DEFS=-DRBL -DRBL_TIMEOUT_SECONDS=1", "CC_OPT=" + mode],
                      "all", ".test-build/test_rbl")
    else:
        flags = []
        if stage == "sanitized":
            flags = ["CC_OPT=-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined",
                     "LDFLAGS=-no-pie -fsanitize=address,undefined"]
        run_stage(stage, flags, "all", "sample", "test")
    print(f"Passed {stage}", flush=True)


if __name__ == "__main__":
    main()
