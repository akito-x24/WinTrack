// Small ASCII string helpers shared by the Phase 2 modules.
#pragma once
#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace wintrack {

inline std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
inline bool isSpaceAscii(char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; }
inline std::string trimAscii(const std::string& s) {
    size_t b = 0, e = s.size();
    while (b < e && isSpaceAscii(s[b])) ++b;
    while (e > b && isSpaceAscii(s[e - 1])) --e;
    return s.substr(b, e - b);
}
inline bool startsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}
inline bool endsWith(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}
inline bool containsStr(const std::string& s, const std::string& needle) {
    return s.find(needle) != std::string::npos;
}
inline bool equalsIgnoreCase(const std::string& a, const std::string& b) {
    return a.size() == b.size() && toLowerAscii(a) == toLowerAscii(b);
}

}  // namespace wintrack
