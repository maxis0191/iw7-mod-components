import argparse, json, os, sqlite3

LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--out", required=True)
    p.add_argument("--prefix", default="m")
    p.add_argument("--start", type=int, default=1)
    p.add_argument("--per-batch", type=int, default=20)
    p.add_argument("--limit", type=int, default=100)
    p.add_argument("--min-funcs", type=int, default=6)
    p.add_argument("--max-funcs", type=int, default=10**9)
    p.add_argument("--presented", default=os.path.join(HERE, "data-presented.txt"))
    a = p.parse_args()
    db = sqlite3.connect("file:" + os.path.join(LAB, "iw7-engine.sqlite") + "?mode=ro", uri=True)
    kn = json.load(open(os.path.join(HERE, "..", "knowledge", "engine-knowledge.json"), encoding="utf-8"))
    named = {int(e["address"], 16) for e in kn["names"]}
    done = {int(x, 16) for x in open(a.presented).read().split()} if os.path.exists(a.presented) else set()
    rows = db.execute("select dst, count(distinct src_func) n, sum(kind='write') w from refs where kind in ('read','write') and src_func is not null "
                      "and dst>=0x143000000 and dst<0x14b000000 group by dst having n>=? and n<=? order by n desc", (a.min_funcs, a.max_funcs)).fetchall()
    rows = [r for r in rows if r[0] not in named and r[0] not in done][:a.limit]
    kname = {int(e["address"], 16): e["name"] for e in kn["names"]}
    os.makedirs(a.out, exist_ok=True)
    for bi in range(0, len(rows), a.per_batch):
        items = []
        for dst, n, w in rows[bi:bi + a.per_batch]:
            fs = db.execute("select src_func, sum(kind='write') w, count(*) c from refs where dst=? and kind in ('read','write') and src_func is not null group by src_func order by w desc, c desc limit 8", (dst,)).fetchall()
            def nm(f):
                r = db.execute("select name from functions where addr=?", (f,)).fetchone()
                return kname.get(f) or (r[0] if r else None)
            items.append({"address": f"{dst:X}", "functions_referencing": n, "functions_writing": w,
                          "sample_functions": [{"func": f"{f:X}", "name": nm(f), "writes": wr} for f, wr, c in fs]})
        json.dump(items, open(os.path.join(a.out, f"{a.prefix}{a.start + bi // a.per_batch:03d}.json"), "w", encoding="utf-8"), indent=1)
    with open(a.presented, "a") as pf:
        pf.write("".join(f"{r[0]:X}" + chr(10) for r in rows))
    print(f"{len(rows)} globals in {(len(rows) + a.per_batch - 1) // a.per_batch} batches")


if __name__ == "__main__":
    main()
