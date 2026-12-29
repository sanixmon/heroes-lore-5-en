#!/usr/bin/env python3
"""Parse Heroes Lore 5 .cif sprite animation files and compose frames.

Format (reverse engineered from libHeroesLore5.so SPRITE_DATA::LoadSprData):

  u8 layer_count
  u8 layer_meta[layer_count]      # per-layer extra ids (unused for drawing)
  u8 anim_count
  for each anim:
      u8 sub_count
      for each sub:
          u8 frame_count
          for each frame:
              s8 record_count
              record[record_count]

Mode 0 (monsters) record: 4 bytes
  b0: bits0-4 layer index, bits5-6 blend mode, bit7 extended
  b1: source frame index in the layer image
  b2: x offset (s8)
  b3: y offset (s8)
  extended adds 5 bytes (rotation/scale), rarely used

Mode 1 (heroes) record: 5 bytes
  b0 same
  b1 source frame
  b2,b3,b4: 12-bit signed x (b2 + high nibble of b3) and y (b4 + low nibble of b3)
"""
from __future__ import annotations

import struct
from dataclasses import dataclass, field
from pathlib import Path


@dataclass
class Record:
    layer: int
    frame: int
    x: int
    y: int
    blend: int
    extended: bool
    ext_data: list[int] = field(default_factory=list)

@dataclass
class Frame:
    records: list[Record] = field(default_factory=list)


@dataclass
class Cif:
    layer_count: int
    layer_meta: list[int]
    anims: list[list[list[Frame]]]   # [anim][sub][frame]


def _signed12(v: int) -> int:
    v &= 0xFFF
    return v - 0x1000 if v & 0x800 else v


def parse_cif(data: bytes, mode: int) -> Cif:
    pos = 0
    layer_count = data[pos]; pos += 1
    layer_meta = list(data[pos:pos + layer_count]); pos += layer_count
    anim_count = data[pos]; pos += 1

    anims: list[list[list[Frame]]] = []
    for _ in range(anim_count):
        sub_count = data[pos]; pos += 1
        subs: list[list[Frame]] = []
        for _ in range(sub_count):
            frame_count = data[pos]; pos += 1
            frames: list[Frame] = []
            for _ in range(frame_count):
                n = struct.unpack_from('<b', data, pos)[0]; pos += 1
                fr = Frame()
                if n > 0:
                    for _ in range(n):
                        b0 = data[pos]
                        if b0 == 0x7F:
                            pos += 5 if mode == 1 else 4
                            continue
                        ext = bool(b0 & 0x80)
                        if mode == 1:
                            frame = data[pos + 1]
                            x = _signed12((data[pos + 2] << 4) | (data[pos + 3] >> 4))
                            y = _signed12(data[pos + 4] | ((data[pos + 3] & 0xF) << 8))
                            size = 5
                        else:
                            frame = data[pos + 1]
                            x = data[pos + 2]
                            if x >= 128:
                                x -= 256
                            y = data[pos + 3]
                            if y >= 128:
                                y -= 256
                            size = 4
                        ext_bytes: list[int] = []
                        if ext:
                            ext_bytes = list(data[pos + size : pos + size + 5])
                        fr.records.append(Record(b0 & 0x1F, frame, x, y,
                                                 (b0 >> 5) & 3, ext, ext_bytes))
                        pos += size + (5 if ext else 0)
                frames.append(fr)
            subs.append(frames)
        anims.append(subs)
    return Cif(layer_count, layer_meta, anims)


def load_cif(path: Path, mode: int) -> Cif:
    return parse_cif(path.read_bytes(), mode)


class SheetLayer:
    """One loaded .mgr image atlas with its frame rects."""

    def __init__(self, png_path: Path, meta_path: Path, palette: dict | None = None):
        import json
        from PIL import Image
        meta = json.loads(meta_path.read_text())
        self.image = Image.open(png_path).convert('RGBA')
        self.frames = meta['frames']
        if palette:
            self.image = apply_palette(self.image, palette)

    def tile(self, index: int):
        fr = self.frames[index]
        return self.image.crop((fr['x'], fr['y'], fr['x'] + fr['w'], fr['y'] + fr['h']))


def apply_palette(image, mapping: dict[tuple[int, int, int], tuple[int, int, int]]):
    px = image.load()
    w, h = image.size
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            t = mapping.get((r, g, b))
            if t is not None:
                px[x, y] = (t[0], t[1], t[2], a)
    return image


def palette_map(pal_json: dict) -> dict[tuple[int, int, int], tuple[int, int, int]]:
    """pal .json entries are (from,to) rgb565 pairs."""
    out = {}
    for e in pal_json.get('entries', []):
        src = tuple(e['rgb888_lo'])
        dst = tuple(e['rgb888_hi'])
        out[src] = dst
    return out


def compose_frame(records: list[Record], layers: dict[int, SheetLayer], pad: int = 4):
    """Compose one frame. Returns (RGBA image, anchor_x, anchor_y).

    Anchor is the character origin (0,0) inside the returned image.
    """
    from PIL import Image
    if not records:
        return Image.new('RGBA', (1, 1)), 0, 0
    minx = min(r.x for r in records)
    miny = min(r.y for r in records)
    maxx = maxx2 = max(r.x + layers[r.layer].frames[r.frame]['w'] for r in records)
    maxy = max(r.y + layers[r.layer].frames[r.frame]['h'] for r in records)
    w = maxx - minx + pad * 2
    h = maxy - miny + pad * 2
    img = Image.new('RGBA', (w, h), (0, 0, 0, 0))
    for r in records:
        tile = layers[r.layer].tile(r.frame)
        img.alpha_composite(tile, (r.x - minx + pad, r.y - miny + pad))
    return img, -minx + pad, -miny + pad


def anim_bounds(cif: Cif, layers: dict[int, SheetLayer]):
    """Compute union bounds over every frame in the cif (relative to origin)."""
    minx = miny = 10 ** 9
    maxx = maxy = -10 ** 9
    for anim in cif.anims:
        for sub in anim:
            for fr in sub:
                for r in fr.records:
                    lf = layers[r.layer].frames[r.frame]
                    minx = min(minx, r.x)
                    miny = min(miny, r.y)
                    maxx = max(maxx, r.x + lf['w'])
                    maxy = max(maxy, r.y + lf['h'])
    if minx > maxx:
        return (0, 0, 1, 1)
    return (minx, miny, maxx, maxy)
