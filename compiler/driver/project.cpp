// project.cpp - mkod.json project file (MKOD 1.0.3 section 5.3)
#include "project.hpp"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace mkod {
namespace fs = std::filesystem;
namespace {

// ---------------------------------------------------------------------------
// A small strict JSON reader: enough for mkod.json, with positions in every
// message so a typo in the project file is easy to find.
// ---------------------------------------------------------------------------
struct JsonValue {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    std::string text;
    bool boolean = false;
    std::vector<JsonValue> items;
    std::vector<std::pair<std::string, JsonValue>> members;
};

class JsonReader {
public:
    JsonReader(const std::string& text, const std::string& file) : text_(text), file_(file) {}

    bool parse(JsonValue& out, std::string& error) {
        // Skip a UTF-8 BOM written by Windows editors.
        if (text_.size() >= 3 && static_cast<unsigned char>(text_[0]) == 0xEF &&
            static_cast<unsigned char>(text_[1]) == 0xBB &&
            static_cast<unsigned char>(text_[2]) == 0xBF) {
            pos_ = 3;
        }
        skip();
        if (!parseValue(out)) { error = error_; return false; }
        skip();
        if (pos_ != text_.size()) {
            error = at("unexpected characters after the JSON value");
            return false;
        }
        return true;
    }

private:
    const std::string& text_;
    const std::string& file_;
    size_t pos_ = 0;
    std::string error_;

    std::string at(const std::string& message) const {
        int line = 1;
        int column = 1;
        for (size_t i = 0; i < pos_ && i < text_.size(); ++i) {
            if (text_[i] == '\n') { ++line; column = 1; } else { ++column; }
        }
        return file_ + ":" + std::to_string(line) + ":" + std::to_string(column) + ": " + message;
    }

    bool fail(const std::string& message) {
        if (error_.empty()) error_ = at(message);
        return false;
    }

    void skip() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') { ++pos_; continue; }
            break;
        }
    }

    bool parseValue(JsonValue& out) {
        skip();
        if (pos_ >= text_.size()) return fail("expected a value");
        const char c = text_[pos_];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') {
            out.kind = JsonValue::Kind::String;
            return parseString(out.text);
        }
        if (c == 't' && text_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            out.kind = JsonValue::Kind::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && text_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            out.kind = JsonValue::Kind::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && text_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            out.kind = JsonValue::Kind::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return fail(std::string("unexpected character '") + c + "'");
    }

    bool parseNumber(JsonValue& out) {
        const size_t start = pos_;
        if (text_[pos_] == '-') ++pos_;
        while (pos_ < text_.size() &&
               (std::isdigit(static_cast<unsigned char>(text_[pos_])) != 0 || text_[pos_] == '.' ||
                text_[pos_] == 'e' || text_[pos_] == 'E' || text_[pos_] == '+' ||
                text_[pos_] == '-')) {
            ++pos_;
        }
        out.kind = JsonValue::Kind::Number;
        out.text = text_.substr(start, pos_ - start);
        return true;
    }

    bool parseString(std::string& out) {
        ++pos_;  // opening quote
        out.clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') return true;
            if (c != '\\') {
                if (static_cast<unsigned char>(c) < 0x20) return fail("control character in a string");
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) return fail("unterminated escape sequence");
            const char esc = text_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    if (pos_ + 4 > text_.size()) return fail("truncated \\u escape");
                    unsigned code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = text_[pos_++];
                        code <<= 4;
                        if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                        else return fail("invalid \\u escape");
                    }
                    if (code <= 0x7F) {
                        out.push_back(static_cast<char>(code));
                    } else if (code <= 0x7FF) {
                        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
                        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    } else {
                        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
                        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                    }
                    break;
                }
                default: return fail("unknown escape sequence");
            }
        }
        return fail("unterminated string");
    }

    bool parseArray(JsonValue& out) {
        ++pos_;  // [
        out.kind = JsonValue::Kind::Array;
        skip();
        if (pos_ < text_.size() && text_[pos_] == ']') { ++pos_; return true; }
        while (true) {
            JsonValue item;
            if (!parseValue(item)) return false;
            out.items.push_back(std::move(item));
            skip();
            if (pos_ >= text_.size()) return fail("unterminated array");
            if (text_[pos_] == ',') { ++pos_; skip(); continue; }
            if (text_[pos_] == ']') { ++pos_; return true; }
            return fail("expected ',' or ']' in an array");
        }
    }

    bool parseObject(JsonValue& out) {
        ++pos_;  // {
        out.kind = JsonValue::Kind::Object;
        skip();
        if (pos_ < text_.size() && text_[pos_] == '}') { ++pos_; return true; }
        while (true) {
            skip();
            if (pos_ >= text_.size() || text_[pos_] != '"') return fail("expected a string key");
            std::string key;
            if (!parseString(key)) return false;
            skip();
            if (pos_ >= text_.size() || text_[pos_] != ':') return fail("expected ':' after a key");
            ++pos_;
            JsonValue value;
            if (!parseValue(value)) return false;
            out.members.emplace_back(std::move(key), std::move(value));
            skip();
            if (pos_ >= text_.size()) return fail("unterminated object");
            if (text_[pos_] == ',') { ++pos_; continue; }
            if (text_[pos_] == '}') { ++pos_; return true; }
            return fail("expected ',' or '}' in an object");
        }
    }
};

const char* const kKeys[] = {"name", "entry", "output", "include",
                             "backend", "link", "subsystem", "icon", "strict"};

bool isKnownKey(const std::string& key) {
    for (const char* k : kKeys) {
        if (key == k) return true;
    }
    return false;
}

}  // namespace


std::string joinProjectPath(const std::string& dir, const std::string& rel) {
    if (rel.empty()) return rel;
    fs::path p(rel);
    if (p.is_absolute()) return rel;
    if (dir.empty()) return rel;
    return (fs::path(dir) / p).lexically_normal().string();
}

bool findProjectFile(const std::string& startDir, std::string& outPath) {
    std::error_code ec;
    fs::path dir = fs::weakly_canonical(fs::path(startDir), ec);
    if (ec) dir = fs::path(startDir);
    for (int depth = 0; depth < 64; ++depth) {
        const fs::path candidate = dir / "mkod.json";
        if (fs::is_regular_file(candidate, ec)) {
            outPath = candidate.string();
            return true;
        }
        const fs::path parent = dir.parent_path();
        if (parent.empty() || parent == dir) break;
        dir = parent;
    }
    return false;
}

bool loadProjectConfig(const std::string& path, ProjectConfig& out, std::string& error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "cannot open project file '" + path + "'.";
        return false;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    const std::string text = buffer.str();

    JsonValue root;
    JsonReader reader(text, path);
    if (!reader.parse(root, error)) return false;
    if (root.kind != JsonValue::Kind::Object) {
        error = path + ": the top-level value must be a JSON object.";
        return false;
    }

    out = ProjectConfig{};
    out.path = path;
    out.dir = fs::path(path).parent_path().string();
    out.name = fs::path(out.dir).filename().string();

    bool haveEntry = false;
    for (const auto& member : root.members) {
        const std::string& key = member.first;
        const JsonValue& value = member.second;
        if (!isKnownKey(key)) {
            error = path + ": unknown key '" + key +
                    "' (expected one of: name, entry, output, include, backend, link, "
                    "subsystem, icon, strict).";
            return false;
        }
        if (key == "strict") {
            // MKOD 1.0.5 stage 6: `"strict": true` turns on the ownership /
            // borrow checks (MK3060-MK3062) for every build of the project.
            if (value.kind != JsonValue::Kind::Bool) {
                error = path + ": 'strict' must be true or false.";
                return false;
            }
            out.strict = value.boolean;
            continue;
        }
        if (key == "include") {
            if (value.kind != JsonValue::Kind::Array) {
                error = path + ": 'include' must be an array of folder names.";
                return false;
            }
            for (const JsonValue& item : value.items) {
                if (item.kind != JsonValue::Kind::String) {
                    error = path + ": every 'include' entry must be a string.";
                    return false;
                }
                out.include.push_back(item.text);
            }
            continue;
        }
        if (value.kind != JsonValue::Kind::String) {
            error = path + ": '" + key + "' must be a string.";
            return false;
        }
        if (key == "name") out.name = value.text;
        else if (key == "entry") { out.entry = value.text; haveEntry = true; }
        else if (key == "output") out.output = value.text;
        else if (key == "backend") out.backend = value.text;
        else if (key == "link") out.link = value.text;
        else if (key == "subsystem") out.subsystem = value.text;
        else if (key == "icon") out.icon = value.text;
    }

    if (!haveEntry || out.entry.empty()) {
        error = path + ": 'entry' is required (the .mkod file to build, e.g. "
                      "\"src/main.mkod\").";
        return false;
    }
    if (out.output.empty()) out.output = out.name + ".exe";
    if (out.backend.empty()) out.backend = "auto";
    if (out.link.empty()) out.link = "static";
    if (out.subsystem.empty()) out.subsystem = "console";

    if (out.backend != "auto" && out.backend != "native" && out.backend != "msvc") {
        error = path + ": unknown backend '" + out.backend + "' (expected auto, native or msvc).";
        return false;
    }
    if (out.link != "static" && out.link != "dll") {
        error = path + ": unknown link mode '" + out.link + "' (expected static or dll).";
        return false;
    }
    if (out.subsystem != "console" && out.subsystem != "windows") {
        error = path + ": unknown subsystem '" + out.subsystem +
                "' (expected console or windows).";
        return false;
    }

    std::error_code ec;
    const std::string entryPath = joinProjectPath(out.dir, out.entry);
    if (!fs::is_regular_file(entryPath, ec)) {
        error = path + ": 'entry' points to '" + out.entry + "', which does not exist.";
        return false;
    }
    for (const std::string& folder : out.include) {
        if (!fs::is_directory(joinProjectPath(out.dir, folder), ec)) {
            error = path + ": 'include' folder '" + folder + "' does not exist.";
            return false;
        }
    }
    if (!out.icon.empty() && !fs::is_regular_file(joinProjectPath(out.dir, out.icon), ec)) {
        error = path + ": 'icon' file '" + out.icon + "' does not exist.";
        return false;
    }
    return true;
}

}  // namespace mkod

