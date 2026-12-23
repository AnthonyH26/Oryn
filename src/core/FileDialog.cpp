#include "core/FileDialog.h"

#ifdef _WIN32
#define GLFW_INCLUDE_NONE
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <commdlg.h>

#include <algorithm>
#include <iterator>

namespace {

const wchar_t kSceneFilter[] = L"Scenes (*.scene)\0*.scene\0All files\0*.*\0";
const wchar_t kModelFilter[] = L"Wavefront models (*.obj)\0*.obj\0";

std::wstring widen(const std::string& s) {
    std::wstring w(static_cast<size_t>(MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0)), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), int(w.size()));
    return w;
}

std::string narrow(const std::wstring& w) {
    std::string s(static_cast<size_t>(WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), int(s.size()), nullptr, nullptr);
    return s;
}

std::string run(GLFWwindow* owner, const wchar_t* filter, const std::string& initial, bool save) {
    wchar_t            buffer[4096] = L"";
    const std::wstring start        = widen(initial);
    if (start.size() < std::size(buffer)) std::copy(start.begin(), start.end(), buffer);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = glfwGetWin32Window(owner);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = buffer;
    ofn.nMaxFile    = static_cast<DWORD>(std::size(buffer));
    ofn.Flags       = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save) ofn.lpstrDefExt = L"scene";
    return (save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn)) ? narrow(buffer) : std::string();
}

}  // namespace

std::string FileDialog::open(GLFWwindow* owner, Type type) {
    return run(owner, type == Type::Scene ? kSceneFilter : kModelFilter, "", false);
}

std::string FileDialog::saveScene(GLFWwindow* owner, const std::string& currentPath) {
    return run(owner, kSceneFilter, currentPath.empty() ? "Untitled.scene" : currentPath, true);
}

#else  // Not implemented on other platforms: behaves as if cancelled.
std::string FileDialog::open(GLFWwindow*, Type) { return {}; }
std::string FileDialog::saveScene(GLFWwindow*, const std::string&) { return {}; }
#endif
