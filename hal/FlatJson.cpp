#include "FlatJson.h"

#include <limits>

namespace reversecam {
namespace {

class Parser {
  public:
    explicit Parser(std::string_view t) : t_(t) {}

    std::optional<FlatJson> run() {
        FlatJson out;
        ws();
        if (!eat('{')) return std::nullopt;
        ws();
        if (eat('}')) return finish(out);
        for (;;) {
            ws();
            std::string key;
            if (!string(key)) return std::nullopt;
            ws();
            if (!eat(':')) return std::nullopt;
            ws();
            JsonValue v;
            if (!value(v)) return std::nullopt;
            if (!out.emplace(std::move(key), std::move(v)).second) return std::nullopt;  // duplicate key
            ws();
            if (eat(',')) continue;
            if (eat('}')) return finish(out);
            return std::nullopt;
        }
    }

  private:
    std::optional<FlatJson> finish(FlatJson& out) {
        ws();
        if (p_ != t_.size()) return std::nullopt;
        return std::move(out);
    }
    void ws() {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\t' || t_[p_] == '\n' || t_[p_] == '\r')) ++p_;
    }
    bool eat(char c) {
        if (p_ < t_.size() && t_[p_] == c) {
            ++p_;
            return true;
        }
        return false;
    }
    bool lit(std::string_view w) {
        if (t_.substr(p_, w.size()) != w) return false;
        p_ += w.size();
        return true;
    }
    bool string(std::string& out) {
        if (!eat('"')) return false;
        while (p_ < t_.size()) {
            const char c = t_[p_++];
            if (c == '"') return true;
            if (static_cast<unsigned char>(c) < 0x20) return false;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (p_ >= t_.size()) return false;
            const char e = t_[p_++];
            switch (e) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'n': out.push_back('\n'); break;
                case 't': out.push_back('\t'); break;
                default: return false;  // \uXXXX and the rest are not needed by any §8 file
            }
        }
        return false;
    }
    bool value(JsonValue& v) {
        if (p_ >= t_.size()) return false;
        const char c = t_[p_];
        if (c == '"') {
            v.kind = JsonValue::Kind::STRING;
            return string(v.str);
        }
        if (lit("true")) {
            v.kind = JsonValue::Kind::BOOL;
            v.b = true;
            return true;
        }
        if (lit("false")) {
            v.kind = JsonValue::Kind::BOOL;
            v.b = false;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return integer(v);
        return false;  // null, arrays, objects, floats are rejected
    }
    bool integer(JsonValue& v) {
        bool neg = eat('-');
        const size_t start = p_;
        uint64_t acc = 0;
        while (p_ < t_.size() && t_[p_] >= '0' && t_[p_] <= '9') {
            const uint64_t d = static_cast<uint64_t>(t_[p_] - '0');
            if (acc > (static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) - d) / 10) return false;
            acc = acc * 10 + d;
            ++p_;
        }
        const size_t n = p_ - start;
        if (n == 0) return false;
        if (n > 1 && t_[start] == '0') return false;  // no leading zeros
        if (p_ < t_.size() && (t_[p_] == '.' || t_[p_] == 'e' || t_[p_] == 'E')) return false;
        v.kind = JsonValue::Kind::INT;
        v.i = neg ? -static_cast<int64_t>(acc) : static_cast<int64_t>(acc);
        return true;
    }

    std::string_view t_;
    size_t p_ = 0;
};

}  // namespace

std::optional<FlatJson> parseFlatJson(std::string_view text) {
    if (text.size() > kMaxJsonBytes) return std::nullopt;
    return Parser(text).run();
}

std::string jsonQuote(std::string_view s) {
    std::string out = "\"";
    for (const char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\t': out += "\\t"; break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
                // other control characters are dropped: no §8 value may contain them
        }
    }
    out += '"';
    return out;
}

}  // namespace reversecam
