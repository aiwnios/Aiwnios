#include "Src/KernelA.HH"

extern I64 ExtMarker();
I64 module_value;
I64 LocalMarker() { return 88; }
U8 *module_text="RV_AOT_GLOBAL_OK\n";
class ModuleEntry {
  I64 value;
  U8 *name;
} module_entries[2]={{13,"first"},{29,"second"}};

module_value=LocalMarker;
"RV_AOT_LOCAL:%d\n",module_value;
"RV_AOT_IMPORT:%d\n",ExtMarker;
PutS(module_text);
"RV_AOT_ADDENDS:%d:%s,%d:%s\n",
    module_entries[0].value,module_entries[0].name,
    module_entries[1].value,module_entries[1].name;
