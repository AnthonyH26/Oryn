#pragma once

#include <string>

// Whether double-clicking a project file (.oryn) in Windows opens it with this program. Only for the current user, and only
// changed when they ask for it.
namespace fileTypes {

// `classes`: where Windows looks for the types of the user; tests use another place.
bool opensProjects(const std::string& classes = "Software\\Classes");
bool setOpensProjects(bool open, const std::string& classes = "Software\\Classes");  // false if Windows does not allow it

}  // namespace fileTypes
