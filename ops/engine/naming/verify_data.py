import os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import kjson
import argparse, datetime, json, os, re, sqlite3

HERE = os.path.dirname(os.path.abspath(__file__))
LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
GENERATED = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "knowledge", "engine-knowledge-generated.json")
KNOWLEDGE = os.environ.get("IW7_ENGINE_KNOWLEDGE") or os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
NAME = re.compile(r"^[A-Za-z][A-Za-z0-9_]{3,50}$")
GENERIC = re.compile(r"^(DAT|PTR|FUN|LAB|data|global|unk|unknown)_?", re.I)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("files", nargs="+")
    p.add_argument("--db", default=os.path.join(LAB, "iw7-engine.sqlite"))
    p.add_argument("--merge", action="store_true")
    p.add_argument("--min-evidence", type=int, default=2)
    a = p.parse_args()
    db = sqlite3.connect("file:" + a.db + "?mode=ro", uri=True)
    kn = json.load(open(KNOWLEDGE, encoding="utf-8"))
    used = {e["name"] for e in kn["names"]}
    byaddr = {int(e["address"], 16) for e in kn["names"]}
    if os.path.exists(GENERATED):
        for e in json.load(open(GENERATED, encoding="utf-8"))["names"]:
            used.add(e["name"]); byaddr.add(int(e["address"], 16))
    ok, bad = [], []
    for fn in a.files:
        for ln, line in enumerate(open(fn, encoding="utf-8"), 1):
            if not line.strip():
                continue
            tag = f"{os.path.basename(fn)}:{ln}"
            try:
                pr = json.loads(line)
                addr = int(pr["address"], 16); name = pr["name"]; ev = pr["evidence"]
            except Exception as ex:
                bad.append((tag, f"unreadable: {ex}")); continue
            if not NAME.match(name) or GENERIC.match(name):
                bad.append((tag, f"{name}: name shape")); continue
            if name in used:
                bad.append((tag, f"{name}: name already used")); continue
            if addr in byaddr:
                bad.append((tag, f"{pr['address']}: already named")); continue
            funcs = set()
            why = None
            for e in ev:
                try:
                    f = int(e["func"], 16)
                except Exception:
                    why = "evidence needs func"; break
                if not db.execute("select 1 from refs where src_func=? and dst=? and kind in ('read','write') limit 1", (f, addr)).fetchone():
                    why = f"{e['func']} does not reference {pr['address']}"; break
                funcs.add(f)
            if why or len(funcs) < a.min_evidence:
                bad.append((tag, why or f"needs {a.min_evidence} different referencing functions")); continue
            used.add(name); byaddr.add(addr)
            ok.append({"address": f"{addr:X}", "name": name, "by": pr.get("by", "haiku"), "reason": pr.get("reason", ""), "funcs": sorted(f"{x:X}" for x in funcs)})
    print({"accepted": len(ok), "rejected": len(bad)})
    for b in bad[:12]:
        print(b)
    if a.merge:
        today = datetime.date.today().isoformat()
        for e in ok:
            kn["names"].append({"address": e["address"], "name": e["name"], "kind": "data", "by": e["by"], "date": today,
                                "evidence": (e["reason"] + " | " if e["reason"] else "") + "referenced by " + ", ".join(e["funcs"])})
        kn["names"].sort(key=lambda e: int(e["address"], 16))
        kjson.dump(kn, KNOWLEDGE)
        print(f"merged {len(ok)} globals")


if __name__ == "__main__":
    main()
