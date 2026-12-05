#include "Src/KernelA.HH"

extern I64 ExtMarker();
I64 module_value;
I64 LocalMarker() { return 88; }
U8 *module_text="RV_AOT_GLOBAL_OK\n";

module_value=LocalMarker;
"RV_AOT_LOCAL:%d\n",module_value;
"RV_AOT_IMPORT:%d\n",ExtMarker;
PutS(module_text);
