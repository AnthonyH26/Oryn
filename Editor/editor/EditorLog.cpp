#include "editor/EditorLog.h"

#include "assets/Files.h"

#include <chrono>
#include <cstdio>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>

#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#endif

namespace editorLog {
namespace {

constexpr int kMaxLines = 5000;

std::recursive_mutex mutex;  // recursive, in case that writing itself fails
std::ofstream        out;
int                  lines = 0;

#ifdef _WIN32
std::filesystem::path dumpFile;

LONG WINAPI onCrash(EXCEPTION_POINTERS* info) {
    static LONG entered = 0;
    if (InterlockedExchange(&entered, 1)) return EXCEPTION_CONTINUE_SEARCH;
    // The dump comes first, because it needs the least of the program to be in order.
    if (const HMODULE library = LoadLibraryW(L"dbghelp.dll")) {
        const auto   dump = reinterpret_cast<decltype(&MiniDumpWriteDump)>(GetProcAddress(library, "MiniDumpWriteDump"));
        const HANDLE to   = CreateFileW(dumpFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (dump && to != INVALID_HANDLE_VALUE) {
            MINIDUMP_EXCEPTION_INFORMATION about{GetCurrentThreadId(), info, FALSE};
            dump(GetCurrentProcess(), GetCurrentProcessId(), to, MiniDumpNormal, &about, nullptr, nullptr);
        }
        if (to != INVALID_HANDLE_VALUE) CloseHandle(to);
    }
    const void* const address = info->ExceptionRecord->ExceptionAddress;
    HMODULE           module  = nullptr;
    wchar_t           name[MAX_PATH] = L"?";
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<const wchar_t*>(address), &module)) GetModuleFileNameW(module, name, MAX_PATH);
    char text[160];
    std::snprintf(text, sizeof(text), "The program has crashed: exception %08lX at +%llX in ", info->ExceptionRecord->ExceptionCode,
                  static_cast<unsigned long long>(static_cast<const char*>(address) - reinterpret_cast<const char*>(module)));
    write(text + files::toUtf8(std::filesystem::path(name).filename()));
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void onTerminate() {
    std::string text = "The program has to end";
    if (const std::exception_ptr e = std::current_exception()) {
        try {
            std::rethrow_exception(e);
        } catch (const std::exception& x) {
            text += std::string(": ") + x.what();
        } catch (...) {
            text += ": unknown error";
        }
    }
    write(text);
    std::abort();
}

}  // namespace

std::string file() { return files::toUtf8(files::settingsFile("editor_log.txt")); }

void start() {
    const std::lock_guard lock(mutex);
    std::error_code       ec;
    const auto            path = files::toPath(file());
    std::filesystem::rename(path, files::settingsFile("editor_log_previous.txt"), ec);  // fails while another editor writes to it
    out.open(path, std::ios::app);
#ifdef _WIN32
    dumpFile = files::settingsFile("crash.dmp");
    SetUnhandledExceptionFilter(onCrash);
#endif
    std::set_terminate(onTerminate);
}

void write(const std::string& text) {
    const std::lock_guard lock(mutex);
    if (!out.is_open() || ++lines > kMaxLines) return;
    const std::time_t now = std::time(nullptr);
    std::tm           local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S  ", &local);
    out << when << text << std::endl;
}

}  // namespace editorLog
