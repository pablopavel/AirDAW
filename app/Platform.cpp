// Platform-specific bits kept out of headers (windows.h must not leak into JUCE-using headers).
#include <juce_core/juce_core.h>
#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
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

void raiseWorkerThreadPriority() {
#if JUCE_WINDOWS
  ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_HIGHEST);  // highest non-realtime priority
#endif
  // Linux/macOS: left at default for now (real-time scheduling needs rtkit / entitlements).
}
