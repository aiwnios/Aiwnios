// DolNet/HolyCGI/DolNetV2.HC — DolNet v2 Adapter for HolyCGI / AiwniosTube
// Brings HolyCGI video apps onto DolNet v2 (HTTP/1.1 + TLS 1.3 + PQ X25519MLKEM768
// + HTTP/3 QUIC v1) with zero-temp-file DolDoc HTML5 + transparent PNG sprites and
// native HolyC struct reflection (honoring `format` and `html_input_type` metadata).

#ifndef DOLNET_HOLYCGI_V2_HC
#define DOLNET_HOLYCGI_V2_HC

#include "/DolNet/DolNet.HC"

// Shared HolyCGI reflected models (same fields & metadata as VideoAdmin.HC / VideoComment.HC)
class CHolyCgiVideoAdmin {
  U8 video_admin_pass[256]    format "$$DA-P,A=\"Admin Password for this Video:%s\"$$" html_input_type "password";
  Bool video_disable_comments format "$$CB,\"Disable Comments\"$$";
  Bool video_delete           format "$$CB,\"Delete Video\"$$";
};

class CHolyCgiVideoComment {
  U8 from[128]    format "$$DA-P,A=\"From:%s\"$$";
  U8 message[512] format "$$DA-P,A=\"Message:%s\"$$" html_input_type "textbox";
};

// Render any HolyCGI CDoc directly into a DolNet v2 HTTP response (zero temp files)
U0 HolyCgiResDoc(CDolCtx *ctx, CDoc *doc, U8 *title=NULL) {
  ResDolDoc(ctx, doc, FALSE, title, "/cgi/doc/");
}

// Mount modern DolNet v2 routes for HolyCGI video admin, comments, and search
U0 HolyCgiAdminGet(CDolCtx *ctx) {
  CHolyCgiVideoAdmin form;
  U8 *v = ReqQuery(ctx, "video", "sample");
  U8 action[256], title[256];
  MemSet(&form, 0, sizeof(CHolyCgiVideoAdmin));
  StrPrint(action, "/cgi/admin?video=%s", v);
  StrPrint(title, "Admin Panel: %s", v);
  ResFormClass(ctx, &form, , action, title);
}

U0 HolyCgiAdminPost(CDolCtx *ctx) {
  CHolyCgiVideoAdmin form;
  MemSet(&form, 0, sizeof(CHolyCgiVideoAdmin));
  ReqFormClass(ctx, &form);
  ResJsonClass(ctx, &form);
}

U0 HolyCgiCommentGet(CDolCtx *ctx) {
  CHolyCgiVideoComment c;
  U8 *v = ReqQuery(ctx, "for", "sample");
  U8 action[256], title[256];
  MemSet(&c, 0, sizeof(CHolyCgiVideoComment));
  StrPrint(action, "/cgi/comment?for=%s", v);
  StrPrint(title, "Comment on %s", v);
  ResFormClass(ctx, &c, , action, title);
}

U0 HolyCgiCommentPost(CDolCtx *ctx) {
  CHolyCgiVideoComment c;
  MemSet(&c, 0, sizeof(CHolyCgiVideoComment));
  ReqFormClass(ctx, &c);
  ResJsonClass(ctx, &c);
}

U0 HolyCgiMount(CDolApp *app, U8 *www_root="DolNet") {
  AppGet(app, "/cgi/admin", &HolyCgiAdminGet);
  AppPost(app, "/cgi/admin", &HolyCgiAdminPost);
  AppGet(app, "/cgi/comment", &HolyCgiCommentGet);
  AppPost(app, "/cgi/comment", &HolyCgiCommentPost);
  AppMountDolDoc(app, "/cgi/doc", www_root, TRUE);
}

#endif
