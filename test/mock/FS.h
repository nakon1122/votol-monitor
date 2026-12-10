#include <cstdarg>
#pragma once
#include "Arduino.h"
#include <map>
#include <memory>
#include <vector>
#define FILE_READ "r"
#define FILE_WRITE "w"
#define FILE_APPEND "a"
namespace fs {
struct Store { std::map<std::string, std::string> files; };
class File {
 public:
  Store *st = nullptr; std::string path, name_; size_t pos = 0; bool dir = false, wr = false; std::vector<std::string> list; size_t li = 0;
  explicit operator bool() const { return st != nullptr; }
  std::string &data() { return st->files[path]; }
  size_t size() { return data().size(); }
  bool seek(size_t p) { pos = p; return true; }
  int available() { return dir ? 0 : (int)(data().size() - pos); }
  String readString() { std::string r = data().substr(pos); pos = data().size(); return String(r); }
  int read() { return pos < data().size() ? (uint8_t)data()[pos++] : -1; }
  size_t read(uint8_t *b, size_t n) { size_t k = 0; while (k < n && pos < data().size()) b[k++] = data()[pos++]; return k; }
  size_t readBytesUntil(char t, char *b, size_t n) { size_t k = 0; while (pos < data().size()) { char c = data()[pos++]; if (c == t) break; if (k < n) b[k++] = c; } return k; }
  size_t print(const String &x) { data() += x.s; return x.length(); }
  size_t print(const char *x) { data() += x; return strlen(x); }
  size_t print(char c) { data() += c; return 1; }
  size_t printf(const char *f, ...) { char b[256]; va_list ap; va_start(ap, f); int n = vsnprintf(b, sizeof b, f, ap); va_end(ap); data() += b; return n; }
  String readStringUntil(char c) { auto &d = data(); size_t e = d.find(c, pos); std::string r = d.substr(pos, e == std::string::npos ? std::string::npos : e - pos); pos = e == std::string::npos ? d.size() : e + 1; return String(r); }
  size_t write(const uint8_t *b, size_t n) { data().append((const char *)b, n); return n; }
  const char *name() { return name_.c_str(); }
  time_t getLastWrite() { return 0; }
  void close() { st = nullptr; }
  File openNextFile();
};
class FS {
 public:
  Store st;
  File open(const String &p, const char *mode = FILE_READ) {
    File f; std::string path = p.s;
    bool isDir = false;
    for (auto &kv : st.files) if (kv.first.rfind(path + "/", 0) == 0) isDir = true;
    if (isDir || path == "/log") {
      f.st = &st; f.dir = true; f.path = path;
      for (auto &kv : st.files) if (kv.first.rfind(path + "/", 0) == 0) f.list.push_back(kv.first);
      return f;
    }
    if (mode[0] == 'r' && !st.files.count(path)) return f;
    if (mode[0] == 'w') st.files[path] = "";
    if (mode[0] == 'a') st.files[path];
    f.st = &st; f.path = path; f.wr = mode[0] != 'r';
    return f;
  }
  File open(const char *p, const char *mode = FILE_READ) { return open(String(p), mode); }
  bool exists(const String &p) { if (p.s == "/log" || p.s == "/bk") return true; return st.files.count(p.s) > 0; }
  bool exists(const char *p) { return exists(String(p)); }
  bool remove(const String &p) { return st.files.erase(p.s) > 0; }
  bool remove(const char *p) { return remove(String(p)); }
  bool rename(const String &a, const String &b) { if (!st.files.count(a.s)) return false; st.files[b.s] = st.files[a.s]; st.files.erase(a.s); return true; }
  bool mkdir(const char *) { return true; }
  size_t totalBytes() { return 1 << 22; }
  size_t usedBytes() { size_t n = 0; for (auto &kv : st.files) n += kv.second.size(); return n; }
  bool begin(bool = false) { return true; }
};
inline File File::openNextFile() { File f; if (li >= list.size()) return f; f.st = st; f.path = list[li++]; f.name_ = f.path.substr(f.path.rfind('/') + 1); return f; }
}  // namespace fs
using fs::File;
