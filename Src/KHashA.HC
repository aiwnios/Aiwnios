//Mirrors KHashA from TempleOS
I64 HashStr(U8 *str)
{
	I64 res = 5381;
	while (*str)
		res += (res << 5) + res + *str++;
	return res;
}

// Bucket index with a final avalanche.  djb2 has poor low-bit distribution
// (measured: 1407 entries in 4096 buckets, longest chain 44), and every
// index used only the low bits.  Mix first, then mask -- placement changes,
// but all semantics (newest-first chains, inst, mask, use_cnt) are untouched.
I64 HashMix(I64 h)
{
  h^=h>>16;
  h*=0x9E3779B97F4A7C15;
  h^=h>>15;
  return h;
}

I64 HashIdx(U8 *str,I64 mask)
{
  return HashMix(HashStr(str))&mask;
}

CHash *HashFind(U8 *needle,CHashTable *table,I64 mask,I64 inst=1)
{
  // Inline HashStr + HashMix and first-byte check to avoid 2-3 calls per lookup.
  I64 h=5381,idx;
  U8 *s=needle;
  U8 c0=*s;
  while (*s)
    h+=(h<<5)+h+*s++;
  h^=h>>16;
  h*=0x9E3779B97F4A7C15;
  h^=h>>15;
  CHash *ret;
  while(table) {
    idx=h&table->mask; // hash once for the whole table chain
    for(ret=table->body[idx];ret;ret=ret->next) {
      if(ret->type&mask)
        if(*ret->str==c0 && !StrCmp(ret->str,needle)) {
          if(!--inst) {
            ret->use_cnt++;
            goto pass;
          }
        }
    }
    table=table->next;
  }
  ret=NULL;
pass:
  return ret;
}

CHash *HashSingleTableFind(U8 *needle,CHashTable *table,I64 mask,I64 inst=1)
{
  I64 h=5381,idx;
  U8 *s=needle;
  U8 c0=*s;
  while (*s)
    h+=(h<<5)+h+*s++;
  h^=h>>16;
  h*=0x9E3779B97F4A7C15;
  h^=h>>15;
  idx=h&table->mask;
  CHash *ret;
  for(ret=table->body[idx];ret;ret=ret->next) {
    if(ret->type&mask)
      if(*ret->str==c0 && !StrCmp(ret->str,needle))
        if(!--inst) {
          ret->use_cnt++;
          goto pass;
        }
  }
  ret=NULL;
pass:
  return ret;
}

CHash **HashBucketFind(U8 *str,CHashTable *table)
{
  I64 idx=HashIdx(str,table->mask);
  return &table->body[idx];
}
U0 HashAdd(CHash *h,CHashTable *table)
{
  I64 idx=HashIdx(h->str,table->mask);
  h->next=table->body[idx];
  table->body[idx]=h;
}
extern U0 HashDel(CHashSrcSym *tmph);
Bool HashRemDel(CHash *tmph,CHashTable *table,
	I64 instance=1) {
  I64 b=HashIdx(tmph->str,table->mask);
  CHash *p=NULL,*c;
  for(c=table->body[b];c;c=c->next) {
    if(c==tmph) {
      if(p) p->next=c->next;
      else table->body[b]=c->next;
      c->next=NULL;
      HashDel(c);
      return TRUE;
    }
    p=c;
  }
  return FALSE;
}
U0 HashAddAfter(CHash *tmph,CHash *to,CHashTable *) {
  CHash *next=to->next;
  to->next=tmph;
  tmph->next=next;
}
