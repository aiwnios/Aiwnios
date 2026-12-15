U64 JvmDocWelcomeHash(CDoc *doc) {
  CDocEntry *e;
  U8 *str;
  U64 mix=0xCBF29CE484222325;
  for(e=doc->head.next;e!=doc;e=e->next) {
    mix=(mix^e->type)*0x100000001B3;
    mix=(mix^e->de_flags)*0x100000001B3;
    mix=(mix^e->x)*0x100000001B3;
    mix=(mix^e->y)*0x100000001B3;
    mix=(mix^e->attr)*0x100000001B3;
    if (e->de_flags&DOCEF_TAG && e->tag)
      for (str=e->tag;*str;str++) mix=(mix^*str)*0x100000001B3;
    mix*=0x100000001B3;
    if (e->de_flags&DOCEF_AUX_STR && e->aux_str)
      for (str=e->aux_str;*str;str++) mix=(mix^*str)*0x100000001B3;
    mix*=0x100000001B3;
  }
  return mix;
}
