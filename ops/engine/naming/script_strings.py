"""script_strings: name the globals that hold script string ids.

The engine initialises them in one function: `DAT_x = Scr_AllocGlobalString("text")`. The global is then the string id the VM uses for
notify, waittill and field names ("damage", "death", "begin_firing"). Each is named scr_str_<text>.
"""
import argparse, datetime, os, re, sqlite3, sys, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import json
import kjson

LAB = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "IW7-RE-Lab", "engine")
KN = os.path.join(HERE, "..", "knowledge", "engine-knowledge.json")
GEN = os.path.join(HERE, "..", "knowledge", "engine-knowledge-generated.json")
LINE = re.compile(r"_?DAT_([0-9a-fA-F]{8,9}) = Scr_AllocGlobalString\((?:\"((?:[^\"\\]|\\.)*)\"|&DAT_([0-9a-fA-F]{8,9}))\)")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--func", default="140b727b0")
    a = p.parse_args()
    db = sqlite3.connect("file:" + os.path.join(LAB, "iw7-engine.sqlite") + "?mode=ro", uri=True)
    row = db.execute("select code from decomp where addr=?", (int(a.func, 16),)).fetchone()
    code = zlib.decompress(row[0]).decode("utf-8", "replace")
    kn = json.load(open(KN, encoding="utf-8"))
    gen = json.load(open(GEN, encoding="utf-8")) if os.path.exists(GEN) else {"schema": "iw7.engine-knowledge-generated/1", "names": [], "notes": []}
    kn["names"] = kn["names"] + gen["names"]
    used = {e["name"] for e in kn["names"]}
    byaddr = {int(e["address"], 16) for e in kn["names"]}
    today = datetime.date.today().isoformat()
    added = unresolved = 0
    for m in LINE.finditer(code):
        addr = int(m.group(1), 16)
        text = m.group(2)
        if text is None:
            r = db.execute("select text from strings where addr=?", (int(m.group(3), 16),)).fetchone()
            text = r[0] if r else None
        if not text or addr in byaddr:
            unresolved += 0 if text else 1
            continue
        slug = re.sub(r"[^A-Za-z0-9]+", "_", text).strip("_")
        if not slug:
            unresolved += 1
            continue
        nm = "scr_str_" + slug
        k = 2
        while nm in used:
            nm = f"scr_str_{slug}_{k}"
            k += 1
        used.add(nm)
        byaddr.add(addr)
        kn["names"].append({"address": f"{addr:X}", "name": nm, "kind": "data", "by": "script-string-init", "date": today,
                            "evidence": f"assigned Scr_AllocGlobalString of the string in {a.func.upper()}"})
        added += 1
    gen["names"] = sorted((e for e in kn["names"] if e.get("by") in ("script-string-init", "asset-init")), key=lambda e: int(e["address"], 16))
    kjson.dump(gen, GEN)
    print(f"{added} script string globals named, {unresolved} unresolved")


if __name__ == "__main__":
    main()
