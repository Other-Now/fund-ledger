// Fault injection for the crash test. fault_point() is placed between writes
// inside transactions. With FL_CRASH_AT=N the Nth call in the process calls
// _Exit(9) (no destructors, no commit — the same as kill -9 at that line).
// Tests can install a hook that throws instead.
#pragma once
#include <functional>

namespace fl {
void fault_point(const char* name);
void set_fault_hook(std::function<void(const char*)> hook);  // nullptr to clear
long fault_points_hit();
}  // namespace fl
