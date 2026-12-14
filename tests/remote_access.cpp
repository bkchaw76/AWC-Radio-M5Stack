#define AWC_WIFI_TEST
#include "../src/WifiManager.cpp"
#include <cassert>
#include <cstdio>

int main() {
  using namespace remote;
  Editor e{};
  assert(Store::load(e.draft) && !e.draft.user[0] && !e.draft.secret[0]);
  assert(!e.draft.valid());
  e.edit(true);strcpy(e.field,"a:b");assert(!e.accept());
  strcpy(e.field,"example");assert(e.accept() && !e.field[0]);
  e.edit(false);
  radioWifi::Keyboard k;
  k.type('!',e.field,50);
  assert(!k.visible && !k.expire(1049) && k.expire(1050));
  k.type(k.Eye,e.field,1100);assert(k.visible);
  k.reset();assert(!k.visible);
  strcpy(e.field,"x:y");assert(e.accept() && e.draft.valid());
  assert(!Store::save(e));
  e.verified=true;assert(Store::save(e));
  Credentials saved{};
  assert(Store::load(saved) && saved.same(e.draft));
  e.edit(false);strcpy(e.field,"bad");assert(e.accept() && !e.verified);
  assert(!Store::save(e));
  e.verified=true;mock::fail=true;assert(!Store::save(e));mock::fail=false;
  assert(Store::load(e.draft) && saved.same(e.draft));
  mock::failRead=true;assert(!Store::load(e.draft) && !e.draft.valid());
  mock::failRead=false;
  mock::failErase=true;assert(!Store::clear());mock::failErase=false;
  assert(Store::load(e.draft) && saved.same(e.draft));
  e.reset();assert(!e.draft.valid() && !e.verified);
  assert(!mock::exist[0] && !mock::exist[1] && mock::legacy);

  // Exercise the actual manager with cached keyboard, NVS and transport fixtures.
  using radioWifi::Page;
  radioWifi::Manager m;
  fake::ip=true;
  auto tick=[&](){++fake::now;m.tick(true);};
  auto next=[&](){m.input(false,true,false,false);tick();};
  auto select=[&](){m.input(false,false,true,false);tick();};
  auto back=[&](){m.input(false,false,false,true);tick();};
  auto& frame=m.panel.staging;
  m.enter();tick();
  for(int i=0;i<5;++i) next();
  select();assert(frame.page==Page::Remote);
  select();assert(frame.page==Page::Password && frame.remoteField && frame.password.visible);
  next();select();select();
  assert(frame.page==Page::Password && !frame.password.visible && !frame.password.value[0]);
  next();select();select();
  assert(frame.page==Page::RemoteTest && active && active->input.same(saved));
  back();assert(active->stop.load());
  active->finish(Result::Success);tick();
  assert(frame.page==Page::Remote && !strcmp(frame.note,"Cancelled"));
  select();active->finish(Result::Auth);tick();
  assert(!strcmp(frame.note,"Authentication failed"));
  select();active->stations=41;active->finish(Result::Success);tick();
  assert(strstr(frame.note,"41 stations") && !active && reaped==3);
  select();assert(!strcmp(frame.note,"Saved"));
  for(int i=0;i<4;++i) next();
  select();assert(frame.page==Page::RemoteClear);
  next();select();
  assert(Store::load(saved) && !saved.valid());
  assert(!fake::joins && !fake::held && !fake::bootCalls && !fake::starts);
  mock::bytes=2;assert(!Store::load(saved));assert(Store::clear());
  assert(Store::load(saved) && !saved.valid());
  Probe cycles;
  for(unsigned i=0;i<30;++i) {
    Credentials pair{"test","sample"};
    assert(cycles.start(pair) && cycles.poll()==Result::Running);
    cycles.finish(Result::Success);
    assert(!cycles.start(pair)); // completion published but stack not reclaimed
    if(i%2) cycles.cancel();
    assert(cycles.poll()==(i%2?Result::Cancelled:Result::Success));
    assert(cycles.poll()==Result::Idle && !active && reaped==4+i);
    for(char c:cycles.input.user) assert(!c);
    for(char c:cycles.input.secret) assert(!c);
  }
  puts("PASS private editor, verified-only save, separate storage and manual test cancellation");
}
