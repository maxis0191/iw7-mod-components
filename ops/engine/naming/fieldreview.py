import argparse, collections, glob, json, os

HERE = os.path.dirname(os.path.abspath(__file__))


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--out", required=True)
    p.add_argument("--prefix", default="fr")
    p.add_argument("--start", type=int, default=1)
    p.add_argument("--per-batch", type=int, default=10)
    p.add_argument("--struct", default="gentity_s")
    a = p.parse_args()
    kn = json.load(open(os.path.join(HERE, "..", "knowledge", "engine-knowledge.json"), encoding="utf-8"))
    have = {int(f["offset"], 16) for f in kn.get("fields", []) if f["struct"] == a.struct}
    cand = collections.defaultdict(list)
    for fn in sorted(glob.glob(os.path.join(HERE, "proposals", "f[0-9]*.jsonl"))):
        for line in open(fn, encoding="utf-8"):
            line = line.strip()
            if line:
                pr = json.loads(line)
                if pr["struct"] == a.struct:
                    cand[int(pr["offset"], 16)].append({"name": pr["name"], "type": pr["type"], "reason": pr.get("reason", ""),
                                                        "functions": [e["func"] for e in pr["evidence"]], "from": os.path.basename(fn)[:-6]})
    offs = sorted(o for o in cand if o not in have)
    os.makedirs(a.out, exist_ok=True)
    for bi in range(0, len(offs), a.per_batch):
        items = [{"offset": f"0x{o:X}", "candidates": cand[o]} for o in offs[bi:bi + a.per_batch]]
        json.dump({"struct": a.struct, "items": items}, open(os.path.join(a.out, f"{a.prefix}{a.start + bi // a.per_batch:03d}.json"), "w", encoding="utf-8"), indent=1)
    print(f"{len(offs)} offsets in {(len(offs) + a.per_batch - 1) // a.per_batch} batches")


if __name__ == "__main__":
    main()
