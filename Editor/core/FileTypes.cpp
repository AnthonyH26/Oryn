#include "core/FileTypes.h"

#include "assets/Files.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>

namespace {

const wchar_t* const kTypeName = L"Oryn.Project";

struct Keys {
    std::wstring extension, type;
    explicit Keys(const std::string& classes) : extension(files::toPath(classes).wstring() + L"\\.oryn"), type(files::toPath(classes).wstring() + L"\\" + kTypeName) {}
};

std::wstring value(const std::wstring& key) {
    wchar_t text[2048] = L"";
    DWORD   size       = sizeof(text);
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, text, &size) == ERROR_SUCCESS ? text : L"";
}

bool set(const std::wstring& key, const std::wstring& text) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, REG_SZ, text.c_str(), static_cast<DWORD>((text.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

std::wstring program() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return path;
}

std::wstring command() { return L"\"" + program() + L"\" \"%1\""; }

}  // namespace

bool fileTypes::opensProjects(const std::string& classes) {
    const Keys keys(classes);
    return value(keys.extension) == kTypeName && value(keys.type + L"\\shell\\open\\command") == command();
}

bool fileTypes::setOpensProjects(bool open, const std::string& classes) {
    const Keys keys(classes);
    bool       ok = true;
    if (open) {
        const std::wstring& type = keys.type;
        ok = set(type, L"Oryn Project") && set(type + L"\\DefaultIcon", L"\"" + program() + L"\",0") && set(type + L"\\shell\\open\\command", command()) && set(keys.extension, kTypeName);
    } else {
        if (value(keys.extension) == kTypeName) ok = RegDeleteKeyValueW(HKEY_CURRENT_USER, keys.extension.c_str(), nullptr) == ERROR_SUCCESS;
        const LSTATUS deleted = RegDeleteTreeW(HKEY_CURRENT_USER, keys.type.c_str());
        ok = ok && (deleted == ERROR_SUCCESS || deleted == ERROR_FILE_NOT_FOUND);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}

#else
bool fileTypes::opensProjects(const std::string&) { return false; }
bool fileTypes::setOpensProjects(bool, const std::string&) { return false; }
#endif
