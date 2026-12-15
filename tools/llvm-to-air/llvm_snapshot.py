"""Read the C++ LLVM snapshot using the lowering's existing value interface."""
from enum import Enum
import json
import subprocess

Kinds = Enum("Kinds", "function global_variable instruction argument basic_block "
             "constant_int constant_fp constant_pointer_null poison_value undef_value "
             "constant_expr inline_asm unsupported")
Linkage = Enum("Linkage", "internal private weak_any external unsupported")


class Type:
    def __init__(self,row):
        self.text=row["text"]
        self.name=row.get("name","")
        self.size=row.get("size")
        self.offsets=tuple(row.get("offsets",()))
        self.is_struct="elements" in row

    def __str__(self):
        return self.text

    def get_function_return(self):
        return self.return_type


class Layout:
    @staticmethod
    def get_abi_size(ty):
        if ty.size is None:
            raise NotImplementedError("native snapshot type is unsized or scalable")
        return ty.size

    @staticmethod
    def get_element_offset(ty,index):
        return ty.offsets[index]


class Value:
    def __init__(self,row,types):
        self.value_kind=Kinds[row["kind"]]
        self.type=types[row["type"]]
        self.name=row.get("name","")
        self.text=row.get("text","")
        if "float_bits" in row:self.float_bits=int(row["float_bits"],16)
        self.opcode=row.get("opcode","")
        self.is_declaration=row.get("declaration",False)
        if "linkage" in row:self.linkage=Linkage[row["linkage"]]
        if "return" in row:
            self.global_value_type=Type({"text":""})
            self.global_value_type.is_function_vararg=row["variadic"]
            self.global_value_type.return_type=types[row["return"]]
        if "integer" in row:self.integer=int(row["integer"])

    def __str__(self):
        return self.text

    def get_constant_value(self):
        return self.integer


class Module:
    def __init__(self,data):
        self.triple=data["triple"]
        self.target_layout=Layout()
        types=[Type(r) for r in data["types"]]
        for ty,row in zip(types,data["types"]):
            if ty.is_struct:ty.elements=tuple(types[i] for i in row["elements"])
        values=[Value(r,types) for r in data["values"]]
        refs={"instructions":"instructions","predecessors":"incoming_blocks",
              "operands":"operands","arguments":"arguments","blocks":"blocks"}
        for val,row in zip(values,data["values"]):
            for field,attr in refs.items():
                if field in row:setattr(val,attr,tuple(values[i] for i in row[field]))
        self.functions=tuple(values[i] for i in data["functions"])
        self.global_variables=tuple(values[i] for i in data["globals"])
        self.struct_types=tuple(types[i] for i in data["structs"])
        self.funcs={f.name:f for f in self.functions}

    def get_function(self,name):
        return self.funcs[name]


def snapshot(executable,path):
    raw=subprocess.run([executable,path],check=True,stdout=subprocess.PIPE)
    return Module(json.loads(raw.stdout))
