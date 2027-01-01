#!/usr/bin/env python3
"""RK3588 or RK3576 clocks from a Linux kernel's clock table (drivers/clk/rockchip/clk-rk35xx.c) and register dumps.
    rk3588clk.py <clk-rk35xx.c> rates <dump> [dump to compare with] [name...]   * marks a different speed, ! one that runs on one side only
    rk3588clk.py regs <dump>                                                    the dump of an RK3588 as text, by block
A dump is the probe's Regs value as hex, or the text that `regs` prints."""
import re, struct, sys
from pathlib import Path
CRU = 0xfd7c0000   # RK3588
BLOCKS = {0xfd7c0000: 'cru', 0xfd7c8000: 'php', 0xfd7f0000: 'pmu', 0xfd810000: 'big0', 0xfd812000: 'big1', 0xfd818000: 'dsu',
          0xfd590000: 'big0grf', 0xfd592000: 'big1grf', 0xfd594000: 'litgrf', 0xfd598000: 'dsugrf', 0xfd5a0000: 'gpugrf',
          0xfdf35000: 'qos_gpu', 0xfdf82000: 'qos_vop', 0xfb000000: 'gpu', 0xfb002000: 'gpu_as'}
def pairs(t): return dict(struct.iter_unpack('<II', bytes.fromhex(''.join(t.split()))))
def regs(R):
    for a in sorted({a & ~31 for a in R}):
        print(f"cruread {BLOCKS.get(a & ~0xfff, f'{a & ~0xfff:08x}')} {a & 0xfff:03x}:", *(f'{R[a + i]:08x}' if a + i in R else '--------' for i in range(0, 32, 4)))
if sys.argv[1] == 'regs':
    regs(pairs(Path(sys.argv[2]).read_text())); sys.exit()

src = Path(sys.argv[1]).read_text(); chip = '3588' if 'RK3588_' in src else '3576'
BASES = dict(PHP=0x8000, SECURE_NS=0x10000, PMU=0x30000, BIGCORE0=0x50000, BIGCORE1=0x52000, DSU=0x58000, B0=0x50000, B1=0x52000) if chip == '3588' else \
        dict(PHP=0x8000, SECURE_NS=0x10000, PMU=0x20000, BIGCORE=0x38000, LITCORE=0x40000, CCI=0x48000)
def reg(e):
    e = e.strip(); m = re.fullmatch(r'RK%s_(?:(\w+?)_)?(CLKSEL|CLKGATE|PLL)_CON\((\d+)\)' % chip, e)
    if not m:
        m = re.fullmatch(r'RK3588_LPLL_CON\((\d+)\)', e)
        return int(m[1]) * 4 + BASES['DSU'] if m else 0 if e == '0' else None
    b, k, n = m[1], m[2], int(m[3])
    if k == 'PLL': return n * 4 + (BASES['PHP'] if b == 'PMU' else BASES[b] if b else 0)
    return n * 4 + {'CLKSEL': 0x300, 'CLKGATE': 0x800}[k] + (BASES[b] if b else 0)
def split(a):
    out, d, c = [], 0, ''
    for x in a:
        d += {'(': 1, ')': -1}.get(x, 0)
        if x == ',' and not d: out.append(c.strip()); c = ''
        else: c += x
    return out + [c.strip()]
body = re.sub(r'/\*.*?\*/', '', src, flags=re.S)
names = {m[1]: re.findall(r'"([^"]+)"', m[2]) for m in re.finditer(r'PNAME\((\w+)\)\s*=\s*\{([^}]*)\}', body)}
q = lambda s: s.strip().strip('"')
clocks, plls = {}, {}
for m in re.finditer(r'\b(PLL|COMPOSITE_DIV_OFFSET|COMPOSITE_NOMUX|COMPOSITE_NODIV|COMPOSITE_FRACMUX|COMPOSITE_FRAC|COMPOSITE_HALFDIV|COMPOSITE|MUXGRF|MUX|GATE|FACTOR_GATE|FACTOR)\(', body):
    i = j = m.end(); d = 1
    while d: d += {'(': 1, ')': -1}.get(body[j], 0); j += 1
    a = split(body[i:j - 1]); k = m[1]
    if len(a) < 4: continue
    if k == 'PLL':
        mode = a[6]; mo = 0x280 + next((v for n, v in BASES.items() if n in ('B0', 'B1') and n + '_' in mode), BASES.get('DSU', 0) if 'LPLL' in mode else 0)
        plls[q(a[2])] = (reg(a[5]), mo, int(a[7]), 'ddr' in a[0]); continue
    if not a[1].startswith('"'): continue
    p = [q(a[2])] if a[2].startswith('"') else names[a[2]]; c = dict(parents=p); n = q(a[1])
    if k in ('COMPOSITE', 'COMPOSITE_HALFDIV'): c.update(mux=(reg(a[4]), int(a[5]), int(a[6])), div=(reg(a[4]), int(a[8]), int(a[9])), gate=(reg(a[11]), int(a[12])), half=k != 'COMPOSITE')
    elif k == 'COMPOSITE_DIV_OFFSET': c.update(mux=(reg(a[4]), int(a[5]), int(a[6])), div=(reg(a[8]), int(a[9]), int(a[10])), gate=(reg(a[12]), int(a[13])))
    elif k == 'COMPOSITE_NOMUX': c.update(div=(reg(a[4]), int(a[5]), int(a[6])), gate=(reg(a[8]), int(a[9])))
    elif k == 'COMPOSITE_NODIV': c.update(mux=(reg(a[4]), int(a[5]), int(a[6])), gate=(reg(a[8]), int(a[9])))
    elif k in ('COMPOSITE_FRAC', 'COMPOSITE_FRACMUX'): c.update(frac=reg(a[4]), gate=(reg(a[6]), int(a[7])))
    elif k == 'MUX': c.update(mux=(reg(a[4]), int(a[5]), int(a[6])))
    elif k == 'GATE': c.update(gate=(reg(a[4]), int(a[5])))
    elif k == 'FACTOR': c.update(factor=(int(a[4]), int(a[5])))
    elif k == 'FACTOR_GATE': c.update(factor=(int(a[4]), int(a[5])), gate=(reg(a[6]), int(a[7])))
    clocks[n] = c
AREA = dict(cru=0, php=0x8000, pmu=0x30000, big0=0x50000, big1=0x52000, dsu=0x58000)
def load(p):
    t = Path(p).read_text(errors='replace'); r = {}
    for m in re.finditer(r'cruread (\w+) ([0-9a-f]+): ((?:[0-9a-f-]{8} ?){8})', t):
        if m[1] in AREA: r.update({AREA[m[1]] + int(m[2], 16) + 4 * i: int(v, 16) for i, v in enumerate(m[3].split()) if v[0] != '-'})
    if r: return r
    r = pairs(t)   # the RK3576 probe gives offsets, the RK3588 one addresses
    return {a - CRU: v for a, v in r.items() if 0 <= a - CRU < 0x60000} if max(r) >= CRU else r
def rates(R):
    rate, info = {'xin24m': 24e6, 'xin32k': 32768, 'xin12m': 12e6}, {}
    for n, (b, mo, ms, ddr) in plls.items():
        if b not in R: continue
        m, p, s, k = R[b] & 0x3ff, R[b + 4] & 0x3f, R[b + 4] >> 6 & 7, R[b + 8] & 0xffff
        k -= 0x10000 if k & 0x8000 else 0
        f = 24e6 * (m + k / 65536) / max(p, 1) / 2 ** s * (2 if ddr else 1)
        rate[n] = {0: 24e6, 1: f, 2: 32768}.get(R.get(mo, 0) >> ms & 3, f)
    def get(n, d=0):
        if n in rate: return rate[n]
        c = clocks.get(n)
        if not c or d > 40: rate[n] = None; return None
        i = 0
        if c.get('mux', (None,))[0] in R: r, s, w = c['mux']; i = R[r] >> s & (1 << w) - 1
        p = c['parents'][i] if i < len(c['parents']) else None; f = get(p, d + 1) if p else None
        if f is not None:
            if c.get('div', (None,))[0] in R:
                r, s, w = c['div']; v = R[r] >> s & (1 << w) - 1; f = f * 2 / (2 * v + 3) if c.get('half') else f / (v + 1)
            if c.get('frac') in R: v = R[c['frac']]; f = f * (v >> 16) / (v & 0xffff) if v >> 16 and v & 0xffff else f
            if 'factor' in c: f = f * c['factor'][0] / c['factor'][1]
        g = c.get('gate'); off = bool(R[g[0]] >> g[1] & 1) if g and g[0] in R and g[0] else False
        rate[n] = f; info[n] = (p, off); return f
    for n in clocks: get(n)
    def runs(n):
        while n in info:
            if info[n][1]: return False
            n = info[n][0]
        return True
    return rate, {n: runs(n) for n in clocks}, info
if __name__ == '__main__':
    a = rates(load(sys.argv[3])); b = rates(load(sys.argv[4])) if len(sys.argv) > 4 and Path(sys.argv[4]).exists() else None; only = sys.argv[5 if b else 4:]
    M = lambda f: '-' if f is None else f'{f / 1e6:.4g}' if f < 1e6 else f'{f / 1e6:.6g}'
    for n in list(plls) + list(clocks):
        if only and not any(o in n for o in only): continue
        x = [n.ljust(26), M(a[0].get(n)).rjust(10), 'on ' if a[1].get(n, True) else 'off']
        if b:
            fa, fb = a[0].get(n), b[0].get(n); x += [M(fb).rjust(10), 'on ' if b[1].get(n, True) else 'off', '*' if fa is not None and fb is not None and abs(fa - fb) > 1e-3 * fa else ' ', '!' if a[1].get(n, True) != b[1].get(n, True) else ' ']
        print(' '.join(x), a[2].get(n, ('',))[0] or '')
