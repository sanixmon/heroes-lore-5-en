#!/usr/bin/env python3
"""
hl5_extract.py — Heroes Lore 5 VFS -> Godot-friendly asset extractor

Extracts the following from assets/data.vfs.mp3 (or any HL5 VFS):
  * .mgr  -> atlas PNG + JSON frame manifest   (4/8bpp paletted, RGB565 palettes)
  * .gbm  -> PNG + JSON frame manifest
  * .ogg  -> copied as-is (Ogg Vorbis)
  * .fnt  -> glyph atlas PNG + BMFont .fnt (english) / raw atlas (korean)
  * .dat  -> JSON (text CSV tables via hl5_formats schema; binary rows base64)
  * .scn  -> JSON (scene header, strings, script bytecode base64)
  * .pal  -> JSON (palette entries, raw + RGB565 + RGB888)
  * rest  -> raw copy (cif/ext/par/mon ai/md/...)

Layout:
  <out>/graphics/<dir>/<name>.png / .json
  <out>/audio/<dir>/<name>.ogg
  <out>/fonts/<name>.png / .fnt
  <out>/data/<dir>/<name>.json
  <out>/raw/<vfs path>
  <out>/manifest.json

Usage:
  python3 tools/hl5_extract.py --vfs android/app/src/main/assets/data.vfs.mp3 \
      --out ~/mobile/hl5-godot/assets
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import struct
import sys
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Tuple

from PIL import Image

TOOLS_DIR = Path(__file__).resolve().parent
if str(TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(TOOLS_DIR))

from hl5_vfs import VfsArchive, VfsEntry  # noqa: E402
import hl5_formats as fmt  # noqa: E402

TRANSPARENT_RGB565 = 0xF81F
DEFAULT_SHEET_WIDTH = 1024


# --------------------------------------------------------------------------
# helpers
# --------------------------------------------------------------------------

def rgb565_to_rgb888(v: int) -> Tuple[int, int, int]:
    r = ((v >> 11) & 0x1F) * 255 // 31
    g = ((v >> 5) & 0x3F) * 255 // 63
    b = (v & 0x1F) * 255 // 31
    return r, g, b


def ensure_dir(p: Path) -> None:
    p.parent.mkdir(parents=True, exist_ok=True)


def rel_parts(vfs_path: str, strip_prefix: str = "c/") -> Path:
    p = vfs_path.lstrip("/")
    if p.startswith(strip_prefix):
        p = p[len(strip_prefix):]
    return Path(p)


# --------------------------------------------------------------------------
# image codec
# --------------------------------------------------------------------------

@dataclass
class RawImage:
    w: int
    h: int
    bpp: int
    palette: List[int]
    pixels: bytes          # 4bpp packed (stride=(w+1)//2) or 8bpp raw
    transparent: int = -1


def decode_gbm(data: bytes, off: int = 0) -> Tuple[RawImage, int]:
    """Decode one GBM image. Returns (image, end_offset)."""
    if off + 6 > len(data):
        raise ValueError("truncated gbm header")
    flags = data[off]
    pal_count = data[off + 1]
    w, h = struct.unpack_from("<HH", data, off + 2)
    bpp = flags & 0x0F
    if bpp not in (4, 8):
        raise ValueError(f"unsupported bpp {bpp} (flags=0x{flags:02x})")
    if w <= 0 or h <= 0 or w > 4096 or h > 8192:
        raise ValueError(f"bad dimensions {w}x{h}")

    p = off + 6
    pal_bytes = pal_count * 2
    if p + pal_bytes > len(data):
        raise ValueError("truncated palette")
    palette = list(struct.unpack_from(f"<{pal_count}H", data, p)) if pal_count else []
    p += pal_bytes

    stride = (w + 1) // 2 if bpp == 4 else w
    size = stride * h
    if p + size > len(data):
        raise ValueError(f"truncated pixels (need {size}, have {len(data) - p})")
    pixels = data[p:p + size]
    p += size

    transparent = -1
    for i, c in enumerate(palette):
        if c == TRANSPARENT_RGB565:
            transparent = i
            break
    return RawImage(w, h, bpp, palette, pixels, transparent), p


def decode_mgr(data: bytes) -> List[RawImage]:
    """Decode a .mgr container: u32 count, then per image u32 size + GBM."""
    if len(data) < 4:
        raise ValueError("truncated mgr")
    count = struct.unpack_from("<I", data, 0)[0]
    if count > 10000:
        raise ValueError(f"suspicious mgr count {count}")
    off = 4
    images: List[RawImage] = []
    for i in range(count):
        if off + 4 > len(data):
            raise ValueError(f"truncated mgr at image {i}")
        size = struct.unpack_from("<I", data, off)[0]
        off += 4
        img, end = decode_gbm(data, off)
        if end - off != size:
            raise ValueError(f"mgr image {i}: size field {size} != decoded {end - off}")
        images.append(img)
        off = end
    if off != len(data):
        raise ValueError(f"mgr trailing bytes: {len(data) - off}")
    return images


def render_rgba(img: RawImage) -> Image.Image:
    im = Image.new("RGBA", (img.w, img.h), (0, 0, 0, 0))
    px = im.load()
    pal = [rgb565_to_rgb888(c) for c in img.palette]
    if not pal:
        pal = [(i, i, i) for i in range(256)]
    transparent = img.transparent

    if img.bpp == 4:
        stride = (img.w + 1) // 2
        for y in range(img.h):
            base = y * stride
            for x in range(img.w):
                byte = img.pixels[base + (x >> 1)]
                idx = (byte >> 4) if (x & 1) == 0 else (byte & 0x0F)
                if idx == transparent:
                    continue
                c = pal[idx] if idx < len(pal) else (255, 0, 255)
                px[x, y] = (c[0], c[1], c[2], 255)
    else:
        for y in range(img.h):
            base = y * img.w
            for x in range(img.w):
                idx = img.pixels[base + x]
                if idx == transparent:
                    continue
                c = pal[idx] if idx < len(pal) else (255, 0, 255)
                px[x, y] = (c[0], c[1], c[2], 255)
    return im


def pack_sheet(images: List[RawImage], max_width: int = DEFAULT_SHEET_WIDTH):
    """Shelf-pack images preserving order. Returns (sheet, placements)."""
    sizes = [(im.w, im.h) for im in images]
    x = y = row_h = 0
    placements: List[Tuple[int, int]] = []
    sheet_w = 0
    for w, h in sizes:
        if x > 0 and x + w > max_width:
            x = 0
            y += row_h
            row_h = 0
        placements.append((x, y))
        x += w
        row_h = max(row_h, h)
        sheet_w = max(sheet_w, x)
    sheet_h = y + row_h
    sheet = Image.new("RGBA", (max(1, sheet_w), max(1, sheet_h)), (0, 0, 0, 0))
    for im, (px, py) in zip(images, placements):
        sheet.alpha_composite(render_rgba(im), (px, py))
    return sheet, placements


# --------------------------------------------------------------------------
# fonts (HNF)
# --------------------------------------------------------------------------

def export_font(name: str, data: bytes, out_dir: Path) -> dict:
    if data[:3] != b"HNF":
        raise ValueError("not an HNF font")
    version = data[3]
    gw = data[4]
    gh = data[5]
    row_bytes = 1 if gw <= 8 else 2
    glyph_bytes = row_bytes * gh
    body = data[16:]
    glyph_count = len(body) // glyph_bytes
    trailer = len(body) - glyph_count * glyph_bytes

    cols = 16
    rows = (glyph_count + cols - 1) // cols
    atlas = Image.new("RGBA", (cols * gw, rows * gh), (0, 0, 0, 0))
    px = atlas.load()
    for gi in range(glyph_count):
        gx = (gi % cols) * gw
        gy = (gi // cols) * gh
        base = gi * glyph_bytes
        for y in range(gh):
            if row_bytes == 1:
                bits = body[base + y]
            else:
                bits = struct.unpack_from(">H", body, base + y * 2)[0]
            for x in range(gw):
                if (bits >> (gw - 1 - x)) & 1:
                    px[gx + x, gy + y] = (255, 255, 255, 255)

    ensure_dir(out_dir / f"{name}.png")
    atlas.save(out_dir / f"{name}.png")

    result = {
        "source": name,
        "version": version,
        "glyph_w": gw,
        "glyph_h": gh,
        "glyph_count": glyph_count,
        "trailer_bytes": trailer,
        "atlas": f"{name}.png",
        "atlas_size": [atlas.width, atlas.height],
        "glyph_columns": cols,
    }

    # English ASCII font: glyph index i == codepoint 0x20 + i (verified by rendering).
    if gw == 8 and name.startswith("eng"):
        lines = [
            'info face="HL5eng" size=%d bold=0 italic=0 charset="" unicode=1 '
            'stretchH=100 smooth=0 aa=1 padding=0,0,0,0 spacing=0,0 outline=0' % gh,
            'common lineHeight=%d base=%d scaleW=%d scaleH=%d pages=1 packed=0 '
            'alphaChnl=1 redChnl=0 greenChnl=0 blueChnl=0'
            % (gh, gh - 2, atlas.width, atlas.height),
            f'page id=0 file="{name}.png"',
            f"chars count={glyph_count}",
        ]
        for gi in range(glyph_count):
            cx = (gi % cols) * gw
            cy = (gi // cols) * gh
            lines.append(
                "char id=%d x=%d y=%d width=%d height=%d xoffset=0 yoffset=0 "
                "xadvance=6 page=0 chnl=15" % (0x20 + gi, cx, cy, gw, gh)
            )
        (out_dir / f"{name}.fnt").write_text("\n".join(lines) + "\n", encoding="utf-8")
        result["bmfont"] = f"{name}.fnt"

    (out_dir / f"{name}.json").write_text(json.dumps(result, indent=1), encoding="utf-8")
    return result


# --------------------------------------------------------------------------
# data codecs
# --------------------------------------------------------------------------

def export_dat(path: str, data: bytes) -> dict:
    if fmt.is_text_csv_file(path):
        kind, specs = fmt.get_csv_schema(path)
        rows = fmt.parse_csv_dat(path, data)
        return {
            "source": path,
            "kind": "text_csv",
            "schema": kind,
            "fields": [s.field_name for s in specs],
            "row_count": len(rows),
            "rows": rows,
        }

    # generic row container: [u16 count][u16 len][payload]...
    try:
        count = struct.unpack_from("<H", data, 0)[0]
        pos = 2
        rows_b64 = []
        for i in range(count):
            ln = struct.unpack_from("<H", data, pos)[0]
            pos += 2
            payload = data[pos:pos + ln]
            if len(payload) != ln:
                raise ValueError(f"row {i} truncated")
            rows_b64.append(base64.b64encode(payload).decode("ascii"))
            pos += ln
        return {
            "source": path,
            "kind": "binary_rows",
            "row_count": count,
            "trailing_bytes": len(data) - pos,
            "rows_b64": rows_b64,
        }
    except Exception:
        return {
            "source": path,
            "kind": "raw",
            "size": len(data),
            "data_b64": base64.b64encode(data).decode("ascii"),
        }


def export_scn(path: str, data: bytes) -> dict:
    scn = fmt.parse_scn_file(path, data)
    return {
        "source": path,
        "is_mtf": scn.is_mtf,
        "t": [scn.t1, scn.t2, scn.t3],
        "extra_magic_byte": scn.extra_magic_byte,
        "scene_header_b64": base64.b64encode(scn.scene_header).decode("ascii"),
        "scene_header_hex": scn.scene_header.hex(),
        "strings": [s.rstrip("\x00") for s in scn.strings],
        "scripts1_b64": base64.b64encode(scn.scripts1_prefix).decode("ascii"),
        "scripts2_b64": base64.b64encode(scn.scripts2_prefix).decode("ascii"),
    }


def export_pal(path: str, data: bytes) -> dict:
    count = data[0] if data else 0
    entries = []
    for i in range(count):
        raw = data[1 + i * 4:5 + i * 4]
        if len(raw) < 4:
            break
        lo, hi = struct.unpack("<HH", raw)
        entries.append({
            "raw_hex": raw.hex(),
            "u16": [lo, hi],
            "rgb565_lo": lo,
            "rgb565_hi": hi,
            "rgb888_lo": list(rgb565_to_rgb888(lo)),
            "rgb888_hi": list(rgb565_to_rgb888(hi)),
        })
    return {"source": path, "count": count, "entries": entries, "size": len(data)}


# --------------------------------------------------------------------------
# main extractor
# --------------------------------------------------------------------------

SKIP_EXTS = {".mmf"}          # redundant SMAF audio, OGG twins exist
SKIP_NAMES = {"__manifest__.bin", "version.txt"}


def main() -> int:
    ap = argparse.ArgumentParser(description="Extract HL5 VFS into Godot-ready assets")
    ap.add_argument("--vfs", required=True, help="path to data.vfs.mp3")
    ap.add_argument("--out", required=True, help="output asset directory")
    ap.add_argument("--only", default="graphics,audio,fonts,data,raw",
                    help="comma list of categories to extract")
    ap.add_argument("--sheet-width", type=int, default=DEFAULT_SHEET_WIDTH,
                    help="max atlas sheet width (default 1024)")
    ap.add_argument("--quiet", action="store_true")
    args = ap.parse_args()

    wanted = {c.strip() for c in args.only.split(",") if c.strip()}
    vfs_path = Path(args.vfs).expanduser().resolve()
    out = Path(args.out).expanduser().resolve()
    out.mkdir(parents=True, exist_ok=True)

    raw = vfs_path.read_bytes()
    archive = VfsArchive.from_bytes(raw)
    print(f"[+] VFS {vfs_path.name}: {len(archive.entries)} entries, {len(raw):,} bytes")
    print(f"[+] output: {out}")

    counts: Dict[str, int] = {}
    errors: List[dict] = []
    manifest: Dict[str, list] = {
        "graphics": [], "audio": [], "fonts": [], "data": [], "raw": [], "skipped": [],
    }

    def bump(key: str, n: int = 1) -> None:
        counts[key] = counts.get(key, 0) + n

    for entry in archive.entries:
        name = entry.name
        ext = Path(name).suffix.lower()
        if name in SKIP_NAMES:
            manifest["skipped"].append({"source": name, "reason": "meta"})
            continue
        if ext in SKIP_EXTS:
            manifest["skipped"].append({"source": name, "reason": "redundant audio"})
            continue

        try:
            # ---------------- graphics ----------------
            if ext == ".mgr" and "graphics" in wanted:
                rel = rel_parts(name)
                images = decode_mgr(entry.data)
                sheet, placements = pack_sheet(images, args.sheet_width)
                png_path = out / "graphics" / rel.with_suffix(".png")
                json_path = out / "graphics" / rel.with_suffix(".json")
                ensure_dir(png_path)
                sheet.save(png_path, compress_level=9)
                frames = []
                for i, (im, (x, y)) in enumerate(zip(images, placements)):
                    frames.append({
                        "i": i, "x": x, "y": y, "w": im.w, "h": im.h,
                        "bpp": im.bpp, "palette": len(im.palette),
                        "transparent": im.transparent,
                    })
                meta = {
                    "source": name, "kind": "mgr", "sheet": png_path.name,
                    "sheet_size": [sheet.width, sheet.height],
                    "frame_count": len(frames), "frames": frames,
                }
                json_path.write_text(json.dumps(meta, separators=(",", ":")), encoding="utf-8")
                manifest["graphics"].append({
                    "source": name, "png": str(png_path.relative_to(out)),
                    "meta": str(json_path.relative_to(out)),
                    "frames": len(frames), "size": [sheet.width, sheet.height],
                })
                bump("mgr_files"); bump("mgr_frames", len(frames))
                continue

            if ext == ".gbm" and "graphics" in wanted:
                rel = rel_parts(name)
                img, end = decode_gbm(entry.data, 0)
                if end != len(entry.data):
                    raise ValueError(f"gbm trailing bytes {len(entry.data) - end}")
                png_path = out / "graphics" / rel.with_suffix(".png")
                json_path = out / "graphics" / rel.with_suffix(".json")
                ensure_dir(png_path)
                render_rgba(img).save(png_path, compress_level=9)
                meta = {
                    "source": name, "kind": "gbm", "sheet": png_path.name,
                    "sheet_size": [img.w, img.h], "frame_count": 1,
                    "frames": [{"i": 0, "x": 0, "y": 0, "w": img.w, "h": img.h,
                                "bpp": img.bpp, "palette": len(img.palette),
                                "transparent": img.transparent}],
                }
                json_path.write_text(json.dumps(meta, separators=(",", ":")), encoding="utf-8")
                manifest["graphics"].append({
                    "source": name, "png": str(png_path.relative_to(out)),
                    "meta": str(json_path.relative_to(out)),
                    "frames": 1, "size": [img.w, img.h],
                })
                bump("gbm_files")
                continue

            # ---------------- audio ----------------
            if ext == ".ogg" and "audio" in wanted:
                rel = rel_parts(name)
                dst = out / "audio" / rel
                ensure_dir(dst)
                dst.write_bytes(entry.data)
                manifest["audio"].append({
                    "source": name, "path": str(dst.relative_to(out)), "size": len(entry.data),
                })
                bump("audio")
                continue

            # ---------------- fonts ----------------
            if ext == ".fnt" and "fonts" in wanted:
                stem = Path(name).stem
                res = export_font(stem, entry.data, out / "fonts")
                res["source"] = name
                manifest["fonts"].append(res)
                bump("fonts")
                continue

            # ---------------- data ----------------
            if ext == ".dat" and "data" in wanted:
                # encrypted/opaque calc tables -> raw
                if name.startswith("c/calc/"):
                    rel = rel_parts(name)
                    dst = out / "raw" / rel
                    ensure_dir(dst)
                    dst.write_bytes(entry.data)
                    manifest["raw"].append({"source": name, "path": str(dst.relative_to(out)),
                                            "size": len(entry.data), "reason": "encrypted"})
                    bump("raw")
                    continue
                rel = rel_parts(name)
                json_path = out / "data" / rel.with_suffix(".json")
                ensure_dir(json_path)
                meta = export_dat(name, entry.data)
                json_path.write_text(json.dumps(meta, ensure_ascii=False, separators=(",", ":")),
                                     encoding="utf-8")
                manifest["data"].append({"source": name, "json": str(json_path.relative_to(out)),
                                         "kind": meta["kind"]})
                bump("dat_" + meta["kind"])
                continue

            if ext == ".scn" and "data" in wanted:
                rel = rel_parts(name)
                json_path = out / "data" / rel.with_suffix(".json")
                ensure_dir(json_path)
                meta = export_scn(name, entry.data)
                json_path.write_text(json.dumps(meta, ensure_ascii=False, separators=(",", ":")),
                                     encoding="utf-8")
                manifest["data"].append({"source": name, "json": str(json_path.relative_to(out)),
                                         "kind": "scn"})
                bump("scn")
                continue

            if ext == ".pal" and "data" in wanted:
                rel = rel_parts(name)
                json_path = out / "data" / rel.with_suffix(".json")
                ensure_dir(json_path)
                meta = export_pal(name, entry.data)
                json_path.write_text(json.dumps(meta, separators=(",", ":")), encoding="utf-8")
                manifest["data"].append({"source": name, "json": str(json_path.relative_to(out)),
                                         "kind": "pal"})
                bump("pal")
                continue

            # ---------------- raw fallback ----------------
            if "raw" in wanted:
                rel = rel_parts(name)
                dst = out / "raw" / rel
                ensure_dir(dst)
                dst.write_bytes(entry.data)
                manifest["raw"].append({"source": name, "path": str(dst.relative_to(out)),
                                        "size": len(entry.data)})
                bump("raw")
                continue

        except Exception as exc:  # keep going, report at the end
            errors.append({"source": name, "error": f"{type(exc).__name__}: {exc}"})

    summary = {
        "generated_at": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "vfs": {
            "path": str(vfs_path), "entries": len(archive.entries),
            "size": len(raw), "sha256": hashlib.sha256(raw).hexdigest(),
        },
        "counts": counts,
        "errors": errors,
        **manifest,
    }
    (out / "manifest.json").write_text(json.dumps(summary, indent=1), encoding="utf-8")

    print("[+] counts:", json.dumps(counts, indent=None))
    if errors:
        print(f"[!] {len(errors)} errors")
        for e in errors[:10]:
            print("    -", e["source"], e["error"])
    total_bytes = sum(f.stat().st_size for f in out.rglob("*") if f.is_file())
    print(f"[+] total output: {total_bytes:,} bytes")
    print(f"[+] manifest: {out / 'manifest.json'}")
    return 1 if errors else 0


if __name__ == "__main__":
    raise SystemExit(main())
