#include "BtPacing.h"
#include <cassert>
#include <cstdio>

int main() {
  BtPacing p;
  BtPacing::Shortages s;
  p.beginDecode(true,1,1);
  p.wrote(100,32,true);
  p.wrote(105,5060,true);
  p.wrote(106,12,false);
  p.decoded(101000,72000);
  p.decoded(5200,5201);  // defensive underflow check
  assert(p.writeUs==5060 && p.gapMs==5 && p.nonOutputUs==29000);
  s.note(p.sample(),108);
  assert(s.ageMs==3 && s.duringLog==0);

  // Callback samples the report flag at read time, not at counter update.
  p.beginLog();
  auto during=p.sample();
  p.endLog(46);
  s=BtPacing::Shortages{};
  s.note(during,149);
  s.note(p.sample(),153);
  assert(s.ageMs==48 && s.duringLog==1);
  assert(!p.gapMs && !p.writeUs && !p.nonOutputUs && p.logMs==46);
  p.beginDecode(true,1,1);
  p.wrote(158,100,true);
  assert(p.gapMs==53); // report remains part of producer gap

  p.endLog(0);
  p.interrupt();
  p.wrote(2000,1234,true);
  assert(!p.sample().lastMs && !p.writeUs);
  p.beginDecode(true,1,1);
  p.wrote(3000,33,true);
  p.beginDecode(false,1,1);
  p.wrote(3010,5000,true);
  p.beginDecode(true,1,1);
  p.wrote(4000,12,true);
  p.beginDecode(true,2,1);
  p.wrote(5000,10,true);
  p.beginDecode(true,2,2);
  p.wrote(6000,10,true);
  assert(!p.gapMs && p.writeUs==33);

  p.interrupt();
  p.beginDecode(true,2,2);
  p.wrote(UINT32_MAX-5,1,true);
  s=BtPacing::Shortages{};
  s.note(p.sample(),3);
  p.wrote(4,1,true);
  assert(s.ageMs==9 && p.gapMs==10);
  puts("PASS Bluetooth PCM timing and report correlation");
}
