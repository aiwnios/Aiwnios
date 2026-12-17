import re
from .taskinit import body

def description():
    """Specialize only the observer arm of DocPutKey; never send mock keys to the shell."""
    keys = body("DocPutKey.HC", b"    if (sc&SCF_ALT)", b"  }\n  if (unlock)")
    # Each descriptor is followed by the corresponding editor action. Keep
    # the real dispatch/shift/doc flag decisions, but omit those action arms.
    # Quotes and comments can themselves contain braces or semicolons.
    token = re.compile(rb"""//[^\n]*|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|[{};]""")
    def statement(pos):
        level = 0
        for match in token.finditer(keys, pos):
            level += (match[0] == b"{") - (match[0] == b"}")
            if level == 0 and match[0] in (b"}",b";"):
                return match.end()
        raise ValueError("Missing DocPutKey arm")

    kept, pos = [], 0
    for guard in re.finditer(rb"if \(sc&SCF_KEY_DESC\)", keys):
        end = statement(guard.end())
        other = re.match(rb"\s*else\b", keys[end:])
        if not other or guard.start() < pos:
            raise ValueError("Unexpected DocPutKey descriptor branch")
        kept.extend((keys[pos:guard.start()],keys[guard.end():end].lstrip()))
        pos = statement(end + other.end())
    keys = b"".join(kept+[keys[pos:]])
    keys = re.sub(rb'KeyDescSet\(("[^"]+")\);', rb'return \1;', keys)
    if re.search(rb"\b(?!(?:if|switch)\b)\w+\s*\(", re.sub(rb'"[^"]+"|//[^\n]*', b'', keys)):
        raise ValueError("Unprojected action in DocPutKey descriptors")
    return keys


def install(task):
    """Compile the modifier paths with the same worker, live document and keyboard."""
    training = body("Training.HC", b"U8 *KeyMapKeyMStrPrint(", b"public U0 KeyMap(")
    # A description is a read of the focused editor, not an edit or a job.
    # Run that side-effect-free branch synchronously: no 256 fake key presses,
    # clock delays, shared keydev.desc scratch or dropped real keystrokes.
    training = training.replace(b"I64 i,arg1,arg2;", b"I64 i,arg1,arg2; U8 *desc;")
    start = training.index(b"    *keydev.desc=0;")
    end = training.index(b"\n  }", start)
    training = training[:start] + b"""
    if (TaskValidate(task) && !Bt(&task->win_inhibit,WIf_SELF_KEY_DESC) &&
        (desc=JvmDescribe(DocPut(task),arg1,arg2)) && JvmACPrefixCmp(desc,"Char  /",7))
      entries[i]=KeyMapKeyMStrPrint(arg2,"DocPutKey",desc,task);
""" + training[end:]

    # A managed function token is not a native instruction address. Look up
    # file/line links by compiler symbol, with live CtrlAlt callback identity.
    callbacks = {}
    lookup = [b"U8 *JvmHandlerName(U8 *callback) {"]
    for name in re.findall(rb"CtrlAltCBSet\('[A-Z]',&(\w+),",body("KeyDev.HC",b"U0 KeyDevInit(")):
        lookup.insert(0,b"extern U8 *JvmCallback%s();" % name)
        lookup.append(b'  if (callback==JvmCallback%s) return "%s";' % (name,name))
        callbacks["JvmCallback"+name.decode()] = "aiwnios/runtime/HcrtKernel."+name.decode()+":()J"
    lookup.append(b"  return NULL;\n}")
    training = training.replace(b"U0 (*fp_hndlr)(I64 sc)",b"U8 *fp_hndlr")
    training = training.replace(b'&User,', b'"User",').replace(b'&WinToTop,',b'"WinToTop",')
    training = training.replace(b'keydev.fp_ctrl_alt_cbs[i],',b'JvmHandlerName(keydev.fp_ctrl_alt_cbs[i]),')
    start = training.index(b"  if (TaskValidate(task))")
    end = training.index(b"  k=*desc",start)
    training = training[:start] + b"""
  CHashSrcSym *sym;
  U8 *name=JvmKeyString(fp_hndlr);
  if (TaskValidate(task)) old_hash=task->hash_table;
  sym=HashFind(name,old_hash,HTG_SRC_SYM);
  st2=NULL;
  if (sym) st2=sym->src_link;
  Free(name);
""" + training[end:]
    training = training.replace(b'  Free(st2);',b'  Free(quoted);')
    training = training.replace(b'  res=MStrPrint(',b'  U8 *quoted=MPrintQ(desc,PRTF_DOLLAR);\n  res=MStrPrint(')
    training = training.replace(b'%$$Q',b'%s').replace(b'i,st,c,desc,st2',b'i,st,c,quoted,st2')
    training = re.sub(rb'"%s",([^;]+);',rb'JvmACPrint("%s",\1);',training)
    # Keep the original escaped DolDoc label and width. A char needs at
    # most four bytes (\xNN); avoid taking addresses of JVM value locals.
    quote = body("StrPrint.HC", b"U8 *MPrintQ(", b"U8 *MPrintq(")
    quote = quote[:quote.index(b"  U8 **_buf")] + b"""
  I64 ch,n=0;
  U8 *buf,*dst,*ptr2,*buf2;
  if (ptr) while (ptr[n]) n++;
  buf=dst=MAlloc(4*n+1);
""" + quote[quote.index(b"  if (ptr)"):]
    quote = re.sub(rb"SPutChar\(_dst,(.*?),_buf\);",rb"*dst++=\1;",quote)
    quote = quote.replace(b'StrPrint(buf2,',b'buf2=MStrPrint(').replace(
        b'*dst++=*ptr2++;',b'*dst++=*ptr2++;\n            Free(buf2);')
    # QSortI64's comparator here is always KMCompare. Devirtualize it and
    # share the two scratch buffers for the duration of one sort.
    sort = body("QSort.HC", b"U0 QSortI64(", b"U0 QSort2a(")
    sort = sort.replace(b"QSortI64(",b"JvmKeySort(").replace(b"I64 (*fp_compare)(I64 e1,I64 e2)",b"U8 *scratch")
    sort = sort.replace(b"(*fp_compare)(",b"KMCompare(scratch,").replace(b",fp_compare);",b",scratch);")
    training = training.replace(b"I64 KMCompare(U8 *e1",b"I64 KMCompare(U8 *scratch,U8 *e1").replace(
        b"U8 buf1[STR_LEN],buf2[STR_LEN];", b"U8 *buf1=scratch,*buf2=scratch+STR_LEN;")
    training = training.replace(b"U0 KeyMapFamily2(",sort+b"\nU0 KeyMapFamily2(").replace(
        b"  QSortI64(entries,cnt,&KMCompare);",b"""  U8 *scratch=CAlloc(2*STR_LEN);
  JvmKeySort(entries,cnt,scratch);
  Free(scratch);""")
    training = training.replace(b"StrMatch(",b"JvmKeyMatch(")
    prefix = b"""
extern CKeyDevGlbls keydev;
extern U32 char_bmp_printable[16];
extern U8 *JvmKeyString(U8 *st);
U8 *JvmKeyMatch(U8 *needle,U8 *text) {
  I64 n=0;
  while (needle[n]) n++;
  while (*text) {
    if (!JvmACPrefixCmp(text,needle,n)) return text;
    text++;
  }
  return NULL;
}
U8 *JvmDescribe(CDoc *doc,I64 ch,I64 sc) {
  if (!doc || doc->doc_signature!=DOC_SIGNATURE_VAL || !(sc&SCF_KEY_DESC)) return NULL;
  if (Bt(char_bmp_printable,ch) && !(sc&(SCF_CTRL|SCF_ALT))) return NULL;
"""
    code = b"\n".join((prefix,description(),b"  return NULL;\n}",*lookup,
        body("FULL_PACKAGE.HC",b"U0 SwapI64(",b'#include "CQue.HC"'),quote,training,task))
    methods = ("JvmKeyMatch","JvmDescribe","JvmHandlerName","MPrintQ","SwapI64","JvmKeySort","KeyMapKeyMStrPrint",
               "KeyMapKeyPrint","KeyMapCtrlAltFamily","KMComparePrepare","KMCompare","KeyMapFamily2","KeyMapFamily",
               "ACTaskCtrl","ACTaskAlt")
    imports = {"Char2ScanCode":"HcrtCompiledKeyboard.Char2ScanCode:(JJ)J",
               "ScanCode2Char":"HcrtCompiledKeyboard.ScanCode2Char:(J)J",
               "ScanCode2KeyName":"HcrtCompiledGraphics.ScanCode2KeyName:(J)J",
               "JvmKeyString":"aiwnios/runtime/HcrtTraining.string:(J)J",
               "MStrPrint":"aiwnios/runtime/HcrtTraining.format:(J[J)J"}
    data = {"keydev":"aiwnios/runtime/HcrtKernel.keydev:()J",
            "char_bmp_printable":"aiwnios/runtime/HcrtGraphics.printable:()J"}
    return code,methods,imports|callbacks,data,{}
