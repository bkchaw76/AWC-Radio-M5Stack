#pragma once
#include <atomic>
#include <stdint.h>

namespace radioHealth {
enum Work : unsigned { Download=1, Jpeg=2, SD=4, Lcd=8, Handshake=16, Recover=32, Wifi=64, Bluetooth=128, Station=256 };
extern std::atomic<unsigned> recent;
extern std::atomic<bool> negotiating,paging;
inline void mark(Work phase){recent.fetch_or(phase,std::memory_order_relaxed);}
uint32_t displayTicks();
}
