#include "BtPacing.h"
#include "PeriodicReport.h"
#include <cassert>
#include <string>
#include <cstdio>

struct Port {
  int space = 0;
  size_t limit = 256;
  std::string out;
  int availableForWrite() { return space; }
  size_t write(const uint8_t *p, size_t n) {
    if (n > limit) n = limit;
    out.append(reinterpret_cast<const char*>(p),n);
    return n;
  }
};

static void reporting() {
  PeriodicReport r;
  char storage[64];
  Port port;
  unsigned calls=0, tick=0;
  auto step=[&](){
    r.service(port,[&](){return ++tick;},[&](){++calls;});
  };
  assert(!r.idle());
  r.attach(storage,sizeof storage);
  assert(r.idle());
  int value=42;
  r.printf("snap=%d\n",value);
  r.printf("done\n");
  value=99;
  assert(r.publish(5000,15360,103));
  r.grant();
  step();
  assert(!r.idle() && !r.collect() && port.out.empty());
  port.space=128;
  r.grant();
  step();
  step();
  assert(port.out=="snap=42\n" && !calls && !r.idle());
  port.limit=2;
  r.grant();
  step();
  assert(port.out=="snap=42\ndo" && !calls);
  port.limit=256;
  r.grant();
  step();
  step();
  assert(calls==1 && port.out=="snap=42\ndone\n");
  assert(r.collect() && r.idle() && !r.collect() && r.maxSendUs==1);
  r.printf("%080d\n",value);
  assert(!r.publish(0,0,0) && r.errors==1 && r.idle());
  r.printf("again\n");
  assert(r.publish(1,2,3));
  r.grant();
  step();
  assert(calls==2 && r.collect());
}

int main() {
  BtPacing p;
  BtPacing::Shortages s;
  p.beginDecode(true,1,1);
  p.published(100,0); p.writeCost(32);
  p.published(105,0); p.writeCost(5060);
  p.writeCost(12); // no publication
  p.decoded(101000,72000);
  p.decoded(5200,5201);  // defensive underflow check
  assert(p.writeUs==5060 && p.gapMs==5 && p.nonOutputUs==29000);
  s.note(p.sample(),108,0);
  assert(s.ageMs==3 && s.duringLog==0);

  // Callback samples the report flag at read time, not at counter update.
  p.beginLog();
  auto during=p.sample();
  p.endLog(46);
  s=BtPacing::Shortages{};
  s.note(during,149,0);
  s.note(p.sample(),153,0);
  assert(s.ageMs==48 && s.duringLog==1);
  assert(!p.gapMs && !p.writeUs && !p.nonOutputUs && p.logMs==46);
  p.beginDecode(true,1,1);
  p.published(158,0); p.writeCost(100);
  assert(p.gapMs==53); // report remains part of producer gap

  p.endLog(0);
  p.interrupt();
  p.published(2000,0); p.writeCost(1234);
  assert(!p.sample().lastMs && !p.writeUs);
  p.beginDecode(true,1,1);
  p.published(3000,0); p.writeCost(33);
  p.beginDecode(false,1,1);
  p.published(3010,0); p.writeCost(5000);
  p.beginDecode(true,1,1);
  p.published(4000,0); p.writeCost(12);
  p.beginDecode(true,2,1);
  p.published(5000,0); p.writeCost(10);
  p.beginDecode(true,2,2);
  p.published(6000,0); p.writeCost(10);
  assert(!p.gapMs && p.writeUs==33);

  p.interrupt();
  p.beginDecode(true,2,2);
  p.published(UINT32_MAX-5,0); p.writeCost(1);
  s=BtPacing::Shortages{};
  s.note(p.sample(),3,0);
  p.published(4,0); p.writeCost(1);
  assert(s.ageMs==9 && p.gapMs==10);
  p.interrupt();
  p.beginDecode(true,3,1);
  p.published(100,5);
  p.completed(157);
  s = BtPacing::Shortages{};
  s.note(p.sample(),185,128);
  p.shortage(185);
  p.published(186,0);
  p.writeCost(25713);
  p.published(190,1);
  assert(p.gapMs==86 && s.ageMs==85 && s.sinceEnd==28 && s.occupancy==128);
  assert(p.refillAt==185 && p.refillMs==1 && p.afterReport==29 && p.maxPolls==5);
  p.shortage(191);
  p.endLog(1);
  p.published(194,0);
  assert(p.refillAt==191 && p.refillMs==3 && p.afterReport==UINT32_MAX);
  p.endLog(1);
  p.shortage(195);
  p.interrupt();
  p.beginDecode(true,4,1);
  p.published(250,0);
  assert(!p.refillAt && !p.gapMs);
  reporting();
  puts("PASS Bluetooth PCM timing and report correlation");
}
