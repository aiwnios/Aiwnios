class LiveHeader {
  U8 flags;
  I64 counter;
};

union LiveWord {
  U8 low;
  I64 word;
};

I64 UpdateHeader(LiveHeader *h,I64 id,I64 delta) {
  h->flags=id;
  h->counter+=delta;
  return h->counter+h->flags;
}

I64 UpdateLow(LiveWord *w,I64 bits) {
  w->low=bits;
  return w->word;
}

I64 HeaderAt(LiveHeader *headers,I64 i,I64 delta) {
  headers[i].counter+=delta;
  return headers[i].counter;
}

class LivePacket {
  U8 tag;
  I64 items[3];
  U8 bytes[2];
};

I64 UpdatePacket(LivePacket *packet,I64 index,I64 value) {
  packet->items[index]=value;
  packet->bytes[1]=value;
  return packet->items[index]+packet->bytes[1]+packet->tag;
}
