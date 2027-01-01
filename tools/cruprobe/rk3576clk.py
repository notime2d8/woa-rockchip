#!/usr/bin/env python3
"""RK3576 clocks from a Linux kernel's clock table (drivers/clk/rockchip/clk-rk3576.c) and a register
dump made by vitacruprobe.
    rk3576clk.py <clk-rk3576.c> offsets                         registers the table uses (for cruprobe.c)
    rk3576clk.py <clk-rk3576.c> rates <dump.hex> [clk_summary [name...]]
The dump is the probe's Regs value as hex. With a Linux clk_summary (debugfs) each clock is shown beside
Linux's rate and a * marks a different rate; clocks outside the table (SCMI, pins) take Linux's rate."""
import re, sys
from pathlib import Path

src = Path(sys.argv.pop(1)).read_text()
BASES = dict(PHP=0x8000, SECURE_NS=0x10000, PMU=0x20000, BIGCORE=0x38000, LITCORE=0x40000, CCI=0x48000)

def reg(expr):
    """RK3576_[X_]CLKSEL_CON(n) / CLKGATE_CON(n) / PMU_PLL_CON(n) -> CRU offset, None if not in the CRU."""
    expr = expr.strip()
    m = re.fullmatch(r'RK3576_(?:(\w+?)_)?(CLKSEL|CLKGATE|PLL)_CON\((\d+)\)', expr)
    if not m:
        return None if expr != '0' else 0
    blk, kind, n = m.group(1), m.group(2), int(m.group(3))
    if kind == 'PLL':
        return n * 4 + (BASES['PHP'] if blk == 'PMU' else 0)
    return n * 4 + {'CLKSEL': 0x300, 'CLKGATE': 0x800}[kind] + (BASES[blk] if blk else 0)

def split(args):
    out, depth, cur = [], 0, ''
    for c in args:
        if c == '(': depth += 1
        if c == ')': depth -= 1
        if c == ',' and depth == 0:
            out.append(cur.strip()); cur = ''
        else:
            cur += c
    out.append(cur.strip())
    return out

pnames = {m.group(1): re.findall(r'"([^"]+)"', m.group(2)) for m in re.finditer(r'PNAME\((\w+)\)\s*=\s*\{([^}]*)\}', src)}
body = src[src.index('rk3576_clk_branches[] __initdata = {'):]
body = body[:body.index('\n};')]
body = re.sub(r'/\*.*?\*/', '', body, flags=re.S)

clocks = {}  # name -> dict(parents, mux=(reg,shift,width), div=(reg,shift,width), frac=reg, gate=(reg,bit), factor=(m,d))
def unq(s): return s.strip().strip('"')
def par(s):
    s = s.strip()
    return [unq(s)] if s.startswith('"') else pnames[s]
for m in re.finditer(r'\b(COMPOSITE_DIV_OFFSET|COMPOSITE_NOMUX|COMPOSITE_NODIV|COMPOSITE_FRAC|COMPOSITE|MUXGRF|MUX|GATE|FACTOR_GATE|FACTOR)\(', body):
    i = m.end(); depth = 1; j = i
    while depth:
        depth += {'(': 1, ')': -1}.get(body[j], 0); j += 1
    a = split(body[i:j - 1]); kind = m.group(1); c = dict(kind=kind)
    name = unq(a[1]); c['parents'] = par(a[2])
    if kind == 'COMPOSITE':
        c.update(mux=(reg(a[4]), int(a[5]), int(a[6])), div=(reg(a[4]), int(a[8]), int(a[9])), gate=(reg(a[11]), int(a[12])))
    elif kind == 'COMPOSITE_DIV_OFFSET':
        c.update(mux=(reg(a[4]), int(a[5]), int(a[6])), div=(reg(a[8]), int(a[9]), int(a[10])), gate=(reg(a[12]), int(a[13])))
    elif kind == 'COMPOSITE_NOMUX':
        c.update(div=(reg(a[4]), int(a[5]), int(a[6])), gate=(reg(a[8]), int(a[9])))
    elif kind == 'COMPOSITE_NODIV':
        c.update(mux=(reg(a[4]), int(a[5]), int(a[6])), gate=(reg(a[8]), int(a[9])))
    elif kind == 'COMPOSITE_FRAC':
        c.update(frac=reg(a[4]), gate=(reg(a[6]), int(a[7])))
    elif kind == 'MUX':
        c.update(mux=(reg(a[4]), int(a[5]), int(a[6])))
    elif kind == 'MUXGRF':
        c.update(grfmux=True)
    elif kind == 'GATE':
        c.update(gate=(reg(a[4]), int(a[5])))
    elif kind == 'FACTOR':
        c.update(factor=(int(a[4]), int(a[5])))
    elif kind == 'FACTOR_GATE':
        c.update(factor=(int(a[4]), int(a[5])), gate=(reg(a[6]), int(a[7])))
    clocks[name] = c

PLLS = dict(vpll=(0x160, 4), aupll=(0x180, 6), cpll=(0x1a0, 8), gpll=(0x1c0, 2), ppll=(0x8200, 10))
MODE = 0x280

def offsets():
    o = {MODE}
    for b, _ in PLLS.values():
        o.update({b, b + 4, b + 8, b + 0x18})
    for c in clocks.values():
        for k in ('mux', 'div', 'gate'):
            if k in c and c[k][0] is not None:
                o.add(c[k][0])
        if c.get('frac') is not None:
            o.add(c['frac'])
    return sorted(x for x in o if x)

def summary(path):
    """Android clk_summary -> name: (rate, hardware enable)."""
    out = {}
    for line in Path(path).read_text().splitlines():
        f = line.split()
        if len(f) >= 9 and f[1].isdigit() and f[4].isdigit():
            out[f[0]] = (int(f[4]), f[8])
    return out

def rates(dump, ref):
    R = dump
    rate = {'xin24m': 24000000, 'xin32k': 32768}
    for n, (b, ms) in PLLS.items():
        if b not in R: continue
        m, p, s, k = R[b] & 0x3ff, R[b + 4] & 0x3f, (R[b + 4] >> 6) & 7, R[b + 8] & 0xffff
        if k & 0x8000: k -= 0x10000
        mode = (R[MODE] >> ms) & 3
        f = int(24000000 * (m + k / 65536) / max(p, 1)) >> s
        if n == 'ppll': f *= 2   # pll_rk3588_ddr: the kernel doubles this type's result
        rate[n] = {0: 24000000, 1: f, 2: 32768}.get(mode, f)
    info = {}
    def get(n, depth=0):
        if n in rate: return rate[n]
        c = clocks.get(n)
        if c is None or depth > 40:
            rate[n] = ref.get(n, (None,))[0]   # outside the table: fixed, SCMI or pin clocks, from the reference
            info[n] = dict(parent='(reference)', gated=None)
            return rate[n]
        ps = c['parents']; idx = 0
        if 'mux' in c and c['mux'][0] in R:
            r, s, w = c['mux']; idx = (R[r] >> s) & ((1 << w) - 1)
        parent = ps[idx] if idx < len(ps) else None
        pr = get(parent, depth + 1) if parent else None
        f = pr
        if pr is not None:
            if 'div' in c and c['div'][0] in R:
                r, s, w = c['div']; f = pr // (((R[r] >> s) & ((1 << w) - 1)) + 1)
            if c.get('frac') in R:
                v = R[c['frac']]; num, den = v >> 16, v & 0xffff
                f = pr * num // den if den and num else pr
            if 'factor' in c:
                f = pr * c['factor'][0] // c['factor'][1]
        gated = None
        if 'gate' in c and c['gate'][0] in R and c['gate'][0]:
            gated = bool((R[c['gate'][0]] >> c['gate'][1]) & 1)
        rate[n] = f; info[n] = dict(parent=parent, gated=gated, idx=idx)
        return f
    for n in clocks: get(n)
    return rate, info

if __name__ == '__main__':
    if sys.argv[1] == 'offsets':
        o = offsets(); print(len(clocks), 'clocks,', len(o), 'registers', file=sys.stderr)
        print(',\n'.join(', '.join(f'0x{x:05x}' for x in o[i:i + 10]) for i in range(0, len(o), 10)))
    if sys.argv[1] == 'rates':
        import struct
        raw = bytes.fromhex(Path(sys.argv[2]).read_text().strip())
        dump = dict(struct.iter_unpack('<II', raw))
        ref = summary(sys.argv[3]) if len(sys.argv) > 3 else {}
        rate, info = rates(dump, ref)
        mhz = lambda f: '-' if f is None else (f'{f/1e6:.3f}'.rstrip('0').rstrip('.') if f >= 1000000 else f'{f/1e3:.3f}k')
        rows = []
        for n in list(PLLS) + list(clocks):
            f = rate.get(n); i = info.get(n, {}); a = ref.get(n)
            on = None if i.get('gated') is None else not i['gated']
            # effective: a clock runs only if all its gated ancestors run
            p, eff = n, True
            while p in info and eff:
                if info[p].get('gated'): eff = False
                p = info[p].get('parent')
            rows.append((n, f, i.get('parent'), on, eff, a))
        only = set(sys.argv[4:])
        print(f"{'clock':28} {'Windows MHz':>12} {'run':>4} {'Android MHz':>12} {'run':>4}  parent")
        for n, f, p, on, eff, a in rows:
            if only and not any(o in n for o in only): continue
            diff = a is not None and f is not None and a[0] != f
            mark = ' *' if diff else ''
            print(f"{n:28} {mhz(f):>12} {('yes' if eff else 'no'):>4} {(mhz(a[0]) if a else '-'):>12} {(a[1] if a else '-'):>4}  {p or ''}{mark}")
