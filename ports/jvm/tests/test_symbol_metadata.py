#!/usr/bin/env python3
"""Regression tests for the sealed compiler → JVM symbol handoff."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[3]))

from ports.jvm.tools.auto_hcrt import checked_records, inventory, pointee, relocations


class SymbolMetadata(unittest.TestCase):
    def setUp(self):
        temp=tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.out=Path(temp.name)
        (self.out/"kernel-types.tsv").write_text("AIWNIOS-KERNEL-TYPES-1\n")
        self.table=self.out/"hcrt-functions.tsv"
        self.header="AIWNIOS-HCRT-FUNCTIONS-2\n"
        self.fn="Read\t64\t128\t1\t1\tI64i:0:7\tI64i:0:7:0:0:-"
        self.original=self.header+self.fn+"\n"
        self.table.write_text(self.original)
        self.symbols=inventory(self.table)
        self.emitted={"Read":(1,["Read"],[]),"Use":(1,["Read","Use"],[])}
        self.rows=[
            "abi\t"+self.fn,"abi\t"+self.fn.replace("Read","Use"),
            "data\tarr\tU8i\t0\t2\t2\tzero\t0","dim\tarr\t2\t1",
            "init\tarr\t0\t1\t7","init\tarr\t1\t1\t235",
            "use\tRead\tarr","use\tUse\tarr","call\tUse\tRead\t(J)J","end",
        ]

    def link(self,rows):
        path=self.out/"symbols.tsv"
        path.write_text("AIWNIOS-AIR-SYMBOLS-1\n"+"\n".join(rows)+"\n")
        return relocations(path,self.out,self.symbols,self.emitted)

    def test_fixed_record(self):
        path=self.out/"kernel-types.tsv"
        rows=["AIWNIOS-KERNEL-TYPES-1","record X 24 9 2 -",
              "member X cb I64i 1 0 8 7 1 8 0",
              "member X table U8i 1 8 16 2 2 0 0","dim X table 2 1"]
        def layout(lines):
            path.write_text("\n".join(line.replace(" ","\t") for line in lines)+"\n")
            return checked_records(path)
        self.assertEqual(layout(rows),({"X":24},{"X"}))
        for index,bad in [
            (1,"record X 23 9 2 -"), (1,"record X 24 9 3 -"),
            (2,"member X cb I64i 1 0 4 7 1 8 0"), (2,"member X cb I64i 2 0 8 7 1 8 0"),
            (2,"member X cb I64i 1 0 8 7 1 10 0"), (2,"member X cb F64 1 0 8 10 1 8 0"),
            (3,"member X table U8i 1 8 16 2 3 0 0"), (3,"member X table U8i 1 8 15 2 2 0 0"),
            (4,"dim X table 3 1"), (4,"dim X table 2 2")]:
            with self.subTest(case=bad):
                self.assertEqual(layout(rows[:index]+[bad]+rows[index+1:]),({},set()))
        self.assertEqual(layout(rows[:-1]),({},set()))
        with self.assertRaises(ValueError):
            layout(rows[:-1]+["dim Y table 2 1"])

    def test_record_prefix(self):
        path=self.out/"kernel-types.tsv"
        rows=["AIWNIOS-KERNEL-TYPES-1",
              "record Leaf 24 9 1 Child", "member Leaf data I64i 0 16 8 7 1 0 0",
              "record Child 16 9 1 Base", "member Child flags I64i 0 8 8 7 1 0 0",
              "record Base 8 9 1 -", "member Base name U8i 1 0 8 2 1 0 0"]
        def layout(lines):
            path.write_text("\n".join(line.replace(" ","\t") for line in lines)+"\n")
            return checked_records(path)
        self.assertEqual(layout(rows),({"Base":8,"Child":16,"Leaf":24},{"Base","Child","Leaf"}))
        for index,bad in [(3,"record Child 16 9 1 Opaque"),(3,"record Child 16 9 1 Leaf"),
                          (4,"member Child flags I64i 0 7 8 7 1 0 0")]:
            with self.subTest(case=bad):
                self.assertEqual(layout(rows[:index]+[bad]+rows[index+1:]),({"Base":8},{"Base"}))

    def test_complete_forward(self):
        path=self.out/"kernel-types.tsv"
        empty=("AIWNIOS-KERNEL-TYPES-1\nrecord\tX\t0\t9\t0\t-\n"
               "record\tY\t0\t9\t0\t-\nrecord\tZ\t0\t9\t0\t-\n")
        use=self.rows[1].replace("I64i:0:7:0:0:-","X:1:9:0:0:-")
        def join(rows):
            path.write_text(empty)
            self.table.write_text(self.original)
            self.symbols=inventory(self.table)
            self.link([self.rows[0],use,*(row.replace(" ","\t") for row in rows),"end"])
            return checked_records(path)
        root=["record X 24 1","field X head Y 0 0 24 9 0"]
        child=["record Y 24 2","field Y next Y 1 0 8 9 0","field Y items U8i 1 8 16 2 2"]
        self.assertEqual(join(root),({},set())) # unknown inline layout
        self.assertEqual(join(child),({},set())) # no signature owns this definition
        self.assertEqual(join(root+["record Y 24 1","field Y loop X 0 0 24 9 0"]),({},set()))
        self.assertEqual(join(root+child+["record Z 8 1","field Z val I64i 0 0 8 7 0"]),
                         ({"X":24,"Y":24},{"X","Y"}))
        for bad in [root+root,root+child[:-1],root+child+child[1:],
                    root+child[:-1]+["field Y next U8i 1 8 16 2 2"],
                    root+child[:-1]+["field Y items U8i 1 7 16 2 2"],
                    root+child[:-1]+["field Y items U8i 1 8 16 7 2"],
                    root+child[:-1]+["field Y items U8i 1 8 16 2 3"],
                    ["record X 8 1","field X head Y 0 0 8 9 0"]+child]:
            with self.subTest(case=bad), self.assertRaises(ValueError):
                join(bad)
            self.assertEqual(path.read_text(),empty)

    def test_segmented_arguments(self):
        path=self.out/"kernel-types.tsv"
        rows=["AIWNIOS-KERNEL-TYPES-1","record Y 8 9 1 -","member Y link U8i 1 0 8 2 1 0 0",
              "record X 65544 9 2 -","member X slot U8i 1 0 8 2 1 0 0",
              "member X body Y 0 8 65536 9 8192 0 0","dim X body 8192 1"]
        def layout(lines):
            path.write_text("\n".join(line.replace(" ","\t") for line in lines)+"\n")
            return checked_records(path)[0]
        self.assertEqual(layout(rows),{"Y":8,"X":65544})
        self.assertEqual(pointee("X:1:9:0:0:-",layout(rows)),65544)
        self.assertEqual(pointee("X:1:9",layout(rows)),0)  # not a result
        self.assertEqual(pointee("X:2:9:0:0:-",layout(rows)),0)
        for index,bad in [(2,"member Y cb I64i 1 0 8 7 1 8 0"),
                          (3,"record X 65545 9 2 -"), (3,"record X 65544 9 2 Y"),
                          (5,"member X body Y 0 7 65536 9 8192 0 0"),
                          (5,"member X body Y 0 8 65536 9 8191 0 0"),
                          (6,"dim X body 8191 1"), (6,"dim X body 8192 2")]:
            with self.subTest(case=bad):
                self.assertNotIn("X",layout(rows[:index]+[bad]+rows[index+1:]))
        self.assertNotIn("X",layout(rows[:-1]))
        self.assertNotIn("X",layout(rows[:3]+["record X 65537 9 1 -",
            "member X body U8i 0 0 65537 2 65537 0 0","dim X body 65537 1"]))

    def test_supplement(self):
        data,uses=self.link(self.rows)
        self.assertEqual(data["arr"],("U8i",0,2,1,"bytes","07eb",2))
        self.assertEqual(uses,{"Use":{"arr"},"Read":{"arr"}})
        self.assertEqual(self.symbols.keys(),{"Read","Use"})
        self.assertEqual(self.symbols,inventory(self.table))

    def test_private_literal(self):
        blob="literal\t$15\t4\t41004200"
        use="use\tUse\t$15"
        for label,lines in {
            "missing":[use],"unused":[blob],"duplicate":[blob,blob,use],
            "public alias":[blob.replace("$15","arr"),use.replace("$15","arr")],
            "invalid private key":[blob.replace("$15","$01"),use.replace("$15","$01")],
            "bad hex":[blob.replace("41","zz"),use],
            "truncated":[blob.replace("4100","41"),use],
            "no NUL":[blob[:-1]+"1",use],
            "empty payload":["literal\t$15\t0\t",use],
        }.items():
            with self.subTest(case=label), self.assertRaises(ValueError):
                self.link([*self.rows[:-1],*lines,"end"])
            self.assertEqual(self.table.read_text(),self.original)
        data,uses=self.link([*self.rows[:-1],blob,use,"end"])
        self.assertEqual(data["$15"],(4,"41004200"))
        self.assertEqual(uses["Use"],{"arr","$15"})
        self.assertNotIn("$15",self.symbols)

    def test_memory_import(self):
        # Both I64 and U8 * occupy one J, only the latter is an operand.
        leaf="StrLen\t64\t32769\t1\t1\tI64i:0:7\tU8i:1:2:32:0:-"
        self.table.write_text(self.original+leaf+"\n")
        self.symbols=inventory(self.table)
        line="memory\t"+leaf
        for label,lines in {
            "missing service":[line.replace("StrLen","Other")],
            "erased pointer":[line.replace("U8i:1:2","I64i:0:7")],
            "different result":[line.replace("I64i:0:7","U64i:0:8")],
            "duplicate":[line,line],
        }.items():
            with self.subTest(case=label), self.assertRaises(ValueError):
                self.link([*lines,*self.rows])
        self.link([line,*self.rows])

    def test_callback_abi(self):
        rows=self.rows.copy()
        rows[1]=rows[1].replace(":0:7:0:",":1:7:8:")
        code="callback\tUse\t0\tcallback_7_7"
        for label,lines in {
            "missing":[], "duplicate":[code,code],
            "not a callback":[code.replace("Use","Read"),code],
            "out of range":[code.replace("\t0\t","\t1\t")],
            "unknown definition":[code.replace("Use","Other")],
            "unsupported pointer":[code+"_pp7"],
            "malformed adapter":[code+"("],
        }.items():
            with self.subTest(case=label), self.assertRaises(ValueError):
                self.link([*rows[:-1],*lines,"end"])
            self.assertEqual(self.table.read_text(),self.original)
        self.link([*rows[:-1],code,"end"])
        self.assertEqual(self.symbols["Use"].args,("I64i:1:7:8:0:-",))

    def test_reject(self):
        rows=self.rows
        for label,invalid in {
            "unsealed":rows[:-1],
            "missing ABI":rows[1:],
            "variadic mismatch":[rows[0].replace("\t128\t","\t16512\t"),*rows[1:]],
            "duplicate declaration":[rows[2],*rows],
            "duplicate call":[rows[-2],*rows],
            "undeclared reference":rows[:6]+["use\tUse\tmissing"]+rows[7:],
            "pointer vs scalar":[rows[0].replace(":0:7:0:",":1:7:0:"),*rows[1:]],
            "incompatible call":rows[:-2]+["call\tUse\tRead\t(D)J","end"],
            "unresolved call":rows[:-2]+["call\tUse\tOther\t(J)J","end"],
            "layout":rows[:3]+["dim\tarr\t2\t2"]+rows[4:],
            "partial initializer":rows[:5]+rows[6:],
            "pointer literal":rows[:-1]+["data\tobj\tU8i\t1\t2\t8\tbits\t13","end"],
            "function/data collision":rows[:-1]+["data\tUse\tU8i\t0\t2\t1\tzero\t0","end"],
        }.items():
            with self.subTest(case=label):
                with self.assertRaises(ValueError):
                    self.link(invalid)
                self.assertEqual(self.table.read_text(),self.original)
                self.assertEqual(self.symbols.keys(),{"Read"})


if __name__=="__main__":
    unittest.main()
