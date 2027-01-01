// lsp.cpp - MKOD language server (MarkK 1.0.2).
#include "lsp.hpp"

#include "format.hpp"
#include "project.hpp"
#include "../lexer/lexer.hpp"
#include "../lexer/source_text.hpp"
#include "../parser/parser.hpp"
#include "../ast/ast.hpp"
#include "../diagnostics/diagnostics.hpp"
#include "../modules/module_loader.hpp"
#include "../sema/sema.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <vector>
#include <fcntl.h>
#include <io.h>

namespace mkod {
namespace {

namespace fs = std::filesystem;

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    std::string text;
    std::vector<Json> array;
    std::map<std::string, Json> object;

    bool isNull() const { return type == Type::Null; }
    const Json* find(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
    std::string stringOr(const std::string& fallback = std::string()) const {
        return type == Type::String ? text : fallback;
    }
    int intOr(int fallback = 0) const {
        if (type != Type::Number) return fallback;
        return std::atoi(text.c_str());
    }
};

std::string escapeJson(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (unsigned char c : value) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned>(c));
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}
std::string quoteJson(const std::string& value) { return "\"" + escapeJson(value) + "\""; }

std::string serializeJson(const Json& value) {
    switch (value.type) {
        case Json::Type::Null: return "null";
        case Json::Type::Bool: return value.boolean ? "true" : "false";
        case Json::Type::Number: return value.text;
        case Json::Type::String: return quoteJson(value.text);
        case Json::Type::Array: {
            std::string out = "[";
            for (size_t i = 0; i < value.array.size(); ++i) {
                if (i != 0) out += ",";
                out += serializeJson(value.array[i]);
            }
            return out + "]";
        }
        case Json::Type::Object: {
            std::string out = "{";
            bool first = true;
            for (const auto& entry : value.object) {
                if (!first) out += ",";
                first = false;
                out += quoteJson(entry.first) + ":" + serializeJson(entry.second);
            }
            return out + "}";
        }
    }
    return "null";
}

void appendUtf8(std::string& out, unsigned codePoint) {
    if (codePoint <= 0x7F) out.push_back(static_cast<char>(codePoint));
    else if (codePoint <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (codePoint >> 6)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else if (codePoint <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (codePoint >> 12)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (codePoint >> 18)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((codePoint >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (codePoint & 0x3F)));
    }
}

class JsonParser {
public:
    explicit JsonParser(const std::string& input) : input_(input) {}
    bool parse(Json& out) {
        skip();
        if (!parseValue(out)) return false;
        skip();
        return pos_ == input_.size();
    }
private:
    void skip() {
        while (pos_ < input_.size() && (input_[pos_] == ' ' || input_[pos_] == '\t' ||
                                        input_[pos_] == '\r' || input_[pos_] == '\n')) ++pos_;
    }
    bool parseValue(Json& out) {
        skip();
        if (pos_ >= input_.size()) return false;
        const char c = input_[pos_];
        if (c == '{') return parseObject(out);
        if (c == '[') return parseArray(out);
        if (c == '"') { out.type = Json::Type::String; return parseString(out.text); }
        if (c == 't' && input_.compare(pos_, 4, "true") == 0) { pos_ += 4; out.type = Json::Type::Bool; out.boolean = true; return true; }
        if (c == 'f' && input_.compare(pos_, 5, "false") == 0) { pos_ += 5; out.type = Json::Type::Bool; out.boolean = false; return true; }
        if (c == 'n' && input_.compare(pos_, 4, "null") == 0) { pos_ += 4; out.type = Json::Type::Null; return true; }
        if (c == '-' || (c >= '0' && c <= '9')) return parseNumber(out);
        return false;
    }
    bool parseNumber(Json& out) {
        const size_t start = pos_;
        if (input_[pos_] == '-') ++pos_;
        while (pos_ < input_.size() &&
               ((input_[pos_] >= '0' && input_[pos_] <= '9') || input_[pos_] == '.' ||
                input_[pos_] == 'e' || input_[pos_] == 'E' || input_[pos_] == '+' ||
                input_[pos_] == '-')) ++pos_;
        if (pos_ == start) return false;
        out.type = Json::Type::Number;
        out.text = input_.substr(start, pos_ - start);
        return true;
    }
    bool parseString(std::string& out) {
        if (input_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < input_.size()) {
            const char c = input_[pos_++];
            if (c == '"') return true;
            if (c != '\\') { out.push_back(c); continue; }
            if (pos_ >= input_.size()) return false;
            const char esc = input_[pos_++];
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
                    if (pos_ + 4 > input_.size()) return false;
                    unsigned code = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = input_[pos_++];
                        code <<= 4;
                        if (h >= '0' && h <= '9') code |= static_cast<unsigned>(h - '0');
                        else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned>(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned>(h - 'A' + 10);
                        else return false;
                    }
                    appendUtf8(out, code);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool parseArray(Json& out) {
        ++pos_;
        out.type = Json::Type::Array;
        skip();
        if (pos_ < input_.size() && input_[pos_] == ']') { ++pos_; return true; }
        while (pos_ < input_.size()) {
            Json item;
            if (!parseValue(item)) return false;
            out.array.push_back(std::move(item));
            skip();
            if (pos_ < input_.size() && input_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < input_.size() && input_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
        return false;
    }
    bool parseObject(Json& out) {
        ++pos_;
        out.type = Json::Type::Object;
        skip();
        if (pos_ < input_.size() && input_[pos_] == '}') { ++pos_; return true; }
        while (pos_ < input_.size()) {
            skip();
            std::string key;
            if (!parseString(key)) return false;
            skip();
            if (pos_ >= input_.size() || input_[pos_] != ':') return false;
            ++pos_;
            Json value;
            if (!parseValue(value)) return false;
            out.object[key] = std::move(value);
            skip();
            if (pos_ < input_.size() && input_[pos_] == ',') { ++pos_; continue; }
            if (pos_ < input_.size() && input_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
        return false;
    }
    const std::string& input_;
    size_t pos_ = 0;
};

struct Document {
    std::string uri;
    std::string path;
    std::string text;
};

std::string percentDecode(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size()) {
            const char h1 = text[i + 1];
            const char h2 = text[i + 2];
            auto hex = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return -1;
            };
            const int a = hex(h1), b = hex(h2);
            if (a >= 0 && b >= 0) {
                out.push_back(static_cast<char>((a << 4) | b));
                i += 2;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return out;
}

std::string uriToPath(const std::string& uri) {
    std::string rest = uri;
    if (rest.rfind("file://", 0) == 0) rest = rest.substr(7);
    rest = percentDecode(rest);
    if (rest.size() >= 3 && rest[0] == '/' && std::isalpha(static_cast<unsigned char>(rest[1])) &&
        rest[2] == ':') {
        rest = rest.substr(1);
    }
    for (char& c : rest) {
        if (c == '/') c = '\\';
    }
    return rest;
}

std::string moduleStemOf(const std::string& path) {
    if (path.empty()) return "document";
    std::error_code ec;
    fs::path p(path);
    std::string stem = p.stem().string();
    return stem.empty() ? std::string("document") : stem;
}

// Compares two paths the way the module loader does: canonical form when the
// file exists, otherwise a normalized lowercase comparison.
bool samePath(const std::string& a, const std::string& b) {
    auto normalize = [](const std::string& path) {
        std::error_code ec;
        fs::path p = fs::weakly_canonical(fs::path(path), ec);
        std::string s = ec ? fs::path(path).lexically_normal().string() : p.string();
        for (char& c : s) {
            if (c == '\\') c = '/';
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return s;
    };
    return normalize(a) == normalize(b);
}

bool readTextFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

// Lexes and parses the in-memory buffer (unsaved edits included).
bool parseDocumentBuffer(const Document& doc, Diagnostics& diags, Module& out) {
    const std::string source = decodeSourceText(doc.text);
    const std::string name = doc.path.empty() ? doc.uri : doc.path;
    Lexer lexer(source, name, diags);
    std::vector<Token> tokens = lexer.run();
    if (diags.hasErrors()) return false;
    Parser parser(std::move(tokens), moduleStemOf(doc.path), diags);
    out = parser.parseModule();
    return !diags.hasErrors();
}

// MKOD 1.0.5 stage 6: the ownership / borrow checks (MK3060-MK3065) are opt-in
// on the command line (`markk --strict`) and in mkod.json (`"strict": true`).
// The language server reports them when the client asks for them
// (`initializationOptions.strict` or `settings.markk.strict`) or when the
// mkod.json of the project that owns the buffer sets it. A buffer outside a
// project stays on the default (no strict diagnostics).
bool gStrictRequested = false;

bool projectStrictFor(const std::string& path) {
    if (path.empty()) return false;
    std::error_code ec;
    const fs::path dir = fs::path(path).parent_path();
    if (dir.empty()) return false;
    std::string projectPath;
    if (!findProjectFile(dir.string(), projectPath)) return false;
    ProjectConfig project;
    std::string error;
    // A broken mkod.json must not break the editor: the build reports MK6009,
    // the server simply keeps the default (no strict checks).
    if (!loadProjectConfig(projectPath, project, error)) return false;
    return project.strict;
}

// Reads `{"strict": true}` (or `{"markk": {"strict": true}}`) out of an LSP
// options object: `initializationOptions` or the `settings` of
// `workspace/didChangeConfiguration`.
bool readStrictSetting(const Json* options, bool& value) {
    if (options == nullptr) return false;
    const Json* flag = options->find("strict");
    if (flag == nullptr) {
        if (const Json* markk = options->find("markk")) flag = markk->find("strict");
    }
    if (flag == nullptr || flag->type != Json::Type::Bool) return false;
    value = flag->boolean;
    return true;
}

std::vector<Diagnostic> analyzeDocument(const Document& doc, const std::string& stdDir) {
    // MKOD 1.0.2: the full front-end runs on the editor buffer, not on the file
    // on disk, so an unsaved file gets semantic diagnostics (types, imports
    // from disk) too. The root module comes from `doc.text`; imported modules
    // are still loaded from disk.
    Diagnostics diags;
    if (doc.path.empty()) {
        Module ignored;
        parseDocumentBuffer(doc, diags, ignored);
        return diags.all();
    }
    ModuleSearchPaths search;
    search.stdDir = stdDir;
    std::error_code ec;
    fs::path dir = fs::path(doc.path).parent_path();
    if (!dir.empty()) search.paths.push_back(dir.string());
    ModuleLoader loader(diags, search);
    Program program;
    const std::string stem = moduleStemOf(doc.path);
    if (!loader.loadFromText(doc.text, doc.path, stem, program)) return diags.all();
    SemaOptions options;
    options.requireMain = false;
    options.strict = gStrictRequested || projectStrictFor(doc.path);
    analyzeProgram(program, diags, options);
    return diags.all();
}

std::string positionJson(int line, int character) {
    return "{\"line\":" + std::to_string(std::max(0, line)) + ",\"character\":" +
           std::to_string(std::max(0, character)) + "}";
}

std::string rangeJson(int line, int column, int length = 1) {
    const int startLine = std::max(0, line - 1);
    const int startChar = std::max(0, column - 1);
    return "{\"start\":" + positionJson(startLine, startChar) + ",\"end\":" +
           positionJson(startLine, startChar + std::max(1, length)) + "}";
}

// MKOD 1.0.3: the diagnostic range must cover the whole identifier, not one
// character, so the squiggle in the editor matches the name in the message.
int identifierLengthAt(const std::string& source, int line, int column) {
    if (line <= 0 || column <= 0) return 1;
    int currentLine = 1;
    size_t pos = 0;
    while (pos < source.size() && currentLine < line) {
        if (source[pos] == '\n') ++currentLine;
        ++pos;
    }
    if (currentLine != line) return 1;
    size_t index = pos + static_cast<size_t>(column - 1);
    if (index >= source.size()) return 1;
    auto isWord = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_';
    };
    if (!isWord(source[index])) return 1;
    size_t finish = index;
    while (finish < source.size() && isWord(source[finish])) ++finish;
    return static_cast<int>(std::max<size_t>(1, finish - index));
}

std::string diagnosticsJson(const Document& doc, const std::string& stdDir) {
    std::vector<Diagnostic> diagnostics = analyzeDocument(doc, stdDir);
    const std::string source = decodeSourceText(doc.text);
    std::string out = "[";
    bool first = true;
    for (const Diagnostic& d : diagnostics) {
        // MKOD 1.0.2: semantic analysis also walks imported modules. Only the
        // diagnostics of this buffer belong to this document's URI.
        if (!d.loc.file.empty() && !doc.path.empty() && !samePath(d.loc.file, doc.path)) continue;
        if (!first) out += ",";
        first = false;
        int severity = 1;
        if (d.severity == Severity::Warning) severity = 2;
        else if (d.severity == Severity::Info) severity = 3;
        std::string message = d.message;
        if (!d.hint.empty()) message += " Suggestion: " + d.hint;
        const int line = d.loc.line > 0 ? d.loc.line : 1;
        const int column = d.loc.column > 0 ? d.loc.column : 1;
        out += "{\"range\":" + rangeJson(line, column,
                                         identifierLengthAt(source, line, column)) +
               ",\"severity\":" + std::to_string(severity) + ",\"code\":" + quoteJson(d.code) +
               ",\"source\":\"markk\",\"message\":" + quoteJson(message) + "}";
    }
    out += "]";
    return out;
}

void writeLspMessage(const std::string& json) {
    std::cout << "Content-Length: " << json.size() << "\r\n\r\n" << json;
    std::cout.flush();
}

void sendResponse(const std::string& idRaw, const std::string& resultJson) {
    writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + idRaw + ",\"result\":" + resultJson + "}");
}

void sendError(const std::string& idRaw, int code, const std::string& message) {
    writeLspMessage("{\"jsonrpc\":\"2.0\",\"id\":" + idRaw + ",\"error\":{\"code\":" +
                    std::to_string(code) + ",\"message\":" + quoteJson(message) + "}}");
}

void sendNotification(const std::string& method, const std::string& paramsJson) {
    writeLspMessage("{\"jsonrpc\":\"2.0\",\"method\":" + quoteJson(method) +
                    ",\"params\":" + paramsJson + "}");
}

void publishDiagnostics(const Document& doc, const std::string& stdDir) {
    sendNotification("textDocument/publishDiagnostics",
                     "{\"uri\":" + quoteJson(doc.uri) + ",\"diagnostics\":" +
                         diagnosticsJson(doc, stdDir) + "}");
}

std::string completionItemsJson() {
    struct Item { const char* label; int kind; const char* detail; };
    static const Item items[] = {
        {"import", 14, "keyword"}, {"as", 14, "keyword"}, {"fn", 14, "keyword"},
        {"let", 14, "keyword"}, {"var", 14, "keyword"}, {"const", 14, "keyword"},
        {"struct", 14, "keyword"}, {"class", 14, "keyword"}, {"enum", 14, "keyword"},
        {"extern", 14, "keyword"}, {"return", 14, "keyword"}, {"if", 14, "keyword"},
        {"elif", 14, "keyword"}, {"else", 14, "keyword"}, {"while", 14, "keyword"},
        {"for", 14, "keyword"}, {"in", 14, "keyword"}, {"match", 14, "keyword"},
        {"case", 14, "keyword"}, {"default", 14, "keyword"}, {"break", 14, "keyword"},
        {"continue", 14, "keyword"}, {"true", 14, "keyword"}, {"false", 14, "keyword"},
        {"null", 14, "keyword"}, {"and", 14, "keyword"}, {"or", 14, "keyword"},
        {"not", 14, "keyword"}, {"is", 14, "keyword"}, {"pub", 14, "keyword"},
        {"self", 14, "keyword"}, {"new", 14, "keyword"}, {"delete", 14, "keyword"},
        {"i8", 7, "type"}, {"i16", 7, "type"}, {"i32", 7, "type"}, {"i64", 7, "type"},
        {"isize", 7, "type"}, {"u8", 7, "type"}, {"u16", 7, "type"}, {"u32", 7, "type"},
        {"u64", 7, "type"}, {"usize", 7, "type"}, {"bool", 7, "type"}, {"char", 7, "type"},
        {"str", 7, "type"}, {"f32", 7, "type"}, {"f64", 7, "type"}, {"byte", 7, "type"},
        {"ptr", 7, "type"}, {"ref", 7, "type"}, {"len", 2, "built-in"},
        // MKOD 1.0.6: compile-time file inclusion and moves.
        {"include_text", 2, "built-in"}, {"move", 2, "built-in"},
        // MKOD 1.0.5 stage 4: defer, Option<T> and Result<T, E>.
        {"defer", 14, "keyword"}, {"Option", 7, "type"}, {"Result", 7, "type"},
        {"Some", 2, "built-in"}, {"None", 2, "built-in"},
        {"Ok", 2, "built-in"}, {"Err", 2, "built-in"},
        {"std.io", 9, "module"}, {"std.fs", 9, "module"}, {"std.path", 9, "module"},
        {"std.env", 9, "module"}, {"std.args", 9, "module"}, {"std.time", 9, "module"},
        {"std.math", 9, "module"}, {"std.system", 9, "module"}, {"std.process", 9, "module"},
        {"std.log", 9, "module"}, {"std.hash", 9, "module"}, {"std.sb", 9, "module"},
        {"std.strings", 9, "module"}, {"std.collections", 9, "module"},
        {"std.random", 9, "module"}, {"std.datetime", 9, "module"}, {"std.test", 9, "module"},
        {"std.thread", 9, "module"}, {"std.sync", 9, "module"}, {"std.net", 9, "module"},
        {"std.http", 9, "module"}, {"std.json", 9, "module"}, {"std.gui", 9, "module"},
        {"std.graphics", 9, "module"}, {"std.browser", 9, "module"},
        {"std.compress", 9, "module"}, {"std.db", 9, "module"}, {"std.ini", 9, "module"},
        {"std.media", 9, "module"}, {"std.term", 9, "module"}, {"std.uuid", 9, "module"},
        {"std.url", 9, "module"}, {"std.csv", 9, "module"}, {"std.crypto", 9, "module"},
        {"std.encoding", 9, "module"}, {"std.xml", 9, "module"}, {"std.regex", 9, "module"},
        {"std.zip", 9, "module"}, {"std.dialog", 9, "module"}, {"std.clipboard", 9, "module"},
        {"std.registry", 9, "module"},
    };
    std::string out = "[";
    bool first = true;
    for (const Item& item : items) {
        if (!first) out += ",";
        first = false;
        out += "{\"label\":" + quoteJson(item.label) + ",\"kind\":" + std::to_string(item.kind) +
               ",\"detail\":" + quoteJson(item.detail) + "}";
    }
    return out + "]";
}

std::string hoverTextFor(const std::string& word) {
    static const std::map<std::string, std::string> docs = {
        {"fn", "Declares a function: `fn name(args) -> Ret:`."},
        {"let", "Immutable binding: `let x = value`."},
        {"var", "Mutable binding: `var x = value`."},
        {"const", "Compile-time constant: `const NAME: T = value`."},
        {"struct", "Value type with fields and methods."},
        {"class", "Value type with fields and methods (same as `struct` in MKOD 1.0)."},
        {"enum", "Enum: `enum Name: i32`, or with data `enum Shape: Point / Circle(f64)` (MKOD 1.0.5)."},
        {"match", "Exhaustive pattern match with `case` / `default`."},
        {"i32", "32-bit signed integer."}, {"i64", "64-bit signed integer."},
        {"u32", "32-bit unsigned integer."}, {"u64", "64-bit unsigned integer."},
        {"f64", "64-bit IEEE floating point."}, {"str", "UTF-8 string type."},
        {"bool", "Boolean (`true` / `false`)."}, {"char", "Single byte character."},
        {"ptr", "Opaque pointer / handle (`void*`)."},
        {"len", "Built-in length: `len(array)` / `len(str)`."},
        {"defer", "Runs a statement when the enclosing block is left (MKOD 1.0.5)."},
        {"Option", "`Option<T>` is `Some(value)` or `None` (MKOD 1.0.5)."},
        {"Result", "`Result<T, E>` is `Ok(value)` or `Err(error)` (MKOD 1.0.5)."},
        {"Some", "Wraps a value into `Option<T>`."},
        {"None", "The empty `Option<T>`."},
        {"Ok", "Wraps a success value into `Result<T, E>`."},
        {"Err", "Wraps an error value into `Result<T, E>`."},
        {"print_line", "std.io: writes a string followed by a newline."},
        {"print", "std.io: prints an i32 followed by a newline."},
        {"std.io", "Standard library: console input/output."},
        {"std.fs", "Standard library: files and directories."},
        {"std.strings", "Standard library: string parsing, padding, UTF-8 helpers."},
        {"std.collections", "Standard library: typed maps, sets, stacks, queues."},
        {"std.random", "Standard library: PRNG, secure bytes, shuffling."},
        {"std.datetime", "Standard library: calendar dates, ISO 8601 and arithmetic."},
        {"std.test", "Standard library: assertion and test helpers."},
        {"std.process", "Standard library: child processes and capture."},
        {"std.crypto", "Standard library: hashes, HMAC, PBKDF2 and secure comparison."},
        {"std.regex", "Standard library: regular expressions (match/find/replace)."},
    };
    auto it = docs.find(word);
    return it == docs.end() ? std::string() : it->second;
}

std::string wordAt(const std::string& text, int line, int character) {
    int currentLine = 0;
    size_t start = 0;
    while (start < text.size() && currentLine < line) {
        if (text[start] == '\n') ++currentLine;
        ++start;
    }
    if (currentLine != line) return std::string();
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    std::string lineText = text.substr(start, end - start);
    size_t pos = static_cast<size_t>(std::max(0, character));
    if (pos > lineText.size()) pos = lineText.size();
    auto isWord = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '_' || c == '.';
    };
    size_t begin = pos;
    while (begin > 0 && isWord(lineText[begin - 1])) --begin;
    size_t finish = pos;
    while (finish < lineText.size() && isWord(lineText[finish])) ++finish;
    if (begin == finish) return std::string();
    return lineText.substr(begin, finish - begin);
}

// ---------------------------------------------------------------------------
// MKOD 1.0.2: go-to-definition, find-references and rename.
//
// The language server works on one document at a time here: identifiers are
// matched lexically, so a lookup finds the declaration (`fn`, `struct`,
// `class`, `enum`, `const`, then `let` / `var`) and every identifier token
// with the same spelling. Interpolated strings and comments are already
// tokenised separately, so their contents never match.
// ---------------------------------------------------------------------------
std::string lowerAscii(const std::string& text) {
    std::string out = text;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return out;
}

std::vector<Token> lexDocument(const Document& doc) {
    Diagnostics diags;
    const std::string source = decodeSourceText(doc.text);
    Lexer lexer(source, doc.path.empty() ? doc.uri : doc.path, diags);
    return lexer.run();
}

bool tokenAtPosition(const std::vector<Token>& tokens, int line, int character, Token& out) {
    for (const Token& t : tokens) {
        if (t.type != Tok::Ident) continue;
        if (t.line - 1 != line) continue;
        const int start = t.column - 1;
        const int end = start + static_cast<int>(t.text.size());
        if (character >= start && character <= end) {
            out = t;
            return true;
        }
    }
    return false;
}

bool isDeclKeyword(Tok type) {
    return type == Tok::KwFn || type == Tok::KwStruct || type == Tok::KwClass ||
           type == Tok::KwEnum || type == Tok::KwConst || type == Tok::KwLet ||
           type == Tok::KwVar;
}

// First declaration of `name`: function/struct/enum/const declarations win over
// local `let`/`var` bindings so a call to `helper()` resolves to the function
// even when a local with the same name exists elsewhere.
bool findDeclaration(const std::vector<Token>& tokens, const std::string& name, Token& out) {
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i + 1 < tokens.size(); ++i) {
            const Token& t = tokens[i];
            if (!isDeclKeyword(t.type)) continue;
            const bool local = t.type == Tok::KwLet || t.type == Tok::KwVar;
            if ((pass == 0) == local) continue;
            const Token& next = tokens[i + 1];
            if (next.type == Tok::Ident && next.text == name) {
                out = next;
                return true;
            }
        }
    }
    return false;
}

std::vector<Token> findAllIdentifiers(const std::vector<Token>& tokens, const std::string& name) {
    std::vector<Token> out;
    for (const Token& t : tokens) {
        if (t.type == Tok::Ident && t.text == name) out.push_back(t);
    }
    return out;
}

std::string locationJson(const Document& doc, const Token& token) {
    return "{\"uri\":" + quoteJson(doc.uri) + ",\"range\":" +
           rangeJson(token.line, token.column, static_cast<int>(token.text.size())) + "}";
}

std::string definitionJson(const Document& doc, const Json& params) {
    const Json* pos = params.find("position");
    if (!pos) return "null";
    int line = 0, character = 0;
    if (const Json* l = pos->find("line")) line = l->intOr();
    if (const Json* c = pos->find("character")) character = c->intOr();
    const std::vector<Token> tokens = lexDocument(doc);
    Token hit;
    if (!tokenAtPosition(tokens, line, character, hit)) return "null";
    Token decl;
    if (!findDeclaration(tokens, hit.text, decl)) return "null";
    return locationJson(doc, decl);
}

std::string referencesJson(const Document& doc, const Json& params) {
    const Json* pos = params.find("position");
    if (!pos) return "[]";
    int line = 0, character = 0;
    if (const Json* l = pos->find("line")) line = l->intOr();
    if (const Json* c = pos->find("character")) character = c->intOr();
    const std::vector<Token> tokens = lexDocument(doc);
    Token hit;
    if (!tokenAtPosition(tokens, line, character, hit)) return "[]";
    bool includeDeclaration = true;
    if (const Json* ctx = params.find("context")) {
        if (const Json* inc = ctx->find("includeDeclaration")) includeDeclaration = inc->boolean;
    }
    Token decl;
    const bool hasDecl = findDeclaration(tokens, hit.text, decl);
    std::string out = "[";
    bool first = true;
    for (const Token& t : findAllIdentifiers(tokens, hit.text)) {
        if (!includeDeclaration && hasDecl && t.line == decl.line && t.column == decl.column)
            continue;
        if (!first) out += ",";
        first = false;
        out += locationJson(doc, t);
    }
    return out + "]";
}

bool isValidIdentifier(const std::string& text) {
    if (text.empty()) return false;
    const unsigned char first = static_cast<unsigned char>(text[0]);
    if (!(std::isalpha(first) != 0 || first == '_')) return false;
    for (unsigned char c : text) {
        if (!(std::isalnum(c) != 0 || c == '_')) return false;
    }
    return true;
}

std::string renameJson(const Document& doc, const Json& params) {
    const Json* pos = params.find("position");
    const Json* newName = params.find("newName");
    if (!pos || !newName) return "null";
    const std::string replacement = newName->stringOr();
    if (!isValidIdentifier(replacement)) return "null";
    int line = 0, character = 0;
    if (const Json* l = pos->find("line")) line = l->intOr();
    if (const Json* c = pos->find("character")) character = c->intOr();
    const std::vector<Token> tokens = lexDocument(doc);
    Token hit;
    if (!tokenAtPosition(tokens, line, character, hit)) return "null";
    std::string edits = "[";
    bool first = true;
    for (const Token& t : findAllIdentifiers(tokens, hit.text)) {
        if (!first) edits += ",";
        first = false;
        edits += "{\"range\":" + rangeJson(t.line, t.column, static_cast<int>(t.text.size())) +
                 ",\"newText\":" + quoteJson(replacement) + "}";
    }
    edits += "]";
    return "{\"changes\":{" + quoteJson(doc.uri) + ":" + edits + "}}";
}

// MKOD 1.0.2: `textDocument/prepareRename` returns the identifier range and its
// current text when a rename is possible, `null` otherwise.
std::string prepareRenameJson(const Document& doc, const Json& params) {
    const Json* pos = params.find("position");
    if (!pos) return "null";
    int line = 0, character = 0;
    if (const Json* l = pos->find("line")) line = l->intOr();
    if (const Json* c = pos->find("character")) character = c->intOr();
    const std::vector<Token> tokens = lexDocument(doc);
    Token hit;
    if (!tokenAtPosition(tokens, line, character, hit)) return "null";
    return "{\"range\":" + rangeJson(hit.line, hit.column, static_cast<int>(hit.text.size())) +
           ",\"placeholder\":" + quoteJson(hit.text) + "}";
}

// Built-in function signatures shown by `textDocument/signatureHelp`.
struct SignatureDoc {
    const char* label;
    const char* doc;
};

const std::vector<SignatureDoc>& signatureDocs() {
    static const std::vector<SignatureDoc> docs = {
        {"print_line(text)", "std.io: writes a string followed by a newline."},
        {"print(value)", "std.io: prints an i32 followed by a newline."},
        {"print_i64(value)", "std.io: prints an i64 followed by a newline."},
        {"print_f64(value)", "std.io: prints an f64 followed by a newline."},
        {"len(value)", "Built-in: length of an array or string."},
        {"substr(start, count)", "str: clamped substring."},
        {"find(needle)", "str: first index of a substring or -1."},
        {"find_from(needle, start)", "str: first index at/after start or -1."},
        {"replace(from, to)", "str: replace every occurrence."},
        {"split(separator)", "str: split on a separator."},
        {"trim()", "str: strip leading/trailing whitespace."},
        {"repeat(count)", "str: repeat the text count times."},
        {"contains(needle)", "str/array: membership test."},
        {"push(value)", "array: append a value."},
        {"pop()", "array: remove and return the last value."},
        {"join(separator)", "array: join string elements."},
        {"sort()", "array: sort in place."},
        {"clear()", "array/string: remove all elements."},
        {"deflate_raw(text)", "std.compress: raw DEFLATE (RFC 1951)."},
        {"inflate_raw(data, max_output)", "std.compress: decode raw DEFLATE."},
        {"zlib_compress(text)", "std.compress: zlib stream (RFC 1950)."},
        {"zlib_decompress(data, max_output)", "std.compress: decode a zlib stream."},
        {"gzip_compress(text)", "std.compress: gzip stream (RFC 1952)."},
        {"gzip_decompress(data, max_output)", "std.compress: decode a gzip stream."},
        {"valid(pattern)", "std.regex: true when the pattern compiles."},
        {"matches(pattern, text)", "std.regex: whole-string match."},
        {"replace(pattern, text, replacement)", "std.regex: replace the first match."},
        {"replace_all(pattern, text, replacement)", "std.regex: replace every match."}
    };
    return docs;
}

// Returns the callee name and the active argument index for the cursor, or
// false when the position is not inside a call's argument list.
bool callContextAt(const std::string& text, int line, int character, std::string& callee,
                   int& activeParameter) {
    int currentLine = 0;
    size_t start = 0;
    while (start < text.size() && currentLine < line) {
        if (text[start] == '\n') ++currentLine;
        ++start;
    }
    if (currentLine != line) return false;
    size_t end = text.find('\n', start);
    if (end == std::string::npos) end = text.size();
    const std::string lineText = text.substr(start, end - start);
    size_t pos = static_cast<size_t>(std::max(0, character));
    if (pos > lineText.size()) pos = lineText.size();
    int depth = 0;
    int commas = 0;
    size_t open = std::string::npos;
    for (size_t i = pos; i > 0; --i) {
        const char c = lineText[i - 1];
        if (c == ')') ++depth;
        else if (c == '(') {
            if (depth == 0) { open = i - 1; break; }
            --depth;
        }
    }
    if (open == std::string::npos) return false;
    for (size_t i = open + 1; i < pos; ++i) {
        if (lineText[i] == ',') ++commas;
    }
    activeParameter = commas;
    size_t nameEnd = open;
    while (nameEnd > 0 && (std::isalnum(static_cast<unsigned char>(lineText[nameEnd - 1])) != 0 ||
                           lineText[nameEnd - 1] == '_' || lineText[nameEnd - 1] == '.'))
        --nameEnd;
    callee = lineText.substr(nameEnd, open - nameEnd);
    return !callee.empty();
}

// Renders a syntactic type expression for a signature label.
std::string typeExprText(const TypeExprPtr& type);

std::string typeExprTextImpl(const TypeExpr& type) {
    switch (type.kind) {
        case TypeExprKind::Named: {
            const auto& named = static_cast<const NamedTypeExpr&>(type);
            std::string out;
            for (size_t i = 0; i < named.path.size(); ++i) {
                if (i) out += ".";
                out += named.path[i];
            }
            return out;
        }
        case TypeExprKind::Pointer:
            return "*" + typeExprText(static_cast<const PointerTypeExpr&>(type).inner);
        case TypeExprKind::Reference:
            return "&" + typeExprText(static_cast<const ReferenceTypeExpr&>(type).inner);
        case TypeExprKind::Array:
            return "[" + typeExprText(static_cast<const ArrayTypeExpr&>(type).elem) + "]";
        case TypeExprKind::Fn: {
            const auto& fn = static_cast<const FnTypeExpr&>(type);
            std::string out = "fn(";
            for (size_t i = 0; i < fn.params.size(); ++i) {
                if (i) out += ", ";
                out += typeExprText(fn.params[i]);
            }
            out += ")";
            if (fn.ret) out += " -> " + typeExprText(fn.ret);
            return out;
        }
    }
    return "?";
}

std::string typeExprText(const TypeExprPtr& type) {
    return type ? typeExprTextImpl(*type) : std::string("void");
}

// Signature labels of the functions declared in the buffer itself.
std::vector<std::pair<std::string, std::string>> documentSignatures(const Document& doc) {
    std::vector<std::pair<std::string, std::string>> out;
    Diagnostics diags;
    const std::string source = decodeSourceText(doc.text);
    Lexer lexer(source, doc.path.empty() ? doc.uri : doc.path, diags);
    std::vector<Token> tokens = lexer.run();
    if (diags.hasErrors()) return out;
    Parser parser(std::move(tokens), moduleStemOf(doc.path), diags);
    Module mod = parser.parseModule();
    for (const FuncDeclPtr& fd : mod.funcs) {
        if (!fd) continue;
        std::string label = fd->name;
        // MKOD 1.0.5 stage 1: generic functions show their type parameters.
        if (!fd->typeParams.empty()) {
            label += "<";
            for (size_t i = 0; i < fd->typeParams.size(); ++i) {
                if (i) label += ", ";
                label += fd->typeParams[i];
            }
            label += ">";
        }
        label += "(";
        for (size_t i = 0; i < fd->params.size(); ++i) {
            if (i) label += ", ";
            label += fd->params[i].name + ": " + typeExprText(fd->params[i].type);
        }
        label += ")";
        if (fd->retType) label += " -> " + typeExprText(fd->retType);
        out.emplace_back(fd->name, label);
    }
    return out;
}

std::string signatureHelpJson(const Document& doc, const Json& params) {
    const Json* pos = params.find("position");
    if (!pos) return "null";
    int line = 0, character = 0;
    if (const Json* l = pos->find("line")) line = l->intOr();
    if (const Json* c = pos->find("character")) character = c->intOr();
    std::string callee;
    int active = 0;
    if (!callContextAt(doc.text, line, character, callee, active)) return "null";
    // A qualified call (`mod.name(`) matches the plain function name too.
    const std::string bare = callee.substr(callee.rfind('.') == std::string::npos
                                               ? 0
                                               : callee.rfind('.') + 1);
    std::string out = "{\"signatures\":[";
    bool first = true;
    auto addSignature = [&](const std::string& label, const std::string& documentation) {
        if (!first) out += ",";
        first = false;
        out += "{\"label\":" + quoteJson(label) + ",\"documentation\":" +
               quoteJson(documentation) + "}";
    };
    for (const auto& entry : documentSignatures(doc)) {
        if (entry.first == callee || entry.first == bare)
            addSignature(entry.second, "fn " + entry.first + " declared in this file.");
    }
    for (const SignatureDoc& entry : signatureDocs()) {
        const std::string label(entry.label);
        const size_t paren = label.find('(');
        const std::string name = paren == std::string::npos ? label : label.substr(0, paren);
        if (name == callee || name == bare) addSignature(label, entry.doc);
    }
    if (first) return "null";
    out += "],\"activeSignature\":0,\"activeParameter\":" + std::to_string(active) + "}";
    return out;
}

// Every top-level declaration of every open document, for `workspace/symbol`.
std::string workspaceSymbolsJson(const std::map<std::string, Document>& documents,
                                 const std::string& query) {
    const std::string needle = lowerAscii(query);
    std::string out = "[";
    bool first = true;
    auto add = [&](const Document& doc, const std::string& name, int kind, const SourceLoc& loc) {
        if (name.empty()) return;
        if (!needle.empty() && lowerAscii(name).find(needle) == std::string::npos) return;
        if (!first) out += ",";
        first = false;
        const int line = std::max(0, loc.line - 1);
        const int col = std::max(0, loc.column - 1);
        out += "{\"name\":" + quoteJson(name) + ",\"kind\":" + std::to_string(kind) +
               ",\"location\":{\"uri\":" + quoteJson(doc.uri) + ",\"range\":{\"start\":" +
               positionJson(line, col) + ",\"end\":" + positionJson(line, col + 1) + "}}}";
    };
    for (const auto& entry : documents) {
        const Document& doc = entry.second;
        Diagnostics diags;
        const std::string source = decodeSourceText(doc.text);
        Lexer lexer(source, doc.path.empty() ? doc.uri : doc.path, diags);
        std::vector<Token> tokens = lexer.run();
        if (diags.hasErrors()) continue;
        Parser parser(std::move(tokens), moduleStemOf(doc.path), diags);
        Module mod = parser.parseModule();
        for (const FuncDeclPtr& fd : mod.funcs) if (fd) add(doc, fd->name, 12, fd->loc);
        for (const StructDeclPtr& sd : mod.structs) if (sd) add(doc, sd->name, 23, sd->loc);
        for (const EnumDeclPtr& ed : mod.enums) if (ed) add(doc, ed->name, 10, ed->loc);
        for (const auto& gd : mod.globals) if (gd) add(doc, gd->name, 13, gd->loc);
    }
    return out + "]";
}

std::string documentSymbolsJson(const Document& doc) {
    Diagnostics diags;
    const std::string source = decodeSourceText(doc.text);
    Lexer lexer(source, doc.path.empty() ? doc.uri : doc.path, diags);
    std::vector<Token> tokens = lexer.run();
    if (diags.hasErrors()) return "[]";
    Parser parser(std::move(tokens), moduleStemOf(doc.path), diags);
    Module mod = parser.parseModule();
    std::string out = "[";
    bool first = true;
    auto add = [&](const std::string& name, int kind, const SourceLoc& loc) {
        if (name.empty()) return;
        if (!first) out += ",";
        first = false;
        const int line = std::max(0, loc.line - 1);
        const int col = std::max(0, loc.column - 1);
        out += "{\"name\":" + quoteJson(name) + ",\"kind\":" + std::to_string(kind) +
               ",\"location\":{\"uri\":" + quoteJson(doc.uri) + ",\"range\":{\"start\":" +
               positionJson(line, col) + ",\"end\":" + positionJson(line, col + 1) + "}}}";
    };
    for (const FuncDeclPtr& fd : mod.funcs) if (fd) add(fd->name, 12, fd->loc);
    for (const StructDeclPtr& sd : mod.structs) if (sd) add(sd->name, 23, sd->loc);
    for (const EnumDeclPtr& ed : mod.enums) if (ed) add(ed->name, 10, ed->loc);
    for (const auto& gd : mod.globals) if (gd) add(gd->name, 13, gd->loc);
    out += "]";
    return out;
}

std::string formattingEditsJson(const Document& doc) {
    const std::string formatted = formatMkodSource(doc.text);
    int endLine = 0;
    size_t lastNewline = std::string::npos;
    for (size_t i = 0; i < doc.text.size(); ++i) {
        if (doc.text[i] == '\n') { ++endLine; lastNewline = i; }
    }
    int endCharacter = 0;
    if (lastNewline == std::string::npos) endCharacter = static_cast<int>(doc.text.size());
    else endCharacter = static_cast<int>(doc.text.size() - lastNewline - 1);
    if (doc.text.empty()) { endLine = 0; endCharacter = 0; }
    return "[{\"range\":{\"start\":" + positionJson(0, 0) + ",\"end\":" +
           positionJson(endLine, endCharacter) + "},\"newText\":" + quoteJson(formatted) + "}]";
}

const char* kInitializeResult =
    "{\"capabilities\":{\"textDocumentSync\":1,\"completionProvider\":{\"triggerCharacters\":[\".\",\":\"]},"
    "\"hoverProvider\":true,\"documentFormattingProvider\":true,\"documentSymbolProvider\":true,"
    "\"definitionProvider\":true,\"referencesProvider\":true,"
    "\"renameProvider\":{\"prepareProvider\":true},"
    "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]},"
    "\"workspaceSymbolProvider\":true},"
    "\"serverInfo\":{\"name\":\"markk-lsp\",\"version\":\"" MKOD_VERSION "\"}}";

std::string textDocumentUri(const Json& params) {
    const Json* td = params.find("textDocument");
    if (!td) return std::string();
    const Json* uri = td->find("uri");
    return uri ? uri->stringOr() : std::string();
}

}  // namespace

int runLanguageServer(const std::string& stdDir, bool verbose) {
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    std::map<std::string, Document> documents;
    bool shutdownRequested = false;
    for (;;) {
        int contentLength = 0;
        bool headersDone = false;
        bool eof = false;
        std::string line;
        for (;;) {
            const int ch = std::cin.get();
            if (ch == EOF) { eof = true; break; }
            if (ch == '\n') {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) { headersDone = true; break; }
                if (line.rfind("Content-Length:", 0) == 0) contentLength = std::atoi(line.c_str() + 15);
                line.clear();
            } else line.push_back(static_cast<char>(ch));
        }
        if (eof) break;
        if (!headersDone || contentLength <= 0) continue;
        std::string body(static_cast<size_t>(contentLength), '\0');
        std::cin.read(body.data(), contentLength);
        if (std::cin.gcount() != contentLength) break;
        Json root;
        JsonParser parser(body);
        if (!parser.parse(root)) continue;
        const Json* methodJ = root.find("method");
        if (!methodJ) continue;
        const std::string method = methodJ->stringOr();
        const Json* idJ = root.find("id");
        const bool hasId = idJ != nullptr;
        const std::string idRaw = hasId ? serializeJson(*idJ) : std::string();
        Json params;
        if (const Json* pJ = root.find("params")) params = *pJ;
        if (verbose) std::cerr << "[markk-lsp] " << method << "\n";

        if (method == "initialize") {
            bool strictValue = false;
            if (readStrictSetting(params.find("initializationOptions"), strictValue)) {
                gStrictRequested = strictValue;
            }
            if (hasId) sendResponse(idRaw, kInitializeResult);
            continue;
        }
        if (method == "initialized") continue;
        if (method == "workspace/didChangeConfiguration") {
            // MKOD 1.0.5 stage 6: `settings.markk.strict` switches the
            // ownership checks (MK3060-MK3065) for every open buffer.
            bool strictValue = false;
            if (readStrictSetting(params.find("settings"), strictValue)) {
                gStrictRequested = strictValue;
                for (const auto& entry : documents) publishDiagnostics(entry.second, stdDir);
            }
            continue;
        }
        if (method == "shutdown") {
            shutdownRequested = true;
            if (hasId) sendResponse(idRaw, "null");
            continue;
        }
        if (method == "exit") return shutdownRequested ? 0 : 1;

        if (method == "textDocument/didOpen") {
            const Json* td = params.find("textDocument");
            if (!td) continue;
            Document doc;
            if (const Json* uri = td->find("uri")) doc.uri = uri->stringOr();
            if (const Json* text = td->find("text")) doc.text = text->stringOr();
            doc.path = uriToPath(doc.uri);
            documents[doc.uri] = doc;
            publishDiagnostics(doc, stdDir);
            continue;
        }
        if (method == "textDocument/didChange" || method == "textDocument/didSave") {
            const std::string uri = textDocumentUri(params);
            if (uri.empty()) continue;
            auto it = documents.find(uri);
            if (it == documents.end()) {
                Document doc;
                doc.uri = uri;
                doc.path = uriToPath(uri);
                it = documents.emplace(uri, doc).first;
            }
            if (method == "textDocument/didChange") {
                const Json* changes = params.find("contentChanges");
                if (changes && changes->type == Json::Type::Array && !changes->array.empty()) {
                    const Json* text = changes->array.back().find("text");
                    if (text) it->second.text = text->stringOr();
                }
            } else if (const Json* text = params.find("text")) {
                it->second.text = text->stringOr();
            } else {
                std::string disk;
                if (!it->second.path.empty() && readTextFile(it->second.path, disk))
                    it->second.text = disk;
            }
            publishDiagnostics(it->second, stdDir);
            continue;
        }
        if (method == "textDocument/didClose") {
            const std::string uri = textDocumentUri(params);
            documents.erase(uri);
            sendNotification("textDocument/publishDiagnostics",
                             "{\"uri\":" + quoteJson(uri) + ",\"diagnostics\":[]}");
            continue;
        }
        if (method == "textDocument/completion") {
            if (hasId) sendResponse(idRaw, completionItemsJson());
            continue;
        }
        if (method == "textDocument/hover") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            std::string result = "null";
            auto it = documents.find(uri);
            if (it != documents.end()) {
                const Json* pos = params.find("position");
                int posLine = 0, character = 0;
                if (pos) {
                    if (const Json* l = pos->find("line")) posLine = l->intOr();
                    if (const Json* c = pos->find("character")) character = c->intOr();
                }
                const std::string word = wordAt(it->second.text, posLine, character);
                const std::string text = hoverTextFor(word);
                if (!text.empty()) {
                    result = "{\"contents\":{\"kind\":\"markdown\",\"value\":" + quoteJson(text) + "}}";
                }
            }
            sendResponse(idRaw, result);
            continue;
        }
        if (method == "textDocument/documentSymbol") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "[]" : documentSymbolsJson(it->second));
            continue;
        }
        if (method == "textDocument/formatting") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "[]" : formattingEditsJson(it->second));
            continue;
        }
        if (method == "textDocument/definition") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "null" : definitionJson(it->second, params));
            continue;
        }
        if (method == "textDocument/references") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "[]" : referencesJson(it->second, params));
            continue;
        }
        if (method == "textDocument/rename") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "null" : renameJson(it->second, params));
            continue;
        }
        if (method == "textDocument/prepareRename") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "null"
                                                      : prepareRenameJson(it->second, params));
            continue;
        }
        if (method == "textDocument/signatureHelp") {
            if (!hasId) continue;
            const std::string uri = textDocumentUri(params);
            auto it = documents.find(uri);
            sendResponse(idRaw, it == documents.end() ? "null"
                                                      : signatureHelpJson(it->second, params));
            continue;
        }
        if (method == "workspace/symbol") {
            if (!hasId) continue;
            const Json* queryJ = params.find("query");
            const std::string query = queryJ ? queryJ->stringOr() : std::string();
            sendResponse(idRaw, workspaceSymbolsJson(documents, query));
            continue;
        }
        if (hasId) sendError(idRaw, -32601, "Method not found: " + method);
    }
    return 0;
}

}  // namespace mkod






