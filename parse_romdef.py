#!/usr/bin/env python3
"""Generate/refresh roms/roms.json metadata skeleton for NES and CPS1 ROMs."""

import json
from pathlib import Path

SYSTEMS = [
    ("nes", ("nes", "fds", "nsf")),
    ("cps1", ("cps1x",)),
]


def main():
    roms_root = Path(__file__).parent / "roms"
    json_path = roms_root / "roms.json"
    romdef = {}
    if json_path.exists():
        try:
            romdef = json.loads(json_path.read_text(encoding="utf-8"))
        except Exception:
            romdef = {}

    for folder, exts in SYSTEMS:
        romdef.setdefault(folder, {})
        sys_dir = roms_root / folder
        if not sys_dir.exists():
            continue
        for f in sorted(sys_dir.iterdir()):
            if not f.is_file():
                continue
            name = f.name.lower()
            matched = False
            stem = f.stem
            for ext in exts:
                if name.endswith("." + ext + ".lzma"):
                    stem = f.with_suffix("").stem
                    matched = True
                    break
                if name.endswith("." + ext):
                    stem = f.stem
                    matched = True
                    break
            if matched and stem not in romdef[folder]:
                romdef[folder][stem] = {"name": stem, "publish": "1"}

    json_path.write_text(json.dumps(romdef, indent=4, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"Updated {json_path}")


if __name__ == "__main__":
    main()
