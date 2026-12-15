U64 AirLicmStable(U64 n, U64 x, U64 y)
{
  U64 i, sum=0;
  for (i=0;i<n;i++)
    sum+=(x*y+x*17) ^ i;
  return sum;
}

U64 AirLicmChanging(U64 n, U64 x, U64 y)
{
  U64 i, sum=0;
  for (i=0;i<n;i++) {
    sum+=(x*y+x*17) ^ i;
    x+=1;
  }
  return sum;
}

U64 AirLicmReference(U64 n, U64 step, U64 change)
{
  U64 i, sum=0;
  for (i=0;i<n;i++) {
    sum+=step ^ i;
    step+=change;
  }
  return sum;
}

U64 AirLicmZeroTrip(U64 n, U64 x, U64 y)
{
  U64 i, sum=0;
  for (i=0;i<n;i++)
    sum+=x/y+i;
  return sum;
}

U64 AirLicmTwoLoops(U64 n, U64 x, U64 y, U64 z, U64 w)
{
  U64 i, first=0, second=0;
  for (i=0;i<n;i++)
    first+=(x*y+x*17) ^ i;
  for (i=0;i<n;i++)
    second+=(z*w+z*13) ^ i;
  return first+second;
}

I64 licm_bad;
licm_bad+=AirLicmStable(0,7,9)!=0;
licm_bad+=AirLicmZeroTrip(0,7,0)!=0;
licm_bad+=AirLicmStable(73,7,9)!=AirLicmReference(73,182,0);
licm_bad+=AirLicmChanging(73,7,9)!=AirLicmReference(73,182,26);
licm_bad+=AirLicmStable(73,0xFFFFFFFFFFFFFFFF,9)!=AirLicmReference(73,-26,0);
licm_bad+=AirLicmTwoLoops(0,7,9,13,11)!=0;
licm_bad+=AirLicmTwoLoops(73,7,9,13,11)!=
  AirLicmReference(73,182,0)+AirLicmReference(73,312,0);
"LICM failures=%d\n",licm_bad;
ExitAiwnios;
