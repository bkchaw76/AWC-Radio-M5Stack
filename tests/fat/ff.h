#pragma once
#include <map>
#include <string>
#include <vector>
#include <cassert>
using UINT = unsigned;
enum FRESULT { FR_OK, FR_NO_FILE, FR_ERR };
enum { FA_READ = 1, FA_WRITE = 2, FA_CREATE_ALWAYS = 8, AM_DIR = 16 };
using Data = std::vector<uint8_t>;
using Files = std::map<std::string, Data>;
static Files files;
static unsigned opens, closes, shortWrite;
static bool active;
extern "C" int awcArtSD(bool on) { assert(active != on); active = on; return 1; }
static uint32_t micros() { return 1; }
struct FIL { Data* data; size_t pos; };
struct FF_DIR { Files::iterator it; };
struct FILINFO { char fname[256]; unsigned fsize, fdate, ftime, fattrib; };
static FRESULT f_open(FIL* f, const char* p, int flags) {
  assert(active);
  if (flags == FA_READ && !files.count(p)) return FR_NO_FILE;
  if (flags & FA_CREATE_ALWAYS) files[p].clear();
  *f = FIL{&files[p], 0};
  ++opens;
  return FR_OK;
}
static size_t f_size(FIL* f) { return f->data->size(); }
static FRESULT f_read(FIL* f, void* data, UINT len, UINT* n) {
  assert(active && len <= 4096 && f->pos + len <= f_size(f));
  memcpy(data, f->data->data() + f->pos, len);
  f->pos += len;
  *n = len;
  return FR_OK;
}
static FRESULT f_write(FIL* f, const void* data, UINT len, UINT* n) {
  assert(active && len <= 4096);
  const auto p = static_cast<const uint8_t*>(data);
  *n = shortWrite ? len - 1 : len;
  f->data->insert(f->data->end(), p, p + *n);
  return FR_OK;
}
static FRESULT f_close(FIL* f) {
  assert(active && f->data);
  f->data = nullptr;
  ++closes;
  return FR_OK;
}
static FRESULT f_opendir(FF_DIR* d, const char* p) {
  assert(active && std::string(p) == "1:/station-logos");
  d->it = files.begin();
  return FR_OK;
}
static FRESULT f_closedir(FF_DIR*) { return FR_OK; }
static FRESULT f_readdir(FF_DIR* d, FILINFO* i) {
  if (d->it == files.end()) { i->fname[0] = 0; return FR_OK; }
  strcpy(i->fname, d->it->first.substr(17).c_str());
  i->fsize = d->it->second.size();
  ++d->it;
  return FR_OK;
}
static FRESULT f_unlink(const char* p) { return files.erase(p) ? FR_OK : FR_ERR; }
static FRESULT f_rename(const char* a, const char* b) {
  assert(active && opens == closes && !files.count(b));
  files[b] = files.at(a);
  files.erase(a);
  return FR_OK;
}
