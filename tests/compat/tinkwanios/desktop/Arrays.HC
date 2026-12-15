// Tinkwanios array API from Kernel/KMisc.HC at
// bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1. The Tinkerer; license in ../LICENSE.
// Aiwnios preserves an existing buffer on failure. A grow copies only
// the old allocation's readable extent, not the requested new extent.

I64 TinkArrayBytes(I64 count,I64 width)
{
  if (count<=0 || width<=0 || count>I64_MAX/width)
    return 0;
  return count*width;
}

public U0 ArrayZero(U8 *ptr,I64 n_elem,I64 s_elem=firstsize)
{
  I64 n=TinkArrayBytes(n_elem,s_elem);
  if (ptr && n) MemSet(ptr,0,n);
}

public Bool ArrayMAlloc(U8 **ptr,I64 n_elem,I64 s_elem=firstsize)
{
  I64 n=TinkArrayBytes(n_elem,s_elem);
  U8 *array;
  if (!ptr || !n || !(array=MAlloc(n))) return FALSE;
  *ptr=array;
  return TRUE;
}

public Bool ArrayCAlloc(U8 **ptr,I64 n_elem,I64 s_elem=firstsize)
{
  I64 n=TinkArrayBytes(n_elem,s_elem);
  U8 *array;
  if (!ptr || !n || !(array=CAlloc(n))) return FALSE;
  *ptr=array;
  return TRUE;
}

public U8 *ReAlloc(U8 *ptr,I64 size=firstsize)
{
  U8 *array;
  if (size<0) return NULL;
  if (!size) {
    Free(ptr);
    return NULL;
  }
  if (!(array=MAlloc(size))) return NULL;
  if (ptr) {
    MemCpy(array,ptr,MinI64(MSize(ptr),size));
    Free(ptr);
  }
  return array;
}

public Bool ArrayReAlloc(U8 **ptr,I64 n_elem,I64 s_elem=firstsize)
{
  I64 n=TinkArrayBytes(n_elem,s_elem);
  U8 *array;
  if (!ptr || !n || !(array=ReAlloc(*ptr,n))) return FALSE;
  *ptr=array;
  return TRUE;
}

public I64 ArraySize(U8 *ptr,I64 s_elem=firstsize)
{
  if (!ptr || s_elem<=0) return 0;
  return MSize(ptr)/s_elem;
}
