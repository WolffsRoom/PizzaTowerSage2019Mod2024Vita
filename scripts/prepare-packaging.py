#!/usr/bin/env python3
"""Extract only the packaging resources from an existing official port VPK."""
import argparse
from pathlib import Path
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parent.parent
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("vpk", type=Path)
args = parser.parse_args()
out = ROOT / "packaging"
fixed = {
    "sce_sys/icon0.png": "livearea/icon0.png",
    "sce_sys/pic0.png": "livearea/pic0.png",
    "sce_sys/livearea/contents/startup.png": "livearea/startup.png",
    "sce_sys/livearea/contents/bg0.png": "livearea/bg0.png",
    "sce_sys/livearea/contents/template.xml": "livearea/template.xml",
    "sce_sys/trophy/PTSG00019_00/TROPHY.TRP": "trophy/TROPHY.TRP",
    "assets/pt19plus_patch.pak": "assets/pt19plus_patch.pak",
}
with ZipFile(args.vpk) as z:
    names = set(z.namelist())
    missing = set(fixed) - names
    if missing:
        parser.error("Missing VPK resources: " + ", ".join(sorted(missing)))
    if z.testzip() is not None:
        parser.error("Invalid VPK CRC")
    for prefix in ("assets/loading/", "assets/intro_wolff/", "assets/manual/"):
        entries = [n for n in names if n.startswith(prefix) and "/" not in n[len(prefix):] and n != prefix]
        if not entries:
            parser.error("Missing resource group: " + prefix)
        for n in entries:
            fixed[n] = n
    for src, dest in fixed.items():
        path = out / dest
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(z.read(src))
print("Prepared", len(fixed), "resources in", out)
