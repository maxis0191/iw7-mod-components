import argparse, json, os, re

HERE = os.path.dirname(os.path.abspath(__file__))
KNOWLEDGE = os.environ.get("IW7_ENGINE_KNOWLEDGE") or os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
NAME = re.compile(r"^[A-Za-z][A-Za-z0-9]{0,15}_[A-Za-z0-9_]{4,60}$")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("files", nargs="+")
    a = p.parse_args()
    kn = json.load(open(KNOWLEDGE, encoding="utf-8"))
    by = {int(e["address"], 16): e for e in kn["names"]}
    used = {e["name"] for e in kn["names"]}
    stats = {"agree": 0, "unsure": 0, "renamed": 0, "removed": 0, "missing": 0}
    for fn in a.files:
        for line in open(fn, encoding="utf-8"):
            line = line.strip()
            if not line:
                continue
            r = json.loads(line)
            e = by.get(int(r["address"], 16))
            if not e:
                stats["missing"] += 1
                continue
            v = r["verdict"]
            if v == "agree":
                e["review"] = "agree"
                stats["agree"] += 1
            elif v == "unsure":
                e["review"] = "unsure"
                stats["unsure"] += 1
            elif v == "disagree":
                better = r.get("better")
                if better and NAME.match(better) and better not in used:
                    used.discard(e["name"]); used.add(better)
                    e["name"] = better
                    e["review"] = "renamed by reviewer"
                    stats["renamed"] += 1
                else:
                    kn["names"].remove(e)
                    stats["removed"] += 1
    kn["names"].sort(key=lambda e: int(e["address"], 16))
    with open(KNOWLEDGE, "w", encoding="utf-8", newline="\n") as f:
        json.dump(kn, f, indent=1, ensure_ascii=False)
        f.write("\n")
    print(stats)


if __name__ == "__main__":
    main()
