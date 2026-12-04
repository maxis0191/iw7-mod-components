"""asset_globals: name the globals that hold asset handles loaded by name.

`DAT_x = Material_RegisterHandle("white_nocull_2d")` makes the global the handle of that material: it is named mat_<name>. The same for
fonts (font_<file>) and sound alias lookups (snd_<alias>).
"""
import argparse, datetime, json, os, re, sqlite3, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import kjson

LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
KN = os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
GEN = os.path.join(HERE, "..", "knowledge", "engine-knowledge-generated.json")
KINDS = {"Material_RegisterHandle": "mat_", "R_RegisterFont": "font_", "FUN_140ca44c0": "snd_"}
LINE = re.compile(r"\b_?DAT_([0-9a-fA-F]{8,9}) = (Material_RegisterHandle|R_RegisterFont|FUN_140ca44c0)\(\"([^\"]{2,80})\"")


def main():
    db = sqlite3.connect("file:" + os.path.join(LAB, "iw7-engine.sqlite") + "?mode=ro", uri=True)
    kn = json.load(open(KN, encoding="utf-8"))
    gen = json.load(open(GEN, encoding="utf-8")) if os.path.exists(GEN) else {"schema": "iw7.engine-knowledge-generated/1", "names": [], "notes": []}
    kn["names"] = kn["names"] + gen["names"]
    used = {e["name"] for e in kn["names"]}
    byaddr = {int(e["address"], 16) for e in kn["names"]}
    today = datetime.date.today().isoformat()
    seen = {}
    for addr, code in db.execute("select addr,code from decomp where ok=1"):
        try:
            text = zlib.decompress(code).decode("utf-8", "replace")
        except Exception:
            continue
        for m in LINE.finditer(text):
            a = int(m.group(1), 16)
            seen.setdefault(a, (KINDS[m.group(2)], m.group(3)))
    added = 0
    for a, (pre, lit) in sorted(seen.items()):
        if a in byaddr:
            continue
        slug = re.sub(r"[^A-Za-z0-9]+", "_", os.path.splitext(os.path.basename(lit))[0] if pre == "font_" else lit).strip("_")
        if not slug:
            continue
        nm = pre + slug
        k = 2
        while nm in used:
            nm = f"{pre}{slug}_{k}"
            k += 1
        used.add(nm)
        byaddr.add(a)
        kn["names"].append({"address": f"{a:X}", "name": nm, "kind": "data", "by": "asset-init", "date": today,
                            "evidence": "assigned the handle loaded by name"})
        added += 1
    gen["names"] = sorted((e for e in kn["names"] if e.get("by") in ("script-string-init", "asset-init")), key=lambda e: int(e["address"], 16))
    kjson.dump(gen, GEN)
    print(f"{added} asset handle globals named")


if __name__ == "__main__":
    main()
