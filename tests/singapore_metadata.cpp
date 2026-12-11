#include "SingaporeMetadata.h"
#include <algorithm>
#include <assert.h>
#include <initializer_list>
#include <string>
#include <vector>

static std::vector<uint8_t> wire(const char* audio, const char* title, const char* artist) {
  std::vector<uint8_t> result(audio, audio + strlen(audio));
  if (!title) {
    result.push_back(0);
    return result;
  }
  const size_t titleSize = strlen(title), artistSize = strlen(artist);
  result.push_back(uint8_t(titleSize + artistSize + 2));
  result.push_back(uint8_t(titleSize));
  result.push_back(uint8_t(artistSize));
  result.insert(result.end(), title, title + titleSize);
  result.insert(result.end(), artist, artist + artistSize);
  return result;
}

static void feed(SingaporeMetadata& sync, uint32_t& head, const std::vector<uint8_t>& bytes,
                 size_t fragment, const char* expected) {
  std::string audio;
  for (size_t offset = 0; offset < bytes.size();) {
    const size_t end = std::min(bytes.size(), offset + fragment);
    std::vector<uint8_t> chunk(bytes.begin() + offset, bytes.begin() + end);
    const auto accepted = sync.strip(chunk.data(), chunk.size(), head);
    head += accepted;
    audio.append(reinterpret_cast<const char*>(chunk.data()), accepted);
    offset = end;
  }
  assert(audio == expected);
}

static void show(SingaporeMetadata& sync, uint32_t played, const char* title,
                 const char* artist = "", unsigned generation = 1, bool legacy = false) {
  sync.advance(played);
  SingaporeText text{};
  assert(sync.snapshot(generation, text));
  assert(!strcmp(text.title, title) && !strcmp(text.artist, artist) && text.legacy == legacy);
}

int main() {
  uint32_t interval = 0;
  assert(SingaporeMetadata::parseInterval("16000", interval) && interval == 16000);
  assert(SingaporeMetadata::parseInterval("0", interval) && interval == 0);
  assert(!SingaporeMetadata::parseInterval("16000z", interval));
  assert(!SingaporeMetadata::parseInterval("1048577", interval));

  for (const uint32_t size : {4u, 17u}) {
    for (const size_t fragment : {1u, 3u, 99u}) {
      SingaporeMetadata sync;
      sync.open(size);
      const std::string bytes(size, 'a');
      uint32_t head = 0xfffffff8;
      const uint32_t start = head;
      feed(sync, head, wire(bytes.c_str(), "One", "Artist"), fragment, bytes.c_str());
      feed(sync, head, wire(bytes.c_str(), nullptr, nullptr), fragment, bytes.c_str());
      feed(sync, head, wire(bytes.c_str(), "", ""), fragment, bytes.c_str());

      // Variable AAC frame sizes, a wrapped cursor, and a queued PCM backlog.
      sync.frame(start, 1, false);
      sync.wrotePcm(0xffffff00);
      sync.frame(start + size - 1, 1, false);
      sync.wrotePcm(0xffffff80);
      sync.frame(start + size + 1, 1, false);
      sync.wrotePcm(0xffffffc0);
      sync.frame(start + 2 * size, 1, false);
      sync.wrotePcm(0x100);
      sync.frame(head, 1, false);
      sync.wrotePcm(0x300);
      show(sync, 0xffffff50, "");
      show(sync, 0xffffffc0, "");
      show(sync, 0xffffffc1, "One", "Artist");
      show(sync, 0x300, "One", "Artist");
      show(sync, 0x301, "");
    }
  }

  SingaporeMetadata sync;
  uint32_t head = 0;
  sync.open(4);
  sync.frame(0, 1, false);
  sync.wrotePcm(0);
  feed(sync, head, wire("abcd", "New", "A"), 4, "abcd");
  // A marker received late is used on the next mapped frame. An incomplete
  // PCM write does not consume the cue or cause the UI to jump forward.
  sync.frame(10, 1, false);
  show(sync, 100, "");
  sync.frame(18, 1, false);
  sync.wrotePcm(200);
  show(sync, 200, "");
  show(sync, 201, "New", "A");

  feed(sync, head, wire("efgh", "Old session", "A"), 5, "efgh");
  sync.frame(head, 1, false);
  sync.wrotePcm(400);
  feed(sync, head, wire("ijkl", "Undecoded", "A"), 5, "ijkl");
  sync.resetSession();
  sync.open(0);
  sync.frame(head, 1, false);
  sync.wrotePcm(800);
  show(sync, 401, "Old session", "A");
  show(sync, 800, "Old session", "A");
  show(sync, 801, "");

  sync.resetSession();
  sync.open(4);
  feed(sync, head, wire("mnop", "New station", "B"), 3, "mnop");
  sync.frame(head, 2, false);
  sync.wrotePcm(1000);
  sync.discardPcm();
  show(sync, 1050, "", "", 2);
  sync.frame(head + 2, 2, false);
  sync.wrotePcm(1100);
  show(sync, 1101, "New station", "B", 2);
  show(sync, 1101, "", "", 1);

  sync.resetSession();
  sync.open(0);
  sync.frame(head, 2, true);
  sync.wrotePcm(1200);
  show(sync, 1200, "New station", "B", 2);
  show(sync, 1201, "", "", 2, true);

  SingaporeMetadata trace;
  uint32_t position = 0;
  trace.open(4, 10);
  assert(trace.diagnostics().receivedEmpty == 4);
  feed(trace, position, wire("aaaa", nullptr, nullptr), 2, "aaaa");
  feed(trace, position, wire("bbbb", "Song", "Artist"), 2, "bbbb");
  feed(trace, position, wire("cccc", "Song", "Artist"), 2, "cccc");
  feed(trace, position, {'d', 'd', 'd', 'd', 1, 0}, 3, "dddd");
  auto stats = trace.diagnostics();
  assert(stats.http == 10 && stats.received == 3 && stats.queued == 1);
  assert(stats.noChange == 1 && stats.duplicate == 1 && stats.invalid == 1);
  assert(stats.receivedEmpty == 4);
  trace.frame(position, 5, false);
  trace.wrotePcm(100);
  show(trace, 100, "", "", 5);
  assert(trace.diagnostics().mapped == 1 && trace.diagnostics().applied == 0);
  show(trace, 101, "Song", "Artist", 5);
  stats = trace.diagnostics();
  assert(stats.applied == 1 && stats.appliedHttp == 10 && stats.outputState == (5u << 3));

  feed(trace, position, wire("ffff", "", ""), 4, "ffff");
  trace.resetSession(); // A cue discarded at the boundary is never applied.
  trace.open(4, 11);
  assert(trace.diagnostics().discarded == 1 && trace.diagnostics().receivedEmpty == 4);
  feed(trace, position, wire("gggg", "Song", "Artist"), 1, "gggg");
  trace.frame(position, 9, false);
  trace.wrotePcm(200);
  show(trace, 201, "Song", "Artist", 9);
  stats = trace.diagnostics();
  assert(stats.received == 5 && stats.queued == 3 && stats.applied == 2);
  assert(stats.appliedHttp == 11 && stats.outputState == (9u << 3));
  feed(trace, position, wire("hhhh", "", ""), 2, "hhhh");
  assert(trace.diagnostics().receivedEmpty == 3);
  trace.frame(position, 9, false);
  trace.wrotePcm(300);
  show(trace, 300, "Song", "Artist", 9);
  show(trace, 301, "", "", 9);
  stats = trace.diagnostics();
  assert(stats.applied == 3 && stats.outputState == ((9u << 3) | 3u));
}
