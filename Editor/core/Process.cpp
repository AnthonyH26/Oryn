#include "core/Process.h"

#include "assets/Files.h"

#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#ifdef _WIN32

namespace {

// As programs take a line apart again: quotes, and backslashes before them, need one of their own.
std::wstring quoted(const std::wstring& s) {
    std::wstring out     = L"\"";
    size_t       slashes = 0;
    for (const wchar_t c : s) {
        if (c == L'"') out.append(slashes + 1, L'\\');
        slashes = c == L'\\' ? slashes + 1 : 0;
        out += c;
    }
    return out.append(slashes, L'\\') + L'"';
}

}  // namespace

Process::Process(const std::string& program, const std::vector<std::string>& arguments) {
    std::wstring line = quoted(files::toPath(program).wstring());
    for (const std::string& a : arguments) line += L" " + quoted(files::toPath(a).wstring());
    STARTUPINFOW        start{sizeof(start)};
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(files::toPath(program).c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &info)) {
        throw std::runtime_error(program + " could not be started");
    }
    CloseHandle(info.hThread);
    handle_ = info.hProcess;
}

Process::~Process() {
    if (!exitCode()) TerminateProcess(handle_, 1);
    CloseHandle(handle_);
}

std::optional<int> Process::exitCode() const {
    DWORD code = 0;
    if (WaitForSingleObject(handle_, 0) == WAIT_TIMEOUT || !GetExitCodeProcess(handle_, &code)) return std::nullopt;
    return static_cast<int>(code);
}

std::string ownProgram() {
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return files::toUtf8(std::filesystem::path(path));
}

#else

Process::Process(const std::string& program, const std::vector<std::string>&) { throw std::runtime_error(program + " cannot be started on this system"); }
Process::~Process() = default;
std::optional<int> Process::exitCode() const { return 1; }
std::string        ownProgram() { return ""; }

#endif
