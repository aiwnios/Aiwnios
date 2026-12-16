if (!Load("Module.BIN"))
  ExitAiwnios(84);
"BEGIN:UfAotProbe\n";
Uf("UfAotProbe");
"BEGIN:UfAotImport\n";
Uf("UfAotImport");
"BEGIN:UfAotPool\n";
Uf("UfAotPool");
"PASS: AOT e2k Uf\n";
ExitAiwnios(0);
