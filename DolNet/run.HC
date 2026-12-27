// DolNet/run.HC -- Unified DolNet v2 Entrypoint
// Replaces legacy v1 http.HC / ToHtml.HC / gen_html.HC / FileBMP.HC with the
// modern pure-HolyC DolNet v2 stack: DolDoc HTML5 + RGBA PNG sprites,
// TLS 1.3 (Ed25519 / P-256 / P-384 / PEM chains + PQ X25519MLKEM768),
// QUIC v1 / HTTP/3, WebSockets, SSE, Argon2id (salt+pepper), and DolNet/DB.HC.

#include "/DolNet/Demo.HC"

U0 DolNetRun(I64 http_port=8080, I64 tls_port=8443, U8 *doc_root="DolNet",
             U8 *cert_pem="/cert.pem", U8 *key_pem="/key.pem",
             U8 *db_wal="/dolnet_demo.wal", U8 *pepper=NULL) {
  CDolApp *app;
  I64 hp, sp, qp;
  Bool used_pem;

  app = DemoBuildApp(doc_root, db_wal, pepper);
  used_pem = DemoInitTls(app, cert_pem, key_pem, "http/1.1");
  hp = AppBindHttp(app, "0.0.0.0", http_port);
  sp = AppBindHttps(app, "0.0.0.0", tls_port);
  qp = AppBindQuic(app, "0.0.0.0", tls_port);

  Print("[DolNet v2] HTTP/1.1  -> http://127.0.0.1:%d/\n", hp);
  Print("[DolNet v2] HTTPS 1.3 -> https://127.0.0.1:%d/\n", sp);
  if (used_pem) Print("[DolNet v2] TLS cert  -> PEM (%s)\n", cert_pem);
  else          Print("[DolNet v2] TLS cert  -> CSPRNG self-signed (Ed25519/P-256/P-384 + PQ)\n");
  Print("[DolNet v2] HTTP/3    -> https://127.0.0.1:%d/ (QUIC v1 UDP)\n", qp);

  AppServe(app);
  AppStop(app);
  DemoStateShutdown;
}

#if __CMD_LINE__
DolNetRun;
#endif
