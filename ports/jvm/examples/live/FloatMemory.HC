class FloatRecord {
    U8 flags;
    F64 sample;
    F64 history[2];
};

F64 StoreFloat(F64 *p,I64 i,F64 v) {
    p[i]=v;
    return p[i];
}

F64 AddFloat(F64 *p,I64 i,F64 delta) {
    p[i]+=delta;
    return p[i];
}

F64 PackedFloat(FloatRecord *p,F64 v) {
    F64 *history=p->history;
    p->flags=91;
    p->sample=v;
    history[0]=0.5;
    history[0]+=p->sample;
    history[1]=p->sample;
    return history[0];
}

F64 LocalFloat(F64 v,I64 slot) {
    F64 values[3];
    F64 *cells=&values;
    cells[0]=-0.0;
    cells[1]=v;
    cells[2]=7;
    return cells[slot];
}

F64 DirectFloats(FloatRecord *p,F64 v,I64 slot) {
    F64 values[2];
    values[0]=v;
    values[1]=-0.0;
    p->history[0]=values[0];
    p->history[1]=values[1];
    return p->history[slot];
}
