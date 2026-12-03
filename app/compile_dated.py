"""Compiles many C files for app/build.sh, N at a time, each only when its object is missing or older than its source
(the game code and musl: no shared headers that change). One Python process for the date checks: on Windows, a shell
loop starting a process per file spent minutes on the game's 742 files even when nothing had changed.

    python compile_dated.py <jobs> <obj dir> <command ... {src} ... {o}> -- <sources or glob:<pattern>>
"""
import os
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def main():
    jobs, obj = int(sys.argv[1]), Path(sys.argv[2])
    rest = sys.argv[3:]
    cut = rest.index("--")
    template, sources = rest[:cut], []
    for a in rest[cut + 1:]:  # "glob:<pattern>" is expanded here (742 paths are too long for a Windows command line)
        sources += sorted(str(p) for p in Path(a[5:]).parent.glob(Path(a[5:]).name)) if a.startswith("glob:") else [a]

    def one(src):
        o = obj / (Path(src).stem + ".o")
        if o.exists() and os.path.getmtime(o) >= os.path.getmtime(src):
            return None
        cmd = [a.replace("{src}", src).replace("{o}", str(o)) for a in template]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            return (src, r.stderr)
        return (src, None)

    with ThreadPoolExecutor(jobs) as ex:
        results = [r for r in ex.map(one, sources) if r]
    failed = [(s, e) for s, e in results if e]
    for s, e in failed:
        sys.stderr.write(f"FAILED {s}\n{e}\n")
    print(f"{len(results) - len(failed)} file(s) compiled")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
