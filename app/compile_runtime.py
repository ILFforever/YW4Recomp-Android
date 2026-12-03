"""Compiles the runtime's C/C++ files for app/build.sh, 8 at a time, rebuilding by content instead of date.

Each object keeps <object>.hash: a hash of its source, of every runtime header and of the compile command. Redoing
work/src (app/prepare-src.sh re-applies the patches, so every file gets a new date) then recompiles only what really
changed. One Python process does all the hashing: on Windows, Git Bash is slow at starting the ~200 small processes a
shell loop needs (about a minute for nothing).

    python compile_runtime.py <obj dir> <runtime dir> <app src dir> <cc> --target ... --cflags ... --inc ... -- <sources>
"""
import hashlib
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def split_args(argv):
    groups, key = {"target": [], "cflags": [], "inc": [], "src": []}, None
    for a in argv:
        if a in ("--target", "--cflags", "--inc"):
            key = a[2:]
        elif a == "--":
            key = "src"
        else:
            groups[key].append(a)
    return groups


def main():
    obj, runtime, appsrc, cc = (Path(sys.argv[1]), Path(sys.argv[2]), Path(sys.argv[3]), sys.argv[4])
    g = split_args(sys.argv[5:])
    h = hashlib.sha1()
    for p in sorted(list((runtime / "include").glob("*.h")) + list((runtime / "src").glob("*.h")) +
                    list(appsrc.glob("*.h"))):
        h.update(p.name.encode())
        h.update(p.read_bytes())
    h.update(" ".join([cc] + g["target"] + g["cflags"] + g["inc"]).encode())
    headers = h.hexdigest()

    def one(src):
        src = Path(src)
        name = src.stem
        o = obj / f"{name}.o"
        want = headers + " " + hashlib.sha1(src.read_bytes()).hexdigest()
        stamp = Path(str(o) + ".hash")
        if o.exists() and stamp.exists() and stamp.read_text().strip() == want:
            return None
        if src.suffix == ".cpp":  # as recomp.build: no exceptions or RTTI, so no C++ runtime library
            cmd = [cc] + g["target"] + ["-x", "c++", "-c", "-std=c++17", "-O2", "-ffp-contract=off", "-Wall",
                                        "-fno-exceptions", "-fno-rtti", "-fPIC"] + g["inc"] + [str(src), "-o", str(o)]
        else:
            extra = ["-Dmain=yw4_main"] if name == "main" else []
            cmd = [cc] + g["target"] + ["-c"] + g["cflags"] + extra + g["inc"] + [str(src), "-o", str(o)]
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode:
            return (name, r.stderr)
        stamp.write_text(want)
        if r.stderr.strip():
            sys.stderr.write(r.stderr)
        return (name, None)

    with ThreadPoolExecutor(8) as ex:
        results = [r for r in ex.map(one, g["src"]) if r]
    failed = [(n, e) for n, e in results if e]
    for n, e in failed:
        sys.stderr.write(f"FAILED {n}\n{e}\n")
    print(f"runtime: {len(results) - len(failed)} file(s) compiled")
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
