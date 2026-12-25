// diagnostics.hpp - MKOD diagnostics engine (MarkK 1.0)
#pragma once

#include <string>
#include <vector>
#include <ostream>
#include <cstdint>

namespace mkod {

// Diagnostic code ranges (documented in docs/compiler/diagnostics.md):
//   MK1xxx : lexical errors
//   MK2xxx : syntax errors
//   MK3xxx : semantic / type errors
//   MK4xxx : module / import errors
//   MK5xxx : code generation errors
//   MK6xxx : backend / link / build errors
//   MK7xxx : warnings
//   MK0xxx : informational messages
enum class Severity { Info, Warning, Error };

struct SourceLoc {
    std::string file;
    int line = 0;    // 1-based, 0 => unknown
    int column = 0;  // 1-based, 0 => unknown
};

struct Diagnostic {
    Severity severity = Severity::Error;
    std::string code;     // e.g. "MK3001"
    std::string message;  // primary message
    SourceLoc loc;
    std::string hint;     // optional suggestion
};

class Diagnostics {
public:
    void error(SourceLoc loc, std::string code, std::string message, std::string hint = {});
    void warn(SourceLoc loc, std::string code, std::string message, std::string hint = {});
    void info(SourceLoc loc, std::string code, std::string message);

    // MKOD 1.0.3: `--warnings-as-errors` turns every warning recorded so far
    // into an error (keeping its MK7xxx code so the cause stays recognisable).
    void escalateWarnings();

    bool hasErrors() const { return errorCount_ > 0; }
    int errorCount() const { return errorCount_; }
    int warningCount() const { return warningCount_; }

    const std::vector<Diagnostic>& all() const { return items_; }

    // Renders diagnostics in the canonical MarkK CLI style.
    void render(std::ostream& os) const;

private:
    std::vector<Diagnostic> items_;
    int errorCount_ = 0;
    int warningCount_ = 0;
};

const char* severityName(Severity s);

} // namespace mkod
