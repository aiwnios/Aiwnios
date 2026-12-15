I64 GameRandomCheck(I64 seed)
{
  I64 old_seed=Fs->rand_seed,result;
  U16 u;
  I32 s;
  Fs->rand_seed=seed;
  u=RandU16;
  s=RandI32;
  result=(u<<40)+s;
  Fs->rand_seed=old_seed;
  return result;
}
