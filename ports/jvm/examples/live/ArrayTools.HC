I64 BumpCell(I64 *cells,I64 i,I64 delta) {
  cells[i]+=delta;
  return cells[i];
}

I64 SumCells(I64 *cells,I64 n) {
  I64 i=0,total=0;
  while(i<n) {
    total=total+cells[i];
    i++;
  }
  return total;
}

I64 WriteByte(U8 *p,I64 i,I64 x) {
  p[i]=x;
  return p[i];
}

I64 LocalPair(I64 n) {
  I64 cells[2];
  U8 bytes[2];
  cells[0]=n;
  cells[1]=7;
  bytes[0]=n;
  return cells[0]+cells[1]+bytes[0];
}

I64 SumRecursive(I64 n) {
  I64 cells[2];
  cells[1]=n;
  if(n<=0) return cells[1];
  return SumRecursive(n-1)+cells[1];
}

I64 LocalDiv(I64 n) {
  I64 cell[1];
  cell[0]=19;
  return cell[0]/n;
}
