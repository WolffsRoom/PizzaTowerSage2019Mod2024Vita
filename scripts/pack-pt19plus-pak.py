#!/usr/bin/env python3
"""
Packs Pizza Tower '19 Plus: SAGE Demo Vita assets into two uncompressed BPAK v1 archives:
  1. pt19plus_data.pak: data.win, Data/*, Libraries/*, sound_wav/*, fmod_events.txt, room-texture-manifest.rtm
  2. pt19plus_tex.pak:  pvr/*.bc3.pvr + texture-cache/*.r444 (20-byte header stub for BC3 pages, full R444 for non-BC3 pages)

Format: BPAK v1 (little-endian, 64-byte aligned payloads)
  Header (24 bytes):
    magic[4]       = b"BPAK"
    version (u32)  = 1
    entryCount(u32)
    flags (u32)    = 0
    tableOffset(u64)
  Payloads:
    Each entry padded to 64-byte alignment
  Entry table at tableOffset:
    For each entry:
      pathLen (u32)
      dataOffset (u64)
      dataSize (u64)
      path (UTF-8 bytes, forward slashes, no leading slash)
"""

import os
import struct
import sys
from pathlib import Path

BPAK_MAGIC = b"BPAK"
BPAK_VERSION = 1
HEADER_SIZE = 24
ALIGN = 64
R444_HEADER_BYTES = 20


def write_pak(out_path: Path, items: list[tuple[str, bytes | Path]]) -> tuple[int, int]:
    """Write a BPAK v1 archive. Each item is (rel_path, Path or raw bytes)."""
    out_path.parent.mkdir(parents=True, exist_ok=True)
    records: list[tuple[str, int, int]] = []

    with open(out_path, "wb") as out:
        # Reserve header
        out.write(b"\x00" * HEADER_SIZE)

        for rel_path, src in sorted(items, key=lambda kv: kv[0].lower()):
            rel_norm = rel_path.replace("\\", "/").lstrip("/")
            # Align payload to 64 bytes
            cur = out.tell()
            pad = (ALIGN - (cur % ALIGN)) % ALIGN
            if pad:
                out.write(b"\x00" * pad)
            data_off = out.tell()

            if isinstance(src, (bytes, bytearray)):
                out.write(src)
                data_size = len(src)
            else:
                data_size = 0
                with open(src, "rb") as f:
                    while True:
                        chunk = f.read(1024 * 1024)
                        if not chunk:
                            break
                        out.write(chunk)
                        data_size += len(chunk)

            records.append((rel_norm, data_off, data_size))

        table_off = out.tell()
        for rel_norm, data_off, data_size in records:
            encoded = rel_norm.encode("utf-8")
            out.write(struct.pack("<IQQ", len(encoded), data_off, data_size))
            out.write(encoded)

        total_size = out.tell()
        out.seek(0)
        out.write(struct.pack("<4sIIIQ", BPAK_MAGIC, BPAK_VERSION, len(records), 0, table_off))

    return len(records), total_size


def main() -> int:
    script_dir = Path(__file__).resolve().parent
    port_root = script_dir.parent
    data_vita = port_root / "data-vita"
    out_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else (port_root / "artifacts" / "pak")

    if not (data_vita / "data.win").is_file():
        print(f"ERROR: data.win not found in {data_vita}", file=sys.stderr)
        return 1

    # 1. Collect data pack entries
    data_items: list[tuple[str, bytes | Path]] = []
    for root_file in ("data.win", "fmod_events.txt", "room-texture-manifest.rtm", "texture_manifest.json"):
        fp = data_vita / root_file
        if fp.is_file():
            data_items.append((root_file, fp))

    for folder in ("Data", "Libraries", "sound_wav"):
        base = data_vita / folder
        if not base.is_dir():
            continue
        for fp in base.rglob("*"):
            if fp.is_file():
                rel = fp.relative_to(data_vita).as_posix()
                data_items.append((rel, fp))

    # 2. Collect texture pack entries (BC3 .pvr + 20-byte header stub for BC3 pages, full .r444 for non-BC3 pages)
    tex_items: list[tuple[str, bytes | Path]] = []
    bc3_pages: set[str] = set()
    pvr_dir = data_vita / "pvr"
    if pvr_dir.is_dir():
        for fp in pvr_dir.rglob("*.bc3.pvr"):
            if fp.is_file():
                rel = fp.relative_to(data_vita).as_posix()
                tex_items.append((rel, fp))
                # page_001.bc3.pvr -> page_001
                bc3_pages.add(fp.name.split(".")[0].lower())

    tx_dir = data_vita / "texture-cache"
    stub_count = 0
    full_r444_count = 0
    saved_bytes = 0
    if tx_dir.is_dir():
        for fp in tx_dir.rglob("*"):
            if not fp.is_file():
                continue
            rel = fp.relative_to(data_vita).as_posix()
            stem = fp.stem.lower()
            if fp.suffix.lower() == ".r444" and stem in bc3_pages:
                with open(fp, "rb") as f:
                    hdr = f.read(R444_HEADER_BYTES)
                if len(hdr) == R444_HEADER_BYTES:
                    tex_items.append((rel, hdr))
                    stub_count += 1
                    saved_bytes += fp.stat().st_size - R444_HEADER_BYTES
                    continue
            tex_items.append((rel, fp))
            if fp.suffix.lower() == ".r444":
                full_r444_count += 1

    data_pak = out_dir / "pt19plus_data.pak"
    tex_pak = out_dir / "pt19plus_tex.pak"

    d_cnt, d_sz = write_pak(data_pak, data_items)
    t_cnt, t_sz = write_pak(tex_pak, tex_items)

    print(f"Generated {data_pak}: {d_cnt} entries, {d_sz / (1024 * 1024):.2f} MiB")
    print(f"Generated {tex_pak}: {t_cnt} entries, {t_sz / (1024 * 1024):.2f} MiB "
          f"(BC3={len(bc3_pages)}, R444_stubs={stub_count}, R444_full={full_r444_count}, "
          f"dedup_saved={saved_bytes / (1024 * 1024):.1f} MiB)")
    print(f"Total pak payload: {(d_sz + t_sz) / (1024 * 1024):.2f} MiB")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
