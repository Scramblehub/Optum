#include <catch2/catch_test_macros.hpp>

#include "optum/locale.hpp"

using namespace optum;

TEST_CASE("locale: the region in a locale name") {
  CHECK(region_of_locale("en_US.UTF-8") == "US");
  CHECK(region_of_locale("en-GB") == "GB");
  CHECK(region_of_locale("de_DE@euro") == "DE");
  CHECK(region_of_locale("pt_br") == "BR");
  CHECK(region_of_locale("C") == "");
  CHECK(region_of_locale("POSIX") == "");
  CHECK(region_of_locale("C.UTF-8") == "");
  CHECK(region_of_locale("") == "");
  CHECK(region_of_locale("zh_Hans_CN") == "");  // a script, not a region: not guessed
}

TEST_CASE("locale: a region's currency") {
  CHECK(currency_of_region("US") == "USD");
  CHECK(currency_of_region("GB") == "GBP");
  CHECK(currency_of_region("DE") == "EUR");
  CHECK(currency_of_region("IE") == "EUR");
  CHECK(currency_of_region("CH") == "CHF");
  CHECK(currency_of_region("JP") == "JPY");
  CHECK(currency_of_region("XX") == "");
  CHECK(currency_of_region("") == "");
}
