#!/usr/bin/env python3
"""ROM importer & build metadata generator for Game & Watch Zelda (NES + CPS1)."""

import argparse
import json
import lzma
import os
import re
import subprocess
import sys
from pathlib import Path
from tempfile import TemporaryDirectory
from typing import Dict, List, Set, Tuple

try:
    from tqdm import tqdm
except ImportError:
    tqdm = None

MAX_CHEAT_CODES = 16
MAX_COMPRESSED_NES_SIZE = 0x00080010  # 512 KB + 16-byte header

SAVE_SIZES = {
    "nes": 24 * 1024,    # fallback; overridden by nesmapper.py
    "cps1": 32 * 1024,   # LZSS4K+RLE v3 compressed savestate
    "neogeo": 128 * 1024, # LZSS4K+RLE MVSS compressed savestate (~25-30 KB typical)
    "snes": 160 * 1024,  # LZSS4K+RLE SNSS compressed savestate (~22-105 KB typical + SRAM)
    "md": 96 * 1024,     # LZSS2K+RLE MDSS compressed savestate (~35-65 KB typical + SRAM)
}

SYSTEM_PROTO_TEMPLATE = """\
#if !defined (BIG_BANK)
#define BIG_BANK 1
#endif
#if (BIG_BANK == 1) && (EXTFLASH_SIZE <= 128*1024*1024)
#define EMU_DATA
#else
#define EMU_DATA __attribute__((section(".extflash_emu_data")))
#endif
extern const rom_system_t {name};
"""

ROM_ENTRIES_TEMPLATE = """\
const retro_emulator_file_t {name}[] EMU_DATA = {{
{body}}};
const uint32_t {name}_count = {rom_count};
"""

ROM_ENTRY_TEMPLATE = """\t{{
#if CHEAT_CODES == 1
\t\t.id = {rom_id},
#endif
\t\t.name = "{name}",
\t\t.ext = "{extension}",
\t\t.address = {rom_entry},
\t\t.size = {size},
\t\t.save_address = {save_entry},
\t\t.save_size = {save_size},
\t\t.system = &{system},
\t\t.region = {region},
\t\t.mapper = {mapper},
\t\t.game_config = {game_config},
#if CHEAT_CODES == 1
\t\t.cheat_codes = {cheat_codes},
\t\t.cheat_descs = {cheat_descs},
\t\t.cheat_count = {cheat_count},
#endif
\t}},
"""

SYSTEM_TEMPLATE = """\
const rom_system_t {name} EMU_DATA = {{
\t.system_name = "{system_name}",
\t.roms = {variable_name},
\t.extension = "{extension}",
\t.roms_count = {roms_count},
}};
"""

PAL_SUBSTRINGS = (
    "(E)", "(Europe)", "(Sweden)", "(Germany)",
    "(Italy)", "(France)", "(A)", "(Australia)",
)


def compress_lzma(data: bytes) -> bytes:
    compressed = lzma.compress(
        data,
        format=lzma.FORMAT_ALONE,
        filters=[{
            "id": lzma.FILTER_LZMA1,
            "preset": 9 | lzma.PRESET_EXTREME,
            "dict_size": 128 * 1024,
        }],
    )
    return compressed[13:]


def is_dirty_ines_header(hdr: bytes) -> bool:
    """Detect legacy dirty iNES 1.0 headers (DiskDude!, demiforce, Ni03, trailing junk)."""
    if len(hdr) < 16 or hdr[:4] != b"NES\x1a":
        return False
    # NES 2.0 headers have bits 2..3 of byte 7 == 0b10 (0x08)
    if (hdr[7] & 0x0C) == 0x08:
        return False
    tail = hdr[7:16]
    if b"DiskDude" in tail or b"demiforce" in tail or b"Ni03" in tail:
        return True
    if any(hdr[12:16]):
        return True
    return False


def run_nesmapper(cmd: str, rom_path: Path) -> int:
    """Invoke fceumm-go/nesmapper.py, sanitizing dirty iNES headers without modifying the ROM or submodule."""
    raw_path = Path(str(rom_path).replace(".lzma", ""))
    with open(raw_path, "rb") as f:
        hdr = f.read(16)

    if is_dirty_ines_header(hdr):
        with TemporaryDirectory() as tmpdir:
            clean_path = Path(tmpdir) / raw_path.name
            with open(raw_path, "rb") as src, open(clean_path, "wb") as dst:
                dst.write(hdr[:7] + b"\x00" * 9)
                src.seek(16)
                while True:
                    chunk = src.read(65536)
                    if not chunk:
                        break
                    dst.write(chunk)
            out = subprocess.check_output([sys.executable, "./fceumm-go/nesmapper.py", cmd, str(clean_path)])
            return int(out.strip())

    out = subprocess.check_output([sys.executable, "./fceumm-go/nesmapper.py", cmd, str(raw_path)])
    return int(out.strip())


def resolve_active_nes_boards(mappers_h: Path) -> Tuple[List[str], bool]:
    """Map active #define NES_MAPPER_xxx macros in build/mappers.h to exact board .c files."""
    active_mappers: Set[int] = set()
    has_nsf = False
    if mappers_h.exists():
        for line in mappers_h.read_text().splitlines():
            m = re.match(r"^\s*#define\s+NES_MAPPER_(\d+)\s*$", line)
            if m:
                active_mappers.add(int(m.group(1)))
            elif "NES_MAPPER_NSF" in line:
                has_nsf = True

    if not active_mappers:
        return [], has_nsf

    # 1. Extract required init functions from fceumm-go/src/ines.c bmap[]
    ines_src = Path("fceumm-go/src/ines.c").read_text(errors="replace")
    needed_syms: Set[str] = set()
    for m in re.finditer(r'INES_BOARD\s*\([^,]+,\s*(\d+)\s*,\s*([A-Za-z0-9_]+)\s*\)', ines_src):
        if int(m.group(1)) in active_mappers:
            needed_syms.add(m.group(2))

    # 2. Index symbol definitions across fceumm-go/src/boards/*.c
    boards_dir = Path("fceumm-go/src/boards")
    fast_core_dir = Path("Core/Src/porting/nes_fceu/fast_core")
    sym_to_file: Dict[str, Path] = {}
    file_text: Dict[Path, str] = {}
    def_re = re.compile(
        r"^[A-Za-z_][A-Za-z0-9_\s\*]*?\b([A-Za-z_][A-Za-z0-9_]*)\s*\(",
        re.MULTILINE,
    )
    skip_kw = {
        "if", "for", "while", "switch", "return", "sizeof", "else", "static",
        "FP_FASTAPASS", "FASTAPASS", "DECLFR", "DECLFW", "INLINE",
    }

    for cfile in sorted(boards_dir.glob("*.c")):
        if cfile.name in ("__dummy_mapper.c", "__serial.c"):
            continue
        txt = cfile.read_text(errors="replace")
        file_text[cfile] = txt
        for line in txt.splitlines():
            if line.startswith((" ", "\t", "#", "/", "*", "static ")):
                continue
            m = def_re.match(line)
            if m and m.group(1) not in skip_kw:
                sym_to_file.setdefault(m.group(1), cfile)

    # 3. Transitive closure over cross-board helper calls (e.g., GenMMC3_Init, Latch_Init, OPLL_new)
    selected: Set[Path] = set()
    queue: List[Path] = []
    for sym in sorted(needed_syms):
        if sym in sym_to_file and sym_to_file[sym] not in selected:
            selected.add(sym_to_file[sym])
            queue.append(sym_to_file[sym])

    # Build quick token lookup for exported board symbols
    exported_syms = set(sym_to_file.keys())
    call_re = re.compile(r"\b([A-Za-z_][A-Za-z0-9_]*)\s*\(")
    while queue:
        cur = queue.pop()
        for m in call_re.finditer(file_text[cur]):
            sym = m.group(1)
            if sym in exported_syms:
                dep = sym_to_file[sym]
                if dep not in selected:
                    selected.add(dep)
                    queue.append(dep)

    # Prefer local Core/Src/porting/nes_fceu/fast_core/<file> override if present
    result: List[str] = []
    for cfile in sorted(selected, key=lambda p: p.name):
        override = fast_core_dir / cfile.name
        result.append(str(override if override.exists() else cfile))
    return result, has_nsf


class ROM:
    def __init__(self, system_name: str, filepath: Path, extension: str, romdefs: dict, enable_save_default: bool):
        self.rom_id = 0
        self.path = filepath
        self.filename = filepath.with_suffix("").stem if filepath.suffix == ".lzma" else filepath.stem
        romdefs.setdefault(self.filename, {})
        self.romdef = romdefs[self.filename]
        self.romdef.setdefault("name", self.filename)
        self.romdef.setdefault("publish", "1")
        self.romdef.setdefault("embed", "1")
        self.romdef.setdefault("enable_save", "0")
        self.publish = self.romdef["publish"] == "1"
        self.embed = self.romdef["embed"] == "1"
        self.enable_save = (self.romdef["enable_save"] == "1") or enable_save_default
        self.system_name = system_name
        self.name = self.romdef["name"]
        self._mapper_cache = None

        obj_name = "".join(c if c.isalnum() else "_" for c in self.path.name)
        self.obj_path = "build/roms/" + obj_name + ".o"
        symbol_path = str(self.path.parent) + "/" + obj_name
        if self.embed:
            self.symbol = "_binary_" + "".join(c if c.isalnum() else "_" for c in symbol_path) + "_start"
        else:
            self.symbol = "0"

    @property
    def ext(self) -> str:
        return self.path.suffix[1:].lower()

    @property
    def size(self) -> int:
        return self.path.stat().st_size

    @property
    def mapper(self) -> int:
        if self._mapper_cache is not None:
            return self._mapper_cache
        if self.system_name == "Nintendo Entertainment System":
            self._mapper_cache = run_nesmapper("mapper", self.path)
        else:
            self._mapper_cache = 0
        return self._mapper_cache

    def get_cheat_codes(self):
        for suffix in (".cht", ".ggcodes"):
            gg_path = Path(self.path.parent, self.filename + suffix)
            if gg_path.exists():
                codes_and_descs = []
                for line in gg_path.read_text(encoding="utf-8", errors="replace").splitlines():
                    line = line.strip()
                    if not line or line.startswith("#") or line.startswith(";"):
                        continue
                    parts = line.split(",", 1)
                    code = "".join(parts[0].split()).upper()
                    if not code:
                        continue
                    desc = None
                    if len(parts) > 1:
                        desc = parts[1][:40].replace("\\", r"\\\\").replace('"', r'\"').strip()
                    codes_and_descs.append((code, desc))
                if len(codes_and_descs) > MAX_CHEAT_CODES:
                    print(f"INFO: {self.name} has more than {MAX_CHEAT_CODES} cheat codes. Truncating...")
                    codes_and_descs = codes_and_descs[:MAX_CHEAT_CODES]
                return codes_and_descs
        return []


class ROMParser:
    def __init__(self, args):
        self.args = args
        self.gcc_prefix = Path(os.environ.get("GCC_PATH", ""))

    def find_roms(self, system_name: str, folder: str, extension: str, romdefs: dict) -> List[ROM]:
        ext = extension.lower().lstrip(".")
        dot_ext = "." + ext
        roms_folder = Path(__file__).parent / "roms" / folder
        if not roms_folder.exists():
            return []

        rom_files = sorted(r for r in roms_folder.iterdir() if r.is_file() and r.name.lower().endswith(dot_ext))
        found = [ROM(system_name, rf, ext, romdefs, self.args.save) for rf in rom_files]
        for rom in found:
            if rom.name.endswith("_no_save"):
                rom.name = rom.name[:-8]
                rom.enable_save = False
        return found

    def generate_object_file(self, rom: ROM) -> str:
        subprocess.check_output([
            self.gcc_prefix / "arm-none-eabi-objcopy",
            "--rename-section",
            ".data=.extflash_game_rom,alloc,load,readonly,data,contents",
            "--set-section-alignment",
            ".data=32",
            "-I", "binary",
            "-O", "elf32-littlearm",
            "-B", "armv7e-m",
            str(rom.path),
            rom.obj_path,
        ])
        subprocess.check_output([
            self.gcc_prefix / "arm-none-eabi-ar",
            "-cr",
            "build/roms.a",
            rom.obj_path,
        ])
        return f"extern const uint8_t {rom.symbol}[];\n"

    def generate_save_entry(self, name: str, save_size: int) -> str:
        return f'uint8_t {name}[{save_size}]  __attribute__((section (".saveflash"))) __attribute__((aligned(4096)));\n'

    def generate_cheat_entry(self, prefix: str, num: int, codes_and_descs) -> str:
        codes = "{%s}" % ",".join(f'"{c}"' for (c, _d) in codes_and_descs)
        descs = "{%s}" % ",".join("NULL" if d is None else f'"{d}"' for (_c, d) in codes_and_descs)
        n = len(codes_and_descs)
        return (
            f"#if CHEAT_CODES == 1\n"
            f"const char* const {prefix}CODE_{num}[{n}] = {codes};\n"
            f"const char* const {prefix}DESC_{num}[{n}] = {descs};\n"
            f"const int {prefix}{num}_COUNT = {n};\n"
            f"#endif\n"
        )

    def generate_rom_entries(self, name: str, roms: List[ROM], save_prefix: str, system: str, cheat_prefix: str) -> str:
        body = ""
        pubcount = 0
        for i, rom in enumerate(roms):
            if not rom.publish:
                continue
            region = "REGION_PAL" if any(s in rom.filename for s in PAL_SUBSTRINGS) else "REGION_NTSC"
            body += ROM_ENTRY_TEMPLATE.format(
                rom_id=rom.rom_id,
                name=str(rom.name),
                size=rom.size,
                rom_entry=rom.symbol,
                save_entry=(save_prefix + str(i)) if rom.enable_save else "NULL",
                save_size=("sizeof(" + save_prefix + str(i) + ")") if rom.enable_save else "0",
                region=region,
                extension=rom.ext,
                system=system,
                cheat_codes=f"{cheat_prefix}CODE_{i}" if cheat_prefix else "NULL",
                cheat_descs=f"{cheat_prefix}DESC_{i}" if cheat_prefix else "0",
                cheat_count=f"{cheat_prefix}{i}_COUNT" if cheat_prefix else "0",
                mapper=rom.mapper,
                game_config=0xFF,
            )
            pubcount += 1
        return ROM_ENTRIES_TEMPLATE.format(name=name, body=body, rom_count=pubcount)

    def _compress_nes_rom(self, rom: ROM):
        if not rom.publish:
            return
        if rom.size > MAX_COMPRESSED_NES_SIZE:
            print(f"INFO: {rom.name} is too large to compress, skipping compression!")
            return
        out = Path(str(rom.path) + ".lzma")
        out.write_bytes(compress_lzma(rom.path.read_bytes()))

    def generate_system(
        self,
        out_c: str,
        system_name: str,
        variable_name: str,
        folder: str,
        extensions: List[str],
        save_prefix: str,
        romdefs: dict,
        cheat_prefix: str,
        current_id: int,
        compress: str = None,
        array_name: str = None,
        allow_save: bool = True,
    ):
        json_file = Path(__file__).parent / "roms" / f"{folder}.json"
        if json_file.exists():
            try:
                romdefs = json.loads(json_file.read_text())
            except Exception:
                pass

        roms_raw: List[ROM] = []
        for ext in extensions:
            roms_raw += self.find_roms(system_name, folder, ext, romdefs)

        roms_compressed: List[ROM] = []
        if compress == "lzma":
            for ext in extensions:
                roms_compressed += self.find_roms(system_name, folder, ext + ".lzma", romdefs)

        compressed_names = {r.name for r in roms_compressed}
        uncompressed_todo = [r for r in roms_raw if r.name not in compressed_names]

        if uncompressed_todo and compress == "lzma" and variable_name == "nes_system":
            iterator = tqdm(uncompressed_todo) if tqdm else uncompressed_todo
            for r in iterator:
                if tqdm:
                    iterator.set_description(f"Compressing: {system_name} / {r.name}")
                self._compress_nes_rom(r)
            roms_compressed = []
            for ext in extensions:
                roms_compressed += self.find_roms(system_name, folder, ext + ".lzma", romdefs)
            compressed_names = {r.name for r in roms_compressed}

        roms = roms_compressed + [r for r in roms_raw if r.name not in compressed_names]
        roms.sort(key=lambda r: r.filename.lower())

        has_fds = any(
            (r.path.with_suffix("").suffix.lower() if r.ext == "lzma" else "." + r.ext) == ".fds"
            for r in roms if r.publish
        )

        for rom in roms:
            rom.rom_id = current_id
            current_id += 1
            if not allow_save:
                rom.enable_save = False

        system_save_size = 0
        total_save_size = 0
        total_rom_size = 0
        pubcount = sum(1 for r in roms if r.publish)
        save_size = SAVE_SIZES.get(folder, 0) if allow_save else 0
        arr_sym = array_name if array_name else (folder + "_roms")

        out_lines = [SYSTEM_PROTO_TEMPLATE.format(name=variable_name)]
        for i, rom in enumerate(roms):
            if not rom.publish:
                continue
            if folder == "nes":
                save_size = run_nesmapper("savesize", rom.path)

            if rom.enable_save and save_size > 0:
                rom_save_size = ((save_size + 4095) // 4096) * 4096
                total_save_size += rom_save_size
                system_save_size = max(system_save_size, rom_save_size)
            else:
                rom.enable_save = False
            total_rom_size += rom.size

            if rom.embed:
                out_lines.append(self.generate_object_file(rom))
            if rom.enable_save:
                out_lines.append(self.generate_save_entry(save_prefix + str(i), save_size))
            if cheat_prefix:
                out_lines.append(self.generate_cheat_entry(cheat_prefix, i, rom.get_cheat_codes()))

        out_lines.append(self.generate_rom_entries(arr_sym, roms, save_prefix, variable_name, cheat_prefix))
        out_lines.append(
            SYSTEM_TEMPLATE.format(
                name=variable_name,
                system_name=system_name,
                variable_name=arr_sym,
                extension=folder,
                roms_count=pubcount,
            )
        )
        self.write_if_changed(out_c, "".join(out_lines))
        return system_save_size, total_save_size, total_rom_size, current_id, has_fds

    def write_if_changed(self, path: str, data: str):
        p = Path(path)
        if p.exists() and p.read_text(encoding=self.args.codepage, errors="replace") == data:
            return
        p.write_text(data, encoding=self.args.codepage)

    def parse(self):
        larger_save_size = 0
        total_save_size = 0
        total_rom_size = 0
        current_id = 0
        build_config = ""

        json_file = Path(__file__).parent / "roms" / "roms.json"
        romdef = {}
        if json_file.exists():
            try:
                romdef = json.loads(json_file.read_text())
            except Exception:
                romdef = {}
        romdef.setdefault("nes", {})
        romdef.setdefault("nes_bios", {})
        romdef.setdefault("cps1", {})
        romdef.setdefault("neogeo", {})
        romdef.setdefault("neogeo_bios", {})
        romdef.setdefault("snes", {})
        romdef.setdefault("md", {})

        # Auto-pack raw CPS1 .zip archives into .cps1x bundles when cps1_pack is built
        cps1_packer = Path("tools/cps1_packer/cps1_pack")
        cps1_dir = Path("roms/cps1")
        if cps1_dir.exists() and cps1_packer.exists():
            for zf in sorted(cps1_dir.glob("*.zip")):
                out_cps1x = zf.with_suffix(".cps1x")
                if not out_cps1x.exists() or zf.stat().st_mtime > out_cps1x.stat().st_mtime:
                    print(f"[ CPS1-PACK ] {zf.name} -> {out_cps1x.name}")
                    subprocess.check_call([str(cps1_packer), str(zf), str(out_cps1x), "--hd"])

        # Auto-pack raw SNES .sfc/.smc ROMs into 8KB LZ4-HC .snesx bundles when snes_pack is built
        snes_packer = Path("tools/snes_packer/snes_pack")
        snes_dir = Path("roms/snes")
        if snes_dir.exists() and snes_packer.exists():
            for sf in sorted(list(snes_dir.glob("*.sfc")) + list(snes_dir.glob("*.smc"))):
                out_snesx = sf.with_suffix(".snesx")
                if not out_snesx.exists() or sf.stat().st_mtime > out_snesx.stat().st_mtime:
                    print(f"[ SNES-PACK ] {sf.name} -> {out_snesx.name}")
                    subprocess.check_call([str(snes_packer), str(sf), str(out_snesx)])

        # Auto-pack raw Genesis .md/.bin/.smd/.gen ROMs into 16KB LZ4-HC .mdx bundles when gen_pack is built
        gen_packer = Path("tools/gen_packer/gen_pack")
        gen_dir = Path("roms/md")
        if gen_dir.exists() and gen_packer.exists():
            raw_md = []
            for pat in ("*.md", "*.bin", "*.smd", "*.gen"):
                raw_md.extend(gen_dir.glob(pat))
            for mf in sorted(raw_md):
                out_mdx = mf.with_suffix(".mdx")
                if not out_mdx.exists() or mf.stat().st_mtime > out_mdx.stat().st_mtime:
                    print(f"[ GEN-PACK ] {mf.name} -> {out_mdx.name}")
                    subprocess.check_call([str(gen_packer), str(mf), str(out_mdx)])

        # Recreate build/mappers.h cleanly
        mappers_file = Path("build/mappers.h")
        mappers_file.write_text("")

        sys_save, save_sz, nes_rom_sz, current_id, has_fds = self.generate_system(
            "Core/Src/retro-go/nes_roms.c",
            "Nintendo Entertainment System",
            "nes_system",
            "nes",
            ["nes", "fds", "nsf"],
            "SAVE_NES_",
            romdef["nes"],
            "GG_NES_",
            current_id,
            self.args.compress,
        )
        total_save_size += save_sz
        total_rom_size += nes_rom_sz
        larger_save_size = max(larger_save_size, sys_save)
        if nes_rom_sz > 0:
            build_config += "#define ENABLE_EMULATOR_NES\n"
        build_config += f"#define ENABLE_NES_FDS {1 if has_fds else 0}\n"

        # NES FDS BIOS (only embed if FDS games are present)
        bios_exts = ["rom", "nes"] if has_fds else []
        _, save_sz, rom_sz, current_id, _ = self.generate_system(
            "Core/Src/retro-go/nes_bios.c",
            "NES_BIOS",
            "nes_bios",
            "nes_bios",
            bios_exts,
            "SAVE_NESB_",
            romdef["nes_bios"],
            None,
            current_id,
        )
        total_save_size += save_sz
        total_rom_size += rom_sz

        # Capcom CPS-1 XIP bundles (.cps1x)
        sys_save, save_sz, cps1_rom_sz, current_id, _ = self.generate_system(
            "Core/Src/retro-go/cps1_roms.c",
            "Capcom CPS-1",
            "cps1_system",
            "cps1",
            ["cps1x"],
            "SAVE_CPS1_",
            romdef["cps1"],
            "CHT_CPS1_",
            current_id,
        )
        total_save_size += save_sz
        total_rom_size += cps1_rom_sz
        larger_save_size = max(larger_save_size, sys_save)
        if cps1_rom_sz > 0:
            build_config += "#define ENABLE_EMULATOR_CPS1\n"

        # SNK Neo Geo MVS XIP bundles (.mvsx) + shared BIOS (mvs_bios.bin)
        sys_save, save_sz, mvs_rom_sz, current_id, _ = self.generate_system(
            "Core/Src/retro-go/neogeo_roms.c",
            "SNK Neo Geo MVS",
            "neogeo_system",
            "neogeo",
            ["mvsx"],
            "SAVE_MVS_",
            romdef["neogeo"],
            "CHT_MVS_",
            current_id,
        )
        total_save_size += save_sz
        total_rom_size += mvs_rom_sz
        larger_save_size = max(larger_save_size, sys_save)
        if mvs_rom_sz > 0:
            build_config += "#define ENABLE_EMULATOR_MVS\n"

        mvs_bios_exts = ["bin"] if mvs_rom_sz > 0 else []
        _, save_sz, mvs_bios_sz, current_id, _ = self.generate_system(
            "Core/Src/retro-go/neogeo_bios.c",
            "Neo Geo BIOS",
            "neogeo_bios",
            "neogeo",
            mvs_bios_exts,
            "SAVE_MVSB_",
            romdef["neogeo_bios"],
            None,
            current_id,
            array_name="neogeo_bios_roms",
            allow_save=False,
        )
        total_save_size += save_sz
        total_rom_size += mvs_bios_sz
        if mvs_rom_sz > 0 and mvs_bios_sz == 0:
            print("Error: Found .mvsx ROMs in roms/neogeo/ but missing shared BIOS roms/neogeo/mvs_bios.bin!")
            sys.exit(1)

        # Super NES (.snesx 8KB LZ4-HC paged XIP bundles)
        sys_save, save_sz, snes_rom_sz, current_id, _ = self.generate_system(
            "Core/Src/retro-go/snes_roms.c",
            "Super Nintendo Entertainment System",
            "snes_system",
            "snes",
            ["snesx"],
            "SAVE_SNES_",
            romdef["snes"],
            "CHT_SNES_",
            current_id,
        )
        total_save_size += save_sz
        total_rom_size += snes_rom_sz
        larger_save_size = max(larger_save_size, sys_save)
        if snes_rom_sz > 0:
            build_config += "#define ENABLE_EMULATOR_SNES\n"

        # Sega Genesis / Mega Drive (.mdx 16KB LZ4-HC paged XIP bundles)
        sys_save, save_sz, gen_rom_sz, current_id, _ = self.generate_system(
            "Core/Src/retro-go/gen_roms.c",
            "Sega Genesis",
            "gen_system",
            "md",
            ["mdx"],
            "SAVE_GEN_",
            romdef["md"],
            "CHT_GEN_",
            current_id,
            array_name="gen_roms",
        )
        total_save_size += save_sz
        total_rom_size += gen_rom_sz
        larger_save_size = max(larger_save_size, sys_save)
        if gen_rom_sz > 0 or os.environ.get("FORCE_ENABLE_GEN") == "1":
            build_config += "#define ENABLE_EMULATOR_GEN\n"

        total_size = total_save_size + total_rom_size
        if total_size == 0:
            print("No roms found! Add .nes, .cps1x, .mvsx, .snesx, or .mdx ROMs under roms/")
            sys.exit(1)

        if self.args.verbose:
            print(
                f"Save data:\t{total_save_size} bytes\n"
                f"ROM data:\t{total_rom_size} bytes\n"
                f"Total:\t\t{total_size} / {self.args.flash_size} bytes (plus metadata)."
            )

        if total_size > self.args.flash_size:
            print(f"Error: External flash will overflow! Need at least {total_size / 1024 / 1024:.2f} MB")
            Path("build/roms.a").unlink(missing_ok=True)
            sys.exit(1)

        # Emit build/nes_boards.mk with ONLY the active NES board .c files (saves ~247 compiles!)
        board_sources, has_nsf = resolve_active_nes_boards(mappers_file)
        if has_fds:
            board_sources += ["fceumm-go/src/fds.c", "fceumm-go/src/fds_apu.c"]
        if has_nsf:
            board_sources += ["fceumm-go/src/nsf.c"]
        boards_mk = "# Auto-generated by parse_roms.py - active NES board & optional sources only\n"
        boards_mk += "NES_BOARD_C_SOURCES := " + " \\\n\t".join(board_sources) + "\n"
        self.write_if_changed("build/nes_boards.mk", boards_mk)

        build_config += f"#define ROM_COUNT {current_id}\n"
        build_config += f"#define MAX_CHEAT_CODES {MAX_CHEAT_CODES}\n"

        self.write_if_changed("build/saveflash.ld", f"__SAVEFLASH_LENGTH__ = {total_save_size};\n")
        off_len = larger_save_size if self.args.off_saveflash == 1 else 0
        self.write_if_changed("build/offsaveflash.ld", f"__OFFSAVEFLASH_LENGTH__ = {off_len};\n")
        self.write_if_changed("build/cacheflash.ld", "__CACHEFLASH_LENGTH__ = 0;\n")
        self.write_if_changed("build/config.h", build_config)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Import NES & CPS1 ROMs into the G&W build")
    parser.add_argument("--flash-size", "-s", type=int, default=16 * 1024 * 1024)
    parser.add_argument("--codepage", type=str, default="iso-8859-1")
    parser.add_argument("--off_saveflash", type=int, default=0)
    parser.add_argument("--compress", choices=["lzma"], type=str, default=None)
    parser.add_argument("--no-save", dest="save", action="store_false")
    parser.add_argument("--verbose", action="store_true")
    parser.set_defaults(save=True)
    args = parser.parse_args()

    Path("build/roms").mkdir(mode=0o755, parents=True, exist_ok=True)

    # Disallow loose .zip/.7z outside roms/cps1/
    bad_zips = [p for p in Path("roms").glob("*/*.zip") if p.parent.name != "cps1"]
    bad_zips.extend(Path("roms").glob("*/*.7z"))
    if bad_zips:
        print("\nzip and/or 7z rom files found outside roms/cps1/. Please extract and delete them:")
        for f in bad_zips:
            print(f"    {f}")
        sys.exit(1)

    ROMParser(args).parse()
