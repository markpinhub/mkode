// rt_json.cpp - MKOD runtime: JSON parser, writer and DOM builder.
//
// `mk_json_parse` returns an opaque root handle. Every child handle handed out
// by `mk_json_get` / `mk_json_at` is owned by the same root, so a single
// `mk_json_free(root)` releases the whole document.
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

extern "C" void mk_rt_set_last_error(const char* message);

namespace {

struct Node {
    enum class Kind { Null, Bool, Number, String, Array, Object } kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<std::unique_ptr<Node>> items;   // array elements / object values
    std::vector<std::string> keys;              // object keys (parallel to items)

    Node* child(const std::string& key) const;
};

struct JsonRoot;

struct JsonRef {
    JsonRoot* root = nullptr;
    Node* node = nullptr;
    bool ownsRoot = false;
};

struct JsonRoot {
    std::unique_ptr<Node> root;
    std::vector<std::unique_ptr<JsonRef>> refs;

    JsonRef* makeRef(Node* node, bool owns = false) {
        auto ref = std::make_unique<JsonRef>();
        ref->root = this;
        ref->node = node;
        ref->ownsRoot = owns;
        JsonRef* raw = ref.get();
        refs.push_back(std::move(ref));
        return raw;
    }
};

Node* Node::child(const std::string& key) const {
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] == key) return items[i].get();
    }
    return nullptr;
}

class Parser {
public:
    Parser(const std::string& text) : text_(text) {}

    Node* parse(std::string& error) {
        skipSpace();
        Node* value = parseValue(0);
        if (value == nullptr) {
            error = error_;
            errorPos_ = errorPosHint_;
            return nullptr;
        }
        skipSpace();
        if (pos_ != text_.size()) {
            error = "unexpected trailing characters at offset " + std::to_string(pos_);
            errorPos_ = static_cast<int>(pos_);
            return nullptr;
        }
        return value;
    }

    int errorPos() const { return errorPos_; }

private:
    const std::string& text_;
    size_t pos_ = 0;
    std::string error_;
    int errorPos_ = -1;
    int errorPosHint_ = -1;

    void skipSpace() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    bool fail(const std::string& message) {
        if (error_.empty()) {
            error_ = message + " at offset " + std::to_string(pos_);
            errorPosHint_ = static_cast<int>(pos_);
        }
        return false;
    }

    std::unique_ptr<Node> make(Node::Kind kind) {
        auto node = std::make_unique<Node>();
        node->kind = kind;
        return node;
    }

    Node* parseValue(int depth) {
        if (depth > 200) {
            fail("nesting too deep");
            return nullptr;
        }
        skipSpace();
        if (pos_ >= text_.size()) {
            fail("unexpected end of input");
            return nullptr;
        }
        const char c = text_[pos_];
        if (c == '{') return parseObject(depth);
        if (c == '[') return parseArray(depth);
        if (c == '"') {
            std::string text;
            if (!parseString(text)) return nullptr;
            auto node = make(Node::Kind::String);
            node->text = std::move(text);
            return node.release();
        }
        if (c == 't' && text_.compare(pos_, 4, "true") == 0) {
            pos_ += 4;
            auto node = make(Node::Kind::Bool);
            node->boolean = true;
            return node.release();
        }
        if (c == 'f' && text_.compare(pos_, 5, "false") == 0) {
            pos_ += 5;
            auto node = make(Node::Kind::Bool);
            node->boolean = false;
            return node.release();
        }
        if (c == 'n' && text_.compare(pos_, 4, "null") == 0) {
            pos_ += 4;
            return make(Node::Kind::Null).release();
        }
        return parseNumber();
    }

    Node* parseNumber() {
        const size_t start = pos_;
        if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
        while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '-' || text_[pos_] == '+')) ++pos_;
            while (pos_ < text_.size() && text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        }
        if (pos_ == start) {
            fail("expected a value");
            return nullptr;
        }
        const std::string numberText = text_.substr(start, pos_ - start);
        char* end = nullptr;
        const double value = std::strtod(numberText.c_str(), &end);
        if (end == nullptr || *end != '\0') {
            fail("invalid number");
            return nullptr;
        }
        auto node = make(Node::Kind::Number);
        node->number = value;
        return node.release();
    }
    static void appendUtf8(std::string& out, unsigned code) {
        if (code <= 0x7F) {
            out.push_back(static_cast<char>(code));
        } else if (code <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    bool parseHex4(unsigned& value) {
        if (pos_ + 4 > text_.size()) return fail("truncated escape");
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            value <<= 4;
            if (c >= '0' && c <= '9') value |= static_cast<unsigned>(c - '0');
            else if (c >= 'a' && c <= 'f') value |= static_cast<unsigned>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value |= static_cast<unsigned>(c - 'A' + 10);
            else return fail("invalid escape");
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return fail("expected a string");
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const char c = text_[pos_++];
            if (c == '"') return true;
            if (c != '\\') {
                out.push_back(c);
                continue;
            }
            if (pos_ >= text_.size()) return fail("truncated escape");
            const char escape = text_[pos_++];
            switch (escape) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    unsigned code = 0;
                    if (!parseHex4(code)) return false;
                    if (code >= 0xD800 && code <= 0xDBFF && pos_ + 6 <= text_.size() &&
                        text_[pos_] == '\\' && text_[pos_ + 1] == 'u') {
                        pos_ += 2;
                        unsigned low = 0;
                        if (!parseHex4(low)) return false;
                        appendUtf8(out, 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00));
                    } else {
                        appendUtf8(out, code);
                    }
                    break;
                }
                default: return fail("invalid escape");
            }
        }
        return fail("unterminated string");
    }

    Node* parseArray(int depth) {
        ++pos_;  // '['
        auto node = make(Node::Kind::Array);
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == ']') {
            ++pos_;
            return node.release();
        }
        while (true) {
            Node* item = parseValue(depth + 1);
            if (item == nullptr) return nullptr;
            node->items.emplace_back(item);
            skipSpace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return node.release();
            }
            fail("expected ',' or ']'");
            return nullptr;
        }
    }

    Node* parseObject(int depth) {
        ++pos_;  // '{'
        auto node = make(Node::Kind::Object);
        skipSpace();
        if (pos_ < text_.size() && text_[pos_] == '}') {
            ++pos_;
            return node.release();
        }
        while (true) {
            skipSpace();
            std::string key;
            if (!parseString(key)) return nullptr;
            skipSpace();
            if (pos_ >= text_.size() || text_[pos_] != ':') {
                fail("expected ':'");
                return nullptr;
            }
            ++pos_;
            Node* value = parseValue(depth + 1);
            if (value == nullptr) return nullptr;
            node->keys.push_back(std::move(key));
            node->items.emplace_back(value);
            skipSpace();
            if (pos_ < text_.size() && text_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return node.release();
            }
            fail("expected ',' or '}'");
            return nullptr;
        }
    }
};

// Writes `text` as a JSON string. With `asciiOnly` every non-ASCII code point
// is escaped as \uXXXX (UTF-8 input is decoded first).
void writeString(const std::string& text, std::string& out, bool asciiOnly = false) {
    out.push_back('"');
    for (size_t i = 0; i < text.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c >= 0x80 && asciiOnly) {
            // Decode one UTF-8 sequence and emit \uXXXX (or a surrogate pair).
            unsigned cp = 0xFFFD;
            size_t extra = 0;
            if (c >= 0xC2 && c <= 0xDF && i + 1 < text.size()) {
                cp = ((c & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F);
                extra = 1;
            } else if (c >= 0xE0 && c <= 0xEF && i + 2 < text.size()) {
                cp = ((c & 0x0F) << 12) |
                     ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 6) |
                     (static_cast<unsigned char>(text[i + 2]) & 0x3F);
                extra = 2;
            } else if (c >= 0xF0 && c <= 0xF4 && i + 3 < text.size()) {
                cp = ((c & 0x07) << 18) |
                     ((static_cast<unsigned char>(text[i + 1]) & 0x3F) << 12) |
                     ((static_cast<unsigned char>(text[i + 2]) & 0x3F) << 6) |
                     (static_cast<unsigned char>(text[i + 3]) & 0x3F);
                extra = 3;
            }
            i += extra;
            char buffer[16];
            if (cp >= 0x10000) {
                const unsigned high = 0xD800 + ((cp - 0x10000) >> 10);
                const unsigned low = 0xDC00 + ((cp - 0x10000) & 0x3FF);
                std::snprintf(buffer, sizeof(buffer), "\\u%04x\\u%04x", high, low);
            } else {
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", cp);
            }
            out += buffer;
            continue;
        }
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (c < 0x20) {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "\\u%04x", c);
                    out += buffer;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    out.push_back('"');
}

void writeNumber(double value, std::string& out) {
    if (!std::isfinite(value)) {
        out += "null";
        return;
    }
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
    out.append(buffer, result.ptr);
}

void writeValueEx(const Node* node, std::string& out, int depth, int width, bool asciiOnly) {
    const bool pretty = width > 0;
    const std::string pad(static_cast<size_t>(depth) * static_cast<size_t>(width), ' ');
    const std::string padInner(static_cast<size_t>(depth + 1) * static_cast<size_t>(width), ' ');
    switch (node->kind) {
        case Node::Kind::Null: out += "null"; return;
        case Node::Kind::Bool: out += node->boolean ? "true" : "false"; return;
        case Node::Kind::Number: writeNumber(node->number, out); return;
        case Node::Kind::String: writeString(node->text, out, asciiOnly); return;
        case Node::Kind::Array: {
            out.push_back('[');
            if (!node->items.empty()) {
                if (pretty) out.push_back('\n');
                for (size_t i = 0; i < node->items.size(); ++i) {
                    if (pretty) out += padInner;
                    writeValueEx(node->items[i].get(), out, depth + 1, width, asciiOnly);
                    if (i + 1 < node->items.size()) out.push_back(',');
                    if (pretty) out.push_back('\n');
                }
                if (pretty) out += pad;
            }
            out.push_back(']');
            return;
        }
        case Node::Kind::Object: {
            out.push_back('{');
            if (!node->items.empty()) {
                if (pretty) out.push_back('\n');
                for (size_t i = 0; i < node->items.size(); ++i) {
                    if (pretty) out += padInner;
                    writeString(node->keys[i], out, asciiOnly);
                    out.push_back(':');
                    if (pretty) out.push_back(' ');
                    writeValueEx(node->items[i].get(), out, depth + 1, width, asciiOnly);
                    if (i + 1 < node->items.size()) out.push_back(',');
                    if (pretty) out.push_back('\n');
                }
                if (pretty) out += pad;
            }
            out.push_back('}');
            return;
        }
    }
}

// The message and offset of the last parse error ("" / -1 after a success).
std::string& jsonErrorStorage() {
    static std::string message;
    return message;
}
int& jsonErrorPosStorage() {
    static int position = -1;
    return position;
}

void writeValue(const Node* node, std::string& out, int indent, bool pretty) {
    writeValueEx(node, out, indent, pretty ? 2 : 0, false);
}

JsonRef* refOf(void* handle) { return static_cast<JsonRef*>(handle); }

}  // namespace

extern "C" {
void* mk_json_parse(const char* text) {
    if (text == nullptr) return nullptr;
    // `Parser` keeps a reference to the string it is given, so it must outlive
    // the parser: bind the C string to a local std::string first. Passing the
    // temporary `std::string(text)` directly left a dangling reference and made
    // parsing fail at random depending on allocator reuse.
    const std::string source(text);
    Parser parser(source);
    std::string error;
    Node* node = parser.parse(error);
    if (node == nullptr) {
        jsonErrorStorage() = error.empty() ? "invalid JSON" : error;
        jsonErrorPosStorage() = parser.errorPos();
        mk_rt_set_last_error(jsonErrorStorage().c_str());
        return nullptr;
    }
    jsonErrorStorage().clear();
    jsonErrorPosStorage() = -1;
    auto* root = new JsonRoot();
    root->root.reset(node);
    return root->makeRef(node, true);
}

void* mk_json_new_object() {
    auto* root = new JsonRoot();
    auto node = std::make_unique<Node>();
    node->kind = Node::Kind::Object;
    Node* raw = node.get();
    root->root = std::move(node);
    return root->makeRef(raw, true);
}

void* mk_json_new_array() {
    auto* root = new JsonRoot();
    auto node = std::make_unique<Node>();
    node->kind = Node::Kind::Array;
    Node* raw = node.get();
    root->root = std::move(node);
    return root->makeRef(raw, true);
}

void mk_json_free(void* handle) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr) return;
    if (ref->ownsRoot && ref->root != nullptr) delete ref->root;
}

int32_t mk_json_kind(void* handle) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr) return -1;
    return static_cast<int32_t>(ref->node->kind);
}

int32_t mk_json_bool(void* handle) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || ref->node->kind != Node::Kind::Bool) return 0;
    return ref->node->boolean ? 1 : 0;
}

double mk_json_number(void* handle) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || ref->node->kind != Node::Kind::Number) return 0.0;
    return ref->node->number;
}

void mk_json_string(void* handle, void* out) {
    if (out == nullptr) return;
    JsonRef* ref = refOf(handle);
    std::string value;
    if (ref != nullptr && ref->node != nullptr) {
        if (ref->node->kind == Node::Kind::String) value = ref->node->text;
        else if (ref->node->kind == Node::Kind::Number) writeNumber(ref->node->number, value);
        else if (ref->node->kind == Node::Kind::Bool) value = ref->node->boolean ? "true" : "false";
    }
    *static_cast<std::string*>(out) = value;
}

int32_t mk_json_len(void* handle) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr) return 0;
    return static_cast<int32_t>(ref->node->items.size());
}

void* mk_json_at(void* handle, int32_t index) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || index < 0 ||
        static_cast<size_t>(index) >= ref->node->items.size()) {
        return nullptr;
    }
    return ref->root->makeRef(ref->node->items[static_cast<size_t>(index)].get());
}

void mk_json_key_at(void* handle, int32_t index, void* out) {
    if (out == nullptr) return;
    JsonRef* ref = refOf(handle);
    std::string key;
    if (ref != nullptr && ref->node != nullptr && index >= 0 &&
        static_cast<size_t>(index) < ref->node->keys.size()) {
        key = ref->node->keys[static_cast<size_t>(index)];
    }
    *static_cast<std::string*>(out) = key;
}

void* mk_json_get(void* handle, const char* key) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || key == nullptr) return nullptr;
    Node* found = ref->node->child(key);
    return found == nullptr ? nullptr : ref->root->makeRef(found);
}

void* mk_json_path(void* handle, const char* path) {
    JsonRef* current = refOf(handle);
    if (current == nullptr || current->node == nullptr || path == nullptr) return nullptr;
    std::string text = path;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t dot = text.find('.', pos);
        if (dot == std::string::npos) dot = text.size();
        std::string segment = text.substr(pos, dot - pos);
        if (!segment.empty()) {
            const size_t bracket = segment.find('[');
            if (bracket != std::string::npos && segment.back() == ']') {
                const std::string key = segment.substr(0, bracket);
                if (!key.empty()) {
                    Node* child = current->node->child(key);
                    if (child == nullptr) return nullptr;
                    current = current->root->makeRef(child);
                }
                const int32_t index = std::atoi(segment.c_str() + bracket + 1);
                if (index < 0 || static_cast<size_t>(index) >= current->node->items.size()) {
                    return nullptr;
                }
                current = current->root->makeRef(
                    current->node->items[static_cast<size_t>(index)].get());
            } else {
                Node* child = current->node->child(segment);
                if (child == nullptr) return nullptr;
                current = current->root->makeRef(child);
            }
        }
        if (dot == text.size()) break;
        pos = dot + 1;
    }
    return current;
}

int32_t mk_json_has(void* handle, const char* key) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || key == nullptr) return 0;
    return ref->node->child(key) != nullptr ? 1 : 0;
}

void mk_json_write(void* handle, int32_t pretty, void* out) {
    if (out == nullptr) return;
    JsonRef* ref = refOf(handle);
    std::string text;
    if (ref != nullptr && ref->node != nullptr) writeValue(ref->node, text, 0, pretty != 0);
    *static_cast<std::string*>(out) = text;
}

// MKOD 1.0.3: writes with a custom indent width (pretty) or compact (width 0)
// and optionally escapes every non-ASCII code point as \uXXXX.
void mk_json_write_ex(void* handle, int32_t indent, int32_t ascii_only, void* out) {
    if (out == nullptr) return;
    JsonRef* ref = refOf(handle);
    std::string text;
    if (ref != nullptr && ref->node != nullptr) {
        writeValueEx(ref->node, text, 0, indent, ascii_only != 0);
    }
    *static_cast<std::string*>(out) = text;
}

// The message of the last parse error ("" after a successful parse).
void mk_json_last_error(void* out) {
    if (out == nullptr) return;
    *static_cast<std::string*>(out) = jsonErrorStorage();
}

// Byte offset in the parsed text where the last parse error was found, or -1.
int32_t mk_json_error_pos() { return jsonErrorPosStorage(); }

// Keys of an object in insertion order ("" when the value is not an object).
int32_t mk_json_keys(void* handle, void* outKeys) {
    if (outKeys == nullptr) return 0;
    auto& keys = *static_cast<std::vector<std::string>*>(outKeys);
    keys.clear();
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || ref->node->kind != Node::Kind::Object) return 0;
    keys = ref->node->keys;
    return static_cast<int32_t>(keys.size());
}

// Replaces the value of an array element (or appends when index == count).
// (Defined after appendChild below.)
// Removes an object member by key or an array element by index.
int32_t mk_json_remove(void* handle, const char* key) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || key == nullptr) return 0;
    if (ref->node->kind != Node::Kind::Object) return 0;
    for (size_t i = 0; i < ref->node->keys.size(); ++i) {
        if (ref->node->keys[i] == key) {
            ref->node->keys.erase(ref->node->keys.begin() + static_cast<std::ptrdiff_t>(i));
            ref->node->items.erase(ref->node->items.begin() + static_cast<std::ptrdiff_t>(i));
            return 1;
        }
    }
    return 0;
}

int32_t mk_json_remove_at(void* handle, int32_t index) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr) return 0;
    if (ref->node->kind != Node::Kind::Array) return 0;
    if (index < 0 || static_cast<size_t>(index) >= ref->node->items.size()) return 0;
    ref->node->items.erase(ref->node->items.begin() + index);
    return 1;
}

static Node* ensureChild(JsonRef* ref, const char* key, Node::Kind kind) {
    if (ref == nullptr || ref->node == nullptr || key == nullptr) return nullptr;
    ref->node->kind = Node::Kind::Object;
    Node* existing = ref->node->child(key);
    if (existing != nullptr) {
        existing->kind = kind;
        existing->text.clear();
        existing->items.clear();
        existing->keys.clear();
        existing->boolean = false;
        existing->number = 0.0;
        return existing;
    }
    auto created = std::make_unique<Node>();
    created->kind = kind;
    Node* raw = created.get();
    ref->node->keys.push_back(key);
    ref->node->items.emplace_back(std::move(created));
    return raw;
}

static Node* appendChild(JsonRef* ref, Node::Kind kind) {
    if (ref == nullptr || ref->node == nullptr) return nullptr;
    ref->node->kind = Node::Kind::Array;
    auto created = std::make_unique<Node>();
    created->kind = kind;
    Node* raw = created.get();
    ref->node->items.emplace_back(std::move(created));
    return raw;
}

int32_t mk_json_set_str(void* handle, const char* key, const char* value) {
    JsonRef* ref = refOf(handle);
    Node* node = ensureChild(ref, key, Node::Kind::String);
    if (node == nullptr) return 0;
    node->text = value == nullptr ? std::string() : std::string(value);
    return 1;
}

int32_t mk_json_set_num(void* handle, const char* key, double value) {
    Node* node = ensureChild(refOf(handle), key, Node::Kind::Number);
    if (node == nullptr) return 0;
    node->number = value;
    return 1;
}

int32_t mk_json_set_int(void* handle, const char* key, int64_t value) {
    Node* node = ensureChild(refOf(handle), key, Node::Kind::Number);
    if (node == nullptr) return 0;
    node->number = static_cast<double>(value);
    return 1;
}

int32_t mk_json_set_bool(void* handle, const char* key, int32_t value) {
    Node* node = ensureChild(refOf(handle), key, Node::Kind::Bool);
    if (node == nullptr) return 0;
    node->boolean = value != 0;
    return 1;
}

int32_t mk_json_set_null(void* handle, const char* key) {
    return ensureChild(refOf(handle), key, Node::Kind::Null) != nullptr ? 1 : 0;
}

void* mk_json_set_obj(void* handle, const char* key) {
    JsonRef* ref = refOf(handle);
    Node* node = ensureChild(ref, key, Node::Kind::Object);
    return node == nullptr ? nullptr : ref->root->makeRef(node);
}

void* mk_json_set_arr(void* handle, const char* key) {
    JsonRef* ref = refOf(handle);
    Node* node = ensureChild(ref, key, Node::Kind::Array);
    return node == nullptr ? nullptr : ref->root->makeRef(node);
}

void* mk_json_push_obj(void* handle) {
    JsonRef* ref = refOf(handle);
    Node* node = appendChild(ref, Node::Kind::Object);
    return node == nullptr ? nullptr : ref->root->makeRef(node);
}

void* mk_json_push_arr(void* handle) {
    JsonRef* ref = refOf(handle);
    Node* node = appendChild(ref, Node::Kind::Array);
    return node == nullptr ? nullptr : ref->root->makeRef(node);
}

int32_t mk_json_push_str(void* handle, const char* value) {
    Node* node = appendChild(refOf(handle), Node::Kind::String);
    if (node == nullptr) return 0;
    node->text = value == nullptr ? std::string() : std::string(value);
    return 1;
}

int32_t mk_json_push_num(void* handle, double value) {
    Node* node = appendChild(refOf(handle), Node::Kind::Number);
    if (node == nullptr) return 0;
    node->number = value;
    return 1;
}

int32_t mk_json_push_bool(void* handle, int32_t value) {
    Node* node = appendChild(refOf(handle), Node::Kind::Bool);
    if (node == nullptr) return 0;
    node->boolean = value != 0;
    return 1;
}

// Replaces the value of an array element (or appends when index == count).
int32_t mk_json_set_at(void* handle, int32_t index, const char* value) {
    JsonRef* ref = refOf(handle);
    if (ref == nullptr || ref->node == nullptr || ref->node->kind != Node::Kind::Array) return 0;
    Node* node = nullptr;
    if (index >= 0 && static_cast<size_t>(index) < ref->node->items.size()) {
        node = ref->node->items[static_cast<size_t>(index)].get();
    } else if (index == static_cast<int32_t>(ref->node->items.size())) {
        node = appendChild(ref, Node::Kind::String);
    } else {
        return 0;
    }
    if (node == nullptr) return 0;
    node->kind = Node::Kind::String;
    node->text = value == nullptr ? "" : value;
    return 1;
}

}  // extern "C"