#define AWC_WIFI_TEST
#include "../src/WifiManager.cpp"
#include <cassert>
#include <cstdio>
#include "PeriodicReport.h"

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

  // Use real keyboard and menu events. A saved pair alone would hide a stale
  // reload from NVS, so change both fields and verify each worker's input.
  auto row=[&](int target) {
    assert(frame.page==Page::Remote);
    for(int i=0;i<6 && frame.cursor!=target;++i) next();
    assert(frame.cursor==target);
  };
  auto tap=[&](int x,int y) {
    assert(frame.page==Page::Password);
    m.input(false,false,false,false); // empty snapshot after opening
    M5.Touch.point.x=x;M5.Touch.point.y=y;M5.Touch.point.down=true;
    m.input(false,false,false,false);
    M5.Touch.point.down=false;
    m.input(false,false,false,false);tick();
  };
  auto appendQ=[&](int field) {
    row(field);select();
    assert(frame.page==Page::Password && frame.remoteField);
    if(field==1) {
      assert(!frame.password.visible && !frame.password.brief);
      tap(300,40);assert(frame.password.visible); // eye must reset on leaving
    }
    tap(16,72);next();select();
  };
  auto start=[&](const Credentials& pair) {
    assert(frame.page==Page::Remote && frame.cursor==2 && !active);
    select();
    assert(frame.page==Page::RemoteTest && active && active->input.same(pair));
  };
  auto finish=[&](Result result) {
    active->finish(result);
    for(char c:active->input.user) assert(!c);
    for(char c:active->input.secret) assert(!c);
    tick();assert(!active && frame.page==Page::Remote);
  };
  auto unchanged=[&]() {
    Credentials stored{};
    assert(Store::load(stored) && stored.same(saved));
    stored.clear();
  };
  appendQ(0);appendQ(1);
  Credentials draft=saved;
  strcat(draft.user,"q");strcat(draft.secret,"q");
  // A rejected manual test may not create a worker or overwrite the draft.
  const unsigned priorReaps=reaped;
  m.playbackReady=[](){return false;};
  row(2);select();
  assert(frame.page==Page::Remote && frame.cursor==2 && !active);
  assert(!strcmp(frame.note,"Audio buffer low. Retry shortly or stop playback."));
  assert(strstr(frame.rows[0],"Set") && strstr(frame.rows[1],"Set"));
  assert(strstr(frame.rows[3],"verify first") && reaped==priorReaps);
  unchanged();
  m.playbackReady=[](){return true;};
  tick();tick();assert(!active); // no deferred auto-start
  const Result failures[]={Result::Auth,Result::Dns,Result::Tcp,Result::Clock,
    Result::Security,Result::Redirect,Result::Protocol,Result::Timeout,
    Result::Memory,Result::Allocator};
  for(auto result:failures) {
    start(draft);finish(result);
    assert(!strcmp(frame.note,status(result)) && frame.cursor==2);
    assert(strstr(frame.rows[0],"Set") && strstr(frame.rows[1],"Set"));
    assert(strstr(frame.rows[3],"verify first"));
    unchanged();
  }
  row(1);select();
  assert(!frame.password.visible && !frame.password.brief && !frame.password.value[0]);
  assert(frame.password.count==strlen(draft.secret));
  back();row(3);select();assert(!strcmp(frame.note,"Test connection before saving"));
  unchanged();
  fake::ip=false;select();assert(!active && !strcmp(frame.note,"Connect Wi-Fi first"));
  fake::ip=true;rejectStart=true;select();rejectStart=false;
  assert(!active && !strcmp(frame.note,"Insufficient resources"));
  start(draft);fake::ip=false;tick();assert(active->stop.load());
  finish(Result::Success);assert(!strcmp(frame.note,"Wi-Fi disconnected"));
  fake::ip=true;
  start(draft);back();finish(Result::Cancelled);
  assert(!strcmp(frame.note,"Cancelled"));unchanged();

  start(draft);finish(Result::Success);assert(!strcmp(frame.rows[3],"Save"));
  appendQ(0);strcat(draft.user,"q");
  row(3);select();assert(!strcmp(frame.note,"Test connection before saving"));
  start(draft);finish(Result::Success);
  appendQ(1);strcat(draft.secret,"q");
  assert(strstr(frame.rows[3],"verify first"));
  start(draft);finish(Result::Success);
  row(2);start(draft);finish(Result::Auth); // failed retest revokes Save
  row(3);select();assert(!strcmp(frame.note,"Test connection before saving"));
  start(draft);finish(Result::Success);
  mock::fail=true;select();mock::fail=false;
  assert(!strcmp(frame.note,"Save failed. Check storage"));unchanged();
  select();assert(!strcmp(frame.note,"Saved"));saved=draft;unchanged();
  appendQ(1);strcat(draft.secret,"q");
  row(4);select();assert(frame.page==Page::RemoteClear);
  back();unchanged();
  select();next();mock::failErase=true;select();mock::failErase=false;
  assert(!strcmp(frame.note,"Clear failed. Check storage"));unchanged();
  row(2);start(draft);finish(Result::Timeout);
  back();assert(frame.page==Page::Home);
  select();row(2);start(saved);finish(Result::Auth);
  row(4);select();next();select();
  assert(Store::load(saved) && !saved.valid());
  assert(strstr(frame.rows[0],"Empty") && strstr(frame.rows[1],"Empty"));
  appendQ(0);appendQ(1);
  Credentials fresh{"q","q"};
  start(fresh);finish(Result::Auth);
  start(fresh);finish(Result::Memory);
  assert(Store::load(saved) && !saved.valid());
  back();select();
  assert(strstr(frame.rows[0],"Empty") && strstr(frame.rows[1],"Empty"));
  // Confirmed Clear removes the saved password but keeps the edited username.
  appendQ(0);appendQ(1);start(fresh);finish(Result::Success);select();
  assert(!strcmp(frame.note,"Saved"));
  appendQ(0);row(4);select();next();select();
  assert(Store::load(saved) && !saved.valid());
  assert(strstr(frame.rows[0],"Set") && strstr(frame.rows[1],"Empty"));
  back();select();
  assert(strstr(frame.rows[0],"Empty") && strstr(frame.rows[1],"Empty"));
  assert(!fake::joins && !fake::held && !fake::bootCalls && !fake::starts);
  mock::bytes=2;assert(!Store::load(saved));assert(Store::clear());
  assert(Store::load(saved) && !saved.valid());
  // Real deferred report format and capacity. An event must not be reported
  // as completion of an audio statistics interval.
  struct Port {
    char data[2048]={};
    size_t used=0;
    int availableForWrite() const {return 128;}
    size_t write(const uint8_t* p,size_t n) {
      assert(used+n<sizeof(data));
      memcpy(data+used,p,n);used+=n;return n;
    }
  };
  char storage[2048]={};
  PeriodicReport report;
  report.attach(storage,sizeof(storage));
  auto checkReport=[&](const Summary& sample,const char* expected) {
    Port port;
    sample.print(report);
    assert(report.publishEvent());
    for(int i=0;i<12 && !report.idle();++i) {
      report.grant();
      report.service(port,[](){return 0u;},[](){assert(false);});
      report.collect();
    }
    assert(report.idle() && !report.errors && strstr(port.data,expected));
    assert(!strstr(port.data,"Authorization") && !strstr(port.data,"example"));
  };
  Summary sample;
  sample.denied=Admission::Internal;
  checkReport(sample,"reject=internal-heap");
  sample.denied=Admission::Ok;
  sample.stack=2047;
  sample.time.enter(Stage::Handshake,1);
  sample.time.cleanup(Result::Security,31000);
  sample.result=sample.time.complete(Result::Security,35010,false,false);
  checkReport(sample,"stack_ok=0");
  sample.stack=2048;
  checkReport(sample,"stack_ok=1");
  checkReport(sample,"stage=handshake deadline=cleanup");

  Probe cycles;
  const unsigned beforeCycles=reaped;
  for(unsigned i=0;i<30;++i) {
    Credentials pair{"test","sample"};
    assert(cycles.start(pair) && cycles.poll()==Result::Running);
    cycles.finish(Result::Success);
    assert(!cycles.start(pair)); // completion published but stack not reclaimed
    if(i%2) cycles.cancel();
    assert(cycles.poll()==(i%2?Result::Cancelled:Result::Success));
    assert(cycles.poll()==Result::Idle && !active && reaped==beforeCycles+1+i);
    for(char c:cycles.input.user) assert(!c);
    for(char c:cycles.input.secret) assert(!c);
  }
  puts("PASS private editor, draft retention, verified-only save, separate storage and cancellation");
}
