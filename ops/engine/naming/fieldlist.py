import argparse, collections, json, os, sqlite3

LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
HERE = os.path.dirname(os.path.abspath(__file__))
STRIDES = {"gentity_s": 0x3F8}


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--struct", default="gentity_s")
    p.add_argument("--out", required=True)
    p.add_argument("--prefix", default="f")
    p.add_argument("--start", type=int, default=1)
    p.add_argument("--per-batch", type=int, default=8)
    p.add_argument("--limit", type=int, default=32)
    p.add_argument("--min-size", type=int, default=80)
    p.add_argument("--max-size", type=int, default=900)
    p.add_argument("--presented", default=os.path.join(HERE, "fields-presented.txt"))
    a = p.parse_args()
    stride = STRIDES[a.struct]
    db = sqlite3.connect("file:" + os.path.join(LAB, "iw7-engine.sqlite") + "?mode=ro", uri=True)
    ix = sqlite3.connect("file:" + os.path.join(LAB, "iw7-insn-index.sqlite") + "?mode=ro", uri=True)
    kn = json.load(open(os.path.join(HERE, "..", "knowledge", "engine-knowledge.json"), encoding="utf-8"))
    kname = {int(e["address"], 16): e["name"] for e in kn["names"]}
    done = set()
    if os.path.exists(a.presented):
        done = {int(x, 16) for x in open(a.presented).read().split()}
    funcs = []
    for (at,) in ix.execute("select distinct at from insn where kind='imm' and value=? ", (stride,)):
        r = db.execute("select addr,addr+size,name,size from functions where addr<=? order by addr desc limit 1", (at,)).fetchone()
        if r and at < r[1] and a.min_size <= r[3] <= a.max_size and r[0] not in done and r[0] not in [f[0] for f in funcs]:
            funcs.append(r)
    ncall = dict(db.execute("select dst,count(distinct src_func) from calls group by dst").fetchall())
    funcs.sort(key=lambda r: (-ncall.get(r[0], 0), r[0]))
    funcs = funcs[:a.limit]
    os.makedirs(a.out, exist_ok=True)
    for bi in range(0, len(funcs), a.per_batch):
        items = []
        for addr, end, name, size in funcs[bi:bi + a.per_batch]:
            hist = collections.Counter(v for (v,) in ix.execute("select value from insn where kind='disp' and at>=? and at<? and value>=0 and value<?", (addr, end, stride)))
            callers = [n for (n,) in db.execute("select distinct f.name from calls k join functions f on f.addr=k.src_func where k.dst=? and f.name not like 'FUN_%' limit 4", (addr,))]
            items.append({"address": f"{addr:X}", "size": size, "our_name": kname.get(addr), "named_callers": callers,
                          "displacements": {f"0x{k:X}": v for k, v in sorted(hist.items())}})
        json.dump({"struct": a.struct, "stride": f"0x{stride:X}", "functions": items},
                  open(os.path.join(a.out, f"{a.prefix}{a.start + bi // a.per_batch:03d}.json"), "w", encoding="utf-8"), indent=1)
    with open(a.presented, "a") as pf:
        pf.write("".join(f"{r[0]:X}" + chr(10) for r in funcs))
    print(f"{len(funcs)} functions in {(len(funcs) + a.per_batch - 1) // a.per_batch} batches of {a.per_batch} -> {a.out}")


if __name__ == "__main__":
    main()
