#pragma once
// A small JSON reader for the lshw host tests (#335, #336): checks the
// syntax and collects the label/value pairs of the views, in order.
#include <cctype>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

struct Json {
    explicit Json(const std::string& text) : s(text) {}
    const std::string& s;
    size_t i = 0;
    std::vector<std::pair<std::string, std::string>> fields;
    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\n' || s[i] == '\t' || s[i] == '\r')) ++i; }
    bool lit(const char* t) {
        size_t n = strlen(t);
        if (s.compare(i, n, t)) return false;
        i += n;
        return true;
    }
    bool str(std::string* out) {
        if (i >= s.size() || s[i] != '"') return false;
        for (++i; i < s.size() && s[i] != '"'; ++i) {
            const unsigned char c = (unsigned char)s[i];
            if (c < 0x20 || c >= 0x7F) return false;            // lshw escapes everything else
            if (c != '\\') { if (out) *out += char(c); continue; }
            if (++i >= s.size()) return false;
            if (s[i] == 'u') {
                if (i + 4 >= s.size()) return false;
                unsigned v = 0;
                for (int k = 1; k <= 4; ++k) {
                    const char h = s[i + k];
                    if (!isxdigit((unsigned char)h)) return false;
                    v = v * 16 + unsigned(isdigit((unsigned char)h) ? h - '0' : (h | 32) - 'a' + 10);
                }
                if (out) *out += char(v);
                i += 4;
            } else if (strchr("\"\\/bfnrt", s[i])) {
                if (out) *out += s[i];
            } else return false;
        }
        if (i >= s.size()) return false;
        ++i;
        return true;
    }
    bool value(std::string* text) {
        ws();
        if (i >= s.size()) return false;
        if (s[i] == '{') return object();
        if (s[i] == '[') {
            ++i; ws();
            if (i < s.size() && s[i] == ']') { ++i; return true; }
            for (;;) {
                if (!value(nullptr)) return false;
                ws();
                if (i < s.size() && s[i] == ',') { ++i; continue; }
                if (i < s.size() && s[i] == ']') { ++i; return true; }
                return false;
            }
        }
        if (s[i] == '"') return str(text);
        if (lit("true") || lit("false") || lit("null")) return true;
        size_t start = i;
        if (s[i] == '-') ++i;
        while (i < s.size() && isdigit((unsigned char)s[i])) ++i;
        return i > start && isdigit((unsigned char)s[i - 1]);
    }
    bool object() {
        ++i; ws();
        std::string label, val;
        bool has_label = false, has_value = false;
        if (i < s.size() && s[i] == '}') { ++i; return true; }
        for (;;) {
            ws();
            std::string key, text;
            if (!str(&key)) return false;
            ws();
            if (i >= s.size() || s[i++] != ':') return false;
            if (!value(&text)) return false;
            if (key == "label") { label = text; has_label = true; }
            if (key == "value") { val = text; has_value = true; }
            ws();
            if (i < s.size() && s[i] == ',') { ++i; continue; }
            if (i < s.size() && s[i] == '}') { ++i; break; }
            return false;
        }
        if (has_label && has_value) fields.emplace_back(label, val);
        return true;
    }
    bool parse() { ws(); if (!value(nullptr)) return false; ws(); return i == s.size(); }
};
