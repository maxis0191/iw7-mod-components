"""verify_proposals.py: a proposal is accepted only when its evidence is in the call and string tables; no game, no Ghidra."""
import json
import os
import sqlite3
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "..", "ops", "engine", "naming", "verify_proposals.py")


def build(db):
    c = sqlite3.connect(db)
    c.executescript("""
        create table functions(addr integer, name text);
        create table strings(addr integer, text text);
        create table refs(src_func integer, at integer, dst integer, kind text, operand integer);
        create table calls(src_func integer, at integer, dst integer, kind text);
        insert into functions values (4096,'FUN_1000'),(8192,'Com_Error'),(12288,'FUN_3000'),(16384,'Scr_ClearOutParams');
        insert into strings values (20480,'Internal script stack overflow');
        insert into refs values (4096,4100,20480,'data',0);
        insert into calls values (4096,4104,16384,'call');
    """)
    c.commit()
    c.close()


class VerifyProposals(unittest.TestCase):
    def run_tool(self, lines):
        with tempfile.TemporaryDirectory() as d:
            db = os.path.join(d, "e.sqlite")
            build(db)
            kn = os.path.join(d, "k.json")
            json.dump({"schema": "x", "names": [], "notes": []}, open(kn, "w"))
            pf = os.path.join(d, "p.jsonl")
            open(pf, "w").write("\n".join(json.dumps(x) for x in lines) + "\n")
            rep = os.path.join(d, "r.json")
            env = dict(os.environ, IW7_ENGINE_KNOWLEDGE=kn)
            subprocess.run([sys.executable, "-B", TOOL, pf, "--db", db, "--report", rep], check=True, env=env, capture_output=True)
            return json.load(open(rep))

    def test_grounded_semantic_and_rejections(self):
        s = {"kind": "string", "addr": "5000"}
        r = self.run_tool([
            {"address": "1000", "name": "Scr_StackOverflowCheck", "evidence": [s]},
            {"address": "1000", "name": "Scr_Something", "evidence": [{"kind": "callee", "name": "Scr_ClearOutParams"}]},
            {"address": "3000", "name": "Scr_Other", "evidence": [s]},
            {"address": "2000", "name": "Scr_Named", "evidence": [s]},
            {"address": "1000", "name": "GScr_Fake", "evidence": [s]},
            {"address": "1000", "name": "Scr_Lonely", "evidence": []},
            {"address": "1000", "name": "Scr_Nope", "evidence": [{"kind": "callee", "name": "Com_Error"}]},
        ])
        self.assertEqual([e["name"] for e in r["grounded"]], ["Scr_StackOverflowCheck"])
        self.assertEqual([e["name"] for e in r["semantic"]], ["Scr_Something"])
        self.assertEqual(len(r["rejected"]), 5)


if __name__ == "__main__":
    unittest.main()
