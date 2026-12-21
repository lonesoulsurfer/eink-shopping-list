#pragma once
#include <Arduino.h>

struct TapPoint {
  int x;
  int y;
};

enum TouchEvent {
  TOUCH_EVENT_NONE,
  TOUCH_EVENT_TAP,        // point is filled in
  TOUCH_EVENT_PINCH_IN,   // two fingers moved together  (zoom out)
  TOUCH_EVENT_PINCH_OUT,  // two fingers moved apart     (zoom in)
};

void touch_init();

// Non-blocking - call every loop() iteration.
//  TAP fires at most once per press, the moment a finger lands (so taps feel
//  instant, as before).
//  PINCH_IN / PINCH_OUT fire once, when the fingers lift, if two fingers were
//  on the glass and their spacing changed enough. The first finger of a pinch
//  also produces a TAP when it lands - harmless where there's nothing to tap
//  (the chart area), which is the only place pinches are used.
TouchEvent touch_poll(TapPoint& point);
