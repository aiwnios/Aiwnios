"""Independent, source-level oracle for the data directly after boot TaskInit."""
import re


def literals(source, array_pattern, array_literals):
    rows = []
    for name in ("FontStd.HC", "FontCyrillic.HC"):
        matches = re.findall(r"\bU64\s+" + array_pattern, source(name))
        if len(matches) != 1:
            raise ValueError(f"Missing font declaration: {name}")
        sym, count, elements = matches[0]
        rows.extend(array_literals([(sym, count, elements.rstrip().removesuffix(","))], 8))

    # The source contains packed HolyC structs, not C ABI structs. Bool
    # is defined as U64: ignoring this would put several pointers off by 35 bytes.
    kernel = source("KernelA.HH")
    numbers = {n: int(v, 0) for n, v in re.findall(
        r"^#define\s+(\w+)[ \t]+(-?0[xX][\da-fA-F]+|-?\d+)[ \t]*$", kernel, re.M)}
    if not re.search(r"^#define\s+Bool\s+U64\s*$", kernel, re.M):
        raise ValueError("Unexpected HolyC Bool type")
    structs = source("CInit.HC")
    if not re.search(r"class\s+CInternalType\s*\{\s*I8\s+type,size,\*name;\s*\}", structs):
        raise ValueError("CInternalType layout changed")
    if not re.search(r"class\s+CIntermediateStruct\s*\{\s*U8\s+arg_cnt,res_cnt,type;\s*"
                     r"Bool\s+fpop,not_const,pad\[3\];\s*U8\s*\*name;\s*\}", source("CompilerA.HH")):
        raise ValueError("CIntermediateStruct layout changed")

    for name, count, widths, pattern in (
            ("internal_types_table", "INTERNAL_TYPES_NUM", (1, 1, 8), r'(\w+)\s*,\s*(\w+)\s*,\s*"([^"]+)"'),
            ("intermediate_code_table", "IC_ICS_NUM", (1, 1, 1, 8, 8, 8, 8, 8, 8),
             r'(\w+),(\w+),(\w+),(\w+),(\w+),\{(\w+),(\w+),(\w+)\},"([^"]+)"')):
        declaration = re.search(r"\b"+name+r"\["+count+r"\]\s*=\s*\{(.*?)\};", structs, re.S)
        if declaration is None:
            raise ValueError(f"Missing {name}")
        body = re.sub(r"\s+", "", declaration[1]).removesuffix(",")
        entries = re.findall(r"\{("+pattern+r")\}", body)
        if ",".join("{"+row[0]+"}" for row in entries) != body or len(entries) != numbers[count]:
            raise ValueError(f"Unexpected declaration of {name}")
        size = len(entries)*sum(widths)
        offset = 0
        for row in entries:
            for i, (token, width) in enumerate(zip(row[1:], widths)):
                if i == len(widths)-1:
                    bits = token.encode("ascii") + b"\0"
                else:
                    value = numbers[token] if token in numbers else int(token, 0)
                    bits = value & ((1 << (width*8))-1)
                rows.append((name, offset, width, bits, size))
                offset += width

    lex = re.sub(r"#ifdef\s+TARGET_BIG_ENDIAN\b.*?#else\b", "", source("Lex.HC"), flags=re.S)
    if not re.search(r"\bU32\s+lex_zeros\s*=\s*0;", lex):
        raise ValueError("lex_zeros changed")
    rows.append(("lex_zeros", 0, 4, 0, 4))
    decl = re.search(r"cmp_type_flags_src_code\[\(DOCT_TYPES_NUM\+63\)/64\]\s*=\s*\{([^}]+)\};", lex)
    if not decl or not 1 <= numbers["DOCT_TYPES_NUM"] <= 64:
        raise ValueError("cmp_type_flags_src_code layout changed")
    bits = 0
    for term in decl[1].split("|"):
        match = re.fullmatch(r"1\s*<<\s*(DOCT_\w+)", term.strip())
        if not match:
            raise ValueError(f"Unexpected doc-entry mask: {term}")
        bits |= 1 << numbers[match[1]]
    rows.append(("cmp_type_flags_src_code", 0, 8, bits, 8))
    return rows


def keyboard_literals(source):
    """The scalar records between CMiscInit() and the keyboard callback."""
    numbers = {n: int(v, 0) for n, v in re.findall(
        r"^#define\s+((?:CH|SC)_\w+)[ \t]+(0[xX][\da-fA-F]+|\d+)[ \t]*$",
        source("KernelA.HH"), re.M)}
    esc = {"n": "\n", "t": "\t", "'": "'", "`": "`", "\\": "\\", "d": "$"}
    tokens = re.compile(r"'(?:[^'\\]|\\.)'|\w+")
    if not re.search(r"static\s+I64\s+aiwn_static_cnt\s*=\s*0;", source("AIWNIOS_PrsExp.HC")):
        raise ValueError("Unexpected aiwn_static_cnt")
    rows = [("aiwn_static_cnt", 0, 8, 0, 8)]
    names = ("NORMAL_KEY_SCAN_DECODE_TABLE", "SHIFT_KEY_SCAN_DECODE_TABLE",
             "CTRL_KEY_SCAN_DECODE_TABLE", "scan_code_map", "num_lock_map")
    keyboard = source("Keyboard.HC")
    for name in names:
        decl = re.search(r"\bU8\s+"+name+r"\[(0x[\da-f]+|\d+)\]\s*=\s*\{(.*?)^\s*\};",
                         keyboard, re.S|re.M)
        if not decl:
            raise ValueError(f"Missing scan table {name}")
        # Separate only at commas outside quotes (the comma key is a literal).
        items = tokens.findall(decl[2])
        remainder = tokens.sub("T", decl[2])
        if not re.fullmatch(r"\s*T(?:\s*,\s*T)*\s*,?\s*", remainder):
            raise ValueError(f"Unrecognized token in {name}")
        size = int(decl[1], 0)
        if len(items) != size:
            raise ValueError(f"Partial scan table {name}: {len(items)} vs {size}")
        for offset, token in enumerate(items):
            if token.startswith("'"):
                ch = token[1:-1]
                value = ord(esc[ch[1:]] if ch[0] == "\\" else ch)
            else:
                value = numbers[token] if token in numbers else int(token, 0)
            rows.append((name, offset, 1, value, size))
    if not re.search(r"\bI64\s+kb_mtx\s*=\s*0;", keyboard):
        raise ValueError("Unexpected kb_mtx")
    rows.append(("kb_mtx", 0, 8, 0, 8))
    return rows
