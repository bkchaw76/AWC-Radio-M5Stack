#pragma once

#include <atomic>

bool drawStationLogo(const char* streamUrl, const std::atomic<unsigned>& selection,
                     unsigned station, bool allowDownload, bool checkCache);
