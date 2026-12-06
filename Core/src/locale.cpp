#include "optum/locale.hpp"

#include <cctype>
#include <cstdlib>
#include <map>

#ifdef _WIN32
#include <windows.h>
#endif

namespace optum {

std::string currency_of_region(const std::string& region) {
  static const std::map<std::string, std::string> by_region = {
      {"US", "USD"}, {"GB", "GBP"}, {"CA", "CAD"}, {"AU", "AUD"}, {"NZ", "NZD"}, {"IE", "EUR"}, {"IN", "INR"}, {"JP", "JPY"}, {"CN", "CNY"},
      {"HK", "HKD"}, {"SG", "SGD"}, {"CH", "CHF"}, {"LI", "CHF"}, {"SE", "SEK"}, {"NO", "NOK"}, {"DK", "DKK"}, {"IS", "ISK"}, {"PL", "PLN"},
      {"CZ", "CZK"}, {"HU", "HUF"}, {"RO", "RON"}, {"BG", "BGN"}, {"RS", "RSD"}, {"UA", "UAH"}, {"TR", "TRY"}, {"IL", "ILS"}, {"AE", "AED"},
      {"SA", "SAR"}, {"QA", "QAR"}, {"EG", "EGP"}, {"ZA", "ZAR"}, {"NG", "NGN"}, {"KE", "KES"}, {"GH", "GHS"}, {"MA", "MAD"}, {"BR", "BRL"},
      {"MX", "MXN"}, {"AR", "ARS"}, {"CL", "CLP"}, {"CO", "COP"}, {"PE", "PEN"}, {"KR", "KRW"}, {"TW", "TWD"}, {"PH", "PHP"}, {"ID", "IDR"},
      {"MY", "MYR"}, {"TH", "THB"}, {"VN", "VND"}, {"PK", "PKR"}, {"BD", "BDT"}, {"LK", "LKR"},
      // The euro area.
      {"AT", "EUR"}, {"BE", "EUR"}, {"HR", "EUR"}, {"CY", "EUR"}, {"EE", "EUR"}, {"FI", "EUR"}, {"FR", "EUR"}, {"DE", "EUR"}, {"GR", "EUR"},
      {"IT", "EUR"}, {"LV", "EUR"}, {"LT", "EUR"}, {"LU", "EUR"}, {"MT", "EUR"}, {"NL", "EUR"}, {"PT", "EUR"}, {"SK", "EUR"}, {"SI", "EUR"},
      {"ES", "EUR"}};
  const auto it = by_region.find(region);
  return it == by_region.end() ? "" : it->second;
}

std::string region_of_locale(const std::string& locale) {
  const auto sep = locale.find_first_of("_-");
  if (sep == std::string::npos) return "";
  std::string r;
  for (std::size_t i = sep + 1; i < locale.size() && std::isalpha(static_cast<unsigned char>(locale[i])); ++i)
    r += static_cast<char>(std::toupper(static_cast<unsigned char>(locale[i])));
  return r.size() == 2 ? r : "";
}

std::string local_currency() {
#ifdef _WIN32
  wchar_t buf[9] = {};
  if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SINTLSYMBOL, buf, 9) > 1) {
    std::string out;
    for (const wchar_t* p = buf; *p; ++p)
      if (*p < 128 && std::isalpha(static_cast<int>(*p))) out += static_cast<char>(*p);
    if (out.size() == 3) return out;
  }
  return "";
#else
  for (const char* var : {"LC_ALL", "LC_MONETARY", "LANG"}) {
    const char* v = std::getenv(var);
    if (v && *v) return currency_of_region(region_of_locale(v));
  }
  return "";
#endif
}

}  // namespace optum
