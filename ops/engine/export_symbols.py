"""export_symbols: the names we learned, in the formats debuggers and loaders read (names and addresses only, no game bytes).

    python -B ops/engine/export_symbols.py --out <folder>

Writes in <folder>:
    iw7_ship.symbols.csv        address,name,kind            (every function and global name of ops/engine/knowledge)
    iw7_ship.x64dbg.json        labels for x64dbg (Plugins > Database import: module iw7_ship.exe, RVA from 0x140000000)
    iw7_ship.ghidra.csv         name,address                 (Ghidra: script ImportSymbolsScript.py reads "name address" pairs)
    iw7_ship.ida.idc            MakeName calls for IDA
"""
import argparse, csv, json, os, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import engine

HERE = os.path.dirname(os.path.abspath(__file__))
KN = os.path.join(HERE, "knowledge", "engine-knowledge.json")
BASE = 0x140000000


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--out", required=True)
    p.add_argument("--module", default="iw7_ship.exe")
    a = p.parse_args()
    kn = engine.with_dvar_handles(engine.load_knowledge())["data"]
    names = sorted(((int(e["address"], 16), e["name"], e.get("kind", "function")) for e in kn["names"] if e.get("kind", "function") in ("function", "data")))
    os.makedirs(a.out, exist_ok=True)
    with open(os.path.join(a.out, "iw7_ship.symbols.csv"), "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f, lineterminator="\n")
        w.writerow(["address", "name", "kind"])
        for ad, nm, k in names:
            w.writerow([f"0x{ad:X}", nm, k])
    labels = [{"module": a.module, "address": f"0x{ad - BASE:X}", "manual": True, "text": nm} for ad, nm, k in names]
    json.dump({"labels": labels}, open(os.path.join(a.out, "iw7_ship.x64dbg.json"), "w", encoding="utf-8"), separators=(",", ":"))
    with open(os.path.join(a.out, "iw7_ship.ghidra.csv"), "w", encoding="utf-8", newline="") as f:
        for ad, nm, k in names:
            f.write(f"{nm} 0x{ad:X}\n")
    with open(os.path.join(a.out, "iw7_ship.ida.idc"), "w", encoding="utf-8", newline="") as f:
        f.write("#include <idc.idc>\nstatic main() {\n")
        for ad, nm, k in names:
            f.write(f'  MakeName(0x{ad:X}, "{nm}");\n')
        f.write("}\n")
    print(f"{len(names)} names -> {a.out}")


if __name__ == "__main__":
    main()
