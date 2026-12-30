#include "core/FileDialog.h"

#ifdef _WIN32
#define GLFW_INCLUDE_NONE
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <iterator>

namespace {

const wchar_t kSceneFilter[] = L"Scenes (*.scene)\0*.scene\0All files\0*.*\0";
const wchar_t kModelFilter[] = L"Models (*.glb, *.gltf, *.obj)\0*.glb;*.gltf;*.obj\0";
const wchar_t kSoundFilter[] = L"Sounds (*.wav, *.ogg, *.mp3, *.flac)\0*.wav;*.ogg;*.mp3;*.flac\0";
const wchar_t kScriptFilter[] = L"Scripts (*.py, *.graph)\0*.py;*.graph\0";
const wchar_t kProjectFilter[] = L"Oryn projects (*.oryn)\0*.oryn\0";
const wchar_t kTextureFilter[] = L"Images (*.png, *.jpg, *.webp, *.tga, *.bmp, *.ktx2, *.hdr)\0*.png;*.jpg;*.jpeg;*.webp;*.tga;*.bmp;*.ktx2;*.hdr\0";

const wchar_t kHeightsFilter[] = L"Height maps (*.png, *.r16, *.raw, *.tga, *.bmp, *.jpg, *.webp)\0*.png;*.r16;*.raw;*.tga;*.bmp;*.jpg;*.webp\0";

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

std::string run(GLFWwindow* owner, const wchar_t* filter, const std::string& initial, bool save, const std::string& folder = "") {
    wchar_t            buffer[4096] = L"";
    const std::wstring start        = widen(initial);
    if (start.size() < std::size(buffer)) std::copy(start.begin(), start.end(), buffer);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner   = glfwGetWin32Window(owner);
    ofn.lpstrFilter = filter;
    ofn.lpstrFile   = buffer;
    const std::wstring where = widen(folder);
    if (!where.empty()) ofn.lpstrInitialDir = where.c_str();
    ofn.nMaxFile    = static_cast<DWORD>(std::size(buffer));
    ofn.Flags       = OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    if (save) ofn.lpstrDefExt = L"scene";
    return (save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn)) ? narrow(buffer) : std::string();
}

}  // namespace

std::string FileDialog::open(GLFWwindow* owner, Type type, const std::string& folder) {
    return ::run(owner, type == Type::Heights ? kHeightsFilter : type == Type::Project ? kProjectFilter : type == Type::Scene ? kSceneFilter : type == Type::Model ? kModelFilter : type == Type::Sound ? kSoundFilter : type == Type::Script ? kScriptFilter : kTextureFilter, "", false, folder);
}

std::string FileDialog::saveScene(GLFWwindow* owner, const std::string& currentPath) {
    return ::run(owner, kSceneFilter, currentPath.empty() ? "Untitled.scene" : currentPath, true);
}

bool FileDialog::openTextEditor(GLFWwindow* owner, const std::string& path) {
    std::wstring file = widen(path);
    std::replace(file.begin(), file.end(), L'/', L'\\');
    SHELLEXECUTEINFOW info{};
    info.cbSize = sizeof(info);
    info.fMask  = SEE_MASK_FLAG_NO_UI;
    info.hwnd   = glfwGetWin32Window(owner);
    info.lpVerb = L"edit";  // "open" would run a script
    info.lpFile = file.c_str();
    info.nShow  = SW_SHOWNORMAL;
    if (ShellExecuteExW(&info)) return true;
    info.fMask  = SEE_MASK_FLAG_NO_UI | SEE_MASK_CLASSNAME;  // with what opens text files
    info.lpVerb = L"open";
    info.lpClass = L".txt";
    return ShellExecuteExW(&info);
}

void FileDialog::showFolder(GLFWwindow* owner, const std::string& path) {
    ShellExecuteW(glfwGetWin32Window(owner), L"explore", widen(path).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

bool FileDialog::run(GLFWwindow* owner, const std::string& program) {
    const std::wstring file = widen(program), folder = file.substr(0, file.find_last_of(L"\\/"));
    return reinterpret_cast<INT_PTR>(ShellExecuteW(glfwGetWin32Window(owner), L"open", file.c_str(), nullptr, folder.c_str(), SW_SHOWNORMAL)) > 32;
}

std::string FileDialog::pickFolder(GLFWwindow* owner, const std::string& current) {
    const HRESULT    com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::string      result;
    IFileOpenDialog* dialog = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
        dialog->SetOptions(FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR);
        IShellItem* item = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(widen(current).c_str(), nullptr, IID_PPV_ARGS(&item)))) {
            dialog->SetFolder(item);
            item->Release();
        }
        if (SUCCEEDED(dialog->Show(glfwGetWin32Window(owner))) && SUCCEEDED(dialog->GetResult(&item))) {
            wchar_t* path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = narrow(path);
                CoTaskMemFree(path);
            }
            item->Release();
        }
        dialog->Release();
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}

#else  // Not implemented on other platforms: behaves as if cancelled.
std::string FileDialog::open(GLFWwindow*, Type, const std::string&) { return {}; }
void        FileDialog::showFolder(GLFWwindow*, const std::string&) {}
bool        FileDialog::run(GLFWwindow*, const std::string&) { return false; }
std::string FileDialog::saveScene(GLFWwindow*, const std::string&) { return {}; }
std::string FileDialog::pickFolder(GLFWwindow*, const std::string&) { return {}; }
bool        FileDialog::openTextEditor(GLFWwindow*, const std::string&) { return false; }
#endif
