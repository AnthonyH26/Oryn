#include "core/ProcessMemory.h"

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#endif

uint64_t processMemory() {
#ifdef _WIN32
    // PrivateUsage would be simpler, but Windows adds what the process has on the graphics card to it.
    PROCESS_MEMORY_COUNTERS_EX2 now{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&now), sizeof(now))) return now.PrivateWorkingSetSize;
    PROCESS_MEMORY_COUNTERS_EX counters{};  // before Windows 10 22H2
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) return counters.PrivateUsage;
#endif
    return 0;
}
