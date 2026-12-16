#ifndef KOS_LIB_COMMAND_LINE_HPP
#define KOS_LIB_COMMAND_LINE_HPP

#include <lib/libc/stdint.h>

namespace kos::lib::command_line {
constexpr unsigned Capacity = 256;
constexpr int MaxArgs = 16;

inline bool Space(char c) { return c == ' ' || c == '\t' || c == '\r'; }
inline int Hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

enum class Syntax { Interactive, LegacyRun };

enum Error { TooLong = -1, TooMany = -2, InvalidQuote = -3, InvalidUnicodeEscape = -4 };

inline const char* Message(int error) {
    switch (error) {
        case TooLong: return "shell: command line too long (255 bytes maximum)\n";
        case TooMany: return "shell: too many arguments (16 tokens maximum)\n";
        case InvalidQuote: return "shell: unclosed quote\n";
        default: return "shell: invalid Unicode escape\n";
    }
}

// Read the original once; argv points into independent caller-owned storage.
// The result is never dispatched on error. Legacy non-file built-ins can use
// rawArgs for their original option-specific parsing.
inline int Parse(const char* line, char (&words)[Capacity], const char* (&argv)[MaxArgs],
                 const char** rawArgs = nullptr, Syntax syntax = Syntax::Interactive) {
    const bool interactive = syntax == Syntax::Interactive;
    auto separator = [interactive](char c) { return interactive ? Space(c) : c == ' '; };
    if (!line) return 0;
    unsigned len = 0;
    while (len < Capacity && line[len]) ++len;
    if (len == Capacity) return TooLong;
    const char* p = line;
    unsigned w = 0;
    int argc = 0;
    while (*p) {
        while (separator(*p)) ++p;
        if (!*p) break;
        if (argc == MaxArgs) return TooMany;
        argv[argc++] = words + w;
        char quote = 0;
        while (*p && (quote || !separator(*p))) {
            const char c = *p++;
            if (c == quote) { quote = 0; continue; }
            if (!quote && (c == '"' || (interactive && c == '\''))) { quote = c; continue; }
            if (interactive && c == '\\' && quote != '\'') {
                if (*p == '\\' || *p == '"' || *p == '\'' || Space(*p)) {
                    words[w++] = *p++;
                    continue;
                }
                if (*p == 'u' && p[1] == '{') {
                    p += 2;
                    unsigned cp = 0, n = 0;
                    while (Hex(*p) >= 0) {
                        if (++n > 6) return InvalidUnicodeEscape;
                        cp = (cp << 4) | unsigned(Hex(*p++));
                    }
                    if (*p != '}' || !n || cp < 0x20 || cp == 0x7f || cp > 0x10ffff ||
                        (cp >= 0xd800 && cp <= 0xdfff)) return InvalidUnicodeEscape;
                    ++p;
                    if (cp <= 0x7f) words[w++] = char(cp);
                    else if (cp <= 0x7ff) {
                        words[w++] = char(0xc0 | (cp >> 6));
                        words[w++] = char(0x80 | (cp & 63));
                    } else {
                        if (cp > 0xffff) {
                            words[w++] = char(0xf0 | (cp >> 18));
                            words[w++] = char(0x80 | ((cp >> 12) & 63));
                        } else words[w++] = char(0xe0 | (cp >> 12));
                        words[w++] = char(0x80 | ((cp >> 6) & 63));
                        words[w++] = char(0x80 | (cp & 63));
                    }
                    continue;
                }
            }
            words[w++] = c;
        }
        if (quote) return InvalidQuote;
        // Decoding never increases the byte count. Each NUL replaces a
        // separator (or is the final terminator), so storage fits Capacity.
        words[w++] = 0;
        if (argc == 1 && rawArgs) { while (separator(*p)) ++p; *rawArgs = p; }
    }
    return argc;
}
}
#endif
