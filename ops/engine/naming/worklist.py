import argparse, json, os, sqlite3, sys

LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
PROTECTOR = 0x14B2B4000


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--db", default=os.path.join(LAB, "iw7-engine.sqlite"))
    p.add_argument("--out", required=True)
    p.add_argument("--batch", type=int, default=25)
    p.add_argument("--limit", type=int, default=400)
    p.add_argument("--skip", type=int, default=0)
    p.add_argument("--min-size", type=int, default=60)
    p.add_argument("--mode", choices=["strings", "callers"], default="strings")
    p.add_argument("--prefix", default="b")
    p.add_argument("--max-addr", type=lambda x: int(x, 16), default=0x14B2B4000)
    p.add_argument("--min-addr", type=lambda x: int(x, 16), default=0)
    p.add_argument("--start", type=int, default=1)
    p.add_argument("--presented", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "presented.txt"))
    p.add_argument("--knowledge", default=os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "knowledge", "engine-knowledge.json"))
    p.add_argument("--known", help="proposals folder; addresses already proposed are skipped")
    a = p.parse_args()
    c = sqlite3.connect("file:" + a.db + "?mode=ro", uri=True)
    done = set()
    if a.known and os.path.isdir(a.known):
        for fn in os.listdir(a.known):
            if fn.endswith(".jsonl"):
                for line in open(os.path.join(a.known, fn), encoding="utf-8"):
                    line = line.strip()
                    if line:
                        done.add(int(json.loads(line)["address"], 16))
    if os.path.exists(a.presented):
        done |= {int(x, 16) for x in open(a.presented).read().split()}
    if os.path.exists(a.knowledge):
        done |= {int(e["address"], 16) for e in json.load(open(a.knowledge, encoding="utf-8"))["names"]}
    c.execute("create temp table sref as select r.src_func f, count(distinct r.dst) n from refs r join strings s on s.addr=r.dst "
              "where length(s.text)>=8 and s.text glob '*[a-z]*' group by r.src_func")
    c.execute("create temp table ncall as select dst f, count(distinct src_func) n from calls group by dst")
    if a.mode == "strings":
        rows = c.execute(
            "select f.addr, f.size, coalesce(n.n,0) from functions f join sref s on s.f=f.addr left join ncall n on n.f=f.addr "
            "where f.name like 'FUN_%' and f.size>=? and f.addr<? order by coalesce(n.n,0) desc, f.addr", (a.min_size, PROTECTOR)).fetchall()
    else:
        c.execute("create temp table gcall as select k.dst f, count(distinct k.src_func) n from calls k join functions s on s.addr=k.src_func "
                  "where s.name glob 'G_*' or s.name glob 'SV_*' or s.name glob 'Scr_*' or s.name glob 'GScr_*' or s.name glob 'PlayerCmd_*' or s.name glob 'BG_*' or s.name glob 'CG_*' group by k.dst")
        rows = c.execute(
            "select f.addr, f.size, g.n from functions f join gcall g on g.f=f.addr "
            "where f.name like 'FUN_%' and f.size>=? and f.addr<? and f.addr not in (select f from sref where f is not null) order by g.n desc, f.addr", (a.min_size, PROTECTOR)).fetchall()
    rows = [r for r in rows if r[0] not in done and a.min_addr <= r[0] < a.max_addr][a.skip:a.skip + a.limit]
    os.makedirs(a.out, exist_ok=True)
    for bi in range(0, len(rows), a.batch):
        items = []
        for addr, size, ncallers in rows[bi:bi + a.batch]:
            strs = [t for (t,) in c.execute("select distinct s.text from refs r join strings s on s.addr=r.dst where r.src_func=? and length(s.text)>=8 and s.text glob '*[a-z]*' limit 6", (addr,))]
            sa = [f"{x:X}" for (x,) in c.execute("select distinct s.addr from refs r join strings s on s.addr=r.dst where r.src_func=? and length(s.text)>=8 and s.text glob '*[a-z]*' limit 6", (addr,))]
            callers = [n for (n,) in c.execute("select distinct f.name from calls k join functions f on f.addr=k.src_func where k.dst=? and f.name not like 'FUN_%' and f.name not like 'thunk_%' limit 4", (addr,))]
            callees = [n for (n,) in c.execute("select distinct f.name from calls k join functions f on f.addr=k.dst where k.src_func=? and f.name not like 'FUN_%' and f.name not like 'thunk_%' limit 6", (addr,))]
            items.append({"address": f"{addr:X}", "size": size, "callers_total": ncallers, "string_addrs": sa,
                          "strings": [s[:100] for s in strs], "named_callers": callers, "named_callees": callees})
        json.dump(items, open(os.path.join(a.out, f"{a.prefix}{a.start + bi // a.batch:03d}.json"), "w", encoding="utf-8"), indent=1)
    with open(a.presented, "a") as pf:
        pf.write("".join(f"{r[0]:X}" + chr(10) for r in rows))
    print(f"{len(rows)} functions in {(len(rows) + a.batch - 1) // a.batch} batches -> {a.out}")



if __name__ == "__main__":
    main()
