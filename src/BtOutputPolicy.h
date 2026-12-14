#ifndef AWC_BT_OUTPUT_POLICY_H
#define AWC_BT_OUTPUT_POLICY_H
#include <atomic>
#include <stdint.h>

// One loopTask producer, one ESP32-A2DP application-task consumer. GAP only
// publishes inquiry completion. An odd generation means speaker mode.
struct BtOutputPolicy {
  enum Event { Boot, Wake, Beat, Up, Down, Other };
  enum Action { Pass, Ignore, DropLink, CancelScan, ConnectSaved, Discover, Remember };
  std::atomic<uint32_t> wanted{0}, applied{0}, attempts{0};
  std::atomic<bool> queued{false}, stopped{false}, found{false};
  // Only the A2DP application task touches the following fields.
  bool booted=false, scanning=false, cancelling=false, running=false;
  bool outstanding=false, draining=false, established=false;
  unsigned beats=0;

  void select(bool bluetooth) {
    if(enabled()!=bluetooth) wanted.fetch_add(1);
  }
  bool enabled() const {return !(wanted.load()&1u);}
  bool live() const {const auto n=wanted.load();return !(n&1u) && applied.load()==n;}
  bool needsWake() const {return wanted.load()!=applied.load() || stopped.load();}
  bool attempt() {
    if(!live() || draining || !running) return false;
    ++attempts;
    outstanding=true;
    return true;
  }
  Action handle(Event e,bool saved) {
    if(e==Wake) queued=false;
    if(e==Boot) booted=true;
    if(!booted) return Ignore;
    const uint32_t next=wanted.load();
    const bool changed=next!=applied.load();
    if(changed) {
      running=false;
      if(outstanding || established) draining=true;
      applied.store(next);
    }
    if(e==Down) {
      outstanding=established=draining=false;
      beats=0;
    }
    if(e==Up) {
      established=true;
      if(!running || !live() || draining || scanning) {
        draining=true;
        beats=0;
        return DropLink; // an in-flight page succeeded after suspension
      }
    }
    if(draining) {
      // A failed or cancelled outgoing page need not generate DISCONNECTED.
      // Retire it after the same two heartbeats as the source library. Never
      // treat a confirmed live link as down without a terminal event.
      if(e==Beat && !established && ++beats>=2) {
        beats=0;
        draining=outstanding=false;
      } else return changed || e==Beat ? DropLink : Ignore;
    }
    if(!scanning) stopped=false;
    if(scanning) {
      if(stopped.exchange(false)) {
        scanning=false;
        const bool accept=found.exchange(false) && !cancelling && !changed && live();
        cancelling=false;
        if(accept) return Remember;
        running=false;
      } else {
        if(changed || (cancelling && e==Beat)) {
          cancelling=true;
          return CancelScan;
        }
        return Ignore;
      }
    }
    if(!live()) return Ignore;
    if(!running) {
      running=true;
      if(saved) return ConnectSaved;
      scanning=true;
      found=false;
      return Discover;
    }
    return e==Wake || e==Boot ? Ignore : Pass;
  }
};
extern BtOutputPolicy awcOutput;
void awcWakeSource();
#endif
