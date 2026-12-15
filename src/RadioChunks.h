#ifndef AWC_RADIO_CHUNKS_H_INCLUDED
#define AWC_RADIO_CHUNKS_H_INCLUDED
#include <stdint.h>
#include <stddef.h>

// Single owner: awc-http. Never read past a payload boundary or wait for
// another byte. One call to available() processes at most 64 framing bytes.
class RadioChunks {
 public:
  enum class Phase : uint8_t { Plain, Size, Body, Delimiter, Trailer, Done, Bad };
  void reset(bool chunked) {
    state = chunked ? State::Size : State::Plain;
    left = framing = line = trailers = raw = 0;
  }
  bool terminal() const { return state == State::Done || state == State::Bad; }
  Phase phase() const {
    switch (state) {
      case State::Plain: return Phase::Plain;
      case State::Body: return Phase::Body;
      case State::BodyCR: case State::BodyLF: return Phase::Delimiter;
      case State::Trailer: case State::Field: case State::FieldValue:
      case State::FieldLF: case State::EndLF: return Phase::Trailer;
      case State::Done: return Phase::Done;
      case State::Bad: return Phase::Bad;
      default: return Phase::Size;
    }
  }
  uint32_t remaining() const { return state == State::Body ? left : 0; }
  uint32_t framingBytes() const { return framing; }
  unsigned pending() const { return raw; }

  template<class Socket>
  int available(Socket& socket) {
    if (terminal()) return 0;
    const int n = socket.available();
    raw = n > 0 ? unsigned(n) : 0;
    for (unsigned budget = 64; raw && budget && state != State::Body; --budget) {
      const int c = socket.read();
      if (c < 0) return 0;
      --raw;
      ++framing;
      consume(uint8_t(c));
      if (terminal()) return 0;
    }
    if (state != State::Body) return 0;
    return int(raw < left ? raw : left);
  }

  template<class Socket>
  int read(Socket& socket, uint8_t* out, size_t count) {
    if (!count || state != State::Body) return 0;
    if (count > left) count = left;
    if (count > raw) count = raw;
    if (!count) return 0;
    const int n = socket.read(out, count);
    if (n <= 0) return 0;
    raw -= unsigned(n);
    left -= unsigned(n);
    if (!left) state = State::BodyCR;
    return n;  // Publish now, process the delimiter on the next poll.
  }

 private:
  enum class State : uint8_t {
    Plain, Size, Digits, BeforeSemi, ExtStart, Name, AfterName, Value,
    Token, Quoted, Escape, AfterValue, SizeLF, Body, BodyCR, BodyLF,
    Trailer, Field, FieldValue, FieldLF, EndLF, Done, Bad
  };
  State state = State::Plain;
  uint32_t left = 0, framing = 0;
  unsigned raw = 0;
  uint16_t line = 0, trailers = 0;

  static bool space(uint8_t c) { return c == ' ' || c == '\t'; }
  static bool visible(uint8_t c) { return c == '\t' || (c >= 32 && c != 127); }
  static int hex(uint8_t c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  }
  static bool token(uint8_t c) {
    if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
        (c >= 'A' && c <= 'Z')) return true;
    switch (c) {
      case '!': case '#': case '$': case '%': case '&': case 39: case '*':
      case '+': case '-': case '.': case '^': case '_': case 96: case '|':
      case '~': return true;
      default: return false;
    }
  }

  void consume(uint8_t c) {
    // Bound header work even if a peer never terminates its extensions.
    if (++line > 1024 || (phase() == Phase::Trailer && ++trailers > 4096)) {
      state = State::Bad;
      return;
    }
    switch (state) {
      case State::Size: case State::Digits: {
        const int digit = hex(c);
        if (digit >= 0) {
          if (left > (UINT32_MAX >> 4)) break;
          left = (left << 4) | unsigned(digit);
          state = State::Digits;
          return;
        }
        if (state == State::Size) break;
        if (c == '\r') state = State::SizeLF;
        else if (c == ';') state = State::ExtStart;
        else if (space(c)) state = State::BeforeSemi;
        else break;
        return;
      }
      case State::BeforeSemi:
        if (space(c)) return;
        if (c != ';') break;
        state = State::ExtStart;
        return;
      case State::ExtStart:
        if (space(c)) return;
        if (!token(c)) break;
        state = State::Name;
        return;
      case State::Name: case State::AfterName:
        if (state == State::Name && token(c)) return;
        if (space(c)) state = State::AfterName;
        else if (c == '=') state = State::Value;
        else if (c == ';') state = State::ExtStart;
        else if (c == '\r' && state == State::Name) state = State::SizeLF;
        else break;
        return;
      case State::Value:
        if (space(c)) return;
        if (c == '"') state = State::Quoted;
        else if (token(c)) state = State::Token;
        else break;
        return;
      case State::Quoted:
        if (c == '"') state = State::AfterValue;
        else if (c == '\\') state = State::Escape;
        else if (!visible(c)) break;
        return;
      case State::Escape:
        if (!visible(c)) break;
        state = State::Quoted;
        return;
      case State::Token: case State::AfterValue:
        if (state == State::Token && token(c)) return;
        if (c == '\r') state = State::SizeLF;
        else if (space(c)) state = State::BeforeSemi;
        else if (c == ';') state = State::ExtStart;
        else break;
        return;
      case State::SizeLF:
        if (c != '\n') break;
        state = left ? State::Body : State::Trailer;
        line = 0;
        return;
      case State::BodyCR:
        if (c != '\r') break;
        state = State::BodyLF;
        return;
      case State::BodyLF:
        if (c != '\n') break;
        line = 0;
        state = State::Size;
        return;
      case State::Trailer:
        if (c == '\r') state = State::EndLF;
        else if (token(c)) state = State::Field;
        else break;
        return;
      case State::Field:
        if (token(c)) return;
        if (c != ':') break;
        state = State::FieldValue;
        return;
      case State::FieldValue:
        if (c == '\r') state = State::FieldLF;
        else if (!visible(c)) break;
        return;
      case State::FieldLF:
        if (c != '\n') break;
        line = 0;
        state = State::Trailer;
        return;
      case State::EndLF:
        if (c != '\n') break;
        state = State::Done;
        return;
      default: break;
    }
    state = State::Bad;
  }
};

#endif  // AWC_RADIO_CHUNKS_H_INCLUDED
