#pragma once
#include <stdint.h>

// Keeps e-paper refreshes and calendar downloads from running at the same
// time.
//
// Why: the panel driver (LilyGo-EPD47) pushes every refresh through a
// helper task on core 0, and the calendar download (WiFi + TLS) also runs
// on core 0. When the two overlapped - which happened every time the
// calendar screen opened, because opening it asked for a fresh download -
// the refresh never finished and the board froze. The shopping-list-only
// firmware never hit this because its emails are sent from loop(), between
// refreshes, never during one.
//
// Whoever holds the lock has the panel / the radio to itself. A refresh
// takes ~1.5 s and a download ~2.5 s, so the other side waits at most that.

void panel_lock_init();                     // once, before any task can use it
bool panel_lock_take(uint32_t timeoutMs);   // true = taken (must give back); UINT32_MAX = wait forever
void panel_lock_give();
