// diagnostics.cpp - MKOD diagnostics engine (MarkK 1.0)
#include "diagnostics.hpp"

#include <iostream>

namespace mkod {

const char* severityName(Severity s) {
    switch (s) {
        case Severity::Info: return "info";
        case Severity::Warning: return "warning";
        case Severity::Error: return "error";
    }
    return "error";
}

void Diagnostics::error(SourceLoc loc, std::string code, std::string message, std::string hint) {
    items_.push_back({Severity::Error, std::move(code), std::move(message), std::move(loc), std::move(hint)});
    ++errorCount_;
}

void Diagnostics::warn(SourceLoc loc, std::string code, std::string message, std::string hint) {
    items_.push_back({Severity::Warning, std::move(code), std::move(message), std::move(loc), std::move(hint)});
    ++warningCount_;
}

void Diagnostics::info(SourceLoc loc, std::string code, std::string message) {
    items_.push_back({Severity::Info, std::move(code), std::move(message), std::move(loc), {}});
}

void Diagnostics::escalateWarnings() {
    for (Diagnostic& d : items_) {
        if (d.severity != Severity::Warning) continue;
        d.severity = Severity::Error;
        ++errorCount_;
        --warningCount_;
    }
}

void Diagnostics::render(std::ostream& os) const {
    for (const auto& d : items_) {
        os << "\n" << severityName(d.severity) << " " << d.code << ":\n";
        os << d.message << "\n";
        if (!d.loc.file.empty()) {
            os << "\nFile: " << d.loc.file << "\n";
            if (d.loc.line > 0) {
                os << "Line: " << d.loc.line << "\n";
            }
            if (d.loc.column > 0) {
                os << "Column: " << d.loc.column << "\n";
            }
        }
        if (!d.hint.empty()) {
            os << "\nSuggestion: " << d.hint << "\n";
        }
    }
}

} // namespace mkod
