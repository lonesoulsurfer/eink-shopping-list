#include "panel_lock.h"
#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

static SemaphoreHandle_t lock_ = nullptr;

void panel_lock_init() {
  if (!lock_) lock_ = xSemaphoreCreateMutex();
}

bool panel_lock_take(uint32_t timeoutMs) {
  if (!lock_) return false;
  // pdMS_TO_TICKS(UINT32_MAX) would overflow into a short timeout.
  TickType_t ticks = timeoutMs == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeoutMs);
  return xSemaphoreTake(lock_, ticks) == pdTRUE;
}

void panel_lock_give() {
  if (lock_) xSemaphoreGive(lock_);
}
