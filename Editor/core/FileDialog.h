#pragma once

#include <string>

struct GLFWwindow;

// Native open/save dialogs. They block until closed and return a UTF-8 path, or "" if cancelled.
namespace FileDialog {

enum class Type { Scene, Model, Texture, Sound, Script, Project, Heights };  // Texture: also other pictures

std::string open(GLFWwindow* owner, Type type, const std::string& folder = "");  // where to start; "" = the last one
std::string saveScene(GLFWwindow* owner, const std::string& currentPath);

// Opens a file in the program that the user edits such files with; never runs it. False if there is none.
bool openTextEditor(GLFWwindow* owner, const std::string& path);

void showFolder(GLFWwindow* owner, const std::string& path);  // in the Explorer
bool run(GLFWwindow* owner, const std::string& program);     // in its own folder, without waiting for it

std::string pickFolder(GLFWwindow* owner, const std::string& current);

}  // namespace FileDialog
