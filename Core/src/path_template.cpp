// Templating a recorded path: ids out, names kept (path_template.hpp).
#include "path_template.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>

namespace optum {
namespace {
bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }
bool is_alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

}  // namespace

// An id-like path segment: digits, a uuid, a long hex id, or a Stripe-style prefix_id.
bool id_segment(std::string_view s) {
  if (s.empty()) return false;
  if (std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; })) return true;
  if (s.size() >= 36 && s[8] == '-' && std::all_of(s.begin(), s.begin() + 8, is_hex) &&
      std::all_of(s.begin() + 9, s.end(), [](char c) { return is_hex(c) || c == '-'; })) {
    return true;
  }
  if (s.size() >= 24 && std::all_of(s.begin(), s.end(), is_hex)) return true;
  const auto us = s.find('_');
  if (us >= 2 && us <= 4 && us != std::string_view::npos && s.size() - us - 1 >= 8 &&
      std::all_of(s.begin(), s.begin() + static_cast<std::ptrdiff_t>(us), [](char c) { return c >= 'a' && c <= 'z'; }) &&
      std::all_of(s.begin() + static_cast<std::ptrdiff_t>(us) + 1, s.end(), is_alnum)) {
    return true;
  }
  // A generated token (a spreadsheet's document id, an Airtable-style table id): 12 or more letters
  // and digits, with the digits in two or more separate runs. Names a person gives ("orders2024",
  // "VIPs", "v3") have none or one run, so they stay.
  if (s.size() >= 12 && std::all_of(s.begin(), s.end(), is_alnum)) {
    int runs = 0, letters = 0;
    bool in_digits = false;
    for (char c : s) {
      const bool d = c >= '0' && c <= '9';
      if (d && !in_digits) ++runs;
      if (!d) ++letters;
      in_digits = d;
    }
    if (runs >= 2 && letters >= 2) return true;
  }
  return false;
}

// Business-style ids (SO00012, INV-2026-0001) have no shape of their own: they're told by
// cardinality, learned from the recordings (learn_id_parents): a place in a path, under one parent,
// where many distinct values with a digit appear. The parents found, as template_path writes them
// ("/orders/"); a segment under one is an id when it has a digit (a word beside the ids, /orders/count,
// has none).
std::set<std::string>& id_parents() {
  static std::set<std::string> parents;
  return parents;
}

bool business_id_candidate(std::string_view s) {
  if (s.size() < 3 || s.size() > 64) return false;
  bool digit = false;
  for (char c : s) {
    if (c >= '0' && c <= '9') digit = true;
    else if (!is_alnum(c) && c != '-' && c != '_' && c != '.') return false;
  }
  return digit;
}

std::string template_path(std::string_view path) {
  std::string out;
  std::size_t start = 0;
  while (true) {
    const auto end = path.find('/', start);
    const std::string_view seg = path.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
    // An id with a format extension (Shopify's /orders/1.json): the id is templated, the extension kept.
    std::string_view base = seg, ext;
    for (std::string_view e : {".json", ".xml"})
      if (seg.size() > e.size() && seg.substr(seg.size() - e.size()) == e) {
        base = seg.substr(0, seg.size() - e.size());
        ext = e;
      }
    const bool learned = !id_parents().empty() && id_parents().count(out) && business_id_candidate(base);
    out += id_segment(base) || learned ? "{}" + std::string(ext) : std::string(seg);
    if (end == std::string_view::npos) break;
    out += '/';
    start = end + 1;
  }
  return out;
}

}  // namespace optum
