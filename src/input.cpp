#include "input.h"
#include "config.h"

static QueueHandle_t g_q;
static volatile bool g_pressed = false;

const char* inputEventName(InputEvent e) {
  switch (e) {
    case InputEvent::TAP:        return "TAP";
    case InputEvent::DOUBLE_TAP: return "DOUBLE_TAP";
    case InputEvent::HOLD_START: return "HOLD_START";
    case InputEvent::HOLD_END:   return "HOLD_END";
  }
  return "?";
}

static void emit(InputEvent e) {
  Serial.printf("[INPUT] %s\n", inputEventName(e));
  xQueueSend(g_q, &e, 0);
}

static void inputTask(void*) {
  uint8_t history = 0xFF;            // shift register of raw samples (1 = released)
  bool pressed = false, holdSent = false;
  uint32_t pressT = 0, tapDeadline = 0;
  int taps = 0;

  for (;;) {
    history = (history << 1) | (digitalRead(PIN_BOOT) ? 1 : 0);
    uint32_t now = millis();

    // debounce: 4 identical samples (40 ms)
    if (!pressed && (history & 0x0F) == 0x00) {
      pressed = true; g_pressed = true;
      pressT = now; holdSent = false;
    } else if (pressed && (history & 0x0F) == 0x0F) {
      pressed = false; g_pressed = false;
      if (holdSent) emit(InputEvent::HOLD_END);
      else { taps++; tapDeadline = now + DOUBLE_TAP_MS; }
    }

    if (pressed && !holdSent && now - pressT >= HOLD_MS) {
      holdSent = true;
      taps = 0;                       // a hold cancels pending taps
      emit(InputEvent::HOLD_START);
    }

    if (!pressed && taps > 0 && (int32_t)(now - tapDeadline) >= 0) {
      emit(taps >= 2 ? InputEvent::DOUBLE_TAP : InputEvent::TAP);
      taps = 0;
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

void inputBegin() {
  pinMode(PIN_BOOT, INPUT_PULLUP);
  g_q = xQueueCreate(8, sizeof(InputEvent));
  xTaskCreatePinnedToCore(inputTask, "input", 2560, nullptr, 3, nullptr, 1);
}

bool inputGet(InputEvent& ev, TickType_t wait) { return xQueueReceive(g_q, &ev, wait) == pdTRUE; }
bool inputPressed() { return g_pressed; }
