// format.cpp - MKOD source formatter (MarkK 1.0.1).
#include "format.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace mkod {
namespace {

bool isSpaceOnly(const std::string& line) {
    for (char c : line) {
        if (c != ' ' && c != '\t' && c != '\r') return false;
    }
    return true;
}

std::string rstrip(const std::string& text) {
    size_t end = text.size();
    while (end > 0 && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) --end;
    return text.substr(0, end);
}

int indentWidth(const std::string& line, size_t& firstNonSpace) {
    int width = 0;
    size_t i = 0;
    while (i < line.size()) {
        if (line[i] == ' ') { width += 1; ++i; }
        else if (line[i] == '\t') { width += 4; ++i; }
        else break;
    }
    firstNonSpace = i;
    return width;
}

}  // namespace

std::string formatMkodSource(const std::string& source) {
    std::vector<std::string> lines;
    std::string current;
    for (size_t i = 0; i < source.size(); ++i) {
        const char c = source[i];
        if (c == '\r') {
            if (i + 1 < source.size() && source[i + 1] == '\n') ++i;
            lines.push_back(current);
            current.clear();
        } else if (c == '\n') {
            lines.push_back(current);
            current.clear();
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) lines.push_back(current);
    // Drop trailing empty lines (they are re-added as one final newline).
    while (!lines.empty() && isSpaceOnly(lines.back())) lines.pop_back();

    std::vector<int> levels;
    levels.push_back(0);
    std::string out;
    for (const std::string& raw : lines) {
        if (isSpaceOnly(raw)) {
            out += "\n";
            continue;
        }
        size_t first = 0;
        const int width = indentWidth(raw, first);
        if (width > levels.back()) {
            levels.push_back(width);
        } else {
            while (levels.size() > 1 && width < levels.back()) levels.pop_back();
            if (width > levels.back()) levels.push_back(width);
        }
        const size_t depth = levels.size() - 1;
        out.append(depth * 4, ' ');
        out += rstrip(raw.substr(first));
        out += "\n";
    }
    if (out.empty() && !source.empty()) out = "\n";
    return out;
}

}  // namespace mkod
