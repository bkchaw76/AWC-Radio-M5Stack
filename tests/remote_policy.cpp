#include "RemoteTiming.h"
#include "PeriodicReport.h"
#include <cassert>
#include <cstdio>
using namespace remote;
int main() {
  assert(!admit(20000,13000,250000) && !admit(40000,4096,250000));
  assert(!admit(40000,16000,65536) && admit(38000,16000,250000));
  static_assert(taskBytes==7168 && deadlineMs==35000 && stackFloor==2048,".59 limits");
  assert(admit(29696,9216,180224) && admit(30328,9216,180224));
  assert(admission(29695,9216,180224)==Admission::Internal);
  assert(admission(30328,9215,180224)==Admission::Block);
  assert(admission(29696,9216,180223)==Admission::External);
  assert(!strcmp(reason(Admission::Task),"task-create"));
  assert(!expired(34999,0) && expired(35000,0));
  assert(!expired(34998,UINT32_MAX) && expired(34999,UINT32_MAX));
  assert(healthy(16384,8192) && !healthy(16383,8192) && !healthy(16384,8191));
  assert(!expired(998,UINT32_MAX-1000,2000) && expired(999,UINT32_MAX-1000,2000));
  assert(checkedBytes(2,16384)==32768 && !checkedBytes(SIZE_MAX,2));
  assert(!checkedBytes(0,1) && !checkedBytes(1,arenaBytes+1));
  assert(!isolated(0,0,false) && !isolated(12,1,false));
  assert(isolated(12,12,false) && !isolated(12,12,true));
  struct Date {int year,mon,day,hour,min,sec;};
  Date from{2026,12,14,0,0,0},to{2027,1,1,0,0,0};
  tm utc{};utc.tm_year=126;utc.tm_mon=11;utc.tm_mday=14;
  assert(verifyDates(from,to,utc,8,2,1)==8);
  --utc.tm_mday;assert(verifyDates(from,to,utc,8,2,1)==10);
  utc.tm_year=127;utc.tm_mon=0;utc.tm_mday=1;
  assert(!verifyDates(from,to,utc,0,2,1));
  utc.tm_sec=1;assert(verifyDates(from,to,utc,8,2,1)==9);
  uint8_t packet[48]={0x24,2},nonce[8]={3};
  memcpy(packet+24,nonce,8);
  uint32_t seconds=1800000000u+2208988800u;
  for(int j=0;j<4;++j) packet[40+j]=uint8_t(seconds>>(24-8*j));
  assert(ntpTime(packet,48,nonce)==1800000000u);
  assert(!ntpTime(packet,47,nonce));
  packet[24]^=1;assert(!ntpTime(packet,48,nonce));packet[24]^=1;
  packet[0]|=0xc0;assert(!ntpTime(packet,48,nonce));
  packet[0]=0x24;packet[1]=0;assert(!ntpTime(packet,48,nonce));
  packet[1]=1;memset(packet+40,0,4);assert(!ntpTime(packet,48,nonce));
  // Exercise the production stage clock, including tick rollover and a cleanup
  // which crosses the deadline after an earlier, more informative error.
  Timing t;
  t.begin(UINT32_MAX-9,{UINT32_MAX,true,true,UINT32_MAX,0});
  t.enter(Stage::TimeDns,5);
  t.enter(Stage::Handshake,20);
  t.step(1,1,17);t.step(1,2,3);
  t.waited(Timing::Read,5,12);t.waited(Timing::Write,5,4);
  t.waited(Timing::Yield,1,4);t.waited(Timing::SocketPoll,5,6);
  t.enter(Stage::Receive,31000);
  t.cleanup(Result::Auth,34980);
  t.btEnd=LinkSample{0,false,false,2,0};
  assert(t.complete(Result::Auth,35001,false,false)==Result::Auth);
  assert(t.firstStage==Stage::Receive && t.deadlineStage==Stage::Cleanup);
  assert(t.ms[unsigned(Stage::Start)]==15 && t.ms[unsigned(Stage::Cleanup)]==21);
  uint32_t sum=0;
  for(auto n:t.ms) sum+=n;
  assert(sum==35011 && t.at-t.began==sum);
  assert(t.progress==1 && t.steps==2 && t.state==2 && t.maxStep==17);
  assert(t.wantRead==1 && t.readMs==12 && t.wantWrite==1 && t.writeMs==4);
  assert(t.polls==1 && t.waitMs==6 && t.late==11 && t.maxWake==7);
  assert(t.connections()==1 && t.losses()==2 && t.attempts()==3);
  t.btEnd.retired=1;
  assert(t.retired()==1 && t.losses()==1);
  Timing late;
  late.enter(Stage::Handshake,100);
  late.cleanup(Result::Success,35001);
  assert(late.complete(Result::Success,35101,false,false)==Result::Timeout);
  assert(late.firstStage==Stage::Handshake && late.deadlineStage==Stage::Handshake);
  Timing failed;
  failed.enter(Stage::Tcp,15);failed.cleanup(Result::Tcp,35002);
  assert(failed.complete(Result::Tcp,35004,false,false)==Result::Tcp);
  assert(failed.deadlineStage==Stage::Tcp && failed.firstStage==Stage::Tcp);
  Timing pressure;
  pressure.enter(Stage::Json,10);pressure.failure(Result::Memory);
  pressure.cleanup(Result::Protocol,100);
  assert(pressure.complete(Result::Protocol,36000,true,false)==Result::Memory);
  assert(pressure.firstStage==Stage::Json && pressure.raw==Result::Protocol);
  Timing cancel;
  cancel.cleanup(Result::Dns,3);
  assert(cancel.complete(Result::Dns,36000,false,true)==Result::Cancelled);
  assert(cancel.first==Result::Dns);
  Timing pass;
  pass.enter(Stage::Cleanup,34900);
  assert(pass.complete(Result::Success,34999,false,false)==Result::Success);
  assert(pass.first==Result::Idle && pass.deadlineStage==Stage::Done);
  puts("PASS TLS reserve, stage timing, deadline attribution, waits, BT edges, UTC and chain flags");
}
