I64 DeviceCheck()
{
  CDC *dc=DCNew(18,9),*alias;
  I64 n=0;
  DCFill(dc);
  n+=dc->width_internal==24;
  n+=dc->body[0]==255;
  n+=dc->body[24*9-1]==255;
  DCDepthBufAlloc(dc);
  n+=!!dc->depth_buf;
  dc->depth_buf[3]=11;
  alias=DCAlias(dc);
  n+=alias->body==dc->body;
  n+=alias->r!=dc->r;
  n+=alias->depth_buf==dc->depth_buf;
  DCDepthBufRst(alias);
  n+=dc->depth_buf[3]==I32_MAX;
  alias->depth_buf=NULL;
  DCDel(alias);
  n+=dc->body[0]==255;
  DCDel(dc);
  return n;
}
