#pragma once
#include "WifiKeyboard.h"
#include <cstdio>

namespace radioWifi {
constexpr char lowAudio[]="Audio buffer low. Retry shortly or stop playback.";
enum class Page : uint8_t { Closed, Home, List, Saved, Options, Forget, Password, Status, Busy, Message, Remote, RemoteClear, RemoteTest };
struct Frame {
  Page page;
  char title[44],note[64];
  // Password entry and menu rows are mutually exclusive. Reuse the mailbox.
  union {char rows[6][64];PasswordField password;};
  int cursor,keys;
  bool remoteField;
  void scrub() {
    if(page==Page::Password) password.clearText();
  }
  void line(int i,const char* txt) {snprintf(rows[i],sizeof(rows[i]),"%s",txt);}
};
}
