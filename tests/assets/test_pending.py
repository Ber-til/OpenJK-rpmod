#!/usr/bin/env python3
"""Updates put in place as the game starts, cut short at every step.

    python3 tests/assets/test_pending.py <test_assets built for .../replace> [the same for .../replaceexe and .../replacepath]

mock_server.py has to be running. Works in a folder of its own, removed at the end.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor

BASE = os.path.realpath(tempfile.mkdtemp(prefix="assets-pending-"))
OLD = {"JEDI/old.pk3": b"old one", "base/old base.pk3": b"old base", "rpmod/RPMod-Client-Windows.pk3": b"old client",
       "rpmod/RPMod-Strings.pk3": b"old strings", "rpmod/cgamex86.dll": b"old cgame", "rpmod/uix86.dll": b"old ui",
       "base/assets0.pk3": b"the game's"}
failed = 0


def check(ok, what):
    global failed
    failed += not ok
    if not ok or not what.startswith("."):
        print("ok   " if ok else "FAIL ", what, flush=True)


def files(gd):
    out = {}
    for root, _, names in os.walk(gd):
        for n in names:
            p = os.path.join(root, n)
            with open(p, "rb") as f:
                out[os.path.relpath(p, gd).replace(os.sep, "/")] = f.read()
    return out


def left(state):
    return [n for n in state if ".updates" in n and not n.endswith("/lock")]


def make(name, content=OLD):
    gd = os.path.join(BASE, name)
    for n, data in content.items():
        os.makedirs(os.path.dirname(os.path.join(gd, n)), exist_ok=True)
        with open(os.path.join(gd, n), "wb") as f:
            f.write(data)
    return gd


def run(exe, *args):
    r = subprocess.run([exe, *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    return r.returncode, r.stdout.decode("utf-8", "replace")


def staged(exe, name):
    gd = make(name)
    code, said = run(exe, "get", gd, os.path.join(BASE, name + ".cache"), "all")
    return gd, said


def again(src, name):
    gd = os.path.join(BASE, name)
    shutil.rmtree(gd, ignore_errors=True)
    shutil.copytree(src, gd)
    return gd


def game(state):
    return {n: d for n, d in state.items() if ".updates" not in n}


def patch(path, old, new):
    with open(path, "rb") as f:
        data = f.read()
    assert old in data
    with open(path, "wb") as f:
        f.write(data.replace(old, new, 1))


def main():
    exe = sys.argv[1]
    src, said = staged(exe, "staged")
    print(said)
    check(said.count("STAGED") == 5 and "INSTALLED" not in said, "five kept for the next start, the Launcher's two left alone")
    check(game(files(src)) == OLD, "nothing the game has open was touched")
    code, listed = run(exe, "apply", again(src, "whole"))
    print(listed)
    new = files(os.path.join(BASE, "whole"))
    check(not left(new) and new["rpmod/cgamex86.dll"].startswith(b"new cgame") and new["rpmod/uix86.dll"].startswith(b"new ui")
          and new["rpmod/description.txt"] == b"RPMod new" and all(new[n] != OLD[n] for n in OLD if "assets0" not in n)
          and "rpmod/RPMod-Extra.pk3" in new and new["base/assets0.pk3"] == OLD["base/assets0.pk3"], "all in place, nothing left behind")
    new = game(new)

    def cut(step):
        """cut short there, then whole; and the start after that cut short as well, at each of its steps"""
        name = f"cut{step}"
        gd = again(src, name)
        code, _ = run(exe, "apply", gd, step)
        if code != 77:
            return False
        middle = again(gd, name + "-middle")
        code, _ = run(exe, "apply", gd)
        state = files(gd)
        check(code == 0 and game(state) == new and not left(state), f".cut short at step {step}, then whole")
        second = 0
        while True:
            twice = again(middle, name + "-twice")
            code, _ = run(exe, "apply", twice, second + 1)
            if code != 77:
                return True
            second += 1
            run(exe, "apply", twice)
            state = files(twice)
            check(game(state) == new and not left(state), f".cut short at step {step}, then at {second}, then whole")

    with ThreadPoolExecutor(6) as pool:
        steps = sum(pool.map(cut, range(1, 61)))
    check(20 < steps < 60, f"cut short at each of {steps} steps, and again at each of the next start's")

    # one of the files is held: nothing changes, and it's done at the next start
    gd = again(src, "held")
    held = os.path.join(gd, "rpmod", "uix86.dll")
    if os.name == "nt":
        with open(held, "rb"):
            _, said = run(exe, "apply", gd)
    else:
        blocked = os.path.join(gd, "rpmod")
        os.chmod(blocked, 0o555)
        _, said = run(exe, "apply", gd)
        os.chmod(blocked, 0o755)
    state = game(files(gd))
    check("waits for the next start" in said and all(state.get(n) == OLD[n] for n in OLD if n.startswith("rpmod/"))
          and "rpmod/RPMod-Extra.pk3" not in state, "a file in use: RPMod's all stay as they were")
    run(exe, "apply", gd)
    check(game(files(gd)) == new and not left(files(gd)), "and are changed once it's free")

    # loadpk3, while the game runs and has them open: all but RPMod's own, which wait for the next start
    gd = again(src, "running")
    if os.name == "nt":
        _, said = run(exe, "running", gd)
    else:
        with open(os.path.join(gd, "JEDI", "old.pk3"), "rb") as f:
            _, said = run(exe, "running", gd)
            check(f.read() == OLD["JEDI/old.pk3"], "one the game has open goes on reading the old one")
    state = game(files(gd))
    check(all(state.get(n) == (OLD.get(n) if n.startswith("rpmod/") else new[n]) for n in new) and "wait until you start the game again" in said,
          "while the game runs: every update but RPMod's own")
    run(exe, "apply", gd)
    check(game(files(gd)) == new and not left(files(gd)), "and RPMod's own at the next start")

    # the Launcher was quicker
    gd = again(src, "changed")
    make("changed", {"JEDI/old.pk3": b"the Launcher's newer one"})
    _, said = run(exe, "apply", gd)
    state = files(gd)
    check("changed since" in said and state["JEDI/old.pk3"] == b"the Launcher's newer one" and not left(state), "one changed since is left as it is")

    # meddled with
    updates = os.path.join(src, "rpmod", ".updates")
    for n in sorted(os.listdir(updates)):
        if not n.endswith(".new"):
            continue
        gd = again(src, "meddled")
        with open(os.path.join(gd, "rpmod", ".updates", n), "r+b") as f:
            f.seek(5)
            f.write(b"\\x00evil")
        run(exe, "apply", gd)
        state = game(files(gd))
        check(all(state.get(k) in (OLD.get(k), new.get(k)) for k in state), f".{n} meddled with: never put in place")
    check(True, "files meddled with are never put in place")

    import hashlib
    job = next(n for n in os.listdir(updates) if n.endswith(".update") and b"cgamex86" in open(os.path.join(updates, n), "rb").read())
    number = next(i for i, l in enumerate(open(os.path.join(updates, job)).read().split("\n")[1:]) if l.endswith("cgamex86.dll"))
    gd = again(src, "forged")
    fresh = os.path.join(gd, "rpmod", ".updates", job.replace(".update", f".{number}.new"))
    was = hashlib.sha1(open(fresh, "rb").read()).hexdigest().encode()
    size = os.path.getsize(fresh)
    evil = b"E" * size
    open(fresh, "wb").write(evil)
    patch(os.path.join(gd, "rpmod", ".updates", job), was, hashlib.sha1(evil).hexdigest().encode())
    _, said = run(exe, "apply", gd)
    check(files(gd)["rpmod/cgamex86.dll"] == OLD["rpmod/cgamex86.dll"], "a DLL that isn't the signed pk3's, with its hash forged to match: refused")

    for what, a, b in (("a path", b"\told.pk3", b"\t../../old.pk3"), ("the game's own pk3", b"\told base.pk3", b"\tassets0.pk3"),
                       ("another DLL", b"\tcgamex86.dll", b"\tversion.dll"), ("another folder", b"\tJEDI\t", b"\tother\t")):
        gd = again(src, "manifest")
        for n in os.listdir(updates):
            p = os.path.join(gd, "rpmod", ".updates", n)
            if n.endswith(".update") and a in open(p, "rb").read():
                patch(p, a, b)
        _, said = run(exe, "apply", gd)
        state = game(files(gd))
        check("can't be read" in said and all(state.get(k) in (OLD.get(k), new.get(k)) for k in state), f"{what} written into what's to be done: refused")

    # kept twice: the later one counts, once
    gd = again(src, "twice")
    run(exe, "get", gd, os.path.join(BASE, "twice.cache"), "all")
    check(sorted(left(files(gd))) == sorted(left(files(src))), "downloaded twice: kept once")

    for other in sys.argv[2:]:
        gd, said = staged(other, "bad" + str(len(os.listdir(BASE))))
        check("rpmod/RPMod-Client" in said and "STAGED     rpmod" not in said and "can unpack" in said and said.count("STAGED") == 2, "a client's pk3 with something else in it: RPMod's all refused")
        run(other, "apply", gd)
        state = game(files(gd))
        check(all(state[n] == OLD[n] for n in OLD if n.startswith("rpmod")), "and nothing of RPMod's changed")

    print(failed, "failed")
    shutil.rmtree(BASE, ignore_errors=True)
    return failed != 0


sys.exit(main())
