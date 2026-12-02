#include "core/fault.hpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>

namespace fl {

namespace {
std::atomic<long> g_hits{0};
std::mutex g_hook_mu;
std::function<void(const char*)> g_hook;
long crash_at() {
  static const long n = [] {
    const char* s = std::getenv("FL_CRASH_AT");
    return s ? std::atol(s) : 0L;
  }();
  return n;
}
}  // namespace

void fault_point(const char* name) {
  long n = ++g_hits;
  if (crash_at() > 0 && n == crash_at()) {
    std::fprintf(stderr, "fault: crashing at point %ld (%s)\n", n, name);
    std::fflush(stderr);
    std::_Exit(9);
  }
  std::function<void(const char*)> hook;
  {
    std::lock_guard lk(g_hook_mu);
    hook = g_hook;
  }
  if (hook) hook(name);
}

void set_fault_hook(std::function<void(const char*)> hook) {
  std::lock_guard lk(g_hook_mu);
  g_hook = std::move(hook);
}

long fault_points_hit() { return g_hits.load(); }

}  // namespace fl
