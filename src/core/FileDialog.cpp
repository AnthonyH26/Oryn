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
const wchar_t kScriptFilter[] = L"Scripts (*.py)\0*.py\0";
const wchar_t kTextureFilter[] = L"Images (*.png, *.jpg, *.tga, *.bmp, *.ktx2)\0*.png;*.jpg;*.jpeg;*.tga;*.bmp;*.ktx2\0";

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
    return run(owner, type == Type::Scene ? kSceneFilter : type == Type::Model ? kModelFilter : type == Type::Sound ? kSoundFilter : type == Type::Script ? kScriptFilter : kTextureFilter, "", false);
}

std::string FileDialog::saveScene(GLFWwindow* owner, const std::string& currentPath) {
    return run(owner, kSceneFilter, currentPath.empty() ? "Untitled.scene" : currentPath, true);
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
std::string FileDialog::open(GLFWwindow*, Type) { return {}; }
std::string FileDialog::saveScene(GLFWwindow*, const std::string&) { return {}; }
std::string FileDialog::pickFolder(GLFWwindow*, const std::string&) { return {}; }
bool        FileDialog::openTextEditor(GLFWwindow*, const std::string&) { return false; }
#endif
