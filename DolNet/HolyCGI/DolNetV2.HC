// DolNet/HolyCGI/DolNetV2.HC -- DolNet v2 Adapter for HolyCGI / AiwniosTube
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

// Bounded URL query-value encoder (prevents stack overflow & query-param injection)
U0 HolyCgiUrlEnc(U8 *src, U8 *dst, I64 cap) {
  U8 *hex = "0123456789ABCDEF";
  I64 o = 0;
  U8 c;
  if (!dst || cap <= 0) return;
  if (!src) { dst[0] = 0; return; }
  while ((c = *src++) && o < cap - 1) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
      dst[o++] = c;
    } else if (o + 3 < cap) {
      dst[o++] = '%';
      dst[o++] = hex[(c >> 4) & 0x0F];
      dst[o++] = hex[c & 0x0F];
    } else {
      break;
    }
  }
  dst[o] = 0;
}

// Mount modern DolNet v2 routes for HolyCGI video admin, comments, and search
U0 HolyCgiAdminGet(CDolCtx *ctx) {
  CHolyCgiVideoAdmin form;
  U8 *v, *action, *title;
  U8 venc[512];
  MemSet(&form, 0, sizeof(CHolyCgiVideoAdmin));
  v = ReqQuery(ctx, "video", "sample");
  HolyCgiUrlEnc(v, venc, 512);
  action = MStrPrint("/cgi/admin?video=%s", venc);
  title = MStrPrint("Admin Panel: %s", v);
  ResFormClass(ctx, &form, , action, title);
  Free(action);
  Free(title);
}

U0 HolyCgiAdminPost(CDolCtx *ctx) {
  CHolyCgiVideoAdmin form;
  MemSet(&form, 0, sizeof(CHolyCgiVideoAdmin));
  ReqFormClass(ctx, &form);
  ResJsonClass(ctx, &form);
}

U0 HolyCgiCommentGet(CDolCtx *ctx) {
  CHolyCgiVideoComment c;
  U8 *v, *action, *title;
  U8 venc[512];
  MemSet(&c, 0, sizeof(CHolyCgiVideoComment));
  v = ReqQuery(ctx, "for", "sample");
  HolyCgiUrlEnc(v, venc, 512);
  action = MStrPrint("/cgi/comment?for=%s", venc);
  title = MStrPrint("Comment on %s", v);
  ResFormClass(ctx, &c, , action, title);
  Free(action);
  Free(title);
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
