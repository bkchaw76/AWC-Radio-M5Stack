#include "RadioChunks.h"
#include "SingaporeMetadata.h"
#include <assert.h>
#include <stdio.h>
#include <string>

using Phase = RadioChunks::Phase;
struct Socket {
  std::string input;
  size_t pos = 0, visible = 0, limit = 1024;
  bool race = false;
  int available() const { return int(visible - pos); }
  int read() {
    assert(available() > 0);
    if (race) { race = false; return -1; }
    return uint8_t(input[pos++]);
  }
  int read(uint8_t* out, size_t n) {
    assert(n && n <= size_t(available()));
    if (race) { race = false; return 0; }
    if (limit < n) n = limit;
    memcpy(out, input.data() + pos, n);
    pos += n;
    return int(n);
  }
};
struct Run {
  RadioChunks parser;
  Socket sock;
  std::string result;
  Run() { parser.reset(true); }
  void tick() {
    uint8_t buf[1024];
    const size_t start = sock.pos;
    const int a = parser.available(sock);
    assert(sock.pos - start <= 64);
    if (!a) return;
    const int n = parser.read(sock, buf, sizeof buf);
    assert(n >= 0 && n <= a);
    result.append(reinterpret_cast<char*>(buf), size_t(n));
  }
  void feed(const std::string& text) {
    sock.input += text;
    sock.visible = sock.input.size();
    while (sock.available() && !parser.terminal()) {
      size_t old = sock.pos;
      tick();
      assert(sock.pos > old);
    }
  }
  void stall(unsigned ms) {
    assert(!sock.available());
    auto before = parser.framingBytes();
    for (unsigned i = 0; i < ms; i += 5) {
      tick();
      assert(!parser.terminal() && before == parser.framingBytes());
    }
  }
};
static std::string chunk(const std::string& body) {
  char n[20];
  snprintf(n, sizeof n, "%x", unsigned(body.size()));
  return std::string(n) + "\r\n" + body + "\r\n";
}
int main() {
  static_assert(sizeof(RadioChunks) <= 32, "bounded parser state");
  const std::string body("ab\0\r\n\xff", 6);
  const std::string message = "6 ; id = \"a;\\\"b\";flag;v=one\r\n" + body +
      "\r\nA\r\n0123456789\r\n00;done\r\nX-A: yes\r\nX-B:\r\n\r\n";
  for (size_t split = 0; split < message.size(); ++split) {
    Run r;
    r.sock.limit = 2;
    r.feed(message.substr(0,split));
    r.stall(4000);
    r.feed(message.substr(split) + "NEXT");
    assert(r.result == body + "0123456789");
    assert(r.parser.phase() == Phase::Done && r.sock.pos == message.size());
    r.tick();
    assert(r.sock.available() == 4);
  }
  Run r;
  r.feed("4\r\nDATA");
  assert(r.result == "DATA" && r.parser.phase() == Phase::Delimiter);
  r.stall(500);
  r.feed("\r");
  r.stall(2000);
  r.feed("\n3\r\nab");
  r.stall(4000);
  r.feed("c\r\n0\r\n\r\n");
  assert(r.result == "DATAabc" && r.parser.phase() == Phase::Done);

  Run race;
  race.sock.input = "1\r\nx\r\n0\r\n\r\n";
  race.sock.visible = race.sock.input.size();
  race.sock.race = true;
  race.tick();
  assert(race.parser.available(race.sock) == 1);
  race.sock.race = true;
  race.tick();
  race.feed("");
  assert(race.result == "x" && race.parser.phase() == Phase::Done);

  Run longBody;
  std::string audio;
  for (unsigned i=0; i<17000; ++i) audio += char(i & 255);
  longBody.feed("1;foo=" + std::string(900,'a') + "\r\n!\r\n" + chunk(audio) + "0\r\n\r\n");
  assert(longBody.result == "!" + audio && longBody.parser.phase() == Phase::Done);

  for (auto bad : {"\r\n","z\r\n","-1\r\n","1\n","1\rX","100000000\r\n",
                   "FFFFFFFFF\r\n","0x1\r\n","1;\r\n","1;a=\r\n","1;a=\"\r\n",
                   "1;a=\"x\"y\r\n","1\r\nX\n","1\r\nX\rY","0\r\nbad\r\n",
                   "0\r\n x:y\r\n","0\r\nA:\x01\r\n","0\r\n\rX"}) {
    Run m;
    m.feed(bad);
    assert(m.parser.phase() == Phase::Bad);
    assert(m.result == (std::string(bad).find("1\r\nX") == 0 ? "X" : ""));
  }
  Run oversize;
  oversize.feed(std::string(1025,'0'));
  assert(oversize.parser.phase() == Phase::Bad);
  Run trailers;
  trailers.feed("0\r\n");
  for (unsigned i=0; i<6; ++i) trailers.feed("X:" + std::string(900,'a') + "\r\n");
  assert(trailers.parser.phase() == Phase::Bad);
  Run maximum;
  maximum.feed("FFFFFFFF\r\n");
  assert(maximum.parser.remaining() == UINT32_MAX);

  for (auto partial : {"a","2\r","3\r\nx","1\r\nx\r","0\r\nX:","0\r\n\r\n","!"}) {
    Run old;
    old.feed(partial);
    old.parser.reset(false);
    assert(old.parser.phase() == Phase::Plain && !old.parser.framingBytes());
    old.parser.reset(true);
    old.result.clear();
    old.feed("2\r\nOK\r\n0\r\n\r\n");
    assert(old.result == "OK" && old.parser.phase() == Phase::Done);
  }

  // Fragment a positioned cue itself across HTTP chunks. The only
  // positions seen by the Singapore decoder must be AAC byte offsets.
  SingaporeMetadata sg;
  sg.open(4, 23);
  Run sgRun;
  std::string wire = chunk("abcd") + chunk("\x04\x01") + chunk("\x01TA") +
                     chunk(std::string("efgh\0",5)) + "0\r\n\r\n";
  std::string decoded;
  for (char c : wire) {
    sgRun.feed(std::string(1,c));
    if (sgRun.result.empty()) continue;
    uint8_t octet = uint8_t(sgRun.result[0]);
    if (sg.strip(&octet,1,uint32_t(decoded.size()))) decoded += char(octet);
    sgRun.result.clear();
  }
  assert(decoded == "abcdefgh" && sgRun.parser.phase() == Phase::Done);
  sg.frame(3,1,false); sg.wrotePcm(10);
  sg.frame(4,1,false); sg.wrotePcm(20);
  SingaporeText shown{};
  sg.advance(20);
  assert(sg.snapshot(1,shown) && !shown.title[0]);
  sg.advance(21);
  assert(sg.snapshot(1,shown) && !strcmp(shown.title,"T") && !strcmp(shown.artist,"A"));
  puts("PASS incremental radio HTTP and Singapore cue positions");
}
