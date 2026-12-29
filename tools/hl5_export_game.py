#!/usr/bin/env python3
"""Export Heroes Lore 5 sprites and data into a game-ready asset pack.

Reads the extracted VFS assets under ~/mobile/hl5-godot/assets and writes:
  assets/game/chars/heroes/<class>/sheet.png + sheet.json
  assets/game/chars/enemies/<slug>/sheet.png + sheet.json
  assets/game/data/classes.json
  assets/game/data/enemies.json
  assets/game/data/skills_all.json
  assets/game/arena/arena.png
  assets/game/font/eng.fnt + eng.png
  assets/game/audio/*.ogg
"""
from __future__ import annotations

import json
import math
import re
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
import hl5_cif as C  # noqa: E402

A = Path('/home/ubuntu/mobile/hl5-godot/assets')
OUT = A / 'game'
CHARS = OUT / 'chars'
FPS = {'idle': 6, 'walk': 10, 'run': 14, 'attack': 16, 'attack2': 16,
       'attack3': 15, 'hurt': 14, 'die': 9, 'special': 13, 'dash': 18,
       'whirlwind': 18, 'getup': 12, 'extra': 12}


# ---------------------------------------------------------------- utilities
def safe_name(name: str) -> str:
    name = name.replace('^', '').replace('~', '').replace('{', '').replace('}', '')
    name = name.lower().strip()
    name = re.sub(r'[^a-z0-9]+', '_', name).strip('_')
    return name or 'unnamed'


def clean_text(s: str) -> str:
    if not s:
        return ''
    s = re.sub(r'#\d+', '', s)
    s = s.replace('}', '').replace('{', '').replace('|', '').replace(';', ' ')
    s = re.sub(r'\s+', ' ', s)
    return s.strip()


def rgb888_to565(r: int, g: int, b: int) -> int:
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def load_palette(pal_id: int):
    if pal_id is None or pal_id == 0xFFFF:
        return None
    p = A / f'data/sp/pal/{pal_id:03d}.json'
    if not p.exists():
        return None
    d = json.load(open(p))
    out = {}
    for e in d.get('entries', []):
        out[e['rgb565_lo']] = tuple(e['rgb888_hi'])
    return out


def apply_palette_fast(image, mapping):
    """Color-key remap using RGB565 keys (matches engine ChangePal)."""
    if not mapping:
        return image
    px = image.load()
    w, h = image.size
    cache = {}
    for y in range(h):
        for x in range(w):
            r, g, b, a = px[x, y]
            if a == 0:
                continue
            key = (r, g, b)
            hit = cache.get(key)
            if hit is None:
                k565 = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
                dst = mapping.get(k565)
                hit = dst if dst is not None else -1
                cache[key] = hit
            if hit != -1:
                px[x, y] = (hit[0], hit[1], hit[2], a)
    return image


_LAYER_CACHE = {}


class Layer:
    def __init__(self, bank: str, idx: int, pal_id=None):
        self.bank = bank
        self.idx = idx
        base = A / f'graphics/sp/{bank}/{idx:03d}'
        self.png = base.with_suffix('.png')
        self.meta = base.with_suffix('.json')
        if idx < 0 or not self.png.exists():
            self.ok = False
            return
        self.ok = True
        import json as _json
        from PIL import Image
        key = (bank, idx, pal_id if pal_id is not None else 0xFFFF)
        cached = _LAYER_CACHE.get(key)
        if cached is not None:
            self.meta_data, self.frames, self.image = cached
            return
        self.meta_data = _json.load(open(self.meta))
        self.frames = self.meta_data['frames']
        self.image = Image.open(self.png).convert('RGBA')
        pal = load_palette(pal_id)
        if pal:
            apply_palette_fast(self.image, pal)
        _LAYER_CACHE[key] = (self.meta_data, self.frames, self.image)

    def tile(self, frame_idx: int):
        fr = self.frames[frame_idx]
        return self.image.crop((fr['x'], fr['y'], fr['x'] + fr['w'], fr['y'] + fr['h']))

    def size(self, frame_idx: int):
        fr = self.frames[frame_idx]
        return fr['w'], fr['h']


# ---------------------------------------------------------------- compositor
def compose_character(name, kind, cif_path, mode, layers_spec, anim_map, out_dir,
                      margin=6, cols=12, frame_prefix=''):
    """layers_spec: list[(bank, image_id, palette_id)] indexed by layer id.
    anim_map: list[(anim_name, anim_index)].
    """
    import json as _json
    from PIL import Image

    cif = C.load_cif(cif_path, mode)
    layers = {}
    for i, spec in enumerate(layers_spec):
        bank, idx, pal = spec
        lay = Layer(bank, idx, pal)
        if lay.ok:
            layers[i] = lay

    # pick frames
    selected = []          # (anim_name, sub, frame_obj, frame_index_in_anim)
    anims_out = {}
    for anim_name, aidx in anim_map:
        if aidx >= len(cif.anims):
            continue
        anim = cif.anims[aidx]
        subs_out = []
        for sub_idx, sub in enumerate(anim):
            ids = []
            for f_idx, fr in enumerate(sub):
                ids.append(len(selected))
                selected.append((anim_name, sub_idx, fr, f_idx))
            subs_out.append(ids)
        anims_out[anim_name] = {'fps': FPS.get(anim_name, 12), 'subs': subs_out,
                                'frames': [len(s) for s in anim]}

    if not selected:
        raise RuntimeError(f'{name}: no frames selected')

    def drawable(fr):
        out = []
        for r in fr.records:
            lay = layers.get(r.layer)
            if lay is None:
                continue
            if r.frame < 0 or r.frame >= len(lay.frames):
                continue
            if mode == 1 and r.layer == 4 and r.extended and r.ext_data and len(r.ext_data) >= 4:
                if r.ext_data[3] < 128:
                    continue
            out.append(r)
        return out

    def get_tile(r):
        tile = layers[r.layer].tile(r.frame)
        rx, ry = r.x, r.y
        if mode == 1 and r.extended and r.ext_data and len(r.ext_data) >= 5:
            angle = r.ext_data[2] * 2
            flags = r.ext_data[4]
            if flags & 1:
                tile = tile.transpose(Image.FLIP_LEFT_RIGHT)
            if flags & 2:
                tile = tile.transpose(Image.FLIP_TOP_BOTTOM)
            if angle != 0:
                tile_rot = tile.rotate(-angle, expand=True, resample=Image.NEAREST)
                dw = (tile_rot.width - tile.width) // 2
                dh = (tile_rot.height - tile.height) // 2
                tile = tile_rot
                rx -= dw
                ry -= dh
        return tile, rx, ry

    # union bounds relative to origin
    minx = miny = 10 ** 9
    maxx = maxy = -10 ** 9
    for _, _, fr, _ in selected:
        for r in drawable(fr):
            tile, rx, ry = get_tile(r)
            w, h = tile.size
            minx = min(minx, rx)
            miny = min(miny, ry)
            maxx = max(maxx, rx + w)
            maxy = max(maxy, ry + h)
    if minx > maxx:
        minx, miny, maxx, maxy = 0, 0, 1, 1
    minx = min(minx, 0); miny = min(miny, 0)
    maxx = max(maxx, 0); maxy = max(maxy, 0)
    left = minx - margin
    top = miny - margin
    W = maxx - minx + margin * 2
    H = maxy - miny + margin * 2

    n = len(selected)
    rows = (n + cols - 1) // cols
    sheet = Image.new('RGBA', (W * cols, H * rows), (0, 0, 0, 0))
    rects = []
    for i, (_, _, fr, _) in enumerate(selected):
        local = Image.new('RGBA', (W, H), (0, 0, 0, 0))
        for r in drawable(fr):
            tile, rx, ry = get_tile(r)
            local.alpha_composite(tile, (rx - left, ry - top))
        cx = (i % cols) * W
        cy = (i // cols) * H
        sheet.alpha_composite(local, (cx, cy))
        rects.append({'x': cx, 'y': cy, 'w': W, 'h': H})
    out_dir.mkdir(parents=True, exist_ok=True)
    sheet.save(out_dir / 'sheet.png')
    meta = {
        'name': name,
        'kind': kind,
        'frame_w': W,
        'frame_h': H,
        'cols': cols,
        'rows': rows,
        'anchor': [(-left), (-top)],
        'sheet': f'{out_dir.relative_to(OUT)}/sheet.png'.replace('\\', '/'),
        'frames': rects,
        'anims': anims_out,
    }
    # Visual ground alignment. The CIF origin is near the waist, so use the
    # idle frame's opaque bounds to find the actual feet and body height.
    if 'idle' in anims_out and anims_out['idle']['subs']:
        fid = anims_out['idle']['subs'][0][0]
        r = rects[fid]
        bb = sheet.crop((r['x'], r['y'], r['x'] + r['w'], r['y'] + r['h'])).getbbox()
        if bb:
            meta['body'] = [int(bb[0]), int(bb[1]), int(bb[2]), int(bb[3])]
            meta['foot'] = int(bb[3]) - meta['anchor'][1]
    with open(out_dir / 'sheet.json', 'w') as f:
        json.dump(meta, f, indent=1)
    print(f'  {name:22s} {n:4d} frames  {W}x{H}  sheet {sheet.width}x{sheet.height}')
    return meta


# ---------------------------------------------------------------- heroes
HEROES = [
    # id, display, cif, head, hands, body, legs, weapon, stats, skill rows
    dict(id='warrior', name='Warrior', cif=1, head=66, hands=4, body=4, legs=4, weapon=29,
         hp=320, atk=26, spd=62, reach=34, basic='Two-Hand Slash',
         skills=['Charge', 'Whirlwind Slash', 'Slam'],
         icons=[0, 14, 16, 33],
         color='#e05a3a'),
    dict(id='rogue', name='Rogue', cif=2, head=73, hands=10, body=10, legs=10, weapon=31,
         hp=240, atk=20, spd=82, reach=28, basic='Flurry',
         skills=['Shadowstep', 'Sever', 'Blade Storm'],
         icons=[11, 34, 41, 54],
         color='#d050a0'),
    dict(id='gunslinger', name='Gunslinger', cif=3, head=71, hands=0, body=20, legs=0, weapon=32,
         hp=220, atk=22, spd=68, reach=120, basic='Rapid Fire',
         skills=['Shotgun', 'Bombard', 'Shock Cannon'],
         icons=[43, 17, 36, 52],
         color='#c8a040'),
    dict(id='knight', name='Knight', cif=4, head=82, hands=0, body=30, legs=30, weapon=33,
         hp=380, atk=28, spd=52, reach=36, basic='Spearmanship',
         skills=['Flurry', 'Assault', 'Active Block'],
         icons=[13, 25, 44, 3],
         color='#4a90d0'),
    dict(id='sorcerer', name='Sorcerer', cif=1, head=29, hands=40, body=41, legs=43, weapon=34,
         hp=200, atk=24, spd=60, reach=110, basic='Dark Missile',
         skills=['Orb of Light', 'Ice Storm', 'Destruction Ray'],
         icons=[18, 38, 47, 58],
         color='#9a60d0'),
]

HERO_ANIMS = [('idle', 0), ('walk', 1), ('run', 2), ('attack1', 3), ('hurt', 4),
              ('whirlwind', 5), ('dash', 6), ('getup', 7), ('attack2', 9), ('attack3', 10)]


# ---------------------------------------------------------------- enemies
ENEMIES = [
    # row, id, display, tier, hp, atk, spd, radius, ranged, boss, scale
    (0,   'under_goblin', 'Under-Goblin', 'trash',  40,  6, 34, 11, False, False, 1.0),
    (149, 'goblin_bandit', 'Goblin Bandit', 'trash', 55,  8, 38, 11, False, False, 1.0),
    (25,  'skeleton', 'Skeleton', 'trash', 50,  7, 30, 11, False, False, 1.0),
    (12,  'wolf', 'Wolf', 'trash', 45,  9, 72, 12, False, False, 1.0),
    (11,  'wasp', 'Wasp', 'trash', 28,  5, 84, 9, False, False, 0.9),
    (1,   'bat', 'Bat', 'trash', 24,  4, 88, 9, False, False, 0.9),
    (56,  'lava_spider', 'Lava Spider', 'trash', 70,  9, 42, 12, True, False, 1.0),
    (28,  'ice_spirit', 'Ice Spirit', 'trash', 55,  8, 32, 11, True, False, 1.0),
    (40,  'ghost_knight', 'Ghost Knight', 'elite', 220, 18, 46, 14, False, False, 1.15),
    (47,  'demon', 'Demon', 'elite', 300, 22, 40, 15, False, False, 1.2),
    (62,  'high_apostle', 'High Apostle', 'elite', 240, 16, 34, 13, True, False, 1.1),
    (148, 'goblin_chief', 'Goblin Chief', 'boss', 900, 24, 42, 18, False, True, 1.5),
    (116, 'reaper', 'Reaper', 'boss', 1200, 30, 52, 18, False, True, 1.55),
]

ENEMY_ANIMS = [('idle', 0), ('walk', 1), ('attack', 2), ('run', 3), ('attack2', 4),
               ('die', 5), ('special', 6), ('extra', 7)]


def export_enemies():
    import base64
    eg = json.load(open(A / 'data/csv/enemy_g.json'))
    en = json.load(open(A / 'data/csv/enemy_0.json'))
    rows = [base64.b64decode(r) for r in eg['rows_b64']]
    names = [r[0] for r in en['rows']]
    out = []
    print('Enemies:')
    for row, eid, display, tier, hp, atk, spd, rad, ranged, boss, scale in ENEMIES:
        data = rows[row]
        cif_id = data[0]
        cif_path = A / f'raw/sp/cif/{cif_id:03d}.cif'
        if not cif_path.exists():
            print(f'  skip {eid}: no cif {cif_id}')
            continue
        ids = [b for b in data[3:12]]
        ids = [(-1 if b == 0xFF or b >= 128 else b) for b in ids]
        pals = [data[12 + 2 * k] | (data[13 + 2 * k] << 8) for k in range(6)]
        # parse cif to know layer count
        cif = C.load_cif(cif_path, 0)
        specs = []
        for k in range(cif.layer_count):
            bank = f'img{min(k, 5)}'
            img_id = ids[k] if k < len(ids) else -1
            pal = pals[k] if k < 6 else None
            specs.append((bank, img_id, pal))
        meta = compose_character(display, 'enemy', cif_path, 0, specs, ENEMY_ANIMS,
                                 CHARS / 'enemies' / eid)
        meta.update(id=eid, display=display, tier=tier, hp=hp, atk=atk, spd=spd,
                    radius=rad, ranged=ranged, boss=boss, scale=scale)
        out.append(meta)
    return out


def export_heroes():
    out = []
    print('Heroes:')
    for h in HEROES:
        cif_path = A / f'raw/sp/cif/{h["cif"]:03d}.cif'
        specs = [
            ('img0', h['head'], None),
            ('img1', h['hands'], None),
            ('img2', h['body'], None),
            ('img3', h['legs'], None),
            ('img4', h['weapon'], None),
        ]
        meta = compose_character(h['name'], 'hero', cif_path, 1, specs, HERO_ANIMS,
                                 CHARS / 'heroes' / h['id'])
        meta.update({k: h[k] for k in ('id', 'name', 'hp', 'atk', 'spd', 'reach',
                                       'basic', 'skills', 'icons', 'color')})
        out.append(meta)
    return out


# ---------------------------------------------------------------- skills
def export_skills():
    tables = []
    for idx in ['00', '01', '02', '03', '05']:
        p = A / f'data/csv/skill_{idx}.json'
        d = json.load(open(p))
        rows = []
        for name, desc in d['rows']:
            rows.append({'name': name, 'description': clean_text(desc),
                         'description_raw': desc})
        tables.append({'class_index': int(idx), 'rows': rows})
    out = {'classes': tables}
    (OUT / 'data').mkdir(parents=True, exist_ok=True)
    with open(OUT / 'data/skills_all.json', 'w') as f:
        json.dump(out, f, indent=1)
    return out


# ---------------------------------------------------------------- arena
def export_arena():
    from PIL import Image, ImageDraw, ImageFilter
    import random

    def tile(sheet, idx):
        im = Image.open(A / f'graphics/map/{sheet}.png').convert('RGBA')
        return im.crop((0, idx * 16, 16, idx * 16 + 16))

    def tiled(size, t):
        out = Image.new('RGBA', size)
        for y in range(0, size[1], 16):
            for x in range(0, size[0], 16):
                out.paste(t, (x, y))
        return out

    W, H = 960, 540
    floor = tile('tile_020', 19)
    rock = tile('tile_050', 0)
    carpet = tile('tile_040', 3)

    base = tiled((W, H), floor)
    # border wall
    border = tiled((W, H), rock)
    mask = Image.new('L', (W, H), 0)
    dr = ImageDraw.Draw(mask)
    dr.rectangle([0, 0, W, H], fill=255)
    dr.rectangle([26, 26, W - 26, H - 26], fill=0)
    base.paste(border, (0, 0), mask)

    # inner gold-ish trim
    dr2 = ImageDraw.Draw(base)
    dr2.rectangle([24, 24, W - 24, H - 24], outline=(120, 96, 48, 255), width=2)
    dr2.rectangle([30, 30, W - 30, H - 30], outline=(50, 42, 30, 255), width=1)

    # carpet arena in the middle
    cw, ch = 420, 300
    cx, cy = (W - cw) // 2, (H - ch) // 2
    carpet_img = tiled((cw, ch), carpet)
    # dark carpet border
    dr3 = ImageDraw.Draw(base)
    dr3.rectangle([cx - 6, cy - 6, cx + cw + 5, cy + ch + 5], fill=(46, 30, 22, 255))
    base.paste(carpet_img, (cx, cy))
    dr3.rectangle([cx, cy, cx + cw - 1, cy + ch - 1], outline=(150, 120, 60, 255), width=2)
    # center medallion
    dr3 = ImageDraw.Draw(base)
    ccx, ccy = W // 2, H // 2
    for r, col in [(86, (74, 40, 30, 255)), (82, (150, 120, 60, 255)), (76, (96, 48, 38, 255))]:
        dr3.ellipse([ccx - r, ccy - r * 3 // 5, ccx + r, ccy + r * 3 // 5], outline=col, width=2)

    # decorative objects from the map banks
    objects = [
        ('obj_018', 0, 60, 60), ('obj_018', 0, W - 92, 60),
        ('obj_018', 0, 60, H - 100), ('obj_018', 0, W - 92, H - 100),
        ('obj_040', 0, 120, 70), ('obj_040', 0, W - 160, 70),
        ('obj_040', 0, 120, H - 92), ('obj_040', 0, W - 160, H - 92),
        ('obj_055', 0, 210, 58), ('obj_055', 0, W - 250, 58),
        ('obj_055', 0, 210, H - 78), ('obj_055', 0, W - 250, H - 78),
        ('obj_033', 0, W // 2 - 9, 40), ('obj_033', 0, W // 2 - 9, H - 62),
        ('obj_030', 0, 45, H // 2), ('obj_030', 0, W - 60, H // 2),
    ]
    for name, idx, x, y in objects:
        try:
            m = json.load(open(A / f'graphics/map/{name}.json'))
            sh = Image.open(A / f'graphics/map/{name}.png').convert('RGBA')
            fr = m['frames'][idx]
            im = sh.crop((fr['x'], fr['y'], fr['x'] + fr['w'], fr['y'] + fr['h']))
            base.alpha_composite(im, (x, y))
        except Exception:
            pass

    # soft vignette
    vig = Image.new('L', (W, H), 0)
    vd = ImageDraw.Draw(vig)
    vd.ellipse([-W // 3, -H // 3, W + W // 3, H + H // 3], fill=255)
    vig = vig.filter(ImageFilter.GaussianBlur(60))
    dark = Image.new('RGBA', (W, H), (0, 0, 0, 120))
    base.paste(dark, (0, 0), Image.eval(vig, lambda v: 255 - v))

    (OUT / 'arena').mkdir(parents=True, exist_ok=True)
    base.save(OUT / 'arena/arena.png')
    print(f'  arena {W}x{H}')


# ---------------------------------------------------------------- misc
def export_misc():
    # font: the original .fnt lists 94 glyphs as ids 32..125, but the atlas
    # actually starts at '!'. Shift ids by +1 and add a blank space glyph.
    (OUT / 'font').mkdir(parents=True, exist_ok=True)
    import re as _re
    src_lines = (A / 'fonts/eng.fnt').read_text().splitlines()
    out_lines = []
    for line in src_lines:
        if line.startswith('char id='):
            m = _re.match(r'char id=(\d+)(.*)', line)
            out_lines.append(f'char id={int(m.group(1)) + 1}{m.group(2)}')
        elif line.startswith('chars count='):
            out_lines.append('chars count=95')
        else:
            out_lines.append(line)
    first = next(i for i, l in enumerate(out_lines) if l.startswith('char id='))
    out_lines.insert(first, 'char id=32 x=112 y=55 width=4 height=11 xoffset=0 yoffset=0 xadvance=4 page=0 chnl=15')
    (OUT / 'font/eng.fnt').write_text('\n'.join(out_lines) + '\n')
    shutil.copy(A / 'fonts/eng.png', OUT / 'font/eng.png')

    # audio
    (OUT / 'audio').mkdir(parents=True, exist_ok=True)
    for f in ['bgm_00.ogg', 'bgm_03.ogg', 'bgm_07.ogg', 'bgm_12.ogg',
              'eff_00.ogg', 'eff_01.ogg', 'eff_02.ogg', 'eff_03.ogg',
              'eff_04.ogg', 'eff_05.ogg', 'eff_06.ogg', 'eff_07.ogg']:
        src = A / f'audio/snd/{f}'
        if src.exists():
            shutil.copy(src, OUT / 'audio' / f)

    # ui icons: copy the icon sheet and frame metadata
    (OUT / 'ui').mkdir(parents=True, exist_ok=True)
    shutil.copy(A / 'graphics/img/icon.png', OUT / 'ui/icons.png')
    shutil.copy(A / 'graphics/img/icon.json', OUT / 'ui/icons.json')


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    heroes = export_heroes()
    enemies = export_enemies()
    skills = export_skills()
    export_arena()
    export_misc()

    with open(OUT / 'data/classes.json', 'w') as f:
        json.dump(heroes, f, indent=1)
    with open(OUT / 'data/enemies.json', 'w') as f:
        json.dump(enemies, f, indent=1)
    print('done')


if __name__ == '__main__':
    main()
