// Strict parser for the flat JSON objects of §8 (reversecam.json, settings.json): one object, string keys,
// values string / integer / true / false only, no nesting, no duplicate keys, at most 4 KiB.
#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace reversecam {

struct JsonValue {
    enum class Kind { STRING, INT, BOOL };
    Kind kind = Kind::INT;
    std::string str;
    int64_t i = 0;
    bool b = false;
};

using FlatJson = std::map<std::string, JsonValue>;

constexpr size_t kMaxJsonBytes = 4096;

// nullopt on any syntax error, unsupported value, duplicate key or oversize input.
std::optional<FlatJson> parseFlatJson(std::string_view text);

// Escapes `"`, `\` and control characters for writing.
std::string jsonQuote(std::string_view s);

}  // namespace reversecam
