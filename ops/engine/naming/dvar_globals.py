import datetime, json, os, re

HERE = os.path.dirname(os.path.abspath(__file__))
LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
KN = os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")


def main():
    recs = json.load(open(os.path.join(LAB, "atlas", "dvars.json"), encoding="utf-8"))["records"]
    kn = json.load(open(KN, encoding="utf-8"))
    used = {e["name"] for e in kn["names"]}
    byaddr = {int(e["address"], 16): e for e in kn["names"]}
    today = datetime.date.today().isoformat()
    added = skipped = 0
    seen = {}
    for r in recs:
        ptr = r.get("pointer")
        if not ptr:
            continue
        a = int(ptr, 16)
        nm = "dvar_" + re.sub(r"[^A-Za-z0-9_]", "_", r["name"])
        if a in byaddr or nm in used or a in seen:
            skipped += 1
            continue
        seen[a] = nm
        used.add(nm)
        kn["names"].append({"address": f"{a:X}", "name": nm, "kind": "data", "by": "dvar-atlas", "date": today,
                            "evidence": f"the pointer returned by the registration of console variable {r['name']} in {r['registered_in']['addr']}"})
        added += 1
    kn["names"].sort(key=lambda e: int(e["address"], 16))
    with open(KN, "w", encoding="utf-8", newline="\n") as f:
        json.dump(kn, f, indent=1, ensure_ascii=False)
        f.write("\n")
    print(f"{added} dvar pointer globals named, {skipped} skipped")


if __name__ == "__main__":
    main()
