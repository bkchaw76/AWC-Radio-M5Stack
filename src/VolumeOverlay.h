#pragma once

#include <M5Unified.h>
#include <algorithm>
#include <esp_heap_caps.h>
#include <new>
#include <stdio.h>
#include "VolumeUi.h"

class VolumeOverlay {
 public:
  // Setup and the volume overlay are mutually exclusive on the display task.
  M5Canvas* setupRow() { return ensureBuffer() ? &storage_->canvas : nullptr; }

  // The display task owns the card and its PSRAM-backed staging buffer.
  void update(unsigned level, M5Canvas* logo, uint16_t background, bool pageRepainted) {
    if (pageRepainted) shown_ = volumeUi::hidden;
    if (shown_ == level || !ensureBuffer()) return;

    auto& display = M5.Display;
    const int x = (display.width() - width) / 2;
    auto& card = storage_->canvas;
    card.fillSprite(background);
    // Logo pixels already live in PSRAM. Compose just the overlay rectangle
    // in memory, so the rounded corners and dismissal always match the page.
    if (logo) logo->pushSprite(&card, 40 - x, -top);
    if (level != volumeUi::hidden) paintCard(card, level);
    card.pushSprite(x, top);
    display.waitDMA();
    shown_ = level;
  }

 private:
  static constexpr int width = 144;
  static constexpr int height = 22;
  static constexpr int top = 4;
  static constexpr int barWidth = 70;
  static_assert(top + height <= 28, "Keep the overlay above Now Playing artwork");

  struct Storage {
    M5Canvas canvas{&M5.Display};
    alignas(4) uint16_t pixels[width * height + 2];
  };

  bool ensureBuffer() {
    if (storage_) return true;
    void* memory = heap_caps_malloc(sizeof(Storage), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) return false;
    storage_ = new (memory) Storage;
    storage_->canvas.setColorDepth(16);
    storage_->canvas.setBuffer(storage_->pixels, width, height, 16);
    return true;
  }

  static void paintCard(M5Canvas& card, unsigned level) {
    const bool light = volumeUi::lightSurface(card.readPixel(width / 2, height / 2));
    const uint16_t surface = light ? 0xffdf : 0x1905;
    const uint16_t border = light ? 0x8410 : 0x6b8e;
    const uint16_t track = light ? 0xce59 : 0x424a;
    const uint16_t accent = light ? 0x0295 : 0x7dff;
    const uint16_t textColor = light ? TFT_BLACK : TFT_WHITE;
    card.fillRoundRect(0, 0, width, height, 7, surface);
    card.drawRoundRect(0, 0, width, height, 7, border);
    card.fillRoundRect(12, 8, barWidth, 6, 3, track);
    const int fill = volumeUi::filledWidth(barWidth, level);
    if (fill) card.fillRoundRect(12, 8, fill, 6, std::min(3, fill / 2), accent);

    char text[5];
    snprintf(text, sizeof(text), "%u%%", unsigned(static_cast<uint8_t>(level)));
    card.setFont(&fonts::Font0);
    card.setTextSize(2);
    card.setTextDatum(middle_right);
    card.setTextColor(textColor);
    card.drawString(text, width - 12, height / 2);
  }

  Storage* storage_ = nullptr;
  unsigned shown_ = volumeUi::hidden;
};
