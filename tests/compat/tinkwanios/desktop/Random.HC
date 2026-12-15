// Tinkwanios Adam/AMath.HC at bbdf1b8c97066ffe209e8e0a47f75a27dbf5f9a1.
// The Tinkerer; license in ../LICENSE.

#help_index "Math/Random"
public I64 RandRange(I64 min=0,I64 max)
{// Returns a random integer in [min,max], biased, but fast
  return (RandU32()(U64) * (max-min+1)) >> 32 + min;
}
