"""Host-only replay. Run with Python, GNU C (MinGW on Windows), Node and the configurator checkout."""
import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

board = Path(__file__).resolve().parent.parent
common = board.parent / "pcilabs_common"
cli = argparse.ArgumentParser(__doc__)
cli.add_argument("software", type=Path)
cli.add_argument("--cc", default=shutil.which("gcc") or "C:/QMK_MSYS/mingw64/bin/gcc.exe")
args = cli.parse_args()
env = os.environ.copy()
env["PATH"] = str(Path(args.cc).resolve().parent) + os.pathsep + env["PATH"]

def run(*cmd, **kw):
    return subprocess.run(cmd, check=True, env=env, **kw)

layout = (args.software.resolve() / "src/constants/moonLayout.js").as_uri()
js = f'import {{ moonKeyRows }} from {json.dumps(layout)}; console.log(JSON.stringify(moonKeyRows.flat()))'
ui = json.loads(run("node", "--input-type=module", "-e", js, capture_output=True).stdout)
sys.stdout.reconfigure(encoding="utf8")
labels = {(k["row"], k["col"]): k["label"] for k in ui}
mapping = (common / "multiplexer/multiplexer.c").read_text().split("const mux_t mux_index")[1]
channels = re.findall(r"\{(\d+), (\d+)\}|\b(NC)\b", mapping)
coords = [(int(r), int(c)) if not nc else None for r, c, nc in channels]
assert len(coords) == 64 and len(set(coords) - {None}) == len(ui) == 61
assert set(coords) - {None} == labels.keys()
for step in range(16):
    address = step ^ (step >> 1)
    cells = [coords[mux * 16 + address] for mux in range(4)]
    print(address, *[f"{p[0]},{p[1]} {labels[p]}" if p else "NC" for p in cells], sep=" | ", flush=True)

# Concatenate production bodies in dependency order. Keep firmware conditionals.
def body(path):
    return re.sub(r'^\s*#\s*(?:include\s+"[^"]+"|pragma once)\s*$', '', path.read_text(encoding="utf8"), flags=re.M)

with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    matrix = (board / "matrix.c").read_text()
    matrix = matrix.replace('#include "gd32_switch_calibration.inc"', body(board / "gd32_switch_calibration.inc"))
    (folder / "matrix.c").write_text(matrix)
    parts = [body(common / "pcilabs_config_common.h"), body(board / "config.h"),
             body(common / "rapid_trigger.h"), body(common / "analogkeys.h"), body(common / "lut.h"),
             body(board / "gd32_lighting_load.h"), body(board / "gd32_adc.h"), body(board / "gd32_calibration.h"),
             body(common / "multiplexer/multiplexer.h"), "const mux_t NC" + (common / "multiplexer/multiplexer.c").read_text().split("const mux_t NC",1)[1],
             body(common / "rapid_trigger.c"), body(common / "lut.c"), body(common / "scanfunctions.h"),
             body(common / "scanfunctions.c"), body(board / "gd32_calibration.c"), body(board / "gd32_calibration_flash.c"),
             body(folder / "matrix.c")]

    fixture = (board / "audit/replay.c.in").read_text()
    prefix, main = fixture.split("/* PRODUCTION */")
    unit = folder / "audit.c"
    unit.write_text("\n".join([prefix, *parts, main]), encoding="utf8")
    exe = folder / "replay.exe"
    for exponent in (3, 4, 5):
        run(args.cc, *(["-mno-ms-bitfields"] if os.name == "nt" else []), "-std=gnu11", "-O2", "-fplan9-extensions", "-Werror=implicit-function-declaration",
            f"-DGD32_SMA_SAMPLE_EXP={exponent}", str(unit), "-lm", "-o", str(exe))
        run(str(exe))
        run(str(exe), "cold-boot")



