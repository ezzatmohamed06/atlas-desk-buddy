// The on-screen character ("Atlas", a small robot), reacting to sound and to the assistant's
// state / emotions. 13 expressions, jumps, dances, walks; see ui_anim.cpp.
// A private character can replace the robot via a git-ignored src/character_mascot.inc.
#pragma once
#include <U8g2lib.h>
#include <atomic>
#include "app_state.h"

enum class Expr : uint8_t {
  NEUTRAL, HAPPY, LAUGHING, LOVE, EXCITED, SURPRISED, CONFUSED, THINKING, SAD, ANGRY, SLEEPY,
  LISTENING, DANCING, COUNT
};
const char* exprName(Expr e);
bool exprFromName(const char* s, Expr& out);

class Buddy {
 public:
  // once per frame from the display task; micDb = current mic level (dBFS, after the high-pass)
  void update(uint32_t now, AppState st, float micDb);
  void draw(U8G2& g, uint32_t now) const;
  void setEmotion(Expr e, uint32_t ms);   // any task: show this expression for ms
  void poke() { pokeReq_ = true; }        // any task: little hop + blink
  Expr current() const { return expr_; }

 private:
  void choose(uint32_t now, AppState st);
  void drawEye(U8G2& g, int ex, int ey, bool right, uint32_t now) const;

  Expr expr_ = Expr::NEUTRAL, prevExpr_ = Expr::NEUTRAL;
  // sound
  float env_ = -60, floor_ = -40, prevLvl_ = -60, snr_ = 0;
  uint32_t lastSound_ = 0, surpriseUntil_ = 0, last_ = 0, exprSince_ = 0;
  bool hearing_ = false;
  // motion
  float x_ = 0, xTgt_ = 0, y_ = 0, vy_ = 0, gx_ = 0, gy_ = 0, gxT_ = 0, gyT_ = 0;
  float open_ = 1, lid_ = 1, armL_ = 0, armR_ = 0, shake_ = 0;
  uint32_t nextGlance_ = 0, nextBlink_ = 1500, blinkStart_ = 0, nextWander_ = 3000, nextHop_ = 0;
  bool blinking_ = false, walking_ = false;
  uint8_t legPhase_ = 0;
  // requests from other tasks
  std::atomic<bool> pokeReq_{false}, emoReq_{false};
  std::atomic<uint8_t> emoExpr_{0};
  std::atomic<uint32_t> emoMs_{0};
  Expr override_ = Expr::NEUTRAL;
  uint32_t overrideUntil_ = 0;
};
