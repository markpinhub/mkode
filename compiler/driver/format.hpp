// format.hpp - MKOD source formatter (MarkK 1.0.1).
#pragma once

#include <string>

namespace mkod {

// Normalises line endings to LF, strips trailing whitespace, expands tabs in
// indentation and maps indentation levels onto four spaces. The transformation
// is idempotent and comment-preserving.
std::string formatMkodSource(const std::string& source);

}  // namespace mkod
