#pragma once

// Marks for Tracy, which shows on a time line what each thread does: PROFILE("Physics") measures the rest of the block that it stands in.
// Only if the engine was configured with -DORYN_TRACY=ON; otherwise nothing is left of them.
#ifdef TRACY_ENABLE
#include <tracy/Tracy.hpp>
#define PROFILE(name)        ZoneScopedN(name)
#define PROFILE_THREAD(name) tracy::SetThreadName(name)
#define PROFILE_FRAME()      FrameMark
#else
#define PROFILE(name)        static_cast<void>(0)
#define PROFILE_THREAD(name) static_cast<void>(0)
#define PROFILE_FRAME()      static_cast<void>(0)
#endif
