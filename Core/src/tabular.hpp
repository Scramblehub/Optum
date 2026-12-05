#pragma once
// Rows from the exports companies hand over (accounting, expenses, sign-in logs): CSV with a header
// row, or JSON lines; columns found by any of their usual names, compared lower-cased with spaces and
// dashes as underscores ("Invoice Number" is invoice_number). Used by optum ledger and optum discover.
// CSV as RFC 4180 has it: a quoted field may hold commas, doubled quotes and line breaks. A UTF-8 byte
// order mark (Excel's) is dropped, so it doesn't hide the first column's name.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "optum/ir.hpp"

namespace optum::tabular {

inline std::string lower(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

inline std::string column(std::string k) {
  k = lower(k);
  for (auto& c : k)
    if (c == ' ' || c == '-') c = '_';
  return k;
}

// Every CSV record of a text: fields split on commas, a quoted field running across commas and line
// breaks, "" inside one a quote. A record still inside quotes when the text ends is incomplete: counted
// in `unterminated`, not returned. Blank records are left out.
inline std::vector<std::vector<std::string>> csv_records(const std::string& text, std::size_t* unterminated = nullptr) {
  std::vector<std::vector<std::string>> out;
  std::vector<std::string> rec;
  std::string cur;
  bool q = false, any = false;  // any: the record has something in it
  auto end_record = [&] {
    rec.push_back(cur);
    cur.clear();
    if (any) out.push_back(std::move(rec));
    rec.clear();
    any = false;
  };
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (q) {
      if (c == '"' && i + 1 < text.size() && text[i + 1] == '"') cur += '"', ++i;
      else if (c == '"') q = false;
      else cur += c;
    } else if (c == '"') {
      q = any = true;
    } else if (c == ',') {
      rec.push_back(cur), cur.clear();
      any = true;
    } else if (c == '\n') {
      end_record();
    } else if (c != '\r') {
      cur += c;
      if (c != ' ' && c != '\t') any = true;
    }
  }
  if (q) {
    if (unterminated) ++*unterminated;
  } else if (any || !cur.empty()) {
    end_record();
  }
  return out;
}

// Every row of a file (.csv: a header row; else JSON lines), each as a JSON object. Lines that aren't
// one are counted in `skipped`.
inline std::vector<nlohmann::json> read_rows(const std::filesystem::path& f, std::size_t* skipped = nullptr) {
  std::ifstream in(f, std::ios::binary);
  if (!in) throw IrError(f.string() + ": cannot open");
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);  // a UTF-8 byte order mark (Excel's)
  std::vector<nlohmann::json> rows;
  if (lower(f.extension().string()) == ".csv") {  // banks often name it .CSV
    const auto records = csv_records(text, skipped);
    for (std::size_t k = 1; k < records.size(); ++k) {
      nlohmann::json r = nlohmann::json::object();
      for (std::size_t i = 0; i < records[0].size() && i < records[k].size(); ++i) r[records[0][i]] = records[k][i];
      rows.push_back(std::move(r));
    }
    return rows;
  }
  std::size_t pos = 0;
  while (pos < text.size()) {
    auto nl = text.find('\n', pos);
    if (nl == std::string::npos) nl = text.size();
    const std::string line = text.substr(pos, nl - pos);
    pos = nl + 1;
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    nlohmann::json r = nlohmann::json::parse(line, nullptr, false);
    if (r.is_object()) rows.push_back(std::move(r));
    else if (skipped) ++*skipped;
  }
  return rows;
}

// A field by any of its usual names ("" when none is there); a name with dots reaches into an object
// (Okta's "actor.alternateId").
inline std::string field(const nlohmann::json& r, std::initializer_list<const char*> names) {
  for (const char* n : names) {
    const std::string want(n);
    if (want.find('.') != std::string::npos) {
      const nlohmann::json* cur = &r;
      std::size_t start = 0;
      bool ok = true;
      while (ok && start <= want.size()) {
        const auto dot = std::min(want.find('.', start), want.size());
        const std::string part = want.substr(start, dot - start);
        const nlohmann::json* next = nullptr;
        if (cur->is_object())
          for (const auto& [k, v] : cur->items())
            if (column(k) == column(part)) next = &v;
        if (!next && cur->is_array() && !cur->empty() && (*cur)[0].is_object())  // Okta's target: a list
          for (const auto& [k, v] : (*cur)[0].items())
            if (column(k) == column(part)) next = &v;
        if (!next) ok = false;
        else cur = next;
        start = dot + 1;
      }
      if (ok && !cur->is_null()) return cur->is_string() ? cur->get<std::string>() : cur->dump();
      continue;
    }
    for (const auto& [k, v] : r.items())
      if (column(k) == want) return v.is_string() ? v.get<std::string>() : v.is_null() ? "" : v.dump();
  }
  return "";
}

}  // namespace optum::tabular
