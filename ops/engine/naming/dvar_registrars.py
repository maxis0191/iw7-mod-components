"""dvar_registrars: name the functions that register many console variables after the prefix of what they register.

A function that registers 5 or more variables, most of them with the same prefix (cg_, r_, ai_), is named <Prefix>_RegisterDvars
(a second one gets a suffix). Groups without a clear prefix are left alone.
"""
import collections, datetime, json, os, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import kjson

LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
KN = os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
GEN = os.path.join(HERE, "..", "knowledge", "engine-knowledge-generated.json")


def main():
    recs = json.load(open(os.path.join(LAB, "atlas", "dvars.json"), encoding="utf-8"))["records"]
    kn = json.load(open(KN, encoding="utf-8"))
    gen = json.load(open(GEN, encoding="utf-8"))
    used = {e["name"] for e in kn["names"] + gen["names"]}
    byaddr = {int(e["address"], 16) for e in kn["names"] + gen["names"]}
    groups = collections.defaultdict(list)
    for r in recs:
        groups[int(r["registered_in"]["addr"], 16)].append(r["name"])
    today = datetime.date.today().isoformat()
    added = 0
    for addr, names in sorted(groups.items()):
        if len(names) < 5 or addr in byaddr:
            continue
        pre = collections.Counter(n.split("_", 1)[0].lower() for n in names if "_" in n)
        if not pre:
            continue
        top, n = pre.most_common(1)[0]
        if n / len(names) < 0.6:
            continue
        base = top.upper() if len(top) <= 3 else top[:1].upper() + top[1:]
        nm = f"{base}_RegisterDvars"
        k = 2
        while nm in used:
            nm = f"{base}_RegisterDvars{k}"
            k += 1
        used.add(nm)
        gen["names"].append({"address": f"{addr:X}", "name": nm, "kind": "function", "by": "dvar-registrar", "date": today,
                             "evidence": f"registers {len(names)} console variables, {n} with prefix {top}_"})
        added += 1
    gen["names"].sort(key=lambda e: int(e["address"], 16))
    kjson.dump(gen, GEN)
    print(f"{added} registrar functions named")


if __name__ == "__main__":
    main()
