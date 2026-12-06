#pragma once
// The person's own currency, from the computer's region: what prices default to when a statement doesn't say.

#include <string>

namespace optum {

// The currency of a region (ISO 3166 two letters, e.g. "US") as ISO 4217 ("USD"); "" when it isn't known.
std::string currency_of_region(const std::string& region);

// The region in a locale name: "en_US.UTF-8" and "en-US" give "US"; "C", "POSIX" and "" give "".
std::string region_of_locale(const std::string& locale);

// This computer's currency: on Windows, the person's own setting; elsewhere, from LC_ALL, LC_MONETARY or LANG
// (the first that's set). "" when it can't tell.
std::string local_currency();

}  // namespace optum
