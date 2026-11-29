#pragma once
// Minimal JSON reader shared by the network code (SomaFM channel list, Spotify Web API).
// Not a general-purpose library: no number conversion beyond what callers ask for, depth-limited.
#include <cstdlib>
#include <map>
#include <string>
#include <vector>

namespace net {

// Minimal JSON value (enough for channels.json).
struct JsonValue {
    enum Kind { Null, String, Other, Array, Object } kind = Null;
    std::string text;
    std::vector<JsonValue> items;
    std::map<std::string, JsonValue> fields;
    const JsonValue* find(const char* key) const {
        auto it = fields.find(key);
        return it == fields.end() ? nullptr : &it->second;
    }
    std::string getString(const char* key) const {
        const JsonValue* value = find(key);
        return value && value->kind == String ? value->text : std::string();
    }
    long long getInt(const char* key, long long fallback = 0) const {
        const JsonValue* value = find(key);
        return value && value->kind == Other && !value->text.empty() ? std::atoll(value->text.c_str()) : fallback;
    }
};

struct JsonParser {
    const std::string& json;
    size_t pos = 0;
    int depth = 0;
    explicit JsonParser(const std::string& text) : json(text) {}
    void skipWhitespace() { while (pos < json.size() && (unsigned char)json[pos] <= ' ') ++pos; }

    static void appendUtf8(std::string& out, unsigned codepoint) {
        if (codepoint < 0x80) {
            out += char(codepoint);
        } else if (codepoint < 0x800) {
            out += char(0xC0 | codepoint >> 6);
            out += char(0x80 | (codepoint & 63));
        } else if (codepoint < 0x10000) {
            out += char(0xE0 | codepoint >> 12);
            out += char(0x80 | ((codepoint >> 6) & 63));
            out += char(0x80 | (codepoint & 63));
        } else {
            out += char(0xF0 | codepoint >> 18);
            out += char(0x80 | ((codepoint >> 12) & 63));
            out += char(0x80 | ((codepoint >> 6) & 63));
            out += char(0x80 | (codepoint & 63));
        }
    }

    bool parseString(std::string& out) {
        if (pos >= json.size() || json[pos] != '"') return false;
        ++pos;
        while (pos < json.size() && json[pos] != '"') {
            char ch = json[pos++];
            if (ch != '\\') { out += ch; continue; }
            if (pos >= json.size()) return false;
            ch = json[pos++];
            switch (ch) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    if (pos + 4 > json.size()) return false;
                    unsigned codepoint = unsigned(strtoul(json.substr(pos, 4).c_str(), nullptr, 16));
                    pos += 4;
                    if (codepoint >= 0xD800 && codepoint < 0xDC00 && pos + 6 <= json.size() && json[pos] == '\\' &&
                        json[pos + 1] == 'u') {
                        const unsigned low = unsigned(strtoul(json.substr(pos + 2, 4).c_str(), nullptr, 16));
                        codepoint = 0x10000 + ((codepoint - 0xD800) << 10) + (low - 0xDC00);
                        pos += 6;
                    }
                    appendUtf8(out, codepoint);
                    break;
                }
                default: out += ch;
            }
        }
        if (pos >= json.size()) return false;
        ++pos;
        return true;
    }

    bool parseValue(JsonValue& result) {
        if (++depth > 32) return false;
        struct DepthGuard {
            int& depth;
            ~DepthGuard() { --depth; }
        } guard{depth};
        skipWhitespace();
        if (pos >= json.size()) return false;
        const char ch = json[pos];
        if (ch == '"') { result.kind = JsonValue::String; return parseString(result.text); }
        if (ch == '[') {
            result.kind = JsonValue::Array;
            ++pos;
            skipWhitespace();
            if (pos < json.size() && json[pos] == ']') { ++pos; return true; }
            for (;;) {
                JsonValue element;
                if (!parseValue(element)) return false;
                result.items.push_back(std::move(element));
                skipWhitespace();
                if (pos < json.size() && json[pos] == ',') { ++pos; continue; }
                if (pos < json.size() && json[pos] == ']') { ++pos; return true; }
                return false;
            }
        }
        if (ch == '{') {
            result.kind = JsonValue::Object;
            ++pos;
            skipWhitespace();
            if (pos < json.size() && json[pos] == '}') { ++pos; return true; }
            for (;;) {
                skipWhitespace();
                std::string key;
                if (!parseString(key)) return false;
                skipWhitespace();
                if (pos >= json.size() || json[pos] != ':') return false;
                ++pos;
                JsonValue fieldValue;
                if (!parseValue(fieldValue)) return false;
                result.fields[key] = std::move(fieldValue);
                skipWhitespace();
                if (pos < json.size() && json[pos] == ',') { ++pos; continue; }
                if (pos < json.size() && json[pos] == '}') { ++pos; return true; }
                return false;
            }
        }
        result.kind = JsonValue::Other;  // number / true / false / null (raw text kept in `text`)
        const size_t start = pos;
        while (pos < json.size() && json[pos] != ',' && json[pos] != '}' && json[pos] != ']' &&
               (unsigned char)json[pos] > ' ')
            ++pos;
        result.text = json.substr(start, pos - start);
        return true;
    }
};

}  // namespace net
