#pragma once
// Rows from the exports companies hand over (accounting, expenses, sign-in logs): CSV with a header
// row, or JSON lines; columns found by any of their usual names, compared lower-cased with spaces and
// dashes as underscores ("Invoice Number" is invoice_number). Used by optum ledger and optum discover.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <initializer_list>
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

inline std::vector<std::string> csv_row(const std::string& line) {
  std::vector<std::string> out;
  std::string cur;
  bool q = false;
  for (std::size_t i = 0; i < line.size(); ++i) {
    const char c = line[i];
    if (q) {
      if (c == '"' && i + 1 < line.size() && line[i + 1] == '"') cur += '"', ++i;
      else if (c == '"') q = false;
      else cur += c;
    } else if (c == '"') {
      q = true;
    } else if (c == ',') {
      out.push_back(cur), cur.clear();
    } else if (c != '\r') {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}

// Every row of a file (.csv: a header row; else JSON lines), each as a JSON object. Lines that aren't
// one are counted in `skipped`.
inline std::vector<nlohmann::json> read_rows(const std::filesystem::path& f, std::size_t* skipped = nullptr) {
  std::ifstream in(f);
  if (!in) throw IrError(f.string() + ": cannot open");
  std::vector<nlohmann::json> rows;
  std::string line;
  std::vector<std::string> header;
  const bool csv = f.extension() == ".csv";
  while (std::getline(in, line)) {
    if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
    if (csv) {
      auto cells = csv_row(line);
      if (header.empty()) {
        header = cells;
        continue;
      }
      nlohmann::json r = nlohmann::json::object();
      for (std::size_t i = 0; i < header.size() && i < cells.size(); ++i) r[header[i]] = cells[i];
      rows.push_back(std::move(r));
    } else {
      nlohmann::json r = nlohmann::json::parse(line, nullptr, false);
      if (r.is_object()) rows.push_back(std::move(r));
      else if (skipped) ++*skipped;
    }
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
