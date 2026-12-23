// rt_regex.cpp - the MKOD regular expression engine (MKOD 1.0.2, extended 1.0.3).
//
// The pattern is parsed into a small AST, compiled into a bytecode program and
// executed by a backtracking VM that keeps its own stack and an undo trail for
// capture slots. Nothing recurses on the input text, so a hostile pattern
// cannot overflow the stack; a step limit (default 1 000 000, configurable)
// stops catastrophic backtracking.
//
// MKOD 1.0.3 additions: lookahead and lookbehind (?=...) (?!...) (?<=...)
// (?<!...), inline flags (?i) (?m) (?s) (?u) and the scoped form (?i:...),
// \xHH / \uHHHH / \u{...} escapes, POSIX classes [[:alpha:]] ... inside [...],
// named groups (?<name>...) with \k<name> backreferences, and a UTF-8 mode
// (the u flag) with a simplified \p{...} property set.
#include "rt_regex.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace mkod_rt {

namespace {

constexpr int kMaxDepth = 200;
constexpr int kMaxLookDepth = 64;
constexpr uint32_t kMaxCodePoint = 0x10FFFF;

struct Inst {
    enum Op : uint8_t {
        Char, Any, Class, CpChar, CpClass, AnchorStart, AnchorEnd, WordBoundary,
        NotWordBoundary, Split, Jmp, Save, Backref, GuardStart, GuardEnd, Look,
        LookEnd, Match
    };
    Op op = Match;
    int a = 0;
    int b = 0;
    int c = 0;
};

struct CharClass {
    std::array<uint64_t, 4> bits{};
    void set(unsigned char c) { bits[c >> 6] |= (1ull << (c & 63)); }
    bool test(unsigned char c) const { return ((bits[c >> 6] >> (c & 63)) & 1ull) != 0; }
    void addRange(unsigned char lo, unsigned char hi) {
        for (int c = lo; c <= hi; ++c) set(static_cast<unsigned char>(c));
    }
    void negate() {
        for (auto& word : bits) word = ~word;
    }
    // Adds the opposite ASCII case for every letter in the set.
    void foldCase() {
        for (int c = 'A'; c <= 'Z'; ++c) {
            if (test(static_cast<unsigned char>(c))) set(static_cast<unsigned char>(c + 32));
        }
        for (int c = 'a'; c <= 'z'; ++c) {
            if (test(static_cast<unsigned char>(c))) set(static_cast<unsigned char>(c - 32));
        }
    }
};

bool isWordChar(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

unsigned char asciiLower(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + 32) : c;
}

// Decodes one UTF-8 sequence at `pos`. Returns the code point and sets `len`
// to the number of bytes consumed (0 when the bytes are not a valid sequence).
uint32_t decodeUtf8(const std::string& s, size_t pos, size_t& len) {
    len = 0;
    if (pos >= s.size()) return 0;
    const unsigned char c0 = static_cast<unsigned char>(s[pos]);
    if (c0 < 0x80) {
        len = 1;
        return c0;
    }
    int extra = 0;
    uint32_t cp = 0;
    if ((c0 & 0xE0) == 0xC0) { extra = 1; cp = c0 & 0x1Fu; }
    else if ((c0 & 0xF0) == 0xE0) { extra = 2; cp = c0 & 0x0Fu; }
    else if ((c0 & 0xF8) == 0xF0) { extra = 3; cp = c0 & 0x07u; }
    else return 0;
    if (pos + static_cast<size_t>(extra) >= s.size()) return 0;
    for (int i = 1; i <= extra; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[pos + static_cast<size_t>(i)]);
        if ((c & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (c & 0x3Fu);
    }
    len = static_cast<size_t>(extra) + 1;
    return cp;
}

size_t utf8SeqLen(const std::string& s, size_t pos) {
    size_t len = 0;
    decodeUtf8(s, pos, len);
    return len == 0 ? 1 : len;
}

// Simple case folding: ASCII, Latin-1, Latin Extended-A, Greek and Cyrillic.
uint32_t foldCp(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0x00C0 && cp <= 0x00D6) return cp + 0x20;
    if (cp >= 0x00D8 && cp <= 0x00DE) return cp + 0x20;
    if (cp >= 0x0100 && cp <= 0x017F && (cp % 2) == 0) return cp + 1;
    if (cp >= 0x0391 && cp <= 0x03A9) return cp + 0x20;
    if (cp >= 0x0410 && cp <= 0x042F) return cp + 0x20;
    if (cp >= 0x0400 && cp <= 0x040F) return cp + 0x50;
    return cp;
}

// --- Unicode property predicates (simplified: common scripts and categories)
enum PropId : int {
    kPropLetter = 0, kPropUpper, kPropLower, kPropDigit, kPropLatin, kPropCyrillic,
    kPropSpace, kPropAlnum, kPropWord, kPropPunct, kPropAscii, kPropGreek, kPropHebrew,
    kPropArabic, kPropDevanagari, kPropThai, kPropGeorgian, kPropArmenian, kPropHiragana,
    kPropKatakana, kPropHangul, kPropHan
};

bool cpIsLetter(uint32_t cp) {
    if (cp < 0x80) return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    return (cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00F6) ||
           (cp >= 0x00F8 && cp <= 0x024F) || (cp >= 0x0370 && cp <= 0x03FF) ||
           (cp >= 0x0400 && cp <= 0x052F) || (cp >= 0x1E00 && cp <= 0x1EFF);
}

bool cpIsUpper(uint32_t cp) {
    if (cp >= 'A' && cp <= 'Z') return true;
    if (cp >= 0x00C0 && cp <= 0x00D6) return true;
    if (cp >= 0x00D8 && cp <= 0x00DE) return true;
    if (cp >= 0x0391 && cp <= 0x03A9) return true;
    if (cp >= 0x0400 && cp <= 0x042F) return true;
    if (cp >= 0x0100 && cp <= 0x017F) return (cp % 2) == 0;
    if (cp >= 0x1E00 && cp <= 0x1EFF) return (cp % 2) == 0;
    return false;
}

bool cpIsLower(uint32_t cp) {
    if (cp >= 'a' && cp <= 'z') return true;
    if (cp >= 0x00DF && cp <= 0x00F6) return true;
    if (cp >= 0x00F8 && cp <= 0x00FF) return true;
    if (cp >= 0x03B1 && cp <= 0x03C9) return true;
    if (cp >= 0x0430 && cp <= 0x045F) return true;
    if (cp >= 0x0100 && cp <= 0x017F) return (cp % 2) == 1;
    if (cp >= 0x1E00 && cp <= 0x1EFF) return (cp % 2) == 1;
    return false;
}

bool cpIsDigit(uint32_t cp) {
    return (cp >= 0x30 && cp <= 0x39) || (cp >= 0x0660 && cp <= 0x0669) ||
           (cp >= 0x06F0 && cp <= 0x06F9) || (cp >= 0x0966 && cp <= 0x096F) ||
           (cp >= 0xFF10 && cp <= 0xFF19);
}

bool cpIsSpace(uint32_t cp) {
    return cp == ' ' || (cp >= 0x09 && cp <= 0x0D) || cp == 0x85 || cp == 0xA0 ||
           cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
           cp == 0x202F || cp == 0x205F || cp == 0x3000;
}

bool cpIsPunct(uint32_t cp) {
    if (cp < 0x80) {
        return (cp >= 0x21 && cp <= 0x2F) || (cp >= 0x3A && cp <= 0x40) ||
               (cp >= 0x5B && cp <= 0x60) || (cp >= 0x7B && cp <= 0x7E);
    }
    return (cp >= 0x2010 && cp <= 0x2027) || (cp >= 0x2030 && cp <= 0x205E);
}

bool cpIsLatin(uint32_t cp) {
    if (cp < 0x80) return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z');
    return (cp >= 0x00C0 && cp <= 0x00D6) || (cp >= 0x00D8 && cp <= 0x00F6) ||
           (cp >= 0x00F8 && cp <= 0x024F) || (cp >= 0x1E00 && cp <= 0x1EFF);
}

bool propTest(int prop, uint32_t cp) {
    switch (prop) {
        case kPropLetter: return cpIsLetter(cp);
        case kPropUpper: return cpIsUpper(cp);
        case kPropLower: return cpIsLower(cp);
        case kPropDigit: return cpIsDigit(cp);
        case kPropLatin: return cpIsLatin(cp);
        case kPropCyrillic: return cp >= 0x0400 && cp <= 0x052F;
        case kPropSpace: return cpIsSpace(cp);
        case kPropAlnum: return cpIsLetter(cp) || cpIsDigit(cp);
        case kPropWord: return cpIsLetter(cp) || cpIsDigit(cp) || cp == '_';
        case kPropPunct: return cpIsPunct(cp);
        case kPropAscii: return cp < 0x80;
        case kPropGreek: return (cp >= 0x0370 && cp <= 0x03FF) || (cp >= 0x1F00 && cp <= 0x1FFF);
        case kPropHebrew: return cp >= 0x0590 && cp <= 0x05FF;
        case kPropArabic:
            return (cp >= 0x0600 && cp <= 0x06FF) || (cp >= 0x0750 && cp <= 0x077F) ||
                   (cp >= 0x08A0 && cp <= 0x08FF) || (cp >= 0xFB50 && cp <= 0xFDFF) ||
                   (cp >= 0xFE70 && cp <= 0xFEFF);
        case kPropDevanagari: return cp >= 0x0900 && cp <= 0x097F;
        case kPropThai: return cp >= 0x0E00 && cp <= 0x0E7F;
        case kPropGeorgian: return cp >= 0x10A0 && cp <= 0x10FF;
        case kPropArmenian: return cp >= 0x0530 && cp <= 0x058F;
        case kPropHiragana: return cp >= 0x3040 && cp <= 0x309F;
        case kPropKatakana: return (cp >= 0x30A0 && cp <= 0x30FF) || (cp >= 0x31F0 && cp <= 0x31FF);
        case kPropHangul:
            return (cp >= 0xAC00 && cp <= 0xD7AF) || (cp >= 0x1100 && cp <= 0x11FF) ||
                   (cp >= 0x3130 && cp <= 0x318F);
        case kPropHan:
            return (cp >= 0x4E00 && cp <= 0x9FFF) || (cp >= 0x3400 && cp <= 0x4DBF) ||
                   (cp >= 0x20000 && cp <= 0x2A6DF);
        default: return false;
    }
}

// Maps a property name (case-insensitive, '_' and '-' ignored) to a PropId.
int propFromName(const std::string& raw) {
    std::string name;
    for (char c : raw) {
        if (c == '_' || c == '-' || c == ' ') continue;
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
        name.push_back(c);
    }
    // Accept script=Greek / sc=Greek and general_category=Lu / gc=Lu prefixes.
    for (const char* prefix : {"script=", "sc=", "generalcategory=", "gc="}) {
        const std::string head(prefix);
        if (name.size() > head.size() && name.compare(0, head.size(), head) == 0) {
            name.erase(0, head.size());
            break;
        }
    }
    if (name == "l" || name == "letter" || name == "alpha" || name == "alphabetic") return kPropLetter;
    if (name == "lu" || name == "uppercaseletter" || name == "upper" || name == "uppercase") return kPropUpper;
    if (name == "ll" || name == "lowercaseletter" || name == "lower" || name == "lowercase") return kPropLower;
    if (name == "n" || name == "nd" || name == "digit" || name == "number" ||
        name == "decimalnumber") return kPropDigit;
    if (name == "latin") return kPropLatin;
    if (name == "cyrillic") return kPropCyrillic;
    if (name == "space" || name == "whitespace" || name == "wspace" || name == "z") return kPropSpace;
    if (name == "alnum") return kPropAlnum;
    if (name == "word") return kPropWord;
    if (name == "p" || name == "punct" || name == "punctuation") return kPropPunct;
    if (name == "ascii") return kPropAscii;
    if (name == "greek") return kPropGreek;
    if (name == "hebrew") return kPropHebrew;
    if (name == "arabic") return kPropArabic;
    if (name == "devanagari") return kPropDevanagari;
    if (name == "thai") return kPropThai;
    if (name == "georgian") return kPropGeorgian;
    if (name == "armenian") return kPropArmenian;
    if (name == "hiragana") return kPropHiragana;
    if (name == "katakana") return kPropKatakana;
    if (name == "hangul" || name == "korean") return kPropHangul;
    if (name == "han" || name == "cjk" || name == "ideograph" || name == "ideographic") {
        return kPropHan;
    }
    return -1;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// --- Flags and AST ---------------------------------------------------------

struct RegexFlags {
    bool icase = false;
    bool multiline = false;
    bool dotall = false;
    bool extended = false;
    bool utf8 = false;
};

// A character class that matches whole Unicode code points. Used whenever the
// class contains a code point above 0x7F, a \p{...} property or the u flag.
struct CpClassDef {
    std::vector<std::pair<uint32_t, uint32_t>> ranges;
    std::vector<int> props;     // \p{...} and POSIX classes (wide mode)
    std::vector<int> notProps;  // \P{...}, \D, \W, \S, [[:^alpha:]] inside [...]
    bool negated = false;
    bool fold = false;

    bool contains(uint32_t cp) const {
        for (const auto& range : ranges) {
            if (cp >= range.first && cp <= range.second) return true;
        }
        for (int prop : props) {
            if (propTest(prop, cp)) return true;
        }
        for (int prop : notProps) {
            if (!propTest(prop, cp)) return true;
        }
        return false;
    }
    bool test(uint32_t cp) const {
        bool in = contains(cp);
        if (!in && fold) in = contains(foldCp(cp));
        return negated ? !in : in;
    }
};

struct Node {
    enum class Kind {
        Char, CpChar, Any, Class, CpClass, AnchorStart, AnchorEnd, WordBoundary,
        NotWordBoundary, Concat, Alt, Repeat, Group, Backref, Look, Empty
    };
    Kind kind;
    unsigned char ch = 0;
    uint32_t cp = 0;
    int classIndex = -1;
    int cpClassIndex = -1;
    std::vector<std::unique_ptr<Node>> children;
    std::unique_ptr<Node> child;
    int min = 0;
    int max = -1;   // -1 = unbounded
    bool greedy = true;
    int group = 0;
    RegexFlags flags;
    bool negate = false;
    bool behind = false;
    std::string name;
    int srcPos = 0;
    explicit Node(Kind k) : kind(k) {}
};

std::unique_ptr<Node> makeNode(Node::Kind kind) { return std::make_unique<Node>(kind); }

}  // namespace

// The compiled program. Declared in rt_regex.hpp; defined here after Inst,
// CharClass and Node so the parser, compiler and VM below can use it.
struct RegexProgram {
    std::vector<Inst> code;
    std::vector<CharClass> classes;
    std::vector<CpClassDef> cpClasses;
    std::vector<std::string> groupNames;   // index = group number, "" = unnamed
    std::string error;
    int errorPos = 0;
    int groupCount = 0;
    int slotCount = 2;
    int guardCount = 0;
    RegexFlags flags;
    bool valid = false;
};

namespace {

// Writes a code point as UTF-8.
std::string encodeUtf8(uint32_t cp) {
    std::string out;
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
    return out;
}

// ---------------------------------------------------------------------------
// Parser: pattern -> AST, using the flags active at each position
// ---------------------------------------------------------------------------
class Parser {
public:
    Parser(const std::string& pattern, RegexFlags flags) : p_(pattern), flags_(flags) {}

    std::unique_ptr<Node> parse() {
        auto node = parseAlternation();
        if (error_.empty() && pos_ < p_.size() && p_[pos_] == ')') fail("unmatched ')'");
        if (!error_.empty() || !node) return nullptr;
        if (!resolveNames(*node)) return nullptr;
        groupNames.assign(static_cast<size_t>(groups_) + 1, std::string());
        for (const auto& entry : namedGroups_) {
            groupNames[static_cast<size_t>(entry.second)] = entry.first;
        }
        return node;
    }

    bool ok() const { return error_.empty(); }
    const std::string& error() const { return error_; }
    int errorPos() const { return errorPos_; }
    int groupCount() const { return groups_; }
    std::vector<CharClass> classes;
    std::vector<CpClassDef> cpClasses;
    std::vector<std::string> groupNames;

private:
    const std::string& p_;
    RegexFlags flags_;
    size_t pos_ = 0;
    int groups_ = 0;
    int depth_ = 0;
    std::string error_;
    int errorPos_ = 0;
    std::vector<std::pair<std::string, int>> namedGroups_;

    void fail(const std::string& message) {
        if (error_.empty()) {
            error_ = message;
            errorPos_ = static_cast<int>(pos_);
        }
    }
    // New AST node carrying the flags that are active right now.
    std::unique_ptr<Node> mk(Node::Kind kind) {
        auto node = makeNode(kind);
        node->flags = flags_;
        node->srcPos = static_cast<int>(pos_);
        return node;
    }

    // In extended mode ((?x)) unescaped whitespace and # comments are ignored.
    void skipExtended() {
        if (!flags_.extended) return;
        while (pos_ < p_.size()) {
            const unsigned char c = static_cast<unsigned char>(p_[pos_]);
            if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v') {
                ++pos_;
                continue;
            }
            if (c == '#') {
                while (pos_ < p_.size() && p_[pos_] != '\n') ++pos_;
                continue;
            }
            break;
        }
    }

    std::unique_ptr<Node> parseAlternation() {
        std::vector<std::unique_ptr<Node>> branches;
        branches.push_back(parseConcat());
        while (error_.empty() && pos_ < p_.size() && p_[pos_] == '|') {
            ++pos_;
            branches.push_back(parseConcat());
        }
        if (branches.size() == 1) return std::move(branches[0]);
        auto node = mk(Node::Kind::Alt);
        node->children = std::move(branches);
        return node;
    }

    std::unique_ptr<Node> parseConcat() {
        std::vector<std::unique_ptr<Node>> items;
        skipExtended();
        while (error_.empty() && pos_ < p_.size() && p_[pos_] != ')' && p_[pos_] != '|') {
            auto item = parseRepeat();
            if (!item) break;
            if (item->kind != Node::Kind::Empty) items.push_back(std::move(item));
            skipExtended();
        }
        if (items.empty()) return makeNode(Node::Kind::Empty);
        if (items.size() == 1) return std::move(items[0]);
        auto node = makeNode(Node::Kind::Concat);
        node->children = std::move(items);
        return node;
    }

    // Parses * + ? {m} {m,} {m,n} plus the lazy suffix '?'. Returns false when
    // the input does not start with a quantifier (e.g. a literal '{').
    bool parseQuantifier(int& min, int& max, bool& greedy) {
        if (pos_ >= p_.size()) return false;
        const char c = p_[pos_];
        min = 0;
        max = -1;
        greedy = true;
        if (c == '*') {
            ++pos_;
        } else if (c == '+') {
            ++pos_;
            min = 1;
        } else if (c == '?') {
            ++pos_;
            max = 1;
        } else if (c == '{') {
            const size_t save = pos_;
            ++pos_;
            std::string lo;
            while (pos_ < p_.size() && p_[pos_] >= '0' && p_[pos_] <= '9') lo.push_back(p_[pos_++]);
            if (lo.empty()) {
                pos_ = save;
                return false;
            }
            std::string hi = lo;
            if (pos_ < p_.size() && p_[pos_] == ',') {
                ++pos_;
                hi.clear();
                while (pos_ < p_.size() && p_[pos_] >= '0' && p_[pos_] <= '9') hi.push_back(p_[pos_++]);
            }
            if (pos_ >= p_.size() || p_[pos_] != '}') {
                pos_ = save;
                return false;
            }
            ++pos_;
            min = std::atoi(lo.c_str());
            max = hi.empty() ? -1 : std::atoi(hi.c_str());
            if (max != -1 && max < min) {
                fail("quantifier out of order");
                return false;
            }
            if (min > 10000 || max > 10000) {
                fail("quantifier is too large");
                return false;
            }
        } else {
            return false;
        }
        if (pos_ < p_.size() && p_[pos_] == '?') {
            greedy = false;
            ++pos_;
        }
        return true;
    }

    std::unique_ptr<Node> parseRepeat() {
        auto atom = parseAtom();
        if (!atom) return nullptr;
        if (flags_.extended) skipExtended();
        int min = 0;
        int max = -1;
        bool greedy = true;
        if (!parseQuantifier(min, max, greedy)) return atom;
        auto node = mk(Node::Kind::Repeat);
        node->child = std::move(atom);
        node->min = min;
        node->max = max;
        node->greedy = greedy;
        return node;
    }

    std::unique_ptr<Node> parseAtom() {
        if (!error_.empty()) return nullptr;
        if (pos_ >= p_.size()) return makeNode(Node::Kind::Empty);
        const unsigned char c = static_cast<unsigned char>(p_[pos_]);
        if (c == '(') return parseGroup();
        if (c == '[') return parseClass();
        if (c == '\\') {
            ++pos_;
            return parseEscape();
        }
        if (c >= 0x80 && flags_.utf8) {
            size_t len = 0;
            const uint32_t cp = decodeUtf8(p_, pos_, len);
            if (len > 0) {
                auto node = mk(Node::Kind::CpChar);
                node->cp = cp;
                pos_ += len;
                return node;
            }
        }
        ++pos_;
        switch (c) {
            case '.': return mk(Node::Kind::Any);
            case '^': return mk(Node::Kind::AnchorStart);
            case '$': return mk(Node::Kind::AnchorEnd);
            case '*':
            case '+':
            case '?':
                fail("nothing to repeat");
                return nullptr;
            default: {
                auto node = mk(Node::Kind::Char);
                node->ch = c;
                return node;
            }
        }
    }

    static bool isFlagChar(char c) {
        return c == 'i' || c == 'm' || c == 's' || c == 'x' || c == 'u' || c == '-';
    }

    // Reads a group name up to `terminator`; returns "" on error.
    std::string readGroupName(char terminator) {
        const size_t start = pos_;
        std::string name;
        while (pos_ < p_.size() && p_[pos_] != terminator) name.push_back(p_[pos_++]);
        if (pos_ >= p_.size()) {
            fail(std::string("unterminated group name, expected '") + terminator + "'");
            return std::string();
        }
        ++pos_;  // terminator
        if (name.empty()) {
            fail("empty group name");
            return std::string();
        }
        const unsigned char first = static_cast<unsigned char>(name[0]);
        bool okName = (first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || first == '_';
        if (okName) {
            for (char c : name) {
                const unsigned char u = static_cast<unsigned char>(c);
                const bool ok = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                                (u >= '0' && u <= '9') || u == '_';
                if (!ok) okName = false;
            }
        }
        if (!okName) {
            pos_ = start;
            fail("invalid group name");
            return std::string();
        }
        return name;
    }

    int declareNamedGroup(const std::string& name) {
        for (const auto& entry : namedGroups_) {
            if (entry.first == name) {
                fail("duplicate group name '" + name + "'");
                return 0;
            }
        }
        const int group = ++groups_;
        namedGroups_.emplace_back(name, group);
        return group;
    }

    std::unique_ptr<Node> parseGroup() {
        const int groupStart = static_cast<int>(pos_);
        ++pos_;  // '('
        if (++depth_ > kMaxDepth) {
            fail("groups are nested too deeply");
            return nullptr;
        }
        const RegexFlags saved = flags_;
        bool capturing = true;
        int group = 0;
        bool isLook = false;
        bool negate = false;
        bool behind = false;

        if (pos_ < p_.size() && p_[pos_] == '?') {
            ++pos_;
            if (pos_ >= p_.size()) {
                fail("unterminated group");
                return nullptr;
            }
            const char c = p_[pos_];
            if (c == ':') {
                ++pos_;
                capturing = false;
            } else if (c == '>') {
                ++pos_;
                capturing = false;  // atomic group: runs as a non-capturing group
            } else if (c == '=') {
                ++pos_;
                capturing = false;
                isLook = true;
            } else if (c == '!') {
                ++pos_;
                capturing = false;
                isLook = true;
                negate = true;
            } else if (c == '<') {
                ++pos_;
                if (pos_ < p_.size() && p_[pos_] == '=') {
                    ++pos_;
                    capturing = false;
                    isLook = true;
                    behind = true;
                } else if (pos_ < p_.size() && p_[pos_] == '!') {
                    ++pos_;
                    capturing = false;
                    isLook = true;
                    behind = true;
                    negate = true;
                } else {
                    const std::string name = readGroupName('>');
                    if (!ok()) return nullptr;
                    group = declareNamedGroup(name);
                    if (!ok()) return nullptr;
                }

            } else if (c == 'P') {
                ++pos_;
                if (pos_ >= p_.size() || p_[pos_] != '<') {
                    fail("unsupported group syntax");
                    return nullptr;
                }
                ++pos_;
                const std::string name = readGroupName('>');
                if (!ok()) return nullptr;
                group = declareNamedGroup(name);
                if (!ok()) return nullptr;
            } else if (c == '#') {
                ++pos_;
                while (pos_ < p_.size() && p_[pos_] != ')') ++pos_;
                if (pos_ >= p_.size()) {
                    fail("missing ')'");
                    return nullptr;
                }
                ++pos_;
                --depth_;
                return makeNode(Node::Kind::Empty);
            } else if (isFlagChar(c)) {
                bool negating = false;
                bool any = false;
                RegexFlags next = flags_;
                while (pos_ < p_.size()) {
                    const char f = p_[pos_];
                    if (f == '-') {
                        negating = true;
                        ++pos_;
                        continue;
                    }
                    if (f == 'i' || f == 'm' || f == 's' || f == 'x' || f == 'u') {
                        ++pos_;
                        any = true;
                        const bool on = !negating;
                        if (f == 'i') next.icase = on;
                        else if (f == 'm') next.multiline = on;
                        else if (f == 's') next.dotall = on;
                        else if (f == 'x') next.extended = on;
                        else next.utf8 = on;
                        continue;
                    }
                    break;
                }
                if (!any || pos_ >= p_.size() || (p_[pos_] != ')' && p_[pos_] != ':')) {
                    fail("invalid inline flags");
                    return nullptr;
                }
                flags_ = next;
                if (p_[pos_] == ')') {
                    // (?flags): applies to the rest of the enclosing group.
                    ++pos_;
                    --depth_;
                    return makeNode(Node::Kind::Empty);
                }
                ++pos_;  // ':'
                capturing = false;
            } else {
                fail("unsupported group syntax");
                return nullptr;
            }
        }

        if (capturing && group == 0) group = ++groups_;

        auto body = parseAlternation();
        if (!body) return nullptr;
        if (pos_ >= p_.size() || p_[pos_] != ')') {
            fail("missing ')'");
            return nullptr;
        }
        ++pos_;  // ')'
        flags_ = saved;
        --depth_;
        if (isLook) {
            auto node = makeNode(Node::Kind::Look);
            node->child = std::move(body);
            node->negate = negate;
            node->behind = behind;
            node->flags = saved;
            node->srcPos = groupStart;
            return node;
        }
        if (!capturing) return body;
        auto node = makeNode(Node::Kind::Group);
        node->child = std::move(body);
        node->group = group;
        node->srcPos = groupStart;
        return node;
    }

    struct ClassBuilder {
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        std::vector<int> props;
        std::vector<int> notProps;
        bool wide = false;
        // Adds a range; anything above 0x7F switches the class to code points.
        void add(uint32_t lo, uint32_t hi) {
            if (hi > 0x7F) wide = true;
            ranges.emplace_back(lo, hi);
        }
        // Adds a range without forcing wide mode (used for byte complements).
        void addRaw(uint32_t lo, uint32_t hi) { ranges.emplace_back(lo, hi); }
    };

    // Ordinary escapes usable both outside and inside a character class.
    bool readEscapeChar(unsigned char& out) {
        if (pos_ >= p_.size()) {
            fail("trailing backslash");
            return false;
        }
        const char c = p_[pos_++];
        switch (c) {
            case 'n': out = '\n'; return true;
            case 'r': out = '\r'; return true;
            case 't': out = '\t'; return true;
            case 'f': out = '\f'; return true;
            case 'v': out = '\v'; return true;
            case 'a': out = '\a'; return true;
            case 'e': out = 0x1B; return true;
            case '0': out = 0; return true;
            case 'x': {
                int value = 0;
                int digits = 0;
                while (digits < 2 && pos_ < p_.size()) {
                    const int h = hexValue(p_[pos_]);
                    if (h < 0) break;
                    value = value * 16 + h;
                    ++pos_;
                    ++digits;
                }
                if (digits == 0) {
                    fail("expected two hex digits after \\x");
                    return false;
                }
                out = static_cast<unsigned char>(value);
                return true;
            }
            default:
                out = static_cast<unsigned char>(c);
                return true;
        }
    }

    // Builds a node for a single literal code point, honouring icase and u.
    std::unique_ptr<Node> literalCp(uint32_t cp) {
        if (cp < 0x80) {
            auto node = mk(Node::Kind::Char);
            node->ch = static_cast<unsigned char>(cp);
            return node;
        }
        if (flags_.utf8 || flags_.icase) {
            auto node = mk(Node::Kind::CpChar);
            node->cp = cp;
            return node;
        }
        // Byte mode without icase: spell the code point out as UTF-8 bytes.
        const std::string bytes = encodeUtf8(cp);
        if (bytes.size() == 1) {
            auto node = mk(Node::Kind::Char);
            node->ch = static_cast<unsigned char>(bytes[0]);
            return node;
        }
        auto node = makeNode(Node::Kind::Concat);
        node->srcPos = static_cast<int>(pos_);
        node->flags = flags_;
        for (char b : bytes) {
            auto item = makeNode(Node::Kind::Char);
            item->ch = static_cast<unsigned char>(b);
            item->flags = flags_;
            item->srcPos = node->srcPos;
            node->children.push_back(std::move(item));
        }
        return node;
    }

    // A literal byte produced by an escape such as \xE9 or a quoted character.
    std::unique_ptr<Node> literalByte(unsigned char ch) {
        if (ch >= 0x80 && flags_.utf8) return literalCp(ch);
        auto node = mk(Node::Kind::Char);
        node->ch = ch;
        return node;
    }

    std::unique_ptr<Node> parseEscape() {
        if (pos_ >= p_.size()) {
            fail("trailing backslash");
            return nullptr;
        }
        const char c = p_[pos_];
        if (c == 'd' || c == 'D' || c == 'w' || c == 'W' || c == 's' || c == 'S') {
            ++pos_;
            CharClass cls;
            if (c == 'd' || c == 'D') {
                cls.addRange('0', '9');
            } else if (c == 'w' || c == 'W') {
                cls.addRange('0', '9');
                cls.addRange('A', 'Z');
                cls.addRange('a', 'z');
                cls.set('_');
            } else {
                cls.set(' ');
                cls.addRange('\t', '\r');
            }
            if (c == 'D' || c == 'W' || c == 'S') cls.negate();
            const int index = static_cast<int>(classes.size());
            classes.push_back(cls);
            auto node = mk(Node::Kind::Class);
            node->classIndex = index;
            return node;
        }
        if (c == 'b' || c == 'B') {
            ++pos_;
            return mk(c == 'b' ? Node::Kind::WordBoundary : Node::Kind::NotWordBoundary);
        }
        if (c == 'A') {
            ++pos_;
            auto node = mk(Node::Kind::AnchorStart);
            node->flags.multiline = false;
            return node;
        }
        if (c == 'z' || c == 'Z') {
            ++pos_;
            auto node = mk(Node::Kind::AnchorEnd);
            node->flags.multiline = false;
            return node;
        }
        if (c == 'Q') {
            ++pos_;
            std::vector<std::unique_ptr<Node>> items;
            while (pos_ < p_.size()) {
                if (p_[pos_] == '\\' && pos_ + 1 < p_.size() && p_[pos_ + 1] == 'E') {
                    pos_ += 2;
                    break;
                }
                const unsigned char b = static_cast<unsigned char>(p_[pos_++]);
                auto item = makeNode(Node::Kind::Char);
                item->ch = b;
                item->flags = flags_;
                item->srcPos = static_cast<int>(pos_);
                items.push_back(std::move(item));
            }
            if (items.empty()) return makeNode(Node::Kind::Empty);
            if (items.size() == 1) return std::move(items[0]);
            auto node = makeNode(Node::Kind::Concat);
            node->children = std::move(items);
            return node;
        }
        if (c == 'p' || c == 'P') {
            bool negated = (c == 'P');
            ++pos_;
            if (pos_ >= p_.size() || p_[pos_] != '{') {
                fail("expected '{' after \\p");
                return nullptr;
            }
            ++pos_;
            std::string name;
            while (pos_ < p_.size() && p_[pos_] != '}') name.push_back(p_[pos_++]);
            if (pos_ >= p_.size()) {
                fail("unterminated \\p{...} escape");
                return nullptr;
            }
            ++pos_;
            if (!name.empty() && name[0] == '^') {
                negated = !negated;
                name.erase(0, 1);
            }
            const int prop = propFromName(name);
            if (prop < 0) {
                fail("unknown property name '" + name + "'");
                return nullptr;
            }
            CpClassDef def;
            if (negated) def.notProps.push_back(prop);
            else def.props.push_back(prop);
            const int index = static_cast<int>(cpClasses.size());
            cpClasses.push_back(def);
            auto node = mk(Node::Kind::CpClass);
            node->cpClassIndex = index;
            return node;
        }

        if (c == 'k') {
            ++pos_;
            if (pos_ >= p_.size() || (p_[pos_] != '<' && p_[pos_] != '{' && p_[pos_] != '\'')) {
                fail("expected '<', '{' or a quote after \\k");
                return nullptr;
            }
            const char open = p_[pos_++];
            const char close = (open == '<') ? '>' : (open == '{' ? '}' : '\'');
            const std::string name = readGroupName(close);
            if (!ok()) return nullptr;
            auto node = mk(Node::Kind::Backref);
            node->group = -1;  // resolved after parsing, so forward references work
            node->name = name;
            return node;
        }
        if (c >= '1' && c <= '9') {
            size_t scan = pos_;
            int num = 0;
            while (scan < p_.size() && p_[scan] >= '0' && p_[scan] <= '9' && num < 100) {
                num = num * 10 + (p_[scan] - '0');
                ++scan;
            }
            if (num > groups_) {
                // \10 with fewer than ten groups means group 1 followed by '0'.
                num = p_[pos_] - '0';
                scan = pos_ + 1;
            }
            if (num == 0 || num > groups_) {
                fail("reference to a group that does not exist");
                return nullptr;
            }
            pos_ = scan;
            auto node = mk(Node::Kind::Backref);
            node->group = num;
            return node;
        }
        if (c == 'u') {
            ++pos_;
            uint32_t cp = 0;
            if (pos_ < p_.size() && p_[pos_] == '{') {
                ++pos_;
                int digits = 0;
                while (pos_ < p_.size() && p_[pos_] != '}') {
                    const int h = hexValue(p_[pos_]);
                    if (h < 0) {
                        fail("invalid \\u{...} escape");
                        return nullptr;
                    }
                    cp = cp * 16 + static_cast<uint32_t>(h);
                    if (cp > kMaxCodePoint) {
                        fail("code point out of range");
                        return nullptr;
                    }
                    ++digits;
                    ++pos_;
                }
                if (digits == 0 || pos_ >= p_.size()) {
                    fail("invalid \\u{...} escape");
                    return nullptr;
                }
                ++pos_;  // '}'
            } else {
                for (int i = 0; i < 4; ++i) {
                    const int h = (pos_ < p_.size()) ? hexValue(p_[pos_]) : -1;
                    if (h < 0) {
                        fail("expected four hex digits after \\u");
                        return nullptr;
                    }
                    cp = cp * 16 + static_cast<uint32_t>(h);
                    ++pos_;
                }
                // UTF-16 surrogate pair written as two \u escapes.
                if (cp >= 0xD800 && cp <= 0xDBFF && pos_ + 1 < p_.size() &&
                    p_[pos_] == '\\' && p_[pos_ + 1] == 'u') {
                    const size_t save = pos_;
                    pos_ += 2;
                    uint32_t lo = 0;
                    bool haveLo = true;
                    for (int i = 0; i < 4; ++i) {
                        const int h = (pos_ < p_.size()) ? hexValue(p_[pos_]) : -1;
                        if (h < 0) {
                            haveLo = false;
                            break;
                        }
                        lo = lo * 16 + static_cast<uint32_t>(h);
                        ++pos_;
                    }
                    if (haveLo && lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                    } else {
                        pos_ = save;
                    }
                }
            }
            return literalCp(cp);
        }
        unsigned char ch = 0;
        if (!readEscapeChar(ch)) return nullptr;
        return literalByte(ch);
    }

    // One item inside [...]: a literal, an escape or a shorthand class.
    // `isSet` is true when the item already added a whole set to `spec`
    // instead of the single code point `cp`.
    bool parseClassAtom(ClassBuilder& spec, uint32_t& cp, bool& isSet) {
        isSet = false;
        cp = 0;
        if (pos_ >= p_.size()) {
            fail("unterminated character class");
            return false;
        }
        unsigned char c = static_cast<unsigned char>(p_[pos_]);
        if (c != '\\') {
            ++pos_;
            if (c >= 0x80 && flags_.utf8) {
                const size_t at = pos_ - 1;
                size_t len = 0;
                const uint32_t decoded = decodeUtf8(p_, at, len);
                if (len > 0) {
                    pos_ = at + len;
                    cp = decoded;
                    return true;
                }
            }
            cp = c;
            return true;
        }
        ++pos_;  // '\\'
        if (pos_ >= p_.size()) {
            fail("trailing backslash");
            return false;
        }
        const char e = p_[pos_++];
        if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
            isSet = true;
            if (e == 'd') {
                spec.add('0', '9');
            } else if (e == 'D') {
                spec.wide = true;
                spec.notProps.push_back(kPropDigit);
            } else if (e == 'w') {
                spec.add('0', '9');
                spec.add('A', 'Z');
                spec.add('a', 'z');
                spec.add('_', '_');
            } else if (e == 'W') {
                spec.wide = true;
                spec.notProps.push_back(kPropWord);
            } else if (e == 's') {
                spec.add(' ', ' ');
                spec.add('\t', '\r');
            } else {
                spec.wide = true;
                spec.notProps.push_back(kPropSpace);
            }
            return true;
        }
        if (e == 'p' || e == 'P') {
            bool negated = (e == 'P');
            if (pos_ >= p_.size() || p_[pos_] != '{') {
                fail("expected '{' after \\p");
                return false;
            }
            ++pos_;
            std::string name;
            while (pos_ < p_.size() && p_[pos_] != '}') name.push_back(p_[pos_++]);
            if (pos_ >= p_.size()) {
                fail("unterminated \\p{...} escape");
                return false;
            }
            ++pos_;
            if (!name.empty() && name[0] == '^') {
                negated = !negated;
                name.erase(0, 1);
            }
            const int prop = propFromName(name);
            if (prop < 0) {
                fail("unknown property name '" + name + "'");
                return false;
            }
            spec.wide = true;
            if (negated) spec.notProps.push_back(prop);
            else spec.props.push_back(prop);
            isSet = true;
            return true;
        }
        if (e == 'u') {
            uint32_t value = 0;
            if (pos_ < p_.size() && p_[pos_] == '{') {
                ++pos_;
                int digits = 0;
                while (pos_ < p_.size() && p_[pos_] != '}') {
                    const int h = hexValue(p_[pos_]);
                    if (h < 0) {
                        fail("invalid \\u{...} escape");
                        return false;
                    }
                    value = value * 16 + static_cast<uint32_t>(h);
                    if (value > kMaxCodePoint) {
                        fail("code point out of range");
                        return false;
                    }
                    ++digits;
                    ++pos_;
                }
                if (digits == 0 || pos_ >= p_.size()) {
                    fail("invalid \\u{...} escape");
                    return false;
                }
                ++pos_;
            } else {
                for (int i = 0; i < 4; ++i) {
                    const int h = (pos_ < p_.size()) ? hexValue(p_[pos_]) : -1;
                    if (h < 0) {
                        fail("expected four hex digits after \\u");
                        return false;
                    }
                    value = value * 16 + static_cast<uint32_t>(h);
                    ++pos_;
                }
            }
            cp = value;
            if (cp > 0x7F) spec.wide = true;
            return true;
        }
        if (e == 'b') {
            cp = '\b';
            return true;
        }
        --pos_;  // let readEscapeChar re-read the escape letter
        unsigned char out = 0;
        if (!readEscapeChar(out)) return false;
        cp = out;
        if (cp > 0x7F) spec.wide = true;
        return true;
    }

    // [[:alpha:]] and the negated [[:^alpha:]] forms.
    bool parsePosixClass(ClassBuilder& spec) {
        pos_ += 2;  // "[:"
        bool negated = false;
        if (pos_ < p_.size() && p_[pos_] == '^') {
            negated = true;
            ++pos_;
        }
        std::string name;
        while (pos_ < p_.size() && p_[pos_] != ':') name.push_back(p_[pos_++]);
        if (pos_ + 1 >= p_.size() || p_[pos_] != ':' || p_[pos_ + 1] != ']') {
            fail("unterminated POSIX class");
            return false;
        }
        pos_ += 2;
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        auto put = [&](uint32_t lo, uint32_t hi) { ranges.emplace_back(lo, hi); };
        int prop = -1;  // added as a Unicode property when the class is wide
        if (name == "alnum") {
            put('0', '9'); put('A', 'Z'); put('a', 'z');
            prop = kPropAlnum;
        } else if (name == "alpha") {
            put('A', 'Z'); put('a', 'z');
            prop = kPropLetter;
        } else if (name == "ascii") {
            put(0, 0x7F);
        } else if (name == "blank") {
            put(' ', ' '); put('\t', '\t');
        } else if (name == "cntrl") {
            put(0, 0x1F); put(0x7F, 0x7F);
        } else if (name == "digit") {
            put('0', '9');
            prop = kPropDigit;
        } else if (name == "graph") {
            put(0x21, 0x7E);
        } else if (name == "lower") {
            put('a', 'z');
            prop = kPropLower;
        } else if (name == "print") {
            put(0x20, 0x7E);
        } else if (name == "punct") {
            put(0x21, 0x2F); put(0x3A, 0x40); put(0x5B, 0x60); put(0x7B, 0x7E);
            prop = kPropPunct;
        } else if (name == "space") {
            put(' ', ' '); put('\t', '\r');
            prop = kPropSpace;
        } else if (name == "upper") {
            put('A', 'Z');
            prop = kPropUpper;
        } else if (name == "word") {
            put('0', '9'); put('A', 'Z'); put('a', 'z'); put('_', '_');
            prop = kPropWord;
        } else if (name == "xdigit") {
            put('0', '9'); put('A', 'F'); put('a', 'f');
        } else {
            fail("unknown POSIX class '" + name + "'");
            return false;
        }
        if (!negated) {
            for (const auto& r : ranges) spec.add(r.first, r.second);
            if (prop >= 0 && spec.wide) spec.props.push_back(prop);
            return true;
        }
        if (prop >= 0) {
            spec.wide = true;
            spec.notProps.push_back(prop);
            return true;
        }
        // Negated ASCII-only class: add the complement within 0x00..0xFF.
        CharClass members;
        for (const auto& r : ranges) {
            for (uint32_t v = r.first; v <= r.second && v < 0x100; ++v) {
                members.set(static_cast<unsigned char>(v));
            }
        }
        members.negate();
        int runStart = -1;
        for (int v = 0; v <= 256; ++v) {
            const bool in = v < 256 && members.test(static_cast<unsigned char>(v));
            if (in && runStart < 0) runStart = v;
            if (!in && runStart >= 0) {
                spec.addRaw(static_cast<uint32_t>(runStart), static_cast<uint32_t>(v - 1));
                runStart = -1;
            }
        }
        return true;
    }

    std::unique_ptr<Node> parseClass() {
        const int start = static_cast<int>(pos_);
        ++pos_;  // '['
        ClassBuilder spec;
        spec.wide = flags_.utf8;
        bool negated = false;
        if (pos_ < p_.size() && p_[pos_] == '^') {
            negated = true;
            ++pos_;
        }
        bool first = true;
        while (pos_ < p_.size()) {
            const unsigned char c = static_cast<unsigned char>(p_[pos_]);
            if (c == ']' && !first) break;
            first = false;
            if (c == '[' && pos_ + 1 < p_.size() && p_[pos_ + 1] == ':') {
                if (!parsePosixClass(spec)) return nullptr;
                continue;
            }
            uint32_t lo = 0;
            bool isSet = false;
            if (!parseClassAtom(spec, lo, isSet)) return nullptr;
            if (isSet) continue;
            // A range "lo-hi" unless the '-' is the last item before ']'.
            if (pos_ + 1 < p_.size() && p_[pos_] == '-' && p_[pos_ + 1] != ']') {
                const size_t dash = pos_;
                ++pos_;
                if (p_[pos_] == '[' && pos_ + 1 < p_.size() && p_[pos_ + 1] == ':') {
                    // "a-[:digit:]" is the literal 'a', '-' and the POSIX class.
                    pos_ = dash;
                    spec.add(lo, lo);
                    continue;
                }
                uint32_t hi = 0;
                bool hiSet = false;
                if (!parseClassAtom(spec, hi, hiSet)) return nullptr;
                if (hiSet || hi < lo) {
                    fail("invalid range in character class");
                    return nullptr;
                }
                spec.add(lo, hi);
            } else {
                spec.add(lo, lo);
            }
        }
        if (pos_ >= p_.size()) {
            pos_ = start;
            fail("unterminated character class");
            return nullptr;
        }
        ++pos_;  // ']'
        if (!spec.wide) {
            CharClass cls;
            for (const auto& r : spec.ranges) {
                cls.addRange(static_cast<unsigned char>(r.first), static_cast<unsigned char>(r.second));
            }
            if (flags_.icase) cls.foldCase();
            if (negated) cls.negate();
            const int index = static_cast<int>(classes.size());
            classes.push_back(cls);
            auto node = mk(Node::Kind::Class);
            node->classIndex = index;
            return node;
        }
        CpClassDef def;
        def.ranges = spec.ranges;
        def.props = spec.props;
        def.notProps = spec.notProps;
        def.negated = negated;
        def.fold = flags_.icase;
        if (def.fold) {
            // Add the folded counterpart of every range that contains letters.
            const size_t count = def.ranges.size();
            for (size_t i = 0; i < count; ++i) {
                const uint32_t lo = def.ranges[i].first;
                const uint32_t hi = def.ranges[i].second;
                const uint32_t flo = foldCp(lo);
                const uint32_t fhi = foldCp(hi);
                if ((flo != lo || fhi != hi) && fhi >= flo) def.ranges.emplace_back(flo, fhi);
            }
        }
        const int index = static_cast<int>(cpClasses.size());
        cpClasses.push_back(def);
        auto node = mk(Node::Kind::CpClass);
        node->cpClassIndex = index;
        return node;
    }

    // Resolves \k<name> references once every group in the pattern is known.
    bool resolveNames(Node& node) {
        if (node.kind == Node::Kind::Backref && node.group < 0) {
            int found = -1;
            for (const auto& entry : namedGroups_) {
                if (entry.first == node.name) {
                    found = entry.second;
                    break;
                }
            }
            if (found < 0) {
                if (error_.empty()) {
                    error_ = "unknown group name '" + node.name + "'";
                    errorPos_ = node.srcPos;
                }
                return false;
            }
            node.group = found;
        }
        for (auto& child : node.children) {
            if (!resolveNames(*child)) return false;
        }
        if (node.child) {
            if (!resolveNames(*node.child)) return false;
        }
        return true;
    }
};

// ---------------------------------------------------------------------------
// Compiler: AST -> bytecode
// ---------------------------------------------------------------------------
constexpr size_t kMaxProgram = 200000;

struct Compiler {
    std::vector<Inst>& code;
    std::string error;
    int guardCount = 0;

    explicit Compiler(std::vector<Inst>& out) : code(out) {}

    bool ok() const { return error.empty(); }

    int emit(Inst::Op op, int a = 0, int b = 0, int c = 0) {
        Inst inst;
        inst.op = op;
        inst.a = a;
        inst.b = b;
        inst.c = c;
        code.push_back(inst);
        if (code.size() > kMaxProgram && error.empty()) {
            error = "regular expression is too large";
        }
        return static_cast<int>(code.size()) - 1;
    }

    void compile(Node& node) {
        if (!ok()) return;
        switch (node.kind) {
            case Node::Kind::Empty:
                return;
            case Node::Kind::Char:
                emit(Inst::Char, node.ch, node.flags.icase ? 1 : 0);
                return;
            case Node::Kind::CpChar:
                emit(Inst::CpChar, static_cast<int>(node.cp), node.flags.icase ? 1 : 0);
                return;
            case Node::Kind::Any:
                emit(Inst::Any, (node.flags.dotall ? 1 : 0) | (node.flags.utf8 ? 2 : 0));
                return;
            case Node::Kind::Class:
                emit(Inst::Class, node.classIndex);
                return;
            case Node::Kind::CpClass:
                emit(Inst::CpClass, node.cpClassIndex);
                return;
            case Node::Kind::AnchorStart:
                emit(Inst::AnchorStart, node.flags.multiline ? 1 : 0);
                return;
            case Node::Kind::AnchorEnd:
                emit(Inst::AnchorEnd, node.flags.multiline ? 1 : 0);
                return;
            case Node::Kind::WordBoundary:
                emit(Inst::WordBoundary, 0, node.flags.utf8 ? 1 : 0);
                return;
            case Node::Kind::NotWordBoundary:
                emit(Inst::NotWordBoundary, 0, node.flags.utf8 ? 1 : 0);
                return;
            case Node::Kind::Concat:
                for (auto& child : node.children) {
                    compile(*child);
                    if (!ok()) return;
                }
                return;
            case Node::Kind::Alt: {
                std::vector<int> jumps;
                const size_t count = node.children.size();
                for (size_t i = 0; i < count; ++i) {
                    const bool last = (i + 1 == count);
                    int split = -1;
                    if (!last) split = emit(Inst::Split, 0, 0);
                    const int bodyStart = static_cast<int>(code.size());
                    compile(*node.children[i]);
                    if (!ok()) return;
                    if (!last) {
                        code[static_cast<size_t>(split)].a = bodyStart;
                        jumps.push_back(emit(Inst::Jmp, 0));
                        code[static_cast<size_t>(split)].b = static_cast<int>(code.size());
                    }
                }
                const int end = static_cast<int>(code.size());
                for (int j : jumps) code[static_cast<size_t>(j)].a = end;
                return;
            }
            case Node::Kind::Group:
                emit(Inst::Save, 2 * node.group);
                compile(*node.child);
                emit(Inst::Save, 2 * node.group + 1);
                return;
            case Node::Kind::Backref:
                emit(Inst::Backref, node.group,
                     (node.flags.icase ? 1 : 0) | (node.flags.utf8 ? 2 : 0));
                return;
            case Node::Kind::Look: {
                const int look = emit(Inst::Look, 0, 0,
                                      (node.negate ? 1 : 0) | (node.behind ? 2 : 0));
                code[static_cast<size_t>(look)].a = static_cast<int>(code.size());
                compile(*node.child);
                if (!ok()) return;
                emit(Inst::LookEnd);
                code[static_cast<size_t>(look)].b = static_cast<int>(code.size());
                return;
            }
            case Node::Kind::Repeat:
                compileRepeat(node);
                return;
        }
    }

    void compileRepeat(Node& node) {
        for (int i = 0; i < node.min; ++i) {
            compile(*node.child);
            if (!ok()) return;
        }
        if (node.max >= 0) {
            std::vector<int> splits;
            for (int i = node.min; i < node.max; ++i) {
                const int split = emit(Inst::Split, 0, 0);
                const int bodyStart = static_cast<int>(code.size());
                if (node.greedy) code[static_cast<size_t>(split)].a = bodyStart;
                else code[static_cast<size_t>(split)].b = bodyStart;
                splits.push_back(split);
                compile(*node.child);
                if (!ok()) return;
            }
            const int end = static_cast<int>(code.size());
            for (int split : splits) {
                if (node.greedy) code[static_cast<size_t>(split)].b = end;
                else code[static_cast<size_t>(split)].a = end;
            }
            return;
        }
        // Unbounded tail: a guarded loop that leaves when an iteration made no
        // progress, so (a*)* and friends can never spin forever.
        const int guard = guardCount++;
        const int split = emit(Inst::Split, 0, 0);
        const int bodyStart = static_cast<int>(code.size());
        emit(Inst::GuardStart, guard);
        compile(*node.child);
        if (!ok()) return;
        const int guardEnd = emit(Inst::GuardEnd, guard, 0);
        emit(Inst::Jmp, split);
        const int end = static_cast<int>(code.size());
        code[static_cast<size_t>(guardEnd)].b = end;
        if (node.greedy) {
            code[static_cast<size_t>(split)].a = bodyStart;
            code[static_cast<size_t>(split)].b = end;
        } else {
            code[static_cast<size_t>(split)].b = bodyStart;
            code[static_cast<size_t>(split)].a = end;
        }
    }
};

// ---------------------------------------------------------------------------
// VM: a backtracking executor with an explicit backtrack stack, an undo trail
// for capture slots and guards, and a step limit
// ---------------------------------------------------------------------------
int64_t gStepLimit = 1000000;
std::string gLastError;

struct Vm {
    const RegexProgram* prog = nullptr;
    const std::string* text = nullptr;
    std::vector<int> slots;   // -1 = unset
    std::vector<int> guards;  // loop guards: position at the start of an iteration
    struct Trail {
        int slot;  // >= 0 capture slot, < 0 guard (-index-1)
        int old;
    };
    std::vector<Trail> trail;
    struct Back {
        int pc;
        size_t pos;
        size_t trailMark;
    };
    std::vector<Back> stack;
    int64_t steps = 0;
    int64_t stepLimit = 1000000;
    bool limitHit = false;
    int depth = 0;
    int guardBase = 0;  // guard slots live after the capture slots
    size_t endPos = 0;

    Vm(const RegexProgram* p, const std::string* t, size_t slotCount, size_t guardCount,
       int64_t limit, int depthLevel)
        : prog(p), text(t), slots(slotCount, -1), guards(guardCount, -1), stepLimit(limit),
          depth(depthLevel),
          guardBase(static_cast<int>(slotCount) - static_cast<int>(guardCount)) {}

    void setSlot(int slot, int value) {
        trail.push_back({slot, slots[static_cast<size_t>(slot)]});
        slots[static_cast<size_t>(slot)] = value;
    }
    void setGuard(int index, int value) {
        trail.push_back({-index - 1, guards[static_cast<size_t>(index)]});
        guards[static_cast<size_t>(index)] = value;
    }
    void undo(size_t mark) {
        while (trail.size() > mark) {
            const Trail& entry = trail.back();
            if (entry.slot >= 0) slots[static_cast<size_t>(entry.slot)] = entry.old;
            else guards[static_cast<size_t>(-entry.slot - 1)] = entry.old;
            trail.pop_back();
        }
    }
};

// Is the code point at `pos` a word character (u mode aware)?
bool wordCpAt(const std::string& text, size_t pos) {
    size_t len = 0;
    const uint32_t cp = decodeUtf8(text, pos, len);
    if (len == 0) return pos < text.size() && isWordChar(static_cast<unsigned char>(text[pos]));
    return cpIsLetter(cp) || cpIsDigit(cp) || cp == '_';
}

// Same question for the code point that ends right before `pos`.
bool wordCpBefore(const std::string& text, size_t pos) {
    if (pos == 0) return false;
    size_t start = pos - 1;
    int back = 0;
    while (start > 0 && back < 3 && (static_cast<unsigned char>(text[start]) & 0xC0) == 0x80) {
        --start;
        ++back;
    }
    size_t len = 0;
    const uint32_t cp = decodeUtf8(text, start, len);
    if (len == 0 || start + len != pos) return isWordChar(static_cast<unsigned char>(text[pos - 1]));
    return cpIsLetter(cp) || cpIsDigit(cp) || cp == '_';
}

bool wordAt(const std::string& text, size_t pos) {
    return pos < text.size() && isWordChar(static_cast<unsigned char>(text[pos]));
}

bool runVm(Vm& vm, int startPc, size_t startPos) {
    const RegexProgram& prog = *vm.prog;
    const std::string& text = *vm.text;
    int pc = startPc;
    size_t pos = startPos;
    for (;;) {
        if (++vm.steps > vm.stepLimit) {
            vm.limitHit = true;
            return false;
        }
        const Inst& inst = prog.code[static_cast<size_t>(pc)];

        switch (inst.op) {
            case Inst::Char:
                if (pos >= text.size()) break;
                if (inst.b & 1) {
                    const unsigned char fold = asciiLower(static_cast<unsigned char>(inst.a));
                    if (asciiLower(static_cast<unsigned char>(text[pos])) != fold) break;
                } else {
                    if (static_cast<unsigned char>(text[pos]) != static_cast<unsigned char>(inst.a)) break;
                }
                ++pos;
                ++pc;
                continue;
            case Inst::CpChar: {
                size_t len = 0;
                const uint32_t cp = decodeUtf8(text, pos, len);
                if (len == 0) break;
                const uint32_t want = static_cast<uint32_t>(inst.a);
                const bool same = (inst.b & 1) != 0 ? (foldCp(cp) == foldCp(want)) : (cp == want);
                if (!same) break;
                pos += len;
                ++pc;
                continue;
            }
            case Inst::Any: {
                if (pos >= text.size()) break;
                const bool dotall = (inst.a & 1) != 0;
                const bool utf8 = (inst.a & 2) != 0;
                if (utf8) {
                    size_t len = 0;
                    const uint32_t cp = decodeUtf8(text, pos, len);
                    if (len == 0) {
                        if (!dotall && text[pos] == '\n') break;
                        ++pos;
                    } else {
                        if (!dotall && cp == '\n') break;
                        pos += len;
                    }
                } else {
                    if (!dotall && text[pos] == '\n') break;
                    ++pos;
                }
                ++pc;
                continue;
            }
            case Inst::Class:
                if (pos >= text.size()) break;
                if (!prog.classes[static_cast<size_t>(inst.a)].test(static_cast<unsigned char>(text[pos]))) {
                    break;
                }
                ++pos;
                ++pc;
                continue;
            case Inst::CpClass: {
                if (pos >= text.size()) break;
                size_t len = 0;
                uint32_t cp = decodeUtf8(text, pos, len);
                if (len == 0) {
                    cp = static_cast<unsigned char>(text[pos]);
                    len = 1;
                }
                if (!prog.cpClasses[static_cast<size_t>(inst.a)].test(cp)) break;
                pos += len;
                ++pc;
                continue;
            }
            case Inst::AnchorStart:
                if (pos == 0 || ((inst.a & 1) != 0 && text[pos - 1] == '\n')) {
                    ++pc;
                    continue;
                }
                break;
            case Inst::AnchorEnd:
                if (pos >= text.size() || ((inst.a & 1) != 0 && text[pos] == '\n')) {
                    ++pc;
                    continue;
                }
                break;
            case Inst::WordBoundary:
            case Inst::NotWordBoundary: {
                const bool utf8 = (inst.b & 1) != 0;
                const bool before = utf8 ? wordCpBefore(text, pos) : (pos > 0 && wordAt(text, pos - 1));
                const bool after = utf8 ? wordCpAt(text, pos) : wordAt(text, pos);
                const bool boundary = (before != after);
                const bool want = (inst.op == Inst::WordBoundary);
                if (boundary == want) {
                    ++pc;
                    continue;
                }
                break;
            }
            case Inst::Save:
                vm.setSlot(inst.a, static_cast<int>(pos));
                ++pc;
                continue;
            case Inst::GuardStart:
                vm.setGuard(inst.a - vm.guardBase, static_cast<int>(pos));
                ++pc;
                continue;
            case Inst::GuardEnd:
                if (static_cast<int>(pos) == vm.guards[static_cast<size_t>(inst.a - vm.guardBase)]) {
                    pc = inst.b;  // no progress: leave the loop
                    continue;
                }
                ++pc;
                continue;
            case Inst::Split:
                vm.stack.push_back({inst.b, pos, vm.trail.size()});
                pc = inst.a;
                continue;
            case Inst::Jmp:
                pc = inst.a;
                continue;

            case Inst::Backref: {
                const int group = inst.a;
                const int gs = vm.slots[static_cast<size_t>(2 * group)];
                const int ge = vm.slots[static_cast<size_t>(2 * group + 1)];
                if (gs < 0 || ge < gs) break;  // the group did not take part: no match
                const size_t len = static_cast<size_t>(ge - gs);
                if (pos + len > text.size()) break;
                bool same = true;
                if ((inst.b & 1) != 0) {
                    for (size_t i = 0; i < len; ++i) {
                        const unsigned char a = asciiLower(static_cast<unsigned char>(text[static_cast<size_t>(gs) + i]));
                        const unsigned char b = asciiLower(static_cast<unsigned char>(text[pos + i]));
                        if (a != b) {
                            same = false;
                            break;
                        }
                    }
                } else if (len > 0) {
                    same = std::memcmp(text.data() + gs, text.data() + pos, len) == 0;
                }
                if (!same) break;
                pos += len;
                ++pc;
                continue;
            }
            case Inst::Look: {
                const bool negate = (inst.c & 1) != 0;
                const bool behind = (inst.c & 2) != 0;
                if (vm.depth >= kMaxLookDepth) break;
                const int64_t remaining = vm.stepLimit - vm.steps;
                bool found = false;
                std::vector<int> captured;
                if (!behind) {
                    Vm sub(vm.prog, vm.text, vm.slots.size(), vm.guards.size(), remaining,
                           vm.depth + 1);
                    sub.slots = vm.slots;
                    sub.guards = vm.guards;
                    found = runVm(sub, inst.a, pos);
                    vm.steps += sub.steps;
                    if (sub.limitHit) {
                        vm.limitHit = true;
                        return false;
                    }
                    if (found) captured = std::move(sub.slots);
                } else {
                    // Lookbehind: the sub-pattern has to end exactly at `pos`.
                    for (size_t tryStart = pos + 1; tryStart-- > 0;) {
                        Vm sub(vm.prog, vm.text, vm.slots.size(), vm.guards.size(), remaining,
                               vm.depth + 1);
                        sub.slots = vm.slots;
                        sub.guards = vm.guards;
                        const bool hit = runVm(sub, inst.a, tryStart);
                        vm.steps += sub.steps;
                        if (sub.limitHit) {
                            vm.limitHit = true;
                            return false;
                        }
                        if (hit && sub.endPos == pos) {
                            found = true;
                            captured = std::move(sub.slots);
                            break;
                        }
                        if (vm.steps > vm.stepLimit) {
                            vm.limitHit = true;
                            return false;
                        }
                    }
                }
                // A positive lookaround needs a match, a negative one must not.
                if (found == negate) break;
                if (found) {
                    const size_t count = captured.size() < vm.slots.size() ? captured.size()
                                                                            : vm.slots.size();
                    for (size_t i = 0; i < count; ++i) {
                        if (captured[i] != vm.slots[i]) vm.setSlot(static_cast<int>(i), captured[i]);
                    }
                }
                pc = inst.b;
                continue;
            }
            case Inst::LookEnd:
                vm.endPos = pos;
                return true;
            case Inst::Match:
                vm.endPos = pos;
                return true;
            default:
                break;
        }
        // Failure: backtrack to the most recent Split alternative.
        if (vm.stack.empty()) return false;
        const Vm::Back back = vm.stack.back();
        vm.stack.pop_back();
        vm.undo(back.trailMark);
        pc = back.pc;
        pos = back.pos;
    }
}

}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
namespace {

RegexProgram* compileWith(const std::string& pattern, RegexFlags flags) {
    auto program = std::make_unique<RegexProgram>();
    program->flags = flags;
    Parser parser(pattern, flags);
    std::unique_ptr<Node> root = parser.parse();
    if (!parser.ok() || !root) {
        program->error = parser.ok() ? std::string("invalid pattern") : parser.error();
        program->errorPos = parser.errorPos();
        program->valid = false;
        return program.release();
    }
    Compiler compiler(program->code);
    // Slots 0/1 always capture the whole match; group g uses slots 2g/2g+1.
    compiler.emit(Inst::Save, 0);
    compiler.compile(*root);
    compiler.emit(Inst::Save, 1);
    compiler.emit(Inst::Match);
    if (!compiler.ok()) {
        program->error = compiler.error;
        program->errorPos = 0;
        program->valid = false;
        return program.release();
    }
    program->classes = std::move(parser.classes);
    program->cpClasses = std::move(parser.cpClasses);
    program->groupNames = std::move(parser.groupNames);
    program->groupCount = parser.groupCount();
    program->guardCount = compiler.guardCount;
    // Capture slots come first, then one guard slot per unbounded repeat.
    for (Inst& inst : program->code) {
        if (inst.op == Inst::GuardStart || inst.op == Inst::GuardEnd) {
            inst.a += program->groupCount * 2 + 2;
        }
    }
    program->slotCount = program->groupCount * 2 + 2 + compiler.guardCount;
    program->valid = true;
    return program.release();
}

// "imsxu" (and 'g', accepted for compatibility and handled by the caller).
RegexFlags parseFlags(const std::string& flags, std::string& error, int& errorPos) {
    RegexFlags out;
    for (size_t i = 0; i < flags.size(); ++i) {
        switch (flags[i]) {
            case 'i': out.icase = true; break;
            case 'm': out.multiline = true; break;
            case 's': out.dotall = true; break;
            case 'x': out.extended = true; break;
            case 'u': out.utf8 = true; break;
            case 'g': break;  // global search is a caller-side loop
            default:
                error = std::string("unknown regex flag '") + flags[i] + "'";
                errorPos = static_cast<int>(i);
                return out;
        }
    }
    return out;
}

}  // namespace

RegexProgram* regexCompile(const std::string& pattern) {
    return compileWith(pattern, RegexFlags{});
}

RegexProgram* regexCompileEx(const std::string& pattern, const std::string& flags) {
    std::string error;
    int errorPos = 0;
    const RegexFlags parsed = parseFlags(flags, error, errorPos);
    if (!error.empty()) {
        auto program = std::make_unique<RegexProgram>();
        program->error = error;
        program->errorPos = errorPos;
        program->valid = false;
        return program.release();
    }
    return compileWith(pattern, parsed);
}

void regexFree(RegexProgram* program) { delete program; }
bool regexValid(const RegexProgram* program) { return program != nullptr && program->valid; }
std::string regexError(const RegexProgram* program) {
    return program == nullptr ? std::string("no program") : program->error;
}
int regexErrorPos(const RegexProgram* program) {
    if (program == nullptr) return -1;
    return program->valid ? -1 : program->errorPos;
}
int regexGroupCount(const RegexProgram* program) {
    return program == nullptr ? 0 : program->groupCount;
}

// 1-based group number for a name, or -1 when the name is unknown.
int regexGroupIndex(const RegexProgram* program, const std::string& name) {
    if (program == nullptr) return -1;
    for (size_t i = 1; i < program->groupNames.size(); ++i) {
        if (program->groupNames[i] == name) return static_cast<int>(i);
    }
    return -1;
}

// Name of a group ("" for unnamed groups and out-of-range numbers).
std::string regexGroupName(const RegexProgram* program, int group) {
    if (program == nullptr || group < 0 ||
        static_cast<size_t>(group) >= program->groupNames.size()) {
        return std::string();
    }
    return program->groupNames[static_cast<size_t>(group)];
}

// All group names; entry i corresponds to group i+1 ("" when unnamed).
std::vector<std::string> regexGroupNames(const RegexProgram* program) {
    std::vector<std::string> out;
    if (program == nullptr) return out;
    for (size_t i = 1; i < program->groupNames.size(); ++i) out.push_back(program->groupNames[i]);
    return out;
}

bool regexHasFlag(const RegexProgram* program, char flag) {
    if (program == nullptr) return false;
    switch (flag) {
        case 'i': return program->flags.icase;
        case 'm': return program->flags.multiline;
        case 's': return program->flags.dotall;
        case 'x': return program->flags.extended;
        case 'u': return program->flags.utf8;
        default: return false;
    }
}

namespace {

// Copies `source` with an end-of-input check appended before the final Match,
// so a full match has to consume the whole text.
RegexProgram makeAnchored(const RegexProgram& source) {
    RegexProgram anchored;
    anchored.code.reserve(source.code.size() + 1);
    anchored.code.insert(anchored.code.end(), source.code.begin(), source.code.end() - 1);
    anchored.code.push_back({Inst::AnchorEnd, 0, 0, 0});
    anchored.code.push_back({Inst::Match, 0, 0, 0});
    anchored.classes = source.classes;
    anchored.cpClasses = source.cpClasses;
    anchored.groupNames = source.groupNames;
    anchored.groupCount = source.groupCount;
    anchored.slotCount = source.slotCount;
    anchored.guardCount = source.guardCount;
    anchored.flags = source.flags;
    anchored.valid = true;
    return anchored;
}

// Fills `out` from the slots of a successful VM run. Slots 0/1 always exist and
// hold the whole match; group g occupies slots 2g and 2g+1.
void collectMatch(const RegexProgram* program, const Vm& vm, size_t matchStart,
                  RegexMatch& out) {
    out.matched = true;
    const size_t slotCount = static_cast<size_t>(program->groupCount) * 2 + 2;
    out.groups.assign(slotCount, -1);
    out.groups[0] = static_cast<int>(matchStart);
    out.groups[1] = static_cast<int>(vm.slots[1]);
    for (int g = 1; g <= program->groupCount; ++g) {
        const size_t base = static_cast<size_t>(g) * 2;
        out.groups[base] = vm.slots[base];
        out.groups[base + 1] = vm.slots[base + 1];
    }
    out.end = static_cast<size_t>(vm.slots[1]);
}

// Where the next search may start after an empty match at `start`.
size_t nextMatchStart(const RegexProgram* program, const std::string& text, size_t start,
                      size_t end) {
    if (end > start) return end;
    if (program->flags.utf8 && start < text.size()) return start + utf8SeqLen(text, start);
    return start + 1;
}

}  // namespace

bool regexMatchFull(const RegexProgram* program, const std::string& text, RegexMatch& out) {
    out = RegexMatch();
    if (program == nullptr || !program->valid) return false;
    const RegexProgram anchored = makeAnchored(*program);
    Vm vm(&anchored, &text, static_cast<size_t>(anchored.slotCount),
          static_cast<size_t>(anchored.guardCount), gStepLimit, 0);
    if (!runVm(vm, 0, 0)) return false;
    collectMatch(&anchored, vm, 0, out);
    return true;
}

int regexSearch(const RegexProgram* program, const std::string& text, size_t from,
                RegexMatch& out) {
    out = RegexMatch();
    if (program == nullptr || !program->valid) return -1;
    const size_t start = from > text.size() ? text.size() : from;
    int64_t remaining = gStepLimit;
    for (size_t pos = start; pos <= text.size(); ++pos) {
        Vm vm(program, &text, static_cast<size_t>(program->slotCount),
              static_cast<size_t>(program->guardCount), remaining, 0);
        if (runVm(vm, 0, pos)) {
            collectMatch(program, vm, pos, out);
            return static_cast<int>(pos);
        }
        remaining -= vm.steps;
        if (vm.limitHit || remaining <= 0) break;
    }
    return -1;
}

int regexFindAll(const RegexProgram* program, const std::string& text,
                 std::vector<std::string>& out) {
    out.clear();
    if (program == nullptr || !program->valid) return 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        RegexMatch match;
        const int found = regexSearch(program, text, pos, match);
        if (found < 0) break;
        const size_t start = static_cast<size_t>(found);
        out.push_back(text.substr(start, match.end - start));
        // An empty match advances so the loop always terminates.
        pos = nextMatchStart(program, text, start, match.end);
    }
    return static_cast<int>(out.size());
}

int regexSplit(const RegexProgram* program, const std::string& text,
               std::vector<std::string>& out) {
    out.clear();
    if (program == nullptr || !program->valid) {
        out.push_back(text);
        return 1;
    }
    size_t pos = 0;
    size_t last = 0;
    while (pos <= text.size()) {
        RegexMatch match;
        const int found = regexSearch(program, text, pos, match);
        if (found < 0) break;
        const size_t start = static_cast<size_t>(found);
        out.push_back(text.substr(last, start - last));
        last = match.end;
        pos = nextMatchStart(program, text, start, match.end);
    }
    out.push_back(text.substr(last));
    return static_cast<int>(out.size());
}

namespace {

// Expands `$1`, `$2`, ... and `$0` / `$&` (whole match) in a replacement string.
std::string expandReplacement(const RegexProgram* program, const std::string& replacement,
                              const std::string& text, const RegexMatch& match, int groupCount) {
    std::string out;
    for (size_t i = 0; i < replacement.size(); ++i) {
        const char c = replacement[i];
        if (c != '$' || i + 1 >= replacement.size()) {
            out.push_back(c);
            continue;
        }
        const char next = replacement[i + 1];
        if (next == '$') {
            out.push_back('$');
            ++i;
            continue;
        }
        if (next == '&') {
            if (match.groups.size() >= 2) {
                out.append(text, static_cast<size_t>(match.groups[0]),
                           static_cast<size_t>(match.groups[1] - match.groups[0]));
            }
            ++i;
            continue;
        }
        if (next >= '0' && next <= '9') {
            int group = next - '0';
            size_t digits = 1;
            if (i + 2 < replacement.size() && replacement[i + 2] >= '0' &&
                replacement[i + 2] <= '9') {
                const int two = group * 10 + (replacement[i + 2] - '0');
                if (two <= groupCount) {
                    group = two;
                    digits = 2;
                }
            }
            i += digits;
            if (group >= 0 && group <= groupCount &&
                static_cast<size_t>(group * 2 + 1) < match.groups.size()) {
                const int gs = match.groups[static_cast<size_t>(group * 2)];
                const int ge = match.groups[static_cast<size_t>(group * 2 + 1)];
                if (gs >= 0 && ge >= gs) {
                    out.append(text, static_cast<size_t>(gs), static_cast<size_t>(ge - gs));
                }
            }
            continue;
        }
        // MKOD 1.0.3: `${name}` and `$<name>` reference a named group.
        if (next == '{' || next == '<') {
            const char close = next == '{' ? '}' : '>';
            size_t end = i + 2;
            while (end < replacement.size() && replacement[end] != close) ++end;
            if (end < replacement.size()) {
                const std::string name = replacement.substr(i + 2, end - i - 2);
                const int group = program == nullptr ? -1 : regexGroupIndex(program, name);
                if (group >= 0 && static_cast<size_t>(group * 2 + 1) < match.groups.size()) {
                    const int gs = match.groups[static_cast<size_t>(group * 2)];
                    const int ge = match.groups[static_cast<size_t>(group * 2 + 1)];
                    if (gs >= 0 && ge >= gs) {
                        out.append(text, static_cast<size_t>(gs), static_cast<size_t>(ge - gs));
                    }
                }
                i = end;
                continue;
            }
        }
        out.push_back(c);
    }
    return out;
}

}  // namespace

bool regexReplace(const RegexProgram* program, const std::string& text,
                  const std::string& replacement, bool all, std::string& out) {
    out = text;
    if (program == nullptr || !program->valid) return true;
    std::string result;
    size_t pos = 0;
    size_t last = 0;
    bool replaced = false;
    while (pos <= text.size()) {
        RegexMatch match;
        const int found = regexSearch(program, text, pos, match);
        if (found < 0) break;
        const size_t start = static_cast<size_t>(found);
        result.append(text, last, start - last);
        result += expandReplacement(program, replacement, text, match, program->groupCount);
        last = match.end;
        replaced = true;
        if (!all) break;
        pos = nextMatchStart(program, text, start, match.end);
    }
    if (replaced) result.append(text, last, text.size() - last);
    out = replaced ? result : text;
    return true;
}

void regexSetStepLimit(int64_t limit) { gStepLimit = limit > 0 ? limit : 1000000; }
void regexResetStepLimit() { gStepLimit = 1000000; }
int64_t regexStepLimit() { return gStepLimit; }
std::string regexLastError() { return gLastError; }

}  // namespace mkod_rt
