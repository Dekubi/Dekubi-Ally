# SPDX-FileCopyrightText: Copyright 2026 Dekubi Ally Project
# SPDX-License-Identifier: GPL-3.0-or-later
"""Dekubi Ally in one command: build, check, deploy, boot-test and (optionally) commit.

    py tools/dekubi_auto.py                     build + check + deploy + boot test
    py tools/dekubi_auto.py --commit "message"  ...then commit the source on this branch
    py tools/dekubi_auto.py --no-boot           skip the boot test

It stops at the first failed step, so a broken build is never deployed and a failed boot
test is never committed. It never pushes (releases are uploaded by hand).

Rules it enforces:
- Builds with Clang 22.1.8 + Ninja in test-ninja (never MSVC cl.exe).
- dekubi.exe.v115 is never touched: its size is checked before and after the deploy.
- The exe and the commit must contain no Discord webhook or token.
- Only source, build files, docs and release notes are committed: never the test install
  (Dekubi_Ally/), player logs (Logs/), build folders, exes, zips or shader caches.
"""
import argparse, ctypes, ctypes.wintypes as wt, json, os, re, shutil, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "test-ninja")
EXE = os.path.join(BUILD, "bin", "dekubi.exe")
DEPLOY = [os.path.join(ROOT, "Dekubi_Ally"), r"C:\Users\User\Games\Dekubi_Ally"]
GOLDEN = "dekubi.exe.v115"
GOLDEN_SIZE = 76_499_968
VCVARS = r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
GAME = (r"D:\Games\Nintendo Switch\Games\The Legend of Zelda - Ocarina of Time"
        r"\The Legend of Zelda Ocarina of Time [0400486024DEC000][v131072].nup")
NOTES = r"C:\Users\User\claude_notes\live_job.txt"
COMMIT_PATHS = ["src", "dist", "docs", "releases", "tools", "scripts", "externals",
                "CMakeLists.txt", "CMakeModules", "VERSION", "AGENTS.md", "CLAUDE.md",
                "dekubi.ico", "BUILD_CLANG_DEKUBI.bat", "AUTO_DEKUBI.bat", ".gitignore"]
NEVER_COMMIT = re.compile(r"(^|/)(Dekubi_Ally|Logs|test-ninja|build[^/]*)/|__pycache__|"
                          r"\.(exe|pdb|zip|bin|dll|7z)$|(^|/)dekubi\.exe\.", re.I)
# Case-sensitive on purpose (real tokens have fixed-case prefixes; ignoring case makes random
# base64 match). A PEM marker alone is OpenSSL's parser text: only a marker followed by key
# data is a key.
SECRET = re.compile(r"(?i:discord(?:app)?\.com/api/webhooks)|\bghp_[A-Za-z0-9]{36}|"
                    r"\bgithub_pat_[A-Za-z0-9_]{22,}|\bsk-(?:ant-|proj-)?[A-Za-z0-9_-]{32,}|"
                    r"\bAKIA[0-9A-Z]{16}\b|\bxox[bpas]-[0-9A-Za-z-]{10,}|"
                    r"-----BEGIN [A-Z ]*PRIVATE KEY-----\s*[A-Za-z0-9+/]{40}")
NO_WINDOW = 0x08000000  # CREATE_NO_WINDOW: no console windows on screen


def step(text, pct=None):
    """Prints the step and shows it in the live notes ('Dekubi auto: text | pct')."""
    print(f"==> {text}", flush=True)
    try:
        os.makedirs(os.path.dirname(NOTES), exist_ok=True)
        open(NOTES, "w", encoding="utf-8").write(
            f"Dekubi auto: {text}" + (f" | {pct}" if pct is not None else "") + "\n")
    except OSError:
        pass


def fail(text):
    print(f"FAILED: {text}", flush=True)
    step(f"stopped: {text}")
    sys.exit(1)


def run(cmd, **kw):
    return subprocess.run(cmd, capture_output=True, text=True, errors="replace",
                          creationflags=NO_WINDOW, **kw)


def kill_dekubi():
    run(["taskkill", "/F", "/IM", "dekubi.exe"])
    time.sleep(3)


def golden_ok():
    for d in DEPLOY:
        p = os.path.join(d, GOLDEN)
        if os.path.exists(p) and os.path.getsize(p) != GOLDEN_SIZE:
            fail(f"{p} is not {GOLDEN_SIZE} bytes: the golden backup changed, stopping")


def build():
    step("building dekubi with Clang + Ninja", 10)
    kill_dekubi()  # a running exe can't be relinked
    # One string, not a list: a list would escape the inner quotes and cmd can't parse them.
    r = run(f'cmd /s /c "call "{VCVARS}" >nul && cd /d "{BUILD}" && ninja dekubi"')
    log = os.path.join(BUILD, "dekubi_auto_build.log")
    open(log, "w", encoding="utf-8").write(r.stdout + r.stderr)
    if r.returncode != 0:
        errors = [l for l in (r.stdout + r.stderr).splitlines() if "error" in l.lower()]
        print("\n".join(errors[:15]))
        fail(f"build failed (full log: {log})")
    print("   built", EXE, os.path.getsize(EXE), "bytes")


def check_exe():
    step("checking the exe for secrets", 40)
    data = open(EXE, "rb").read()
    if SECRET.search(data.decode("latin-1")):
        fail("the exe contains a webhook or token; not deploying it")
    print("   no webhook or token in the exe")


def deploy():
    step("deploying to both Dekubi_Ally folders", 50)
    golden_ok()
    kill_dekubi()
    for d in DEPLOY:
        if os.path.isdir(d):
            shutil.copy2(EXE, os.path.join(d, "dekubi.exe"))
            print("   ->", os.path.join(d, "dekubi.exe"))
    golden_ok()
    print(f"   {GOLDEN} untouched ({GOLDEN_SIZE} bytes)")


def fit_main_window(pid):
    """Sizes the main window ("Dekubi | ...") to the work area: maximized, taskbar visible."""
    user32 = ctypes.windll.user32
    area = wt.RECT()
    user32.SystemParametersInfoW(0x30, 0, ctypes.byref(area), 0)  # SPI_GETWORKAREA
    found = []

    @ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def each(hwnd, _):
        owner = wt.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(owner))
        buf = ctypes.create_unicode_buffer(256)
        user32.GetWindowTextW(hwnd, buf, 256)
        if owner.value == pid and user32.IsWindowVisible(hwnd) and buf.value.startswith("Dekubi |"):
            found.append(hwnd)
        return True

    user32.EnumWindows(each, 0)
    for hwnd in found:
        user32.ShowWindow(hwnd, 9)  # SW_RESTORE
        user32.SetWindowPos(hwnd, 0, area.left, area.top, area.right - area.left,
                            area.bottom - area.top, 0x0044)  # NOZORDER | SHOWWINDOW
    return len(found)


def debug_status():
    tool = os.path.join(ROOT, "tools", "nx2", "debug_mcp.py")
    r = run([sys.executable, "-I", tool, "--server", "127.0.0.1:6545", "--call",
             json.dumps({"method": "status", "params": {}})], timeout=30)
    return json.loads(r.stdout)


def boot_test(keep_open):
    step("boot-testing Ocarina of Time", 65)
    if not os.path.exists(GAME):
        print("   OoT not found, skipping the boot test")
        return
    kill_dekubi()
    d = DEPLOY[0]
    env = dict(os.environ, EDEN_NX2_DEBUG_SERVER="127.0.0.1:6545")
    proc = subprocess.Popen([os.path.join(d, "dekubi.exe"), "-g", GAME], cwd=d, env=env)
    fitted = 0
    for _ in range(45):
        time.sleep(2)
        if proc.poll() is not None:
            fail(f"dekubi exited with code {proc.returncode} during boot")
        if not fitted:
            fitted = fit_main_window(proc.pid)
        try:
            s = debug_status()
        except Exception:
            continue
        if s.get("presents", 0) > 0:
            print(f"   BOOT OK in {round(s['uptime_s'])} s: {s.get('build')}")
            break
    else:
        fail("OoT showed no frame within 90 s")
    time.sleep(10)  # still alive 10 s later?
    if proc.poll() is not None:
        fail(f"dekubi crashed after boot (exit {proc.returncode})")
    print("   still running 10 s later")
    if not keep_open:
        kill_dekubi()


def commit(message):
    step("committing the source", 90)
    git = ["git", "-C", ROOT]
    paths = [p for p in COMMIT_PATHS if os.path.exists(os.path.join(ROOT, p))]
    if run(git + ["add", "-A", "--"] + paths).returncode != 0:
        fail("git add failed")
    # Added or changed files only: removing a file from git (untracking it) is always allowed.
    staged = run(git + ["diff", "--cached", "--name-only", "--diff-filter=ACMR"]).stdout.splitlines()
    blocked = [p for p in staged if NEVER_COMMIT.search(p)]
    if blocked:
        run(git + ["reset", "-q", "--"] + blocked)
        print(f"   left out {len(blocked)} file(s) that never go in git, e.g. {blocked[0]}")
        staged = [p for p in staged if p not in blocked]
    if not staged and not run(git + ["diff", "--cached", "--name-only"]).stdout.strip():
        print("   nothing to commit")
        return
    added = [l for l in run(git + ["diff", "--cached", "-U0"]).stdout.splitlines()
             if l.startswith("+") and not l.startswith("+++")]
    hits = [l for l in added if SECRET.search(l)]
    if hits:
        fail(f"a staged change contains a webhook or token ({hits[0][:80]}...); nothing committed")
    msg = message + "\n\nCo-Authored-By: Claude Opus 5.5 <noreply@anthropic.com>\n"
    r = run(git + ["commit", "-q", "-F", "-"], input=msg)
    if r.returncode != 0:
        fail("git commit failed: " + (r.stdout + r.stderr)[-300:])
    print("  ", run(git + ["log", "--oneline", "-1"]).stdout.strip(), "(not pushed)")


def package():
    """releases/Dekubi_Ally_v<N>_Windows_x64.zip, laid out like the v1.1.5 package: dekubi.exe,
    nx2_switches.txt, recipes/, icons/, themes/ and ICON_CREDITS.html. Never shaders, caches or
    user data.
    The name uses VERSION as the updater spells it (2, not 2.0.0), so the updater finds it."""
    import zipfile
    step("packaging the Windows zip", 95)
    version = open(os.path.join(ROOT, "VERSION")).read().split()[0]
    # Owner rule (2026-11-24): every release updates What's New and has its release notes.
    whats_new = open(os.path.join(ROOT, "src", "yuzu", "dekubi", "whats-new.md"),
                     encoding="utf-8").read()
    if not whats_new.lstrip("﻿").startswith(f"# Dekubi Ally v{version}\n".replace("\n", "")) \
            or f"**{version} " not in whats_new:
        fail(f"What's New does not cover v{version} (title and a '**{version} — ...' line): "
             "update src/yuzu/dekubi/whats-new.md first")
    if not os.path.exists(os.path.join(ROOT, "releases", f"RELEASE_NOTES_v{version}.md")):
        fail(f"releases/RELEASE_NOTES_v{version}.md is missing")
    base = zipfile.ZipFile(os.path.join(ROOT, "releases", "Dekubi_Ally_v1.1.5_Windows_x64.zip"))
    out = os.path.join(ROOT, "releases", f"Dekubi_Ally_v{version}_Windows_x64.zip")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        z.write(EXE, "dekubi.exe")
        z.write(os.path.join(ROOT, "dist", "nx2_switches.txt"), "nx2_switches.txt")
        # 2.0.9: Fritchii's shader precompile recipes (Frizti's permission; keep the license).
        recipes = os.path.join(ROOT, "dist", "recipes")
        for name in sorted(os.listdir(recipes)):
            if name.endswith(".nx2recipe") or name == "RECIPE-LICENSE.txt":
                z.write(os.path.join(recipes, name), "recipes/" + name)
        for name in base.namelist():
            if name not in ("dekubi.exe", "nx2_switches.txt"):
                z.writestr(name, base.read(name))
    names = zipfile.ZipFile(out).namelist()
    bad = [n for n in names if not (n.startswith("recipes/") and
                                    (n.endswith(".nx2recipe") or n == "recipes/RECIPE-LICENSE.txt")) and
           re.search(r"shader|cache|user/|\.bin$|log|\.ini$|nand|sdmc|keys", n, re.I)]
    if bad:
        os.remove(out)
        fail(f"the package would contain user data ({bad[0]}); removed it")
    print(f"   {out} ({os.path.getsize(out):,} bytes, {len(names)} files, no user data)")


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--package", action="store_true",
                    help="build the Windows release zip after the tests pass")
    ap.add_argument("--commit", metavar="MESSAGE", help="commit the source after the tests pass")
    ap.add_argument("--no-boot", action="store_true", help="skip the OoT boot test")
    ap.add_argument("--no-build", action="store_true", help="use the exe already built")
    ap.add_argument("--keep-open", action="store_true", help="leave Dekubi running after the test")
    a = ap.parse_args()
    started = time.time()
    if not a.no_build:
        build()
    check_exe()
    deploy()
    if not a.no_boot:
        boot_test(a.keep_open)
    if a.package:
        package()
    if a.commit:
        commit(a.commit)
    step(f"done in {round(time.time() - started)} s", 100)


if __name__ == "__main__":
    main()
