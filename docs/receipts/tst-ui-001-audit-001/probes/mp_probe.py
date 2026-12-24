# SPDX-License-Identifier: GPL-3.0-or-later
# Audit probe (TST-UI-001-AUDIT-001): renders MicroPool console panels from synthetic
# snapshot files. Reads fixtures from the audit clone; writes only to a private temp dir.
import copy, json, pathlib, re, subprocess, sys, tempfile

console = sys.argv[1]
fixture = json.loads(pathlib.Path(sys.argv[2]).read_text())
work = pathlib.Path(tempfile.mkdtemp(prefix="ui001-audit-mp-"))

SGR = re.compile(r"\x1b\[38;2;([0-9;]+)m")
NAMES = {
    "203;166;247": "mauve", "166;227;161": "green", "249;226;175": "yellow",
    "243;139;168": "red", "137;180;250": "blue", "148;226;213": "teal",
    "250;179;135": "peach", "205;214;244": "text", "147;153;178": "ovl",
    "166;173;200": "sub", "69;71;90": "surf", "180;190;254": "lav",
    "116;199;236": "sky",
}

def tagged(raw):
    out = []
    for part in re.split(r"(\x1b\[38;2;[0-9;]+m|\x1b\[0m)", raw):
        m = SGR.fullmatch(part)
        if m:
            out.append("<" + NAMES.get(m.group(1), m.group(1)) + ">")
        elif part == "\x1b[0m":
            out.append("</>")
        else:
            out.append(part)
    return "".join(out)

def render(name, snap, panel, width=100, detailed=False, color=True):
    path = work / (name + ".json")
    path.write_text(json.dumps(snap))
    cmd = [console, "--snapshot", str(path), "--panel", panel, "--width", str(width),
           "--color", "always" if color else "never", "--unicode", "always", "--no-preferences"]
    if detailed:
        cmd.append("--detailed")
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=20)
    return r.stdout + r.stderr

def variant(**daemon):
    s = copy.deepcopy(fixture)
    s["daemon"].update(daemon)
    return s

def grep(text, *needles):
    for line in text.splitlines():
        if any(n in line for n in needles):
            print("   ", tagged(line).strip())

print("== RPC latency boundaries (spec 11.2: <=5 ms green, >5 and <50 yellow, >=50 red)")
for ns in (4_999_999, 5_000_000, 5_000_001, 49_999_999, 50_000_000):
    out = render(f"lat{ns}", variant(rpc_latency_last_ns=ns), "N")
    print(f"  latency_ns={ns}")
    grep(out, "RPC latency")

print("== Height tone (spec 6.3)")
cases = {
    "synced": dict(synchronized=True, observed_height=100, target_height=100),
    "behind1": dict(synchronized=False, observed_height=99, target_height=100),
    "behind5": dict(synchronized=False, observed_height=95, target_height=100),
    "behind6": dict(synchronized=False, observed_height=94, target_height=100),
    "target0_unsynced": dict(synchronized=False, observed_height=100, target_height=0),
    "target0_synced": dict(synchronized=True, observed_height=100, target_height=0),
    "stale_status": dict(synchronized=False, status_fresh=False, observed_height=90, target_height=100),
    "observed_ge_target_unsynced": dict(synchronized=False, observed_height=101, target_height=100),
    "disconnected": dict(connected=False, synchronized=False, observed_height=90, target_height=100),
    "offline": dict(daemon_offline=True, synchronized=False, observed_height=90, target_height=100),
}
for name, d in cases.items():
    out = render("h_" + name, variant(**d), "N")
    print(f"  {name}")
    grep(out, "Status", "Height")

print("== Effort colors/format (spec 6.2, 5)")
for ratio in (None, 0.0, 0.004, 0.0049, 0.005, 0.999, 0.9951, 1.0, 1.5, 2.0, 2.004, 2.0001, 2.5, -1.0, float("nan")):
    s = copy.deepcopy(fixture)
    b = s["blocks"]
    if ratio is None:
        b.pop("current_effort_ratio", None); b.pop("average_effort_ratio", None)
    else:
        v = ratio if ratio == ratio else None
        b["current_effort_ratio"] = v; b["average_effort_ratio"] = v
    out = render("e", s, "H", detailed=False)
    print(f"  ratio={ratio}")
    grep(out, "Block effort")
