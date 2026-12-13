#!/usr/bin/env python3
"""
Convert MAME / FBNeo CPS1 cheat files (.ini) into Retro-Go .cht files for roms/cps1/.

Output format (roms/cps1/<game>.cht):
    ADDR:VAL[+ADDR2:VAL2...],Short Description
Where ADDR is 24-bit 68000 RAM address in hex (e.g. FF8419) and VAL is 2-hex-digit byte
or 4-hex-digit 16-bit big-endian word.
"""

import re
import sys
from pathlib import Path


def parse_fbneo_ini(ini_path: Path):
    cheats = []
    cur_name = None
    cur_pokes = []

    def flush():
        nonlocal cur_name, cur_pokes
        if cur_name and cur_pokes:
            code = "+".join(cur_pokes)
            desc = cur_name.strip().replace(",", " ")[:40]
            cheats.append((code, desc))
        cur_name = None
        cur_pokes = []

    for raw in ini_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("//") or line.startswith("#"):
            continue
        m_cheat = re.match(r'^cheat\s+"([^"]+)"', line, re.I)
        if m_cheat:
            flush()
            cur_name = m_cheat.group(1)
            continue
        # Match first non-default option with pokes: "0, 0xFF8419, 0x63"
        m_opt = re.match(r'^\d+\s+"([^"]+)"\s*,\s*(.+)$', line)
        if m_opt and cur_name and not cur_pokes:
            label = m_opt.group(1).strip()
            if label.lower() in ("disabled", "off", "normal", "default"):
                continue
            nums = re.findall(r'0x([0-9a-fA-F]+)', m_opt.group(2))
            # FBNeo format: cpu_idx, addr, val [, cpu_idx, addr, val ...]
            # Or plain addr, val pairs
            if len(nums) >= 3 and int(nums[0], 16) == 0:
                idx = 0
                while idx + 2 < len(nums):
                    cpu = int(nums[idx], 16)
                    addr = int(nums[idx + 1], 16)
                    val = int(nums[idx + 2], 16)
                    if cpu == 0 and (0xFF0000 <= addr <= 0xFFFFFF or 0x100000 <= addr <= 0x10FFFF):
                        cur_pokes.append(f"{addr:06X}:{val:02X}" if val <= 0xFF else f"{addr:06X}:{val:04X}")
                    idx += 3
            elif len(nums) >= 2:
                addr = int(nums[0], 16)
                val = int(nums[1], 16)
                if 0xFF0000 <= addr <= 0xFFFFFF or 0x100000 <= addr <= 0x10FFFF:
                    cur_pokes.append(f"{addr:06X}:{val:02X}" if val <= 0xFF else f"{addr:06X}:{val:04X}")

    flush()
    return cheats[:32]


def main():
    if len(sys.argv) != 3:
        print(f"Usage: {sys.argv[0]} <fbneo_game.ini> <roms/cps1/game.cht>")
        sys.exit(1)
    cheats = parse_fbneo_ini(Path(sys.argv[1]))
    out = Path(sys.argv[2])
    out.parent.mkdir(parents=True, exist_ok=True)
    lines = ["# Auto-converted CPS1 cheats (Retro-Go format: ADDR:VAL,Description)"]
    for code, desc in cheats:
        lines.append(f"{code},{desc}")
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Wrote {len(cheats)} cheats to {out}")


if __name__ == "__main__":
    main()
