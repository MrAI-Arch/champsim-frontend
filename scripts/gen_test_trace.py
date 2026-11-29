#!/usr/bin/env python3
"""生成 ChampSim 格式的合成 trace，用于验证 tc_offline。

loop 模式：已知答案的小循环
  A @0x1000: 2 条 ALU + 稳定 taken 的条件分支 -> B
  B @0x2000: 3 条 ALU + 直接跳转 -> C
  C @0x3000: 2 条 ALU + 稳定不跳的条件分支
  D @0x300c: 1 条 ALU + 50% 跳回 A 的条件分支（不稳定）
  E @0x3014: 1 条 ALU + 直接跳转 -> A（D 不跳时走这里）
random 模式：随机程序，用来测速度和健壮性。
"""
import argparse, gzip, lzma, random, struct

REG_SP, REG_FLAGS, REG_IP = 6, 25, 26
FMT = "<QBB2B4B2Q4Q"  # 与 ChampSim input_instr 一致，64 字节
assert struct.calcsize(FMT) == 64


def rec(ip, kind, taken=False):
    dst, src = [0, 0], [0, 0, 0, 0]
    if kind == "alu":
        dst = [1, 0]; src = [2, 3, 0, 0]
    elif kind == "cond":
        dst = [REG_IP, 0]; src = [REG_IP, REG_FLAGS, 0, 0]
    elif kind == "jmp":
        dst = [REG_IP, 0]; src = [0, 0, 0, 0]
    elif kind == "call":
        dst = [REG_IP, REG_SP]; src = [REG_IP, REG_SP, 0, 0]
    elif kind == "ret":
        dst = [REG_IP, REG_SP]; src = [REG_SP, 0, 0, 0]
    elif kind == "ind":
        dst = [REG_IP, 0]; src = [7, 0, 0, 0]
    is_br = 0 if kind == "alu" else 1
    tk = 1 if (kind in ("jmp", "call", "ret", "ind") or taken) else 0
    return struct.pack(FMT, ip, is_br, tk, *dst, *src, 0, 0, 0, 0, 0, 0)


def gen_loop(n_iter, seed):
    rng = random.Random(seed)
    out = []
    for _ in range(n_iter):
        out += [rec(0x1000, "alu"), rec(0x1004, "alu"), rec(0x1008, "cond", True)]
        out += [rec(0x2000, "alu"), rec(0x2004, "alu"), rec(0x2008, "alu"), rec(0x200c, "jmp")]
        out += [rec(0x3000, "alu"), rec(0x3004, "alu"), rec(0x3008, "cond", False)]
        d_taken = rng.random() < 0.5
        out += [rec(0x300c, "alu"), rec(0x3010, "cond", d_taken)]
        if not d_taken:
            out += [rec(0x3014, "alu"), rec(0x3018, "jmp")]
    return out


def gen_random(n_instr, seed, n_blocks=2000):
    rng = random.Random(seed)
    blocks = []
    for b in range(n_blocks):
        start = 0x400000 + b * 0x40 + rng.randrange(0, 4) * 4
        length = rng.choice([1, 2, 3, 3, 4, 5, 6, 8, 12])
        bias = rng.choice([0.0, 0.0, 1.0, 1.0, 0.99, 0.95, 0.5, 0.01])
        kind = rng.choices(["cond", "jmp", "call", "ret", "ind"], [70, 12, 6, 6, 6])[0]
        blocks.append((start, length, bias, kind, rng.randrange(n_blocks)))
    out, cur, stack = [], 0, []
    while len(out) < n_instr:
        start, length, bias, kind, tgt = blocks[cur]
        for k in range(length - 1):
            out.append(rec(start + 4 * k, "alu"))
        bip = start + 4 * (length - 1)
        if kind == "cond":
            tk = rng.random() < bias
            out.append(rec(bip, "cond", tk))
            cur = tgt if tk else (cur + 1) % n_blocks
        elif kind == "jmp":
            out.append(rec(bip, "jmp")); cur = tgt
        elif kind == "call":
            out.append(rec(bip, "call")); stack.append((cur + 1) % n_blocks); cur = tgt
        elif kind == "ret":
            out.append(rec(bip, "ret")); cur = stack.pop() if stack else rng.randrange(n_blocks)
        else:
            out.append(rec(bip, "ind")); cur = rng.randrange(n_blocks)
    return out


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=["loop", "random"])
    ap.add_argument("out")
    ap.add_argument("--n", type=int, default=10000)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--xz", action="store_true")
    ap.add_argument("--gzip", action="store_true")
    a = ap.parse_args()
    recs = gen_loop(a.n, a.seed) if a.mode == "loop" else gen_random(a.n, a.seed)
    data = b"".join(recs)
    if a.xz:
        data = lzma.compress(data)
    elif a.gzip:
        data = gzip.compress(data, mtime=0)
    with open(a.out, "wb") as f:
        f.write(data)
    print(f"wrote {len(recs)} instructions to {a.out}")
