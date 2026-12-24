# SPDX-License-Identifier: GPL-3.0-or-later
# Audit probe (TST-UI-001-AUDIT-001): MicroPool console keyboard + preference persistence via PTY.
import errno, fcntl, json, os, pathlib, pty, re, select, struct, subprocess, sys, tempfile, termios, time

console, fixture = sys.argv[1], sys.argv[2]
tmp = pathlib.Path(tempfile.mkdtemp(prefix="ui001-audit-pty-"))
prefs = tmp / "prefs.json"
snap = tmp / "snap.json"
d = json.load(open(fixture)); d["generated_unix_ms"] = int(time.time() * 1000)
snap.write_text(json.dumps(d))
ANSI = re.compile(rb"\x1b\[[0-9;?]*[A-Za-z]")

def session(keys, width=100, extra=()):
    master, slave = pty.openpty()
    fcntl.ioctl(slave, termios.TIOCSWINSZ, struct.pack("HHHH", 50, width, 0, 0))
    env = dict(os.environ, TERM="xterm-256color", LANG="C.UTF-8")
    env.pop("NO_COLOR", None)
    p = subprocess.Popen([console, "--snapshot", str(snap), "--interval-ms", "100",
                          "--preferences", str(prefs), *extra],
                         stdin=slave, stdout=slave, stderr=slave, env=env, close_fds=True)
    os.close(slave)
    out = bytearray()
    def pump(t):
        end = time.time() + t
        while time.time() < end:
            if select.select([master], [], [], 0.05)[0]:
                try: out.extend(os.read(master, 65536))
                except OSError as e:
                    if e.errno == errno.EIO: return
                    raise
    pump(1.0)
    marks = []
    for k in keys:
        marks.append(len(out)); os.write(master, k.encode()); pump(0.6)
    if p.poll() is None:
        os.write(master, b"q"); pump(0.8)
    try: p.wait(timeout=3)
    except subprocess.TimeoutExpired: p.kill()
    return ANSI.sub(b"", bytes(out)).decode("utf-8", "replace"), marks, p.returncode

text, marks, rc = session(["a", "j", "v", "v", "c", "h", "n", "c"])
for line in text.splitlines():
    if "CONSOLE" in line: print("  EVENT:", line.strip())
print("  rc =", rc)
print("  prefs after session 1:", json.loads(prefs.read_text()) if prefs.exists() else None)
text2, _, rc2 = session([])
print("  session 2 (reload) first lines:")
for line in text2.splitlines()[:3]: print("   ", line)
print("  prefs after session 2:", json.loads(prefs.read_text()))
print("  help panel labels:")
t3, _, _ = session(["?"], extra=("--no-preferences",)) if False else session(["?"])
for line in t3.splitlines():
    if re.search(r"\b(H|A|J|V|C)\s{2,}", line): print("   ", line.strip())
