#include "ui_anim.h"
#include <Arduino.h>
#include <math.h>

// Character grid: 18 x 5 cells of 4 x 8 px = 72 x 40 px. Eyes are drawn as dark shapes on the lit body
// (4 x 8 px eye cell), so every character gets all expressions for free.
static constexpr int SX = 4, SY = 8;
static constexpr int SPRITE_W = 18 * SX;
static constexpr int BASE_X = (128 - SPRITE_W) / 2;     // 28
static constexpr int BASE_Y = 64 - 5 * SY - 4;          // 20 -> legs end at y = 60

static const char* const NAMES[] = {"neutral", "happy", "laughing", "love", "excited", "surprised",
                                    "confused", "thinking", "sad", "angry", "sleepy", "listening",
                                    "dancing"};

const char* exprName(Expr e) { return (uint8_t)e < (uint8_t)Expr::COUNT ? NAMES[(uint8_t)e] : "?"; }

bool exprFromName(const char* s, Expr& out) {
  if (!s) return false;
  while (*s == ' ') s++;
  if (!strcasecmp(s, "mad")) { out = Expr::ANGRY; return true; }
  for (uint8_t i = 0; i < (uint8_t)Expr::COUNT; i++)
    if (!strcasecmp(s, NAMES[i])) { out = (Expr)i; return true; }
  return false;
}

void Buddy::setEmotion(Expr e, uint32_t ms) {
  emoExpr_ = (uint8_t)e;
  emoMs_ = ms;
  emoReq_ = true;
}

static float approach(float v, float target, float rate, float dt) {
  return v + (target - v) * (1.0f - expf(-rate * dt));
}

// ------------------------------------------------------------------ behaviour
void Buddy::choose(uint32_t now, AppState st) {
  Expr e;
  if (st == AppState::ERROR)                         e = Expr::SAD;
  else if ((int32_t)(overrideUntil_ - now) > 0)      e = override_;
  else if (st == AppState::PROCESSING)               e = Expr::THINKING;
  else if (st == AppState::SPEAKING)                 e = Expr::HAPPY;
  else if ((int32_t)(surpriseUntil_ - now) > 0)      e = Expr::SURPRISED;
  else if (hearing_ || st == AppState::LISTENING)    e = Expr::LISTENING;
  else if (now - lastSound_ > 45000)                 e = Expr::SLEEPY;
  else                                               e = Expr::NEUTRAL;

  if (e != expr_) {
    prevExpr_ = expr_;
    expr_ = e;
    exprSince_ = now;
    Serial.printf("[FACE] %s\n", exprName(e));
  }
}

void Buddy::update(uint32_t now, AppState st, float micDb) {
  float dt = last_ ? (now - last_) / 1000.0f : 0.04f;
  if (dt > 0.1f) dt = 0.1f;
  last_ = now;
  if (!lastSound_) lastSound_ = now;

  // ---- requests from other tasks
  if (emoReq_.exchange(false)) {
    override_ = (Expr)emoExpr_.load();
    overrideUntil_ = now + emoMs_.load();
    lastSound_ = now;
    if (override_ == Expr::EXCITED || override_ == Expr::SURPRISED) vy_ = -70;
  }
  if (pokeReq_.exchange(false)) {
    if (y_ >= 0) vy_ = -45;
    blinking_ = true; blinkStart_ = now;
    lastSound_ = now;
  }

  // ---- hearing: adaptive noise floor so OLED hum (≈ -36 dBFS) and room noise don't count.
  bool canHear = st == AppState::IDLE || st == AppState::LISTENING;
  env_ = micDb > env_ ? micDb : approach(env_, micDb, 6.0f, dt);
  if (env_ < floor_) floor_ = approach(floor_, env_, 2.0f, dt);
  else               floor_ += 0.7f * dt;
  snr_ = env_ - floor_;
  hearing_ = canHear && snr_ > 9.0f;
  if (hearing_) lastSound_ = now;
  if (canHear && micDb - prevLvl_ > 14.0f && micDb - floor_ > 22.0f) {   // clap / bang
    surpriseUntil_ = now + (expr_ == Expr::SLEEPY ? 900 : 1500);
    if (y_ >= 0) vy_ = -80;
    lastSound_ = now;
  }
  prevLvl_ = micDb;

  choose(now, st);
  bool drowsy = expr_ == Expr::NEUTRAL && now - lastSound_ > 15000;

  // ---- gaze (px offsets of the eye slits)
  if (now >= nextGlance_) {
    switch (expr_) {
      case Expr::THINKING: gxT_ = 1; gyT_ = -2; nextGlance_ = now + 800; break;
      case Expr::LISTENING: gxT_ = random(-1, 2); gyT_ = 0; nextGlance_ = now + random(600, 1500); break;
      case Expr::NEUTRAL:
        if (random(100) < 40) { gxT_ = 0; gyT_ = 0; }
        else { gxT_ = random(-1, 2); gyT_ = random(-2, 2); }
        nextGlance_ = now + random(1200, 4000);
        break;
      default: gxT_ = 0; gyT_ = 0; nextGlance_ = now + 500; break;
    }
  }
  gx_ = approach(gx_, gxT_, 14, dt);
  gy_ = approach(gy_, gyT_, 14, dt);

  // ---- blinking
  bool canBlink = expr_ == Expr::NEUTRAL || expr_ == Expr::LISTENING || expr_ == Expr::THINKING ||
                  expr_ == Expr::SAD || expr_ == Expr::ANGRY || expr_ == Expr::CONFUSED;
  if (!blinking_ && canBlink && now >= nextBlink_) { blinking_ = true; blinkStart_ = now; }
  if (blinking_) {
    uint32_t t = now - blinkStart_;
    open_ = t < 90 ? 1.0f - t / 90.0f : (t < 120 ? 0 : (t < 230 ? (t - 120) / 110.0f : 1));
    if (t >= 230) { blinking_ = false; open_ = 1; nextBlink_ = now + random(2000, 6000); }
  }
  lid_ = approach(lid_, drowsy ? 0.45f : 1.0f, 3, dt);

  // ---- body motion
  float yRest = 0;
  armL_ = armR_ = 0;
  shake_ = 0;
  walking_ = false;
  switch (expr_) {
    case Expr::NEUTRAL:
      if (now >= nextWander_) { xTgt_ = random(-14, 15); nextWander_ = now + random(4000, 9000); }
      walking_ = fabsf(xTgt_ - x_) > 0.6f;
      if (walking_) x_ += (xTgt_ > x_ ? 1 : -1) * 12.0f * dt;
      break;
    case Expr::LISTENING: {
      float lvl = snr_ > 0 ? (snr_ > 24 ? 24 : snr_) : 0;
      yRest = -lvl / 8.0f;                              // bobs with your voice
      armR_ = -6;                                       // "hand to ear"
      break;
    }
    case Expr::HAPPY:
      yRest = -fabsf(sinf(now / 1000.0f * 6.0f)) * 2.5f;
      armL_ = armR_ = -4;
      break;
    case Expr::LAUGHING:
      shake_ = (now / 60) % 2 ? 1.5f : -1.5f;
      yRest = -fabsf(sinf(now / 1000.0f * 10.0f)) * 2.0f;
      armL_ = armR_ = -5;
      break;
    case Expr::EXCITED:
      if (y_ >= 0 && now >= nextHop_) { vy_ = -65; nextHop_ = now + 650; }
      armL_ = armR_ = -8;
      walking_ = true;
      break;
    case Expr::SURPRISED: armL_ = armR_ = -8; break;
    case Expr::ANGRY: shake_ = (now / 45) % 2 ? 1.0f : -1.0f; armL_ = armR_ = -3; break;
    case Expr::SAD: yRest = 2; armL_ = armR_ = 4; break;
    case Expr::SLEEPY: yRest = 1.5f + sinf(now / 1000.0f * 1.6f) * 0.8f; armL_ = armR_ = 4; break;
    case Expr::LOVE: yRest = -fabsf(sinf(now / 1000.0f * 3.0f)) * 2.0f; armL_ = armR_ = -4; break;
    case Expr::THINKING: armR_ = -5; break;
    case Expr::DANCING: {                               // sway at 0.5 Hz, hop + arm pumps at 2 Hz
      float t = now / 1000.0f;
      x_ = approach(x_, sinf(t * 3.1416f) * 10.0f, 10, dt);
      yRest = -fabsf(sinf(t * 2.0f * 3.1416f)) * 4.0f;
      bool beat = sinf(t * 4.0f * 3.1416f) > 0;
      armL_ = beat ? -8 : 3;
      armR_ = beat ? 3 : -8;
      shake_ = 0;
      walking_ = true;
      break;
    }
    default: break;
  }
  if (expr_ != Expr::NEUTRAL && expr_ != Expr::DANCING) x_ = approach(x_, 0, 3, dt);

  // jump physics (px/s, gravity 300 px/s^2); otherwise ease to the resting height
  if (vy_ != 0 || y_ < yRest - 0.5f) {
    vy_ += 300.0f * dt;
    y_ += vy_ * dt;
    if (y_ >= yRest && vy_ > 0) { y_ = yRest; vy_ = 0; }
  } else {
    y_ = approach(y_, yRest, 12, dt);
  }
  if (y_ < -14) { y_ = -14; vy_ = 0; }                  // stay on screen
  if (walking_ || y_ < -1) legPhase_ = (now / 150) % 2 ? 1 : 2; else legPhase_ = 0;
}

// ------------------------------------------------------------------ drawing
static void smallHeart(U8G2& g, int x, int y) {          // 7 x 6
  static const uint8_t rows[6] = {0b0110110, 0b1111111, 0b1111111, 0b0111110, 0b0011100, 0b0001000};
  for (int r = 0; r < 6; r++)
    for (int c = 0; c < 7; c++)
      if (rows[r] & (1 << (6 - c))) g.drawPixel(x + c, y + r);
}

static void musicNote(U8G2& g, int x, int y) {          // 5 x 7 eighth note
  static const uint8_t rows[7] = {0b00110, 0b00101, 0b00100, 0b00100, 0b11100, 0b11100, 0b01000};
  for (int r = 0; r < 7; r++)
    for (int c = 0; c < 5; c++)
      if (rows[r] & (1 << (4 - c))) g.drawPixel(x + c, y + r);
}

static void thickLine(U8G2& g, int x0, int y0, int x1, int y1) {
  g.drawLine(x0, y0, x1, y1);
  g.drawLine(x0 + 1, y0, x1 + 1, y1);
}

// (ex, ey) = top-left of the 4 x 8 eye cell. Drawn dark (colour 0) on the lit body.
void Buddy::drawEye(U8G2& g, int ex, int ey, bool right, uint32_t now) const {
  int gx = (int)lroundf(gx_), gy = (int)lroundf(gy_);
  g.setDrawColor(0);
  switch (expr_) {
    case Expr::HAPPY:
    case Expr::EXCITED:
    case Expr::DANCING:                                    // ^ ^
      thickLine(g, ex - 2, ey + 6, ex + 1, ey + 2);
      thickLine(g, ex + 1, ey + 2, ex + 4, ey + 6);
      break;
    case Expr::LAUGHING:                                   // > <
      if (right) { thickLine(g, ex + 4, ey + 1, ex, ey + 4); thickLine(g, ex, ey + 4, ex + 4, ey + 7); }
      else       { thickLine(g, ex - 1, ey + 1, ex + 3, ey + 4); thickLine(g, ex + 3, ey + 4, ex - 1, ey + 7); }
      break;
    case Expr::LOVE:
      smallHeart(g, ex - 2, ey + 1);
      break;
    case Expr::SURPRISED:
      g.drawBox(ex - 1, ey - 2, SX + 2, SY + 4);           // wide open
      break;
    case Expr::SLEEPY:
      g.drawBox(ex - 1, ey + 5, SX + 2, 2);                // closed
      break;
    case Expr::CONFUSED:
      if (right) g.drawBox(ex - 1, ey + 4, SX + 2, 2);
      else       g.drawBox(ex - 1, ey - 2, SX + 2, SY + 4);
      break;
    case Expr::SAD:
    case Expr::ANGRY: {
      int h = (int)lroundf((SY - 1) * open_);
      if (h < 2) h = 2;
      g.drawBox(ex, ey + SY - h, SX, h);
      g.setDrawColor(1);                                   // slanted brow cuts the top corner
      bool inner = expr_ == Expr::ANGRY;                   // angry: inner corner down; sad: outer
      bool cutRightSide = right ? !inner : inner;          // inner side of the left eye = right
      if (cutRightSide) g.drawTriangle(ex - 1, ey - 1, ex + SX + 1, ey - 1, ex + SX + 1, ey + 5);
      else              g.drawTriangle(ex - 1, ey - 1, ex + SX + 1, ey - 1, ex - 1, ey + 5);
      break;
    }
    default: {                                             // neutral / listening / thinking
      int h = (int)lroundf(SY * open_ * lid_);
      if (h < 2) h = 2;
      int w = expr_ == Expr::LISTENING ? SX + 1 : SX;
      g.drawBox(ex + gx, ey + (SY - h) + gy, w, h);
      break;
    }
  }
  g.setDrawColor(1);
}

void Buddy::draw(U8G2& g, uint32_t now) const {
  int ox = BASE_X + (int)lroundf(x_ + shake_);
  int oy = BASE_Y + (int)lroundf(y_);
  auto px = [&](int x, int y, int dy = 0) { g.drawBox(ox + x * SX, oy + y * SY + dy, SX, SY); };
  (void)px;

#if __has_include("character_mascot.inc")
  #include "character_mascot.inc"                       // private local character (git-ignored)
#else
  // ---- Atlas robot (original character): rounded head with antenna, ear bolts and mouth grille,
  //      small body with arms, two feet. Same 72 x 40 px box and eye cells as every character.
  int ant = (expr_ == Expr::DANCING || expr_ == Expr::EXCITED)
                ? (int)lroundf(sinf(now / 1000.0f * 8.0f) * 2.0f) : (int)lroundf(gx_);
  int mx = ox + 9 * SX;
  g.drawLine(mx, oy - 1, mx + ant, oy - 7);              // antenna (sways with gaze / dance)
  g.drawBox(mx + ant - 2, oy - 11, 5, 4);
  g.drawRBox(ox + 3 * SX, oy, 12 * SX, 3 * SY, 3);      // head
  g.drawBox(ox + 2 * SX + 1, oy + SY + 2, 3, 5);        // ear bolts
  g.drawBox(ox + 15 * SX, oy + SY + 2, 3, 5);
  g.setDrawColor(0);
  for (int i = 0; i < 4; i++) g.drawBox(ox + 7 * SX + 1 + i * 5, oy + 2 * SY + 2, 3, 2);  // grille
  g.setDrawColor(1);
  g.drawBox(ox + 8 * SX, oy + 3 * SY, 2 * SX, 2);        // neck
  g.drawBox(ox + 5 * SX + 1, oy + 3 * SY + 2, 8 * SX - 2, SY - 3);                          // body
  g.drawBox(ox + 4 * SX - 2, oy + 3 * SY + 2 + (int)lroundf(armL_), SX - 1, SY - 3);      // arms
  g.drawBox(ox + 13 * SX + 3, oy + 3 * SY + 2 + (int)lroundf(armR_), SX - 1, SY - 3);
  g.setDrawColor(0);
  g.drawBox(ox + 9 * SX - 1, oy + 3 * SY + 4, 3, 2);    // chest light
  g.setDrawColor(1);
  g.drawBox(ox + 6 * SX, oy + 4 * SY + 1 + (legPhase_ == 1 ? -2 : 0), 2 * SX, SY - 4);   // feet
  g.drawBox(ox + 10 * SX, oy + 4 * SY + 1 + (legPhase_ == 2 ? -2 : 0), 2 * SX, SY - 4);
  drawEye(g, ox + 5 * SX + 2, oy + SY - 1, false, now);
  drawEye(g, ox + 12 * SX - 2, oy + SY - 1, true, now);
#endif

  // ---- symbols above / beside the head
  int top = oy - 3;
  int right = ox + SPRITE_W;
  switch (expr_) {
    case Expr::SLEEPY: {
      g.setFont(u8g2_font_6x10_tr);
      int t = (now / 120) % 30;
      g.drawStr(right - 2, top + 4 - t / 3, "z");
      if (t > 12) g.drawStr(right + 4, top - 4 - (t - 12) / 3, "Z");
      break;
    }
    case Expr::SURPRISED:
      g.setFont(u8g2_font_helvB10_tr);
      g.drawStr(ox + SPRITE_W / 2 - 2, top - 1, "!");
      break;
    case Expr::CONFUSED:
      g.setFont(u8g2_font_helvB10_tr);
      g.drawStr(right, top + 8, "?");
      break;
    case Expr::THINKING:
      for (int i = 0; i < 3; i++)
        if (i <= (int)((now / 350) % 4) - 1) g.drawDisc(right - 6 + i * 6, top - 2, 2);
      break;
    case Expr::LOVE: {
      int t = (now / 60) % 20;
      smallHeart(g, right - 2, top - t / 3);
      smallHeart(g, ox - 6, top + 6 - ((t + 10) % 20) / 3);
      break;
    }
    case Expr::LISTENING: {                                // level bars = "I hear you"
      int n = snr_ > 0 ? (int)(snr_ / 4) : 0;
      if (n > 6) n = 6;
      for (int i = 0; i < 5; i++) {
        int h = n - abs(i - 2);
        if (h > 0) g.drawBox(ox + SPRITE_W / 2 - 12 + i * 5, top - h * 2, 3, h * 2);
      }
      break;
    }
    case Expr::ANGRY:                                      // little "anger" mark
      g.drawLine(right - 2, top - 8, right + 4, top - 2);
      g.drawLine(right + 4, top - 8, right - 2, top - 2);
      break;
    case Expr::DANCING: {                                 // notes drifting up on both sides
      int t = (now / 50) % 40;
      musicNote(g, right + 2, top + 10 - t / 2);
      musicNote(g, ox - 8, top + 10 - ((t + 20) % 40) / 2);
      if (t < 20) musicNote(g, ox + SPRITE_W / 2 - 2, top - 6 - t / 4);
      break;
    }
    case Expr::LAUGHING:
      g.setFont(u8g2_font_5x7_tr);
      if ((now / 300) % 2) g.drawStr(right - 4, top + 2, "ha");
      else                 g.drawStr(ox - 6, top + 4, "ha");
      break;
    default: break;
  }
}
