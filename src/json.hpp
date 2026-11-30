#pragma once
// Small, bounded JSON codec for the local API. No third-party dependency.
#include <charconv>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace fd {
struct Json {
    using Object = std::map<std::string, Json>;
    using Array = std::vector<Json>;
    std::variant<std::nullptr_t, bool, int64_t, std::string, Object, Array> value{nullptr};
    Json() = default;
    Json(std::nullptr_t) {}
    Json(bool v) : value(v) {}
    Json(int v) : value(int64_t(v)) {}
    Json(int64_t v) : value(v) {}
    Json(const char* v) : value(std::string(v)) {}
    Json(std::string v) : value(std::move(v)) {}
    Json(Object v) : value(std::move(v)) {}
    Json(Array v) : value(std::move(v)) {}
    static Json object(std::initializer_list<Object::value_type> values) { return Object(values); }
    bool is_object() const { return std::holds_alternative<Object>(value); }
    bool is_int() const { return std::holds_alternative<int64_t>(value); }
    bool is_string() const { return std::holds_alternative<std::string>(value); }
    const Json& at(const std::string& key) const {
        if (!is_object()) throw std::runtime_error("Expected a JSON object");
        auto& o = std::get<Object>(value);
        auto it = o.find(key);
        if (it == o.end()) throw std::runtime_error("Missing field: " + key);
        return it->second;
    }
    std::string str() const {
        if (!is_string()) throw std::runtime_error("Expected a string");
        return std::get<std::string>(value);
    }
    int64_t integer() const {
        if (!is_int()) throw std::runtime_error("Expected an integer");
        return std::get<int64_t>(value);
    }
    static std::string quote(std::string_view text) {
        std::string out = "\"";
        constexpr char hex[] = "0123456789abcdef";
        for (unsigned char c : text) {
            switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
                else out += char(c);
            }
        }
        return out + '"';
    }
    std::string dump() const {
        if (std::holds_alternative<std::nullptr_t>(value)) return "null";
        if (auto p = std::get_if<bool>(&value)) return *p ? "true" : "false";
        if (auto p = std::get_if<int64_t>(&value)) return std::to_string(*p);
        if (auto p = std::get_if<std::string>(&value)) return quote(*p);
        std::string out;
        if (auto p = std::get_if<Object>(&value)) {
            out = "{";
            for (auto& [key, item] : *p) { if (out.size() > 1) out += ','; out += quote(key) + ':' + item.dump(); }
            return out + '}';
        }
        out = "[";
        for (auto& item : std::get<Array>(value)) { if (out.size() > 1) out += ','; out += item.dump(); }
        return out + ']';
    }
    static Json parse(std::string_view text);
};

class JsonParser {
    std::string_view s;
    size_t pos = 0;
    void ws() { while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\n' || s[pos] == '\r' || s[pos] == '\t')) ++pos; }
    char take() { if (pos == s.size()) throw std::runtime_error("Unexpected JSON end"); return s[pos++]; }
    void expect(char c) { if (take() != c) throw std::runtime_error("Invalid JSON syntax"); }
    uint32_t hex4() {
        uint32_t n = 0;
        for (int i = 0; i < 4; ++i) {
            char c = take();
            int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (v < 0) throw std::runtime_error("Invalid Unicode escape");
            n = n * 16 + v;
        }
        return n;
    }
    static void utf8(std::string& out, uint32_t c) {
        if (c < 128) out += char(c);
        else if (c < 2048) { out += char(192 | c >> 6); out += char(128 | (c & 63)); }
        else if (c < 65536) { out += char(224 | c >> 12); out += char(128 | ((c >> 6) & 63)); out += char(128 | (c & 63)); }
        else { out += char(240 | c >> 18); out += char(128 | ((c >> 12) & 63)); out += char(128 | ((c >> 6) & 63)); out += char(128 | (c & 63)); }
    }
    std::string string() {
        expect('"'); std::string out;
        while (true) {
            unsigned char c = take();
            if (c == '"') return out;
            if (c < 32) throw std::runtime_error("Control character in JSON");
            if (c != '\\') { out += char(c); continue; }
            switch (take()) {
            case '"': out += '"'; break; case '\\': out += '\\'; break; case '/': out += '/'; break;
            case 'b': out += '\b'; break; case 'f': out += '\f'; break; case 'n': out += '\n'; break;
            case 'r': out += '\r'; break; case 't': out += '\t'; break;
            case 'u': {
                uint32_t cp = hex4();
                if (cp >= 0xd800 && cp <= 0xdbff) {
                    expect('\\'); expect('u'); uint32_t lo = hex4();
                    if (lo < 0xdc00 || lo > 0xdfff) throw std::runtime_error("Invalid Unicode surrogate");
                    cp = 0x10000 + ((cp - 0xd800) << 10) + lo - 0xdc00;
                } else if (cp >= 0xdc00 && cp <= 0xdfff) throw std::runtime_error("Unpaired Unicode surrogate");
                utf8(out, cp); break;
            }
            default: throw std::runtime_error("Invalid JSON escape");
            }
        }
    }
    Json item(int depth) {
        if (depth > 24) throw std::runtime_error("JSON nesting limit exceeded");
        ws(); if (pos == s.size()) throw std::runtime_error("Empty JSON");
        char c = s[pos];
        if (c == '"') return string();
        if (c == '{') {
            ++pos; ws(); Json::Object out;
            if (pos < s.size() && s[pos] == '}') { ++pos; return out; }
            while (true) {
                ws(); auto key = string(); ws(); expect(':'); auto val = item(depth + 1);
                if (!out.emplace(key, std::move(val)).second) throw std::runtime_error("Duplicate JSON key");
                ws(); char sep = take(); if (sep == '}') break; if (sep != ',') throw std::runtime_error("Invalid JSON object");
            }
            return out;
        }
        if (c == '[') {
            ++pos; ws(); Json::Array out;
            if (pos < s.size() && s[pos] == ']') { ++pos; return out; }
            while (true) {
                out.push_back(item(depth + 1)); ws(); char sep = take();
                if (sep == ']') break; if (sep != ',') throw std::runtime_error("Invalid JSON array");
            }
            return out;
        }
        for (auto literal : {std::string_view("true"), std::string_view("false"), std::string_view("null")}) {
            if (s.substr(pos, literal.size()) == literal) { pos += literal.size(); if (literal == "null") return {}; return literal == "true"; }
        }
        size_t start = pos;
        if (s[pos] == '-') ++pos;
        if (pos == s.size() || s[pos] < '0' || s[pos] > '9') throw std::runtime_error("Invalid JSON number");
        if (s[pos] == '0') ++pos; else while (pos < s.size() && s[pos] >= '0' && s[pos] <= '9') ++pos;
        int64_t number{};
        auto r = std::from_chars(s.data() + start, s.data() + pos, number);
        if (r.ec != std::errc{}) throw std::runtime_error("JSON integer out of range");
        return number;
    }
public:
    explicit JsonParser(std::string_view text) : s(text) {}
    Json run() { Json out = item(0); ws(); if (pos != s.size()) throw std::runtime_error("Trailing JSON content"); return out; }
};
inline Json Json::parse(std::string_view text) { return JsonParser(text).run(); }
}
