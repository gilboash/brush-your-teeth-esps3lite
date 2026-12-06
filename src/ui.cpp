#include "ui.h"
#include "audio.h"
#include "config.h"
#include "net.h"
#include "proximity.h"
#include "stats.h"
#include <M5Unified.h>
#include "he_labels.h"
#include "he_font.h"
#include "camera.h"
#include <vector>

namespace ui {

static constexpr int W = 320, H = 240;
static M5Canvas s_cv(&M5.Display);
static M5Canvas* s_avatarImg[MAX_KIDS] = {};

// Hebrew text is pre-rendered (tools/gen_assets.py) as 8-bit alpha masks and
// tinted + alpha-blended here, since the device can't shape RTL text itself.
struct AlphaImg { uint16_t w = 0, h = 0; lgfx::argb8888_t* px = nullptr; };
static AlphaImg makeAlpha(uint16_t w, uint16_t h, const uint8_t* a, uint32_t rgb) {
  AlphaImg img;
  img.px = (lgfx::argb8888_t*)ps_malloc((size_t)w * h * sizeof(lgfx::argb8888_t));
  if (!img.px) return img;
  img.w = w;
  img.h = h;
  for (size_t i = 0; i < (size_t)w * h; i++)
    img.px[i] = lgfx::argb8888_t(a[i], rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF);
  return img;
}
// Hebrew + Latin smooth font (tools/gen_assets.py), so names typed in Home Assistant
// can be drawn on the device. RTL is handled by reordering the text before drawing.
static lgfx::PointerWrapper s_fontData;
static lgfx::VLWfont s_heFont;
static bool s_fontOk = false;

// Logical -> visual order for a single line: Hebrew runs reversed, runs of Latin
// letters/digits kept left-to-right, run order reversed (enough for names).
static String visualOrder(const String& in) {
  std::vector<uint32_t> cps;
  bool hebrew = false;
  for (size_t i = 0; i < in.length();) {
    uint8_t c = in[i];
    uint32_t cp;
    int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : 4;
    cp = n == 1 ? c : n == 2 ? c & 0x1F : n == 3 ? c & 0x0F : c & 0x07;
    for (int k = 1; k < n && i + k < in.length(); k++) cp = (cp << 6) | (in[i + k] & 0x3F);
    i += n;
    cps.push_back(cp);
    if (cp >= 0x0590 && cp <= 0x05FF) hebrew = true;
  }
  if (!hebrew) return in;
  auto ltr = [](uint32_t c) { return c < 128 && (isalnum(c) || c == ':' || c == '%' || c == '.'); };
  struct Run { size_t a, b; bool l; };
  std::vector<Run> runs;
  for (size_t i = 0; i < cps.size(); i++) {
    bool l = ltr(cps[i]);
    if (runs.empty() || (l != runs.back().l && cps[i] != ' ')) runs.push_back({i, i + 1, l});
    else runs.back().b = i + 1;
  }
  std::vector<uint32_t> out;
  for (int r = (int)runs.size() - 1; r >= 0; r--) {
    if (runs[r].l) for (size_t i = runs[r].a; i < runs[r].b; i++) out.push_back(cps[i]);
    else for (size_t i = runs[r].b; i > runs[r].a; i--) out.push_back(cps[i - 1]);
  }
  String res;
  for (uint32_t cp : out) {
    char b[5] = {0};
    if (cp < 0x80) b[0] = cp;
    else if (cp < 0x800) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 0x3F); }
    else { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 0x3F); b[2] = 0x80 | (cp & 0x3F); }
    res += b;
  }
  return res;
}

// datum: -1 = x is the right edge (RTL), 0 = x is the centre
static void drawImg(const AlphaImg& img, int x, int y, int datum) {
  if (!img.px) return;
  int x0 = datum < 0 ? x - img.w : x - img.w / 2;
  s_cv.pushAlphaImage(x0, y - img.h / 2, img.w, img.h, img.px);
}

static void drawHe(const HeLabel& l, int x, int y, int datum = -1) {
  static const HeLabel* keys[32];
  static AlphaImg imgs[32];
  static int n = 0;
  int i = 0;
  while (i < n && keys[i] != &l) i++;
  if (i == n) {
    if (n == 32) return;
    keys[n] = &l;
    imgs[n] = makeAlpha(l.w, l.h, l.a, 0xFFFFFF);
    n++;
  }
  drawImg(imgs[i], x, y, datum);
}

static constexpr uint16_t KEY = 0xF81F;  // transparent key for cached images

// ---------- colour helpers ----------
static inline uint16_t C(uint32_t rgb) { return lgfx::color565(rgb >> 16, (rgb >> 8) & 0xFF, rgb & 0xFF); }
static uint32_t mix(uint32_t a, uint32_t b, float t) {
  t = constrain(t, 0.f, 1.f);
  auto ch = [&](int s) { return (uint32_t)(((a >> s) & 0xFF) * (1 - t) + ((b >> s) & 0xFF) * t) << s; };
  return ch(16) | ch(8) | ch(0);
}
static inline uint32_t kidColor(int k) { return (k >= 0 && k < cfg.kidCount) ? cfg.kids[k].color : 0x88AACC; }

static constexpr uint32_t BG_NIGHT = 0x0B1630;
static constexpr uint32_t WHITE = 0xFFFFFF;
static constexpr uint32_t BLACK = 0x000000;
static constexpr uint32_t GOLD = 0xFFD23F;
static constexpr uint32_t LIP = 0xE8505B;
static constexpr uint32_t MOUTH = 0x4A0E1C;
static constexpr uint32_t TONGUE = 0xF28C9B;
static constexpr uint32_t TOOTH_DIRTY = 0xE6D28A;
static constexpr uint32_t MONSTER = 0x6BD43A;
static constexpr uint32_t MONSTER_DIM = 0x4E7F3A;

static float t_s() { return millis() / 1000.0f; }

static bool isAscii(const String& s) {
  for (size_t i = 0; i < s.length(); i++)
    if ((uint8_t)s[i] > 127) return false;
  return true;
}

// ---------- shapes ----------
static void fillStar(int cx, int cy, float R, float r, uint32_t color, float rotDeg = -90) {
  int px[10], py[10];
  for (int i = 0; i < 10; i++) {
    float a = (rotDeg + i * 36) * DEG_TO_RAD;
    float rr = (i & 1) ? r : R;
    px[i] = cx + cosf(a) * rr;
    py[i] = cy + sinf(a) * rr;
  }
  uint16_t c = C(color);
  for (int i = 0; i < 10; i++) s_cv.fillTriangle(cx, cy, px[i], py[i], px[(i + 1) % 10], py[(i + 1) % 10], c);
}

static void drawSun(int cx, int cy, int r, bool on) {
  uint32_t col = on ? GOLD : 0x3A4560;
  for (int i = 0; i < 8; i++) {
    float a = i * 45 * DEG_TO_RAD;
    s_cv.drawWideLine(cx + cosf(a) * r * 1.3f, cy + sinf(a) * r * 1.3f, cx + cosf(a) * r * 1.75f,
                      cy + sinf(a) * r * 1.75f, 1.5f, C(col));
  }
  s_cv.fillCircle(cx, cy, r, C(col));
}

static void drawMoon(int cx, int cy, int r, bool on, uint32_t bg) {
  s_cv.fillCircle(cx, cy, r * 1.4f, C(on ? 0xCFE3FF : 0x3A4560));
  s_cv.fillCircle(cx + r * 0.7f, cy - r * 0.45f, r * 1.2f, C(bg));
}

static void drawFlame(int cx, int cy, int s, bool lit) {
  uint32_t outer = lit ? 0xFF6A1A : 0x555566, inner = lit ? 0xFFD23F : 0x777788;
  s_cv.fillCircle(cx, cy + s * 0.3f, s * 0.65f, C(outer));
  s_cv.fillTriangle(cx - s * 0.62f, cy + s * 0.2f, cx + s * 0.62f, cy + s * 0.2f, cx + s * 0.1f, cy - s, C(outer));
  s_cv.fillCircle(cx, cy + s * 0.45f, s * 0.35f, C(inner));
  s_cv.fillTriangle(cx - s * 0.33f, cy + s * 0.4f, cx + s * 0.33f, cy + s * 0.4f, cx, cy - s * 0.2f, C(inner));
}

static void drawToothbrush(int x, int y, int len, uint32_t handle, bool bristlesUp = false) {
  // horizontal brush, bristles on the right end pointing down (or up)
  int by = bristlesUp ? y - 13 : y + 3;
  s_cv.fillRoundRect(x + len / 2 - 26, by, 24, 10, 2, C(WHITE));
  for (int i = 0; i < 5; i++) s_cv.drawFastVLine(x + len / 2 - 23 + i * 5, by + 1, 8, C(0x9AD8FF));
  s_cv.fillSmoothRoundRect(x - len / 2, y - 5, len, 10, 5, C(handle));
}

// Cartoon tooth mascot centred at (cx,cy), roughly 100x110.
static void drawMascot(int cx, int cy, float s, bool happy) {
  uint16_t w = C(WHITE);
  int bw = 90 * s, bh = 70 * s;
  s_cv.fillSmoothRoundRect(cx - bw / 2, cy - bh / 2 - 10 * s, bw, bh, 30 * s, w);
  s_cv.fillSmoothRoundRect(cx - bw / 2, cy, 38 * s, 50 * s, 18 * s, w);
  s_cv.fillSmoothRoundRect(cx + bw / 2 - 38 * s, cy, 38 * s, 50 * s, 18 * s, w);
  // eyes (blink every ~4 s)
  bool blink = fmodf(t_s(), 4.0f) < 0.12f;
  for (int side = -1; side <= 1; side += 2) {
    int ex = cx + side * 18 * s, ey = cy - 15 * s;
    if (blink) {
      s_cv.fillRect(ex - 7 * s, ey, 14 * s, 3, C(BLACK));
    } else {
      s_cv.fillCircle(ex, ey, 8 * s, C(BLACK));
      s_cv.fillCircle(ex + 3 * s, ey - 3 * s, 3 * s, C(WHITE));
    }
    s_cv.fillCircle(cx + side * 30 * s, cy + 2 * s, 6 * s, C(0xFFB3C1));  // cheeks
  }
  if (happy)
    s_cv.fillArc(cx, cy, 16 * s, 11 * s, 20, 160, C(0xD0304A));
  else
    s_cv.fillArc(cx, cy + 4 * s, 10 * s, 7 * s, 30, 150, C(0xD0304A));
}

// Procedural avatar, a profile photo (/avatars/<id>.jpg, cut to a circle) or /img/<id>.png.
static void drawAvatar(int k, int cx, int cy, int r, bool happy = true) {
  if (k >= 0 && k < cfg.kidCount && s_avatarImg[k]) {
    float z = (2.0f * r) / s_avatarImg[k]->width();
    s_avatarImg[k]->pushRotateZoom(&s_cv, cx, cy, 0, z, z, KEY);
    if (cfg.kids[k].avatar == "photo")  // ring in the kid's colour around a photo
      s_cv.fillArc(cx, cy, r + 3, r - 1, 0, 360, C(cfg.kids[k].color));
    return;
  }
  uint32_t col = kidColor(k);
  uint32_t light = mix(col, WHITE, 0.55f), dark = mix(col, BLACK, 0.35f);
  String av = (k >= 0 && k < cfg.kidCount) ? cfg.kids[k].avatar : "bear";
  bool eyesOnTop = false;

  if (av == "bunny") {
    for (int s = -1; s <= 1; s += 2) {
      s_cv.fillEllipse(cx + s * r * 0.4f, cy - r * 1.05f, r * 0.22f, r * 0.6f, C(col));
      s_cv.fillEllipse(cx + s * r * 0.4f, cy - r * 1.0f, r * 0.11f, r * 0.42f, C(light));
    }
  } else if (av == "cat") {
    for (int s = -1; s <= 1; s += 2) {
      s_cv.fillTriangle(cx + s * r * 0.95f, cy - r * 0.2f, cx + s * r * 0.25f, cy - r * 0.85f,
                        cx + s * r * 0.85f, cy - r * 1.15f, C(col));
      s_cv.fillTriangle(cx + s * r * 0.8f, cy - r * 0.4f, cx + s * r * 0.45f, cy - r * 0.8f,
                        cx + s * r * 0.78f, cy - r * 0.95f, C(light));
    }
  } else if (av == "frog") {
    eyesOnTop = true;
  } else if (av == "owl") {
    for (int s = -1; s <= 1; s += 2)
      s_cv.fillTriangle(cx + s * r * 0.85f, cy - r * 0.45f, cx + s * r * 0.35f, cy - r * 0.9f,
                        cx + s * r * 0.95f, cy - r * 1.15f, C(dark));
  } else {  // bear
    for (int s = -1; s <= 1; s += 2) {
      s_cv.fillCircle(cx + s * r * 0.7f, cy - r * 0.7f, r * 0.35f, C(col));
      s_cv.fillCircle(cx + s * r * 0.7f, cy - r * 0.7f, r * 0.18f, C(light));
    }
  }

  if (eyesOnTop) {
    s_cv.fillEllipse(cx, cy + r * 0.05f, r * 1.05f, r * 0.85f, C(col));
    for (int s = -1; s <= 1; s += 2) {
      s_cv.fillCircle(cx + s * r * 0.45f, cy - r * 0.6f, r * 0.33f, C(col));
      s_cv.fillCircle(cx + s * r * 0.45f, cy - r * 0.6f, r * 0.24f, C(WHITE));
      s_cv.fillCircle(cx + s * r * 0.45f, cy - r * 0.58f, r * 0.12f, C(BLACK));
    }
    s_cv.fillArc(cx, cy + r * 0.05f, r * 0.6f, r * 0.5f, 20, 160, C(dark));
    return;
  }

  s_cv.fillSmoothCircle(cx, cy, r, C(col));
  if (av == "owl") {
    for (int s = -1; s <= 1; s += 2) {
      s_cv.fillCircle(cx + s * r * 0.38f, cy - r * 0.15f, r * 0.34f, C(WHITE));
      s_cv.fillCircle(cx + s * r * 0.38f, cy - r * 0.15f, r * 0.16f, C(BLACK));
    }
    s_cv.fillTriangle(cx - r * 0.12f, cy + r * 0.15f, cx + r * 0.12f, cy + r * 0.15f, cx, cy + r * 0.4f, C(GOLD));
    return;
  }
  // muzzle + eyes + nose + smile
  s_cv.fillEllipse(cx, cy + r * 0.3f, r * 0.45f, r * 0.33f, C(light));
  for (int s = -1; s <= 1; s += 2) {
    s_cv.fillCircle(cx + s * r * 0.35f, cy - r * 0.18f, r * 0.12f, C(BLACK));
    s_cv.fillCircle(cx + s * r * 0.35f + r * 0.04f, cy - r * 0.22f, r * 0.04f + 1, C(WHITE));
  }
  s_cv.fillEllipse(cx, cy + r * 0.15f, r * 0.12f, r * 0.08f, C(av == "bunny" ? 0xFF7AA0 : BLACK));
  if (happy) s_cv.fillArc(cx, cy + r * 0.25f, r * 0.24f, r * 0.17f, 20, 160, C(BLACK));
  if (av == "cat")
    for (int s = -1; s <= 1; s += 2)
      for (int j = -1; j <= 1; j++)
        s_cv.drawLine(cx + s * r * 0.3f, cy + r * 0.3f, cx + s * r * 0.85f, cy + r * (0.3f + 0.12f * j), C(dark));
}

static void drawKidName(int k, int cx, int cy, uint32_t color, int maxW = 120) {
  if (k < 0 || k >= cfg.kidCount) return;
  String vis = visualOrder(cfg.kids[k].name);
  if (s_fontOk) s_cv.setFont(&s_heFont);
  else if (isAscii(vis)) s_cv.setFont(&fonts::FreeSansBold12pt7b);
  else return;
  s_cv.setTextSize(1);
  int w = s_cv.textWidth(vis);
  if (w > maxW && w > 0) s_cv.setTextSize((float)maxW / w);  // shrink long names to fit
  s_cv.setTextDatum(middle_center);
  s_cv.setTextColor(C(color));
  s_cv.drawString(vis, cx, cy);
  s_cv.setTextSize(1);
}

// ---------- confetti ----------
struct Particle { float x, y, vx, vy, rot, vr; uint16_t color; uint8_t size; };
static Particle s_conf[90];
static uint32_t s_confLast = 0;

void startConfetti() {
  static const uint32_t cols[] = {0xFF4FA3, 0x2FA8FF, 0x44D16A, 0xFFD23F, 0xFF7A2F, 0xB06BFF, 0xFFFFFF};
  for (auto& p : s_conf) {
    p.x = random(W);
    p.y = -random(10, 260);
    p.vx = random(-30, 30);
    p.vy = random(60, 140);
    p.rot = random(360);
    p.vr = random(-300, 300);
    p.color = C(cols[random(7)]);
    p.size = random(4, 9);
  }
  s_confLast = millis();
}

static void drawConfetti(bool respawn) {
  uint32_t now = millis();
  float dt = (now - s_confLast) / 1000.0f;
  s_confLast = now;
  if (dt > 0.1f) dt = 0.1f;
  for (auto& p : s_conf) {
    p.x += p.vx * dt + sinf(p.y * 0.05f) * 0.6f;
    p.y += p.vy * dt;
    p.rot += p.vr * dt;
    if (p.y > H + 10 && respawn) {
      p.y = -10;
      p.x = random(W);
    }
    if (p.y < -10 || p.y > H + 10) continue;
    int w = p.size * fabsf(cosf(p.rot * DEG_TO_RAD)) + 1;
    s_cv.fillRect(p.x - w / 2, p.y - p.size / 2, w, p.size, p.color);
  }
}

// ---------- setup ----------
static M5Canvas* loadPng(const String& path, int w, int h) {
  fs::FS* f = storage::fs();
  if (!f || !f->exists(path)) return nullptr;
  auto* sp = new M5Canvas(&s_cv);
  sp->setPsram(true);
  sp->setColorDepth(16);
  if (!sp->createSprite(w, h)) {
    delete sp;
    return nullptr;
  }
  sp->fillSprite(KEY);
  sp->drawPngFile(*f, path.c_str(), 0, 0, w, h, 0, 0, 0.0f, 0.0f, middle_center);
  return sp;
}

// Profile photo -> 128x128 sprite with everything outside the circle transparent.
static M5Canvas* loadPhoto(const String& path) {
  fs::FS* f = storage::fs();
  if (!f || !f->exists(path)) return nullptr;
  auto* sp = new M5Canvas(&s_cv);
  sp->setPsram(true);
  sp->setColorDepth(16);
  const int S = 128;
  if (!sp->createSprite(S, S)) {
    delete sp;
    return nullptr;
  }
  sp->fillSprite(KEY);
  sp->drawJpgFile(*f, path.c_str(), 0, 0, S, S, 0, 0, 0.0f, 0.0f, middle_center);
  for (int y = 0; y < S; y++)
    for (int x = 0; x < S; x++) {
      int dx = x - S / 2, dy = y - S / 2;
      if (dx * dx + dy * dy > (S / 2 - 1) * (S / 2 - 1)) sp->drawPixel(x, y, KEY);
    }
  return sp;
}

void reloadAvatar(int i) {
  if (i < 0 || i >= MAX_KIDS) return;
  if (s_avatarImg[i]) {
    s_avatarImg[i]->deleteSprite();
    delete s_avatarImg[i];
    s_avatarImg[i] = nullptr;
  }
  if (i >= cfg.kidCount) return;
  if (cfg.kids[i].avatar == "photo") s_avatarImg[i] = loadPhoto("/avatars/" + cfg.kids[i].id + ".jpg");
  if (!s_avatarImg[i]) s_avatarImg[i] = loadPng("/img/" + cfg.kids[i].id + ".png", 128, 128);
}

void reloadKids() {
  for (int i = 0; i < MAX_KIDS; i++) reloadAvatar(i);
}

void begin() {
  s_cv.setPsram(true);
  s_cv.setColorDepth(16);
  if (!s_cv.createSprite(W, H)) Serial.println("[ui] canvas alloc FAILED");
  s_fontData.set(HE_FONT_VLW, sizeof(HE_FONT_VLW));
  s_fontOk = s_heFont.loadFont(&s_fontData);
  Serial.printf("[ui] hebrew font %s\n", s_fontOk ? "ok" : "FAILED");
  reloadKids();
}

// ---------- profile photo (live camera preview) ----------
void drawPhoto(int kid, uint32_t remainMs, bool flash) {
  if (flash) {
    s_cv.fillScreen(C(WHITE));
    return;
  }
  if (!cam::previewInto((uint8_t*)s_cv.getBuffer(), W * H * 2)) s_cv.fillScreen(C(BG_NIGHT));
  uint32_t kc = kidColor(kid);
  // guide: the circle that becomes the avatar (camera crop is the centre 200x200)
  s_cv.fillArc(W / 2, H / 2, 104, 98, 0, 360, C(kc));
  int secs = (remainMs + 999) / 1000;
  s_cv.fillSmoothCircle(W - 34, 34, 26, C(kc));
  s_cv.setFont(&fonts::Font7);
  s_cv.setTextSize(0.7f);
  s_cv.setTextDatum(middle_center);
  s_cv.setTextColor(C(WHITE));
  s_cv.drawNumber(secs, W - 34, 35);
  s_cv.setTextSize(1);
  s_cv.fillSmoothRoundRect(6, H - 36, 120, 30, 15, C(0x000000));
  drawKidName(kid, 66, H - 21, WHITE, 108);
}

void present() { s_cv.pushSprite(0, 0); }

void dumpScreen(Print& out) {
  // "SHOT <w> <h>\n" + raw big-endian RGB565 — read by tools/screenshot.py
  out.printf("SHOT %d %d\n", W, H);
  out.write((const uint8_t*)s_cv.getBuffer(), W * H * 2);
  out.flush();
}

// ---------- OTA update ----------
void drawOta(int pct) {
  s_cv.fillScreen(C(BG_NIGHT));
  drawMascot(160, 95, 0.9f, true);
  float t = t_s();
  for (int i = 0; i < 3; i++)  // spinning dots
    s_cv.fillCircle(160 + cosf(t * 4 + i * 2.09f) * 70, 95 + sinf(t * 4 + i * 2.09f) * 70, 6, C(0x4F7BD9));
  s_cv.fillSmoothRoundRect(40, 190, 240, 22, 11, C(0x23355E));
  s_cv.fillSmoothRoundRect(40, 190, max(22, 240 * pct / 100), 22, 11, C(0x44D16A));
  s_cv.setFont(&fonts::FreeSansBold9pt7b);
  s_cv.setTextDatum(middle_center);
  s_cv.setTextColor(C(WHITE));
  s_cv.drawNumber(pct, 160, 201);
}

// ---------- idle ----------
void drawIdle(const IdleView& v) {
  uint32_t bg = BG_NIGHT;
  s_cv.fillScreen(C(bg));
  float t = t_s();

  // floating bubbles
  for (int i = 0; i < 7; i++) {
    float y = fmodf(240 - t * (8 + i * 3) + i * 47, 260) - 10;
    float x = 20 + i * 45 + sinf(t + i) * 6;
    s_cv.drawCircle(x, y, 3 + (i % 3) * 2, C(0x23355E));
  }

  if (v.remindKid != -1) {
    // Reminder from Home Assistant: big flashing prompt.
    bool flash = fmodf(t, 1.0f) < 0.5f;
    int k = v.remindKid >= 0 ? v.remindKid : -1;
    uint32_t col = k >= 0 ? kidColor(k) : GOLD;
    for (int i = 0; i < 6; i++) s_cv.drawRoundRect(i, i, W - 2 * i, H - 2 * i, 14, C(flash ? col : bg));
    drawMascot(90, 120 + sinf(t * 6) * 6, 1.0f, true);
    drawToothbrush(90 + sinf(t * 12) * 10, 52, 90, col);
    if (k >= 0) {
      drawAvatar(k, 230, 110, 55);
      drawKidName(k, 230, 200, WHITE);
    } else {
      int n = max(1, cfg.kidCount);
      int step = 200 / n, r = min(40, step / 2 - 6);
      for (int i = 0; i < cfg.kidCount; i++) drawAvatar(i, 235, 20 + step / 2 + i * step + r / 4, r);
    }
    return;
  }

  float bob = sinf(t * 2) * 4;
  drawMascot(85, 118 + bob, 1.0f, true);
  if (!v.dimmed) {  // gentle "tap me" pulse
    float p = fmodf(t, 1.6f) / 1.6f;
    s_cv.drawCircle(85, 118, 70 + p * 25, C(mix(0x4F7BD9, bg, p)));
  }

  // clock
  struct tm lt;
  char buf[8] = "--:--";
  if (clock_::localNow(lt)) snprintf(buf, sizeof buf, "%02d:%02d", lt.tm_hour, lt.tm_min);
  s_cv.setFont(&fonts::Font7);
  s_cv.setTextSize(1);
  s_cv.setTextDatum(middle_center);
  s_cv.setTextColor(C(0xDDE6FF));
  s_cv.drawString(buf, 235, 52);

  // per-kid morning / evening status
  int n = cfg.kidCount;
  int rowH = min(44, 130 / max(1, n));
  int y0 = 108 + rowH / 2;
  for (int i = 0; i < n; i++) {
    int y = y0 + i * rowH;
    int r = min(17, rowH / 2 - 2);
    drawAvatar(i, 178, y, r);
    drawSun(228, y, r * 0.45f, stats::brushedMorning(i));
    drawMoon(270, y, r * 0.45f, stats::brushedEvening(i), bg);
    uint16_t st = stats::liveStreak(i);
    if (st > 0 && rowH >= 30) {
      s_cv.setFont(&fonts::FreeSansBold9pt7b);
      s_cv.setTextDatum(middle_left);
      s_cv.setTextColor(C(0xFF9A3D));
      s_cv.drawNumber(st, 295, y);
    }
  }

  // Tiny status dot (parents only): green = HA connected, orange = Wi-Fi only.
  if (net::configured()) {
    uint32_t dot = net::mqttUp() ? 0x2EC27E : net::wifiUp() ? 0xF5A623 : 0x8B2E2E;
    s_cv.fillCircle(312, 8, 3, C(dot));
  }
}

// ---------- select ----------
static void selectRect(int i, int& x, int& y, int& w, int& h) {
  // 1-3 kids: one row. 4: 2x2. 5-6: 2 rows of 3.
  int n = max(1, cfg.kidCount);
  int cols = n <= 3 ? n : n == 4 ? 2 : 3, rows = (n + cols - 1) / cols;
  int gap = rows > 1 ? 6 : 10;
  w = (W - gap * (cols + 1)) / cols;
  h = (H - gap * (rows + 1)) / rows;
  x = gap + (i % cols) * (w + gap);
  y = gap + (i / cols) * (h + gap);
}

void drawSelect(uint32_t sinceMs) {
  s_cv.fillScreen(C(BG_NIGHT));
  float t = t_s();
  for (int i = 0; i < cfg.kidCount; i++) {
    int x, y, w, h;
    selectRect(i, x, y, w, h);
    // slide-in animation
    float in = min(1.0f, sinceMs / 250.0f);
    y += (1 - in) * 60;
    uint32_t col = kidColor(i);
    s_cv.fillSmoothRoundRect(x, y, w, h, 18, C(mix(col, BG_NIGHT, 0.55f)));
    for (int b = 0; b < 3; b++) s_cv.drawRoundRect(x + b, y + b, w - 2 * b, h - 2 * b, 18, C(col));
    bool small = h < 150;
    int nameH = small ? 24 : 40;
    int r = max(14, min(62, min(w / 2 - 12, (h - nameH) / 2 - 8)));
    float bounce = fabsf(sinf(t * 3 + i * 1.3f)) * (small ? 3 : 6);
    drawAvatar(i, x + w / 2, y + (h - nameH) / 2 + 4 - bounce, r);
    drawKidName(i, x + w / 2, y + h - nameH / 2 - (small ? 2 : 6), WHITE, w - 10);
    // stars total
    if (w > 120) {
      fillStar(x + 22, y + 22, 11, 5, GOLD);
      s_cv.setFont(&fonts::FreeSansBold9pt7b);
      s_cv.setTextDatum(middle_left);
      s_cv.setTextColor(C(WHITE));
      s_cv.drawNumber(stats::weekStars(i), x + 37, y + 23);
    }
  }
}

int selectHit(int px, int py) {
  for (int i = 0; i < cfg.kidCount; i++) {
    int x, y, w, h;
    selectRect(i, x, y, w, h);
    if (px >= x && px < x + w && py >= y && py < y + h) return i;
  }
  return -1;
}

// ---------- prepare (get ready countdown) ----------
static void drawPasteBrush(int x, int y, uint32_t handle, float t) {
  // toothbrush lying horizontally with a blob of toothpaste on the bristles
  drawToothbrush(x, y, 120, handle, true);
  int bx = x + 60 - 14;  // over the bristles
  float wob = sinf(t * 5) * 1.5f;
  s_cv.fillSmoothCircle(bx - 6, y - 18 + wob, 7, C(0xFFFFFF));
  s_cv.fillSmoothCircle(bx + 4, y - 20 + wob, 8, C(0x7FD6FF));
  s_cv.fillSmoothCircle(bx + 12, y - 17 + wob, 6, C(0xFFFFFF));
}

// ---------- cancel button (top-right) ----------
static constexpr int XC_X = 290, XC_Y = 32, XC_R = 17;

static void drawCancel() {
  s_cv.fillSmoothCircle(XC_X, XC_Y, XC_R + 2, C(0x10131F));
  s_cv.fillSmoothCircle(XC_X, XC_Y, XC_R, C(0xD8404A));
  const int d = 7;
  s_cv.drawWideLine(XC_X - d, XC_Y - d, XC_X + d, XC_Y + d, 2.5f, C(WHITE));
  s_cv.drawWideLine(XC_X - d, XC_Y + d, XC_X + d, XC_Y - d, 2.5f, C(WHITE));
}

// Generous hit area: the whole top-right corner, so small fingers find it.
bool cancelHit(int x, int y) { return x >= XC_X - 40 && y <= XC_Y + 36; }

void drawPrepare(int kid, uint32_t remainMs, uint32_t totalMs) {
  uint32_t kc = kidColor(kid);
  s_cv.fillScreen(C(mix(kc, BG_NIGHT, 0.8f)));
  float t = t_s();
  float frac = totalMs ? (float)remainMs / totalMs : 0;
  int secs = (remainMs + 999) / 1000;

  // left: kid + toothbrush with paste
  drawAvatar(kid, 78, 92 - fabsf(sinf(t * 3)) * 6, 46, true);
  drawPasteBrush(78, 180, kc, t);
  drawHe(he::GET_READY, 78, 220, 0);

  // right: big countdown inside a ring that empties as time runs out
  const int cx = 225, cy = 112;
  s_cv.fillArc(cx, cy, 74, 62, 0, 360, C(mix(kc, BG_NIGHT, 0.55f)));
  if (frac > 0) s_cv.fillArc(cx, cy, 74, 62, -90, -90 + 360 * frac, C(kc));
  float beat = (remainMs % 1000) / 1000.0f;  // 1 -> 0 within each second
  s_cv.setFont(&fonts::Font7);
  s_cv.setTextSize(1.25f + 0.25f * beat * beat);
  s_cv.setTextDatum(middle_center);
  s_cv.setTextColor(C(WHITE));
  s_cv.drawNumber(secs, cx, cy + 2);
  s_cv.setTextSize(1);
  drawCancel();
}

// ---------- brushing ----------
static constexpr int MX = 160, MY = 104;       // mouth centre
static constexpr int IRX = 116, IRY = 68;      // inner mouth radii
static constexpr int TW = 22, TG = 2, TH = 26; // tooth width / gap / height

struct ToothPos { int x, y; };  // top-left
static ToothPos toothPos(int row, int i) {   // row 0 = upper, 1 = lower; i = 0..7 left→right
  int x = MX - 4 * (TW + TG) + TG / 2 + i * (TW + TG);
  int edge = (i < 4) ? x : x + TW;            // edge farthest from centre
  float dx = (edge - MX) / (float)IRX;
  float k = sqrtf(max(0.f, 1 - dx * dx));
  if (row == 0) return {x, (int)(MY - IRY * k + 4)};
  return {x, (int)(MY + IRY * k - 4 - TH)};
}

static int zoneOf(int row, int i) { return row * 2 + (i >= 4 ? 1 : 0); }

static void perimeterBar(float frac, uint32_t color, int T) {
  // Clockwise from top-centre.
  const int segLen[5] = {W / 2, H, W, H, W / 2};
  float d = frac * 2 * (W + H);
  uint16_t c = C(color);
  for (int s = 0; s < 5 && d > 0; s++) {
    int len = min((float)segLen[s], d);
    d -= len;
    switch (s) {
      case 0: s_cv.fillRect(W / 2, 0, len, T, c); break;
      case 1: s_cv.fillRect(W - T, 0, T, len, c); break;
      case 2: s_cv.fillRect(W - len, H - T, len, T, c); break;
      case 3: s_cv.fillRect(0, H - len, T, len, c); break;
      case 4: s_cv.fillRect(0, 0, len, T, c); break;
    }
  }
}

static void drawMonster(int cx, int cy, bool active, int seed) {
  float t = t_s();
  int wob = active ? sinf(t * 8 + seed) * 2 : 0;
  uint32_t col = active ? MONSTER : MONSTER_DIM;
  s_cv.fillCircle(cx + wob, cy, 9, C(col));
  s_cv.fillCircle(cx - 6 + wob, cy + 6, 4, C(col));
  s_cv.fillCircle(cx + 6 + wob, cy + 6, 4, C(col));
  s_cv.fillCircle(cx - 3 + wob, cy - 2, 3, C(WHITE));
  s_cv.fillCircle(cx + 3 + wob, cy - 2, 3, C(WHITE));
  s_cv.fillCircle(cx - 3 + wob, cy - 1, 1, C(BLACK));
  s_cv.fillCircle(cx + 3 + wob, cy - 1, 1, C(BLACK));
  if (active) s_cv.fillRect(cx - 3 + wob, cy + 4, 6, 2, C(BLACK));
}

static void drawPop(int cx, int cy, uint32_t ageMs) {
  float p = ageMs / 450.0f;
  if (p >= 1) return;
  s_cv.drawCircle(cx, cy, 6 + p * 22, C(mix(WHITE, MOUTH, p)));
  for (int i = 0; i < 6; i++) {
    float a = i * 60 * DEG_TO_RAD + p;
    s_cv.fillCircle(cx + cosf(a) * p * 26, cy + sinf(a) * p * 26, 3 * (1 - p) + 1, C(mix(MONSTER, GOLD, p)));
  }
  fillStar(cx, cy, 10 * (1 - p) + 2, 4 * (1 - p) + 1, GOLD);
}

void drawBrushing(const BrushView& v) {
  uint32_t kc = kidColor(v.kid);
  uint32_t bg = mix(kc, BG_NIGHT, 0.82f);
  s_cv.fillScreen(C(bg));
  float t = t_s();
  uint32_t now = millis();
  uint32_t zoneMs = v.totalMs / 4;
  float pulse = 0.5f + 0.5f * sinf(t * 6);

  // progress around the edge
  const int T = 8;
  s_cv.fillRect(0, 0, W, T, C(0x1E2742));
  s_cv.fillRect(0, H - T, W, T, C(0x1E2742));
  s_cv.fillRect(0, 0, T, H, C(0x1E2742));
  s_cv.fillRect(W - T, 0, T, H, C(0x1E2742));
  perimeterBar(min(1.0f, (float)v.elapsedMs / v.totalMs), kc, T);
  s_cv.fillRect(W - T - 2, H / 2 - 1, T + 2, 3, C(WHITE));  // zone ticks
  s_cv.fillRect(W / 2 - 1, H - T - 2, 3, T + 2, C(WHITE));
  s_cv.fillRect(0, H / 2 - 1, T + 2, 3, C(WHITE));

  // mouth
  s_cv.fillEllipse(MX, MY, IRX + 14, IRY + 14, C(LIP));
  s_cv.fillEllipse(MX, MY, IRX, IRY, C(MOUTH));
  s_cv.fillEllipse(MX, MY + 8, 52, 15, C(TONGUE));

  for (int row = 0; row < 2; row++)
    for (int i = 0; i < 8; i++) {
      int z = zoneOf(row, i);
      ToothPos p = toothPos(row, i);
      uint32_t col = z < v.zone ? WHITE : z == v.zone ? 0xF5EFD8 : TOOTH_DIRTY;
      int rr = 7;
      if (z == v.zone)  // pulsing glow around each tooth of the active zone
        s_cv.fillSmoothRoundRect(p.x - 3, p.y - 3, TW + 6, TH + 6, rr + 3, C(mix(MOUTH, kc, 0.45f + 0.55f * pulse)));
      s_cv.fillSmoothRoundRect(p.x, p.y, TW, TH, rr, C(col));
      if (z < v.zone && ((int)(t * 3) + i + row) % 5 == 0)  // sparkle on clean teeth
        fillStar(p.x + TW / 2, p.y + TH / 2, 6, 2, 0xBFE8FF, t * 90);

      // monster on this tooth: index within zone 0..3, outer → inner
      int iz = (i < 4) ? i : 7 - i;
      int mIdx = z * 4 + iz;
      int mx = p.x + TW / 2, my = p.y + TH / 2;
      if (mIdx >= v.popped)
        drawMonster(mx, my, z == v.zone, mIdx);
      else if (now - v.popAt[mIdx] < 450)
        drawPop(mx, my, now - v.popAt[mIdx]);
    }

  // brush that scrubs over the active zone
  if (!v.paused) {
    int z = v.zone;
    int bx = (z % 2 ? MX + 52 : MX - 52) + sinf(t * 14) * 14;
    if (z < 2)
      drawToothbrush(bx, 20, 96, kc);
    else
      drawToothbrush(bx, 178, 96, kc, true);
  }

  // bottom bar: avatar, big time, zone dots
  uint32_t remain = v.totalMs > v.elapsedMs ? v.totalMs - v.elapsedMs : 0;
  uint32_t secs = (remain + 999) / 1000;
  char buf[8];
  snprintf(buf, sizeof buf, "%lu:%02lu", (unsigned long)(secs / 60), (unsigned long)(secs % 60));
  s_cv.setFont(&fonts::Font7);
  s_cv.setTextSize(0.82f);
  s_cv.setTextDatum(middle_center);
  s_cv.setTextColor(C(WHITE));
  s_cv.drawString(buf, W / 2, 208);
  s_cv.setTextSize(1);

  drawAvatar(v.kid, 40, 207, 20);
  for (int z = 0; z < 4; z++) {
    int cx = 236 + (z % 2) * 22, cy = 198 + (z / 2) * 20;
    if (z < v.zone)
      s_cv.fillCircle(cx, cy, 7, C(kc));
    else if (z == v.zone)
      s_cv.fillCircle(cx, cy, 5 + pulse * 3, C(WHITE));
    else
      s_cv.drawCircle(cx, cy, 7, C(0x6A7390));
  }
  // zone-time mini bar under the dots
  float zf = (float)(v.elapsedMs - min(v.elapsedMs, v.zone * zoneMs)) / zoneMs;
  s_cv.fillRect(226, 222, 42, 4, C(0x3A4560));
  s_cv.fillRect(226, 222, 42 * min(1.0f, zf), 4, C(kc));

  if (v.paused) {
    s_cv.fillRectAlpha(0, 0, W, H, 150, C(BLACK));
    s_cv.fillSmoothCircle(W / 2, H / 2 - 10, 52, C(kc));
    s_cv.fillSmoothRoundRect(W / 2 - 22, H / 2 - 38, 15, 56, 5, C(WHITE));
    s_cv.fillSmoothRoundRect(W / 2 + 7, H / 2 - 38, 15, 56, 5, C(WHITE));
  }
  drawCancel();
}

// ---------- done ----------
void drawDone(const DoneView& v) {
  uint32_t kc = kidColor(v.kid);
  s_cv.fillScreen(C(mix(kc, BG_NIGHT, 0.7f)));
  float t = t_s();
  float s = v.sinceMs / 1000.0f;

  // rotating sunburst
  for (int i = 0; i < 12; i++) {
    float a0 = (i * 30 + t * 20), a1 = a0 + 14;
    s_cv.fillArc(160, 88, 40, 200, a0, a1, C(mix(kc, BG_NIGHT, 0.55f)));
  }
  bool noStar = v.credit == CREDIT_NONE;
  if (!noStar) drawConfetti(s < 8);

  // big star pops in with an elastic overshoot
  float k = min(1.0f, s / 0.6f);
  float scale = k < 1 ? 1 + sinf(k * PI * 2.5f) * (1 - k) * 0.4f : 1 + sinf(t * 3) * 0.03f;
  scale *= min(1.0f, s / 0.15f);
  // over the daily cap: a grey star (they still brushed, they just don't earn another one)
  fillStar(160, 88, 66 * scale, 28 * scale, noStar ? 0x6A7390 : 0xFFB020, -90 + sinf(t * 1.5f) * 6);
  fillStar(160, 88, 52 * scale, 22 * scale, noStar ? 0x9AA3BC : GOLD, -90 + sinf(t * 1.5f) * 6);
  // smile on the star
  if (scale > 0.6f) {
    s_cv.fillCircle(146, 82, 5, C(BLACK));
    s_cv.fillCircle(174, 82, 5, C(BLACK));
    s_cv.fillArc(160, 92, 13, 9, 20, 160, C(BLACK));
  }

  // bottom panel: avatar, streak, stars
  s_cv.fillSmoothRoundRect(10, 168, 300, 64, 16, C(mix(BG_NIGHT, BLACK, 0.3f)));
  drawAvatar(v.kid, 50, 200 - fabsf(sinf(t * 4)) * 4, 26);

  float popS = (v.streakGrew && s > 0.8f && s < 1.3f) ? 1 + sinf((s - 0.8f) / 0.5f * PI) * 0.5f : 1;
  drawFlame(118, 198, 16 * popS, v.streak > 0);
  s_cv.setFont(&fonts::FreeSansBold24pt7b);
  s_cv.setTextSize(popS > 1 ? 1.1f : 1.0f);
  s_cv.setTextDatum(middle_left);
  s_cv.setTextColor(C(WHITE));
  s_cv.drawNumber(v.streak, 140, 202);
  s_cv.setTextSize(1);

  fillStar(222, 200, 18, 8, GOLD);
  s_cv.setFont(&fonts::FreeSansBold18pt7b);
  s_cv.drawNumber(v.stars, 246, 202);

  // top banner: bonus star / no more stars today
  const HeLabel* banner = v.credit == CREDIT_BONUS ? &he::BONUS : noStar ? &he::NO_MORE_STARS : nullptr;
  if (banner && s > 0.4f) {
    int bw = banner->w + 24, bh = banner->h + 10;
    s_cv.fillSmoothRoundRect(160 - bw / 2, 4, bw, bh, bh / 2, C(noStar ? 0x2A3048 : 0xB8860B));
    drawHe(*banner, 160, 4 + bh / 2, 0);  // centred
  }
}

// ---------- settings (parents) — Hebrew, right-to-left ----------
struct Btn { int x, y, w, h; SettingsButton id; const HeLabel* label; };
static const Btn kBtns[] = {{226, 196, 86, 38, BTN_VOL_UP, &he::VOL_UP},
                            {134, 196, 86, 38, BTN_VOL_DOWN, &he::VOL_DOWN},
                            {68, 196, 60, 38, BTN_TEST, &he::TEST},
                            {8, 196, 54, 38, BTN_EXIT, &he::EXIT}};

void drawSettings(const SettingsView& v) {
  s_cv.fillScreen(C(0x10141C));
  s_cv.setFont(&fonts::FreeSansBold9pt7b);
  s_cv.setTextSize(1);
  s_cv.setTextDatum(middle_right);
  s_cv.setTextColor(C(WHITE));
  constexpr int LABEL_X = 312, VALUE_X = 196;
  int y = 14;
  char line[48];
  // label on the right; value right-aligned in the middle column
  auto label = [&](const HeLabel& l) {
    drawHe(l, LABEL_X, y);
  };
  auto valHe = [&](const HeLabel& l) { drawHe(l, VALUE_X, y); };
  auto valTxt = [&](const char* t) { s_cv.drawString(t, VALUE_X, y); };
  auto next = [&]() { y += 20; };

  label(he::WIFI);
  if (!net::configured()) valHe(he::NOT_SET);
  else if (net::wifiUp()) valTxt(cfg.wifiSsid.c_str());
  else valHe(he::CONNECTING);
  next();

  label(he::IP);
  valTxt(net::ip().length() ? net::ip().c_str() : "-");
  next();

  label(he::HA);
  if (!cfg.mqttHost.length()) valHe(he::NOT_SET);
  else valHe(net::mqttUp() ? he::CONNECTED : he::OFFLINE);
  next();

  label(he::STORAGE);
  valTxt(storage::name());
  next();

  label(he::AUDIO);  // "<n> שירים"
  drawHe(he::TRACKS, VALUE_X, y);
  snprintf(line, sizeof line, "%d", audio::musicTrackCount());
  s_cv.drawString(line, VALUE_X - he::TRACKS.w - 6, y);
  next();

  label(he::PROX);
  if (proximity::present()) {
    snprintf(line, sizeof line, "%u / %u", proximity::raw(), proximity::baseline());
    valTxt(line);
  } else {
    valHe(he::NOT_FOUND);
  }
  next();

  label(he::TIME);
  struct tm lt;
  if (clock_::localNow(lt)) {
    strftime(line, sizeof line, "%H:%M  %d.%m.%Y", &lt);
    valTxt(line);
  } else {
    valHe(he::NOT_SET);
  }
  next();

  label(he::BATTERY);
  snprintf(line, sizeof line, "%d%%", (int)M5.Power.getBatteryLevel());
  valTxt(line);
  if (M5.Power.isCharging()) drawHe(he::CHARGING, VALUE_X - 50, y);
  next();

  label(he::VOLUME);
  snprintf(line, sizeof line, "%u / 255", v.volume);
  valTxt(line);

  for (auto& b : kBtns) {
    s_cv.fillSmoothRoundRect(b.x, b.y, b.w, b.h, 8, C(b.id == BTN_EXIT ? 0x2F6FDB : 0x2A3348));
    drawHe(*b.label, b.x + b.w / 2, b.y + b.h / 2, 0);
  }
}

SettingsButton settingsHit(int x, int y) {
  for (auto& b : kBtns)
    if (x >= b.x && x < b.x + b.w && y >= b.y && y < b.y + b.h) return b.id;
  return BTN_NONE;
}
}  // namespace ui
