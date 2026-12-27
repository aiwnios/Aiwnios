#exe {Cd(__DIR__);;};;
#include "Generic.HC";

class CAiwniosSock:CSocket {
  I64 os_sock;
};

I64 AiwniosGetAddrInfo(U8 *node,U8*ul,addrinfo *hints=NULL,addrinfo **res) {
  sockaddr_in *addr=CAlloc(sizeof sockaddr_in);
  addrinfo *info=CAlloc(sizeof addrinfo);
  CNetAddr *new=CAlloc(sizeof CNetAddr);
  new->hostname=StrNew(node);
  new->port=0;
  info->ai_family=AF_INET;
  info->ai_canonname=StrNew(node);
  info->ai_addr=addr;
  info->ai_socktype=SOCK_STREAM;
  addr->sin_zero[0](U64*)=new;
  *res=info;
  return 0;
}

socket_addr_resolver=CAlloc(sizeof CAddrResolver);
socket_addr_resolver->getaddrinfo=&AiwniosGetAddrInfo;
extern CAiwniosSock *AiwniosSocket(U16 ,U16);
I64 AiwniosAccept(CAiwniosSock *_s,sockaddr *src_addr,I64 addr_len) {
  I64 s=_s->os_sock,fds[1],evs[1],revs[1];
  I64 code;
  CAiwniosSock *sock;
  fds[0]=s; evs[0]=NET_POLLIN; revs[0]=0;
  if(NetPoll(fds,evs,revs,1,0)>0 && (revs[0]&NET_POLLIN)) {
    code=NetAccept(s,NULL);
    if (code<0) return -1;
    NetSetOpt(code,NET_OPT_NODELAY,1);
    sock=AiwniosSocket(0,0);
    NetClose(sock->os_sock);
    sock->os_sock=code;
    return sock;
  }
  return -1;
}
I64 AiwniosClose(CAiwniosSock *_s) {
  I64 s=_s->os_sock;
  NetShutdown(s,NET_SHUT_RDWR);
  NetClose(s);
  Free(_s);
  return 0;
}
I64 AiwniosBind(CAiwniosSock *_s,sockaddr_in *src_addr,I64 addr_len) {
  I64 s=_s->os_sock,rc;
  CNetAddr *from=src_addr->sin_zero[0](U64*),*new;
  NetSetOpt(s,NET_OPT_REUSEADDR,1);
  new=NetAddrNew(from->hostname,htons(src_addr->sin_port));//Update port information
  rc=NetBindIn(s,new);
  NetAddrDel(new);
  return rc;
}
I64 AiwniosConnect(CAiwniosSock *_s,sockaddr_in *src_addr,I64 addr_len) {
  I64 s=_s->os_sock,rc;
  CNetAddr *from=src_addr->sin_zero[0](U64*),*new;
  new=NetAddrNew(from->hostname,htons(src_addr->sin_port));//Update port information
  rc=NetConnectTimeout(s,new,10000);
  NetAddrDel(new);
  if (rc>=0) {
    NetSetOpt(s,NET_OPT_NODELAY,1);
    NetSetOpt(s,NET_OPT_KEEPALIVE,1);
  }
  return rc;
}
I64 AiwniosListen(CAiwniosSock *_s,I64 backlog) {
  I64 s=_s->os_sock;
  return NetListen(s,backlog);
}
I64 AiwniosRecvFrom(CAiwniosSock *_s,U8 *buf,I64 len,I64 flags,sockaddr *ul,I64 addrlen) {
  I64 s=_s->os_sock,fds[1],evs[1],revs[1],rc;
  fds[0]=s; evs[0]=NET_POLLIN;
  while(TRUE) {
    revs[0]=0;
    rc=NetPoll(fds,evs,revs,1,0);
    if (rc<0) return -1;
    if (rc>0) {
      if (revs[0]&NET_POLLIN) return NetRead(s,buf,len);
      if (revs[0]&(NET_POLLHUP|NET_POLLERR|NET_POLLNVAL)) return -1;
    }
    Sleep(3);
  }
}
I64 AiwniosSendTo(CAiwniosSock* _s, U8* buf, I64 len, I64 flags, sockaddr* dest_addr, I64 addrlen) {
  I64 s=_s->os_sock;
  return NetWrite(s,buf,len);
}
I64 AiwniosSockOpt(CAiwniosSock* _s, I64 level, I64 optname, U8* optval, I64 optlen) {
  I64 s=_s->os_sock,val=1;
  if (optval && optlen>=4) val=*optval(I32*);
  if (optname==2) return NetSetOpt(s,NET_OPT_REUSEADDR,val);
  if (optname==9) return NetSetOpt(s,NET_OPT_KEEPALIVE,val);
  if (optname==1) return NetSetOpt(s,NET_OPT_NODELAY,val);
  return 0;
}

CAiwniosSock *AiwniosSocket(U16 ,U16) {
  CAiwniosSock *ret=CAlloc(sizeof CAiwniosSock);
  ret->accept=&AiwniosAccept;
  ret->bind=&AiwniosBind;
  ret->close=&AiwniosClose;
  ret->connect=&AiwniosConnect;
  ret->listen=&AiwniosListen;
  ret->recvfrom=&AiwniosRecvFrom;
  ret->sendto=&AiwniosSendTo;
  ret->setsockopt=&AiwniosSockOpt;
  ret->os_sock=NetSocketNew;
  return ret;
}
RegisterSocketClass(AF_INET,SOCK_STREAM,&AiwniosSocket);
/*
I64 sock=create_connection("aiwnios.com",6667);
sendString(sock,
"NICK clayton\n"
"USER clayotn 0 * :realname\n"
,0);
U8 buf[STR_LEN];
recvLine(sock,buf,STR_LEN,0);
"%s\n",buf;
close(sock);*/