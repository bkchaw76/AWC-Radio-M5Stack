#pragma once
#include "BtMenu.h"
namespace radioBt {
inline void showPair(Screen& s,const Editor& e,const Device& d){
  wipe(s.rows,sizeof(s.rows));
  s.open=true;s.timeline=false;s.details=false;s.prompt=e.shown;
  const auto& c=e.c;
  copyText(s.heading,sizeof(s.heading),e.entering()?"Enter pairing digits":
    c.method==Method::Consent?"Pair without code?":
    c.method==Method::Show?"Enter on receiver":"Compare both codes");
  label(s.rows[0].label,d);
  const auto* mac=c.peer.bytes;
  snprintf(s.rows[1].label,64,"%02X:%02X:%02X:%02X:%02X:%02X",
    unsigned(mac[0]),unsigned(mac[1]),unsigned(mac[2]),unsigned(mac[3]),unsigned(mac[4]),unsigned(mac[5]));
  s.selected=5;
  if(e.entering()){
    auto& masked=s.rows[2].label;
    memset(masked,'*',e.used);
    snprintf(s.rows[2].value,24,"%u / %u",e.used,c.method==Method::Enter?6u:16u);
    copyText(s.rows[3].label,64,c.method==Method::Enter?"Passkey (6 digits)":
             c.method==Method::Pin16?"PIN (16 digits)":"PIN (1 to 16 digits)");
    if(e.choice<10)snprintf(s.rows[5].label,64,"Add digit   %u",e.choice);
    else copyText(s.rows[5].label,64,e.choice==10?"Backspace":
                  e.choice==11?(e.complete()?"Send":"Need more digits"):"Reject");
  }else{
    if(c.method==Method::Consent)copyText(s.rows[2].label,64,"No code to verify");
    else snprintf(s.rows[2].label,64,"Code     %06u",c.number);
    if(c.method==Method::Show){
      copyText(s.rows[4].label,64,"Waiting for receiver...");
      s.selected=7;
    }else{
      copyText(s.rows[3].label,64,c.method==Method::Consent?"Only pair a known device":"Accept only if identical");
      copyText(s.rows[5].label,64,"Reject");
      copyText(s.rows[6].label,64,c.method==Method::Consent?"Accept pairing":"Accept matching codes");
      s.selected=5+e.choice;
    }
  }
}
inline void diagnosticsPage(Screen& s,const Attempt* a){
  s.selected=7;
  wipe(s.rows,sizeof(s.rows));
  if(!a || !a->n){
    copyText(s.heading,sizeof(s.heading),"Bluetooth Diagnostics");
    copyText(s.rows[0].label,64,s.history?"No saved attempt":"No attempts this boot");
    return;
  }
  snprintf(s.heading,sizeof(s.heading),"BT Diagnostics   #%u%s",unsigned(a->n),s.history?"   SD":"");
  auto* row=s.rows;
  copyText(row[0].label,64,a->name);
  copyText(row[1].label,64,stageName(a->stage));
  snprintf(row[1].value,24,"%s %us",a->quiet?"Quiet":"Live",unsigned(a->elapsed/1000));
  if(a->acl<0)copyText(row[2].label,64,"HCI  N/A");
  else snprintf(row[2].label,64,"HCI  0x%02X %s",unsigned(a->acl),a->acl==4?"Page timeout":a->acl==0?"OK":"Error");
  if(a->aclMs>=0)snprintf(row[2].value,24,"%u ms",unsigned(a->aclMs));
  else copyText(row[2].value,24,"N/A");
  snprintf(row[3].label,64,"SSP / PIN    %s",methodName(a->method));
  if(a->auth>0)snprintf(row[4].label,64,"Auth error %d",int(a->auth));
  else copyText(row[4].label,64,a->auth==0?"Auth OK":"Auth N/A");
  copyText(row[4].value,24,a->bonded<0?"Bond N/A":a->bonded?"Bonded":"No bond");
  const char* status=a->search==Search::Looking?"Search":a->search==Search::Found?"Sink OK":
    a->search==Search::Failed?"Failed":a->search==Search::Busy?"API error":"N/A";
  snprintf(row[5].label,64,"SDP %s",status);
  copyText(row[5].value,24,a->started?"Started":a->linked?"A2DP up":a->disc>=0?"A2DP fail":"A2DP N/A");
  if(a->reason<0)copyText(row[6].label,64,"Last drop   N/A");
  else snprintf(row[6].label,64,"Last drop   0x%02X",unsigned(a->reason));
  if(a->disc>=0)snprintf(row[6].value,24,"API %d",int(a->disc));
}
}
