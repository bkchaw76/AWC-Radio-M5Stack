#pragma once

#include <atomic>

void drawStationLogo(const char* streamUrl, const std::atomic<unsigned>& selection,
                     unsigned station);
