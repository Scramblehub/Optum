#pragma once
// Small text and JSON helpers used across Optum's sources: one copy of each, instead of one per file.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace optum {

// The file's bytes. If it can't be opened, returns "" and sets *ok = false, so a caller can report it.
inline std::string read_text(const std::filesystem::path& p, bool* ok = nullptr) {
  std::ifstream in(p, std::ios::binary);
  if (ok) *ok = static_cast<bool>(in);
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// The parts with sep between them.
inline std::string join(const std::vector<std::string>& parts, const std::string& sep) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? sep : "") + parts[i];
  return out;
}

// Without spaces, tabs and line ends at either end.
inline std::string trim(const std::string& s) {
  const auto a = s.find_first_not_of(" \t\r\n");
  if (a == std::string::npos) return "";
  return s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
}

// ASCII lower case.
inline std::string lower(std::string s) {
  for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

// An amount rounded to the cent.
inline double money(double v) { return std::round(v * 100.0) / 100.0; }

// A time as text (strftime's format), in UTC or, with local, the computer's own time zone.
inline std::string time_text(std::time_t t, const char* fmt, bool local = false) {
  std::tm tm{};
#ifdef _WIN32
  local ? localtime_s(&tm, &t) : gmtime_s(&tm, &t);
#else
  local ? localtime_r(&t, &tm) : gmtime_r(&t, &tm);
#endif
  char buf[64];
  std::strftime(buf, sizeof buf, fmt, &tm);
  return buf;
}

// Now, in UTC: 2026-12-05T21:04:00Z.
inline std::string now_utc() { return time_text(std::time(nullptr), "%Y-%m-%dT%H:%M:%SZ"); }

// A JSON object's member, or null when it isn't an object or hasn't the key (json or ordered_json).
template <class J>
const J& member(const J& j, const char* k) {
  static const J null_value;
  if (!j.is_object()) return null_value;
  const auto it = j.find(k);
  return it == j.end() ? null_value : *it;
}

// A member's text, or "" when it's missing or not a string.
template <class J>
std::string str(const J& j, const char* k) {
  const J& v = member(j, k);
  return v.is_string() ? v.template get<std::string>() : std::string();
}

}  // namespace optum
