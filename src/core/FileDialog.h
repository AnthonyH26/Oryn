#pragma once

#include <string>

struct GLFWwindow;

// Native open/save dialogs. They block until closed and return a UTF-8 path, or "" if cancelled.
namespace FileDialog {

enum class Type { Scene, Model, Texture, Sound, Script };

std::string open(GLFWwindow* owner, Type type);
std::string saveScene(GLFWwindow* owner, const std::string& currentPath);

// Opens a file in the program that the user edits such files with; never runs it. False if there is none.
bool openTextEditor(GLFWwindow* owner, const std::string& path);

std::string pickFolder(GLFWwindow* owner, const std::string& current);

}  // namespace FileDialog
