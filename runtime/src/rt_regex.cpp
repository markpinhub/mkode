// rt_regex.cpp - the MKOD regular expression engine (MKOD 1.0.2).
//
// The pattern is parsed into a small AST, compiled into a bytecode program and
// executed by a backtracking VM that keeps its own stack and an undo trail for
// capture slots. Nothing recurses on the input text, so a hostile pattern
// cannot overflow the stack; a step limit (default 1 000 000, configurable)
// stops catastrophic backtracking.
#include "rt_regex.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace mkod_rt {

namespace {

constexpr int kMaxDepth = 200;

struct Inst {
    enum Op : uint8_t {
        Char, Any, Class, AnchorStart, AnchorEnd, WordBoundary, NotWordBoundary,
        Split, Jmp, Save, Backref, GuardStart, GuardEnd, Match
    };
    Op op = Match;
    int a = 0;
    int b = 0;
};

struct CharClass {
    std::array<uint64_t, 4> bits{};
    void set(unsigned char c) { bits[c >> 6] |= (1ull << (c & 63)); }
    bool test(unsigned char c) const { return ((bits[c >> 6] >> (c & 63)) & 1ull) != 0; }
    void addRange(unsigned char lo, unsigned char hi) {
        for (int c = lo; c <= hi; ++c) set(static_cast<unsigned char>(c));
    }
    void addDigit() { addRange('0', '9'); }
    void addWord() {
        addRange('0', '9');
        addRange('A', 'Z');
        addRange('a', 'z');
        set('_');
    }
    void addSpace() {
        set(' ');
        set('\t');
        set('\n');
        set('\r');
        set('\f');
        set('\v');
    }
    void negate() {
        for (auto& word : bits) word = ~word;
    }
    void merge(const CharClass& other) {
        for (size_t i = 0; i < 4; ++i) bits[i] |= other.bits[i];
    }
};

bool isWordChar(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

struct Node {
    enum class Kind {
        Char, Any, Class, AnchorStart, AnchorEnd, WordBoundary, NotWordBoundary,
        Concat, Alt, Repeat, Group, Backref
    };
    Kind kind;
    unsigned char ch = 0;


    int classIndex = -1;
    std::vector<std::unique_ptr<Node>> children;
    std::unique_ptr<Node> child;
    int min = 0;
    int max = -1;   // -1 = unbounded
    bool greedy = true;
    int group = 0;
    explicit Node(Kind k) : kind(k) {}
};

std::unique_ptr<Node> makeNode(Node::Kind kind) { return std::make_unique<Node>(kind); }

}  // namespace

// The compiled program. Declared in rt_regex.hpp; defined here after Inst and
// CharClass so the parser, compiler and VM (in the anonymous namespace below)
// can use it.
struct RegexProgram {
    std::vector<Inst> code;
    std::vector<CharClass> classes;
    std::string error;
    int errorPos = 0;
    int groupCount = 0;
    int slotCount = 2;
    bool valid = false;
};

namespace {

// ---------------------------------------------------------------------------
// Parser
// ---------------------------------------------------------------------------
class Parser {
public:
    explicit Parser(const std::string& pattern) : p_(pattern) {}

    std::unique_ptr<Node> parse() {
        auto node = parseAlternation();
        if (error_.empty() && pos_ < p_.size() && p_[pos_] == ')') fail("unmatched ')'");
        return node;
    }

    bool ok() const { return error_.empty(); }
    const std::string& error() const { return error_; }
    int errorPos() const { return errorPos_; }
    int groupCount() const { return groups_; }
    std::vector<CharClass> classes;

private:
    const std::string& p_;
    size_t pos_ = 0;
    int groups_ = 0;
    int depth_ = 0;
    std::string error_;
    int errorPos_ = 0;

    void fail(const std::string& message) {
        if (error_.empty()) {
            error_ = message;
            errorPos_ = static_cast<int>(pos_);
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
        auto node = makeNode(Node::Kind::Alt);
        node->children = std::move(branches);
        return node;
    }

    std::unique_ptr<Node> parseConcat() {
        std::vector<std::unique_ptr<Node>> items;
        while (error_.empty() && pos_ < p_.size() && p_[pos_] != ')' && p_[pos_] != '|') {
            auto item = parseRepeat();
            if (!item) break;
            items.push_back(std::move(item));
        }
        if (items.empty()) return makeNode(Node::Kind::Concat);
        if (items.size() == 1) return std::move(items[0]);
        auto node = makeNode(Node::Kind::Concat);
        node->children = std::move(items);
        return node;
    }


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
                return false;  // a literal '{'
            }
            std::string hi = lo;
            if (pos_ < p_.size() && p_[pos_] == ',') {
                ++pos_;
                hi.clear();
                while (pos_ < p_.size() && p_[pos_] >= '0' && p_[pos_] <= '9') hi.push_back(p_[pos_++]);
            }
            if (pos_ >= p_.size() || p_[pos_] != '}') {
                pos_ = save;
                return false;  // not a quantifier: literal '{'
            }
            ++pos_;
            min = std::atoi(lo.c_str());
            max = hi.empty() ? -1 : std::atoi(hi.c_str());
            if (max != -1 && max < min) {
                fail("quantifier out of order");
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
        int min = 0, max = -1;
        bool greedy = true;
        if (!parseQuantifier(min, max, greedy)) return atom;
        auto node = makeNode(Node::Kind::Repeat);
        node->child = std::move(atom);
        node->min = min;
        node->max = max;
        node->greedy = greedy;
        if (pos_ < p_.size() && (p_[pos_] == '*' || p_[pos_] == '+' || p_[pos_] == '?')) {
            fail("nothing to repeat");
        }
        return node;
    }



    std::unique_ptr<Node> parseAtom() {
        if (pos_ >= p_.size()) return makeNode(Node::Kind::Concat);
        const char c = p_[pos_];
        if (c == '(') return parseGroup();
        if (c == '[') return parseClass();
        if (c == '\\') {
            ++pos_;
            return parseEscape();
        }
        ++pos_;
        switch (c) {
            case '.': return makeNode(Node::Kind::Any);
            case '^': return makeNode(Node::Kind::AnchorStart);
            case '$': return makeNode(Node::Kind::AnchorEnd);
            case '*': case '+': case '?':
                fail("nothing to repeat");
                return nullptr;
            default: {
                auto node = makeNode(Node::Kind::Char);
                node->ch = static_cast<unsigned char>(c);
                return node;
            }
        }
    }

    std::unique_ptr<Node> parseGroup() {
        ++pos_;  // '('
        if (++depth_ > kMaxDepth) {
            fail("pattern nested too deeply");
            return nullptr;
        }
        bool capturing = true;
        if (pos_ < p_.size() && p_[pos_] == '?') {
            ++pos_;
            if (pos_ < p_.size() && p_[pos_] == ':') {
                ++pos_;
                capturing = false;
            } else {
                fail("unsupported group syntax (only (...) and (?:...) are supported)");
                return nullptr;
            }
        }
        int group = 0;
        if (capturing) group = ++groups_;
        auto body = parseAlternation();
        if (!error_.empty()) return nullptr;
        if (pos_ >= p_.size() || p_[pos_] != ')') {
            fail("missing ')'");
            return nullptr;
        }
        ++pos_;
        --depth_;
        if (!capturing) return body;
        auto node = makeNode(Node::Kind::Group);
        node->group = group;
        node->child = std::move(body);
        return node;
    }

    // Reads one escape sequence. Returns the literal byte for \n \t \r \f \v
    // \0 and \xHH; shorthand classes are handled by the callers.
    bool readEscapeChar(unsigned char& out) {
        if (pos_ >= p_.size()) {
            fail("trailing backslash");
            return false;
        }
        const char e = p_[pos_++];
        switch (e) {
            case 'n': out = '\n'; return true;
            case 't': out = '\t'; return true;
            case 'r': out = '\r'; return true;
            case 'f': out = '\f'; return true;
            case 'v': out = '\v'; return true;
            case '0': out = '\0'; return true;
            case 'x': {
                int value = 0;
                int digits = 0;
                while (digits < 2 && pos_ < p_.size()) {
                    const char h = p_[pos_];
                    int d = -1;
                    if (h >= '0' && h <= '9') d = h - '0';
                    else if (h >= 'a' && h <= 'f') d = h - 'a' + 10;
                    else if (h >= 'A' && h <= 'F') d = h - 'A' + 10;
                    if (d < 0) break;
                    value = value * 16 + d;
                    ++pos_;
                    ++digits;
                }
                if (digits == 0) {
                    fail("invalid \\x escape");
                    return false;
                }
                out = static_cast<unsigned char>(value);
                return true;
            }
            default:
                out = static_cast<unsigned char>(e);
                return true;
        }
    }

    std::unique_ptr<Node> parseEscape() {
        if (pos_ >= p_.size()) {
            fail("trailing backslash");
            return nullptr;
        }
        const char e = p_[pos_];
        if (e == 'd' || e == 'D' || e == 'w' || e == 'W' || e == 's' || e == 'S') {
            ++pos_;
            CharClass cls;
            if (e == 'd' || e == 'D') cls.addDigit();
            else if (e == 'w' || e == 'W') cls.addWord();
            else cls.addSpace();
            if (e == 'D' || e == 'W' || e == 'S') cls.negate();
            classes.push_back(cls);
            auto node = makeNode(Node::Kind::Class);
            node->classIndex = static_cast<int>(classes.size()) - 1;
            return node;
        }
        if (e == 'b') {
            ++pos_;
            return makeNode(Node::Kind::WordBoundary);
        }
        if (e == 'B') {
            ++pos_;
            return makeNode(Node::Kind::NotWordBoundary);
        }
        if (e >= '1' && e <= '9') {
            ++pos_;
            auto node = makeNode(Node::Kind::Backref);
            node->group = e - '0';
            return node;
        }
        unsigned char ch = 0;
        if (!readEscapeChar(ch)) return nullptr;
        auto node = makeNode(Node::Kind::Char);
        node->ch = ch;
        return node;
    }

    std::unique_ptr<Node> parseClass() {
        ++pos_;  // '['
        CharClass cls;
        bool negated = false;
        if (pos_ < p_.size() && p_[pos_] == '^') {
            negated = true;
            ++pos_;
        }
        bool first = true;
        while (pos_ < p_.size() && (p_[pos_] != ']' || first)) {
            first = false;
            const char c = p_[pos_];
            unsigned char lo = 0;
            if (c == '\\') {
                ++pos_;
                if (pos_ < p_.size() && (p_[pos_] == 'd' || p_[pos_] == 'D' || p_[pos_] == 'w' ||
                                         p_[pos_] == 'W' || p_[pos_] == 's' || p_[pos_] == 'S')) {
                    const char e = p_[pos_++];
                    CharClass sub;
                    if (e == 'd' || e == 'D') sub.addDigit();
                    else if (e == 'w' || e == 'W') sub.addWord();
                    else sub.addSpace();
                    if (e == 'D' || e == 'W' || e == 'S') sub.negate();
                    cls.merge(sub);
                    continue;
                }
                if (!readEscapeChar(lo)) return nullptr;
            } else {
                ++pos_;
                lo = static_cast<unsigned char>(c);
            }
            if (pos_ + 1 < p_.size() && p_[pos_] == '-' && p_[pos_ + 1] != ']') {
                ++pos_;  // '-'
                unsigned char hi = 0;
                if (p_[pos_] == '\\') {
                    ++pos_;
                    if (!readEscapeChar(hi)) return nullptr;
                } else {
                    hi = static_cast<unsigned char>(p_[pos_++]);
                }
                if (hi < lo) {
                    fail("character class range out of order");
                    return nullptr;
                }
                cls.addRange(lo, hi);
            } else {
                cls.set(lo);
            }
        }
        if (pos_ >= p_.size() || p_[pos_] != ']') {
            fail("missing ']'");
            return nullptr;
        }
        ++pos_;
        if (negated) cls.negate();
        classes.push_back(cls);
        auto node = makeNode(Node::Kind::Class);
        node->classIndex = static_cast<int>(classes.size()) - 1;
        return node;
    }
};


// ---------------------------------------------------------------------------
// Compiler: AST -> bytecode
// ---------------------------------------------------------------------------
struct Compiler {
    std::vector<Inst>& code;
    int groupCount;
    int guardCount = 0;

    void emit(Inst inst) { code.push_back(inst); }
    int here() const { return static_cast<int>(code.size()); }

    void compile(const Node& node) {
        switch (node.kind) {
            case Node::Kind::Char:
                emit({Inst::Char, node.ch, 0});
                break;
            case Node::Kind::Any:
                emit({Inst::Any, 0, 0});
                break;
            case Node::Kind::Class:
                emit({Inst::Class, node.classIndex, 0});
                break;
            case Node::Kind::AnchorStart:
                emit({Inst::AnchorStart, 0, 0});
                break;
            case Node::Kind::AnchorEnd:
                emit({Inst::AnchorEnd, 0, 0});
                break;
            case Node::Kind::WordBoundary:
                emit({Inst::WordBoundary, 0, 0});
                break;
            case Node::Kind::NotWordBoundary:
                emit({Inst::NotWordBoundary, 0, 0});
                break;
            case Node::Kind::Backref:
                emit({Inst::Backref, node.group, 0});
                break;
            case Node::Kind::Concat:
                for (const auto& child : node.children) compile(*child);
                break;
            case Node::Kind::Group:
                emit({Inst::Save, node.group * 2, 0});
                compile(*node.child);
                emit({Inst::Save, node.group * 2 + 1, 0});
                break;
            case Node::Kind::Alt: {
                std::vector<int> jumps;
                for (size_t i = 0; i < node.children.size(); ++i) {
                    if (i + 1 < node.children.size()) {
                        const int split = here();
                        emit({Inst::Split, split + 1, 0});
                        compile(*node.children[i]);
                        jumps.push_back(here());
                        emit({Inst::Jmp, 0, 0});
                        code[split].b = here();
                    } else {
                        compile(*node.children[i]);
                    }
                }
                const int end = here();
                for (int jump : jumps) code[jump].a = end;
                break;
            }
            case Node::Kind::Repeat:
                compileRepeat(node);
                break;
        }
    }

    void compileRepeat(const Node& node) {
        if (node.max == 0) return;
        for (int i = 0; i < node.min; ++i) compile(*node.child);
        if (node.max < 0) {
            const int guard = guardCount++;
            const int loop = here();
            emit({Inst::GuardStart, guard, 0});
            const int split = here();
            emit({Inst::Split, 0, 0});
            const int body = here();
            compile(*node.child);
            emit({Inst::GuardEnd, guard, 0});
            emit({Inst::Jmp, loop, 0});
            const int after = here();
            code[split].a = node.greedy ? body : after;
            code[split].b = node.greedy ? after : body;
            return;
        }
        const int optional = node.max - node.min;
        if (optional <= 0) return;
        std::vector<int> splits;
        for (int i = 0; i < optional; ++i) {
            const int split = here();
            emit({Inst::Split, 0, 0});
            const int body = here();
            compile(*node.child);
            splits.push_back(split);
            code[split].a = node.greedy ? body : 0;
            code[split].b = node.greedy ? 0 : body;
        }
        const int end = here();
        for (int split : splits) {
            if (node.greedy) code[split].b = end;
            else code[split].a = end;
        }
    }
};


// ---------------------------------------------------------------------------
// Virtual machine: backtracking over bytecode with an explicit stack
// ---------------------------------------------------------------------------
int64_t gStepLimit = 1000000;
std::string gLastError;

struct Choice {
    int pc;
    size_t pos;
    size_t trail;
};

struct VmState {
    const RegexProgram* program = nullptr;
    const std::string* text = nullptr;
    std::vector<int> slots;   // capture slots, then guard slots
    std::vector<std::pair<int, int>> trail;  // (slot index, previous value)
    std::vector<Choice> stack;
    int64_t steps = 0;
    int64_t limit = 0;
    bool limitHit = false;

    void setSlot(int index, int value) {
        trail.emplace_back(index, slots[static_cast<size_t>(index)]);
        slots[static_cast<size_t>(index)] = value;
    }
    void undoTo(size_t mark) {
        while (trail.size() > mark) {
            const auto& entry = trail.back();
            slots[static_cast<size_t>(entry.first)] = entry.second;
            trail.pop_back();
        }
    }
};

bool isWordAt(const std::string& text, size_t pos) {
    return pos < text.size() && isWordChar(static_cast<unsigned char>(text[pos]));
}

// Runs the VM starting at `startPc` with the cursor at `startPos`. Returns
// true on a match with `state.slots` holding the capture slots.
bool runVm(VmState& state, int startPc, size_t startPos) {
    const RegexProgram* program = state.program;
    const auto& code = program->code;
    const std::string& text = *state.text;
    const size_t slotCount = state.slots.size();
    state.trail.clear();
    state.stack.clear();
    state.stack.push_back({startPc, startPos, 0});
    while (!state.stack.empty()) {
        if (++state.steps > state.limit) {
            state.limitHit = true;
            gLastError = "regular expression step limit exceeded";
            state.undoTo(0);
            return false;
        }
        Choice choice = state.stack.back();
        state.stack.pop_back();
        state.undoTo(choice.trail);
        int pc = choice.pc;
        size_t pos = choice.pos;
        bool failed = false;
        for (;;) {
            if (pc < 0 || static_cast<size_t>(pc) >= code.size()) {
                failed = true;
                break;
            }
            const Inst& inst = code[static_cast<size_t>(pc)];
            switch (inst.op) {
                case Inst::Char:
                    if (pos < text.size() &&
                        static_cast<unsigned char>(text[pos]) == static_cast<unsigned char>(inst.a)) {
                        ++pos;
                        ++pc;
                    } else {
                        failed = true;
                    }
                    break;
                case Inst::Any:
                    if (pos < text.size()) {
                        ++pos;
                        ++pc;
                    } else {
                        failed = true;
                    }
                    break;
                case Inst::Class:
                    if (pos < text.size() &&
                        program->classes[static_cast<size_t>(inst.a)].test(
                            static_cast<unsigned char>(text[pos]))) {
                        ++pos;
                        ++pc;
                    } else {
                        failed = true;
                    }
                    break;
                case Inst::AnchorStart:
                    if (pos == 0) ++pc;
                    else failed = true;
                    break;
                case Inst::AnchorEnd:
                    if (pos == text.size()) ++pc;
                    else failed = true;
                    break;
                case Inst::WordBoundary:
                case Inst::NotWordBoundary: {
                    const bool before = pos > 0 && isWordChar(static_cast<unsigned char>(text[pos - 1]));
                    const bool after = isWordAt(text, pos);
                    const bool boundary = before != after;
                    if (inst.op == Inst::WordBoundary ? boundary : !boundary) ++pc;
                    else failed = true;
                    break;
                }
                case Inst::Split:
                    state.stack.push_back({inst.b, pos, state.trail.size()});
                    pc = inst.a;
                    break;
                case Inst::Jmp:
                    pc = inst.a;
                    break;
                case Inst::Save: {
                    const int slot = inst.a;
                    if (slot >= 0 && static_cast<size_t>(slot) < slotCount) {
                        state.setSlot(slot, static_cast<int>(pos));
                    }
                    ++pc;
                    break;
                }
                case Inst::GuardStart: {
                    // Guard slot: remember the position this iteration started
                    // at. A repeat that makes no progress stops looping.
                    const int slot = inst.a;
                    if (static_cast<size_t>(slot) < slotCount) state.setSlot(slot, static_cast<int>(pos));
                    ++pc;
                    break;
                }
                case Inst::GuardEnd: {
                    const int slot = inst.a;
                    if (static_cast<size_t>(slot) < slotCount &&
                        state.slots[static_cast<size_t>(slot)] == static_cast<int>(pos)) {
                        failed = true;  // the loop body consumed nothing
                    } else {
                        ++pc;
                    }
                    break;
                }
                case Inst::Backref: {
                    const int group = inst.a;
                    const int startSlot = group * 2;
                    const int endSlot = startSlot + 1;
                    if (static_cast<size_t>(endSlot) >= slotCount) {
                        failed = true;
                        break;
                    }
                    const int gs = state.slots[static_cast<size_t>(startSlot)];
                    const int ge = state.slots[static_cast<size_t>(endSlot)];
                    if (gs < 0 || ge < gs) {
                        failed = true;
                        break;
                    }
                    const size_t length = static_cast<size_t>(ge - gs);
                    if (pos + length > text.size() ||
                        text.compare(pos, length, text, static_cast<size_t>(gs), length) != 0) {
                        failed = true;
                    } else {
                        pos += length;
                        ++pc;
                    }
                    break;
                }
                case Inst::Match:
                    return true;
            }
            if (failed) break;
        }
    }
    return false;
}


}  // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------
RegexProgram* regexCompile(const std::string& pattern) {
    auto program = std::make_unique<RegexProgram>();
    Parser parser(pattern);
    std::unique_ptr<Node> root = parser.parse();
    if (!parser.ok() || !root) {
        program->error = parser.ok() ? std::string("invalid pattern") : parser.error();
        program->errorPos = parser.errorPos();
        program->valid = false;
        return program.release();
    }
    Compiler compiler{program->code, parser.groupCount()};
    // Slots 0/1 always capture the whole match; group g uses slots 2g/2g+1.
    compiler.emit({Inst::Save, 0, 0});
    compiler.compile(*root);
    compiler.emit({Inst::Save, 1, 0});
    compiler.emit({Inst::Match, 0, 0});
    program->classes = std::move(parser.classes);
    program->groupCount = parser.groupCount();
    // Capture slots first (group 0 = whole match in slots 0/1), then one guard
    // slot per unbounded repeat.
    for (Inst& inst : program->code) {
        if (inst.op == Inst::GuardStart || inst.op == Inst::GuardEnd) {
            inst.a += program->groupCount * 2 + 2;
        }
    }
    program->slotCount = program->groupCount * 2 + 2 + compiler.guardCount;
    program->valid = true;
    return program.release();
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

namespace {

// Fills `out` from the slots of a successful VM run. Slots 0/1 always exist and
// hold the whole match; group g occupies slots 2g and 2g+1.
void collectMatch(const RegexProgram* program, const VmState& state, size_t matchStart,
                  RegexMatch& out) {
    out.matched = true;
    const size_t slotCount = static_cast<size_t>(program->groupCount) * 2 + 2;
    out.groups.assign(slotCount, -1);
    out.groups[0] = static_cast<int>(matchStart);
    out.groups[1] = static_cast<int>(state.slots[1]);
    for (int g = 1; g <= program->groupCount; ++g) {
        const size_t base = static_cast<size_t>(g) * 2;
        out.groups[base] = state.slots[base];
        out.groups[base + 1] = state.slots[base + 1];
    }
    out.end = static_cast<size_t>(state.slots[1]);
}

}  // namespace

bool regexMatchFull(const RegexProgram* program, const std::string& text, RegexMatch& out) {
    out = RegexMatch();
    if (program == nullptr || !program->valid) return false;
    VmState state;
    state.program = program;
    state.text = &text;
    state.slots.assign(static_cast<size_t>(program->slotCount), -1);
    state.limit = gStepLimit;
    // Full match: append an end-of-input check before the final Match so the
    // pattern has to consume the whole text.
    RegexProgram anchored;
    anchored.code.reserve(program->code.size() + 1);
    anchored.code.insert(anchored.code.end(), program->code.begin(), program->code.end() - 1);
    anchored.code.push_back({Inst::AnchorEnd, 0, 0});
    anchored.code.push_back({Inst::Match, 0, 0});
    anchored.classes = program->classes;
    anchored.groupCount = program->groupCount;
    anchored.slotCount = program->slotCount;
    anchored.valid = true;
    state.program = &anchored;
    if (!runVm(state, 0, 0)) return false;
    collectMatch(&anchored, state, 0, out);
    return true;
}

int regexSearch(const RegexProgram* program, const std::string& text, size_t from,
                RegexMatch& out) {
    out = RegexMatch();
    if (program == nullptr || !program->valid) return -1;
    VmState state;
    state.program = program;
    state.text = &text;
    state.slots.assign(static_cast<size_t>(program->slotCount), -1);
    state.limit = gStepLimit;
    const size_t start = from > text.size() ? text.size() : from;
    for (size_t pos = start; pos <= text.size(); ++pos) {
        if (runVm(state, 0, pos)) {
            collectMatch(program, state, pos, out);
            return static_cast<int>(pos);
        }
        if (state.limitHit) break;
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
        // An empty match advances by one byte so the loop always terminates.
        pos = match.end > start ? match.end : start + 1;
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
        pos = match.end > start ? match.end : start + 1;
    }
    out.push_back(text.substr(last));
    return static_cast<int>(out.size());
}

namespace {

// Expands `$1`, `$2`, ... and `$0` / `$&` (whole match) in a replacement string.
std::string expandReplacement(const std::string& replacement, const std::string& text,
                              const RegexMatch& match, int groupCount) {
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
        result += expandReplacement(replacement, text, match, program->groupCount);
        last = match.end;
        replaced = true;
        if (!all) break;
        pos = match.end > start ? match.end : start + 1;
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


