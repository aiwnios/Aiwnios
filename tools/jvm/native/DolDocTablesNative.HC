I64 i;
CHashGeneric *entry;
for (i=0;i<DOCT_TYPES_NUM;i++)
  "doc-ft %d %d %d\n",i,doldoc.dft_de_flags[i],doldoc.dft_type_flags[i];
for (i=0;i<=doldoc.hash->mask;i++)
  for (entry=doldoc.hash->body[i];entry;entry=entry->next)
    "doc-hash %d %d %s\n",entry->type,entry->user_data0,entry->str;
"doc-end %d\n",DOCT_TYPES_NUM;
ExitAiwnios(0);
