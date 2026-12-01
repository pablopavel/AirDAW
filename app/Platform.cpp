// Platform-specific bits kept out of headers (windows.h must not leak into JUCE-using headers).
#include <juce_core/juce_core.h>
#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#else
 #include <time.h>
 static double cpuMs(clockid_t id) { timespec t{}; return clock_gettime(id, &t) == 0 ? (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6 : 0.0; }
#endif

// Makes `child` an owned window of `owner` (Windows): it always stays in front of the owner and minimises with it,
// but not in front of other programs, and clicking the owner never hides it.
void setOwnerWindow(void* child, void* owner) {
#if JUCE_WINDOWS
  if (child && owner) ::SetWindowLongPtrW((HWND)child, GWLP_HWNDPARENT, (LONG_PTR)owner);
#else
  juce::ignoreUnused(child, owner);
#endif
}

// CPU time used so far (ms): by the calling thread / by the whole process (the perf test hook).
double cpuMsThisThread() {
#if JUCE_WINDOWS
  FILETIME c, e, k, u;
  if (!::GetThreadTimes(::GetCurrentThread(), &c, &e, &k, &u)) return 0.0;
  auto ms = [](FILETIME f) { return (double)(((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10000.0; };
  return ms(k) + ms(u);
#else
  return cpuMs(CLOCK_THREAD_CPUTIME_ID);
#endif
}
double cpuMsProcess() {
#if JUCE_WINDOWS
  FILETIME c, e, k, u;
  if (!::GetProcessTimes(::GetCurrentProcess(), &c, &e, &k, &u)) return 0.0;
  auto ms = [](FILETIME f) { return (double)(((unsigned long long)f.dwHighDateTime << 32) | f.dwLowDateTime) / 10000.0; };
  return ms(k) + ms(u);
#else
  return cpuMs(CLOCK_PROCESS_CPUTIME_ID);
#endif
}

void raiseWorkerThreadPriority() {
#if JUCE_WINDOWS
  ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);  // highest non-realtime priority
#endif
  // Linux/macOS: left at default for now (real-time scheduling needs rtkit / entitlements).
}
