// project.hpp - the mkod.json project file (MKOD 1.0.3 section 5.3)
//
// `markk build` / `markk run` without arguments look for mkod.json in the
// current directory (and its parents) and take the entry point, output name,
// include folders, backend, link mode, subsystem and icon from it. Explicit
// command line arguments always win.
#pragma once

#include <string>
#include <vector>

namespace mkod {

struct ProjectConfig {
    std::string path;              // full path of mkod.json
    std::string dir;               // directory that contains mkod.json
    std::string name;              // project name (defaults to the directory name)
    std::string entry;             // entry point, relative to `dir`
    std::string output;            // output file name, relative to `dir`
    std::vector<std::string> include;  // extra module search folders
    std::string backend;           // auto | native | msvc
    std::string link;              // static | dll
    std::string subsystem;         // console | windows
    std::string icon;              // .ico path, relative to `dir`
    bool strict = false;           // MKOD 1.0.5 stage 6: ownership checks (MK3060-MK3062)
};

// Looks for mkod.json in `startDir` and then in its parents. Returns true and
// stores the full path in `outPath` when the file exists.
bool findProjectFile(const std::string& startDir, std::string& outPath);

// Reads and validates mkod.json. On failure returns false and puts a
// human-readable message (with the file name and position) into `error`.
bool loadProjectConfig(const std::string& path, ProjectConfig& out, std::string& error);

// Joins `dir` and `rel` unless `rel` is absolute.
std::string joinProjectPath(const std::string& dir, const std::string& rel);

}  // namespace mkod
