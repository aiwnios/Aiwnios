if (!Load("Module.BIN"))
  ExitAiwnios(84);
"BEGIN:UfAotProbe\n";
Uf("UfAotProbe");
"BEGIN:UfAotImport\n";
Uf("UfAotImport");
"BEGIN:UfAotPool\n";
Uf("UfAotPool");
"BEGIN:UfNamedGoto\n";
Uf("UfNamedGoto");
"BEGIN:UfSumDo\n";
Uf("UfSumDo");
"BEGIN:HashFind\n";
Uf("HashFind");
"PASS: AOT e2k Uf\n";
ExitAiwnios(0);
