#pragma once

#include <string>

// A file or folder that has another place or name now. Both are absolute and normalised.
struct Moved {
    std::string from, to;
    bool        names = false;  // a scene, and texts that name it, as scripts do, are corrected; see assets::renamedScene()

    // Where a file is now: its new path if it is the one or in that folder, otherwise the same.
    std::string of(const std::string& path) const {
        if (!within(path)) return path;
        return to + path.substr(from.size());
    }
    bool within(const std::string& path) const {
        if (from.empty() || path.size() < from.size()) return false;
        for (size_t i = 0; i < from.size(); ++i) if (lower(path[i]) != lower(from[i])) return false;
        // Textures inside of a model are called like it, with # and a number.
        return path.size() == from.size() || path[from.size()] == '\\' || path[from.size()] == '/' || path[from.size()] == '#';
    }

private:
    // Windows makes no difference between A and a.
    static char lower(char c) {
#ifdef _WIN32
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
#else
        return c;
#endif
    }
};
