#include "ErrorLog.h"
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include "AppPaths.h"
#if JUCE_WINDOWS
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#else
 #include <csignal>
 #include <fcntl.h>
 #include <unistd.h>
#endif

namespace errlog {
namespace {

std::mutex mu;
juce::File logFile, flagFile;
bool crashedBefore = false;

// What the crash handler writes. It may run with the heap broken or the stack nearly used up, so everything it
// needs is prepared in fixed buffers beforehand and it writes with plain system calls.
char header[512] = "";
char contextText[1024] = "";
constexpr int kRecent = 24, kLineLen = 240;
char recent[kRecent][kLineLen] = {};
std::atomic<int> recentNext{0};
std::map<juce::String, juce::String> context;
std::atomic<void*> audioThread{nullptr};
void* uiThread = nullptr;
char report[24576];
#if JUCE_WINDOWS
wchar_t logPath[1024] = L"", flagPath[1024] = L"";
const char* kEol = "\r\n";
#else
char logPath[1024] = "", flagPath[1024] = "";
const char* kEol = "\n";
#endif

void appendRaw(const char* s, size_t n) {
#if JUCE_WINDOWS
  HANDLE h = CreateFileW(logPath, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD w = 0; WriteFile(h, s, (DWORD)n, &w, nullptr); CloseHandle(h);
  HANDLE f = CreateFileW(flagPath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
#else
  const int fd = ::open(logPath, O_WRONLY | O_APPEND | O_CREAT, 0644);
  if (fd < 0) return;
  ssize_t ignored = ::write(fd, s, n); (void)ignored; ::close(fd);
  const int f = ::open(flagPath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (f >= 0) ::close(f);
#endif
}

int used = 0;
void add(const char* fmt, ...) {
  if (used >= (int)sizeof(report) - 1) return;
  va_list a; va_start(a, fmt);
  const int n = std::vsnprintf(report + used, sizeof(report) - (size_t)used, fmt, a);
  va_end(a);
  if (n > 0) used = std::min((int)sizeof(report) - 1, used + n);
}

#if JUCE_WINDOWS
// "AirDAW.exe+0x1a2b3c": the module an address is in and how far into it (with the build's .pdb this names the
// function and line).
void addAddress(DWORD64 addr) {
  HMODULE mod = nullptr; char path[MAX_PATH] = "?";
  if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)addr, &mod) && mod) {
    GetModuleFileNameA(mod, path, MAX_PATH);
    const char* name = std::strrchr(path, '\\'); name = name ? name + 1 : path;
    add("%s+0x%llx", name, (unsigned long long)(addr - (DWORD64)mod));
  } else add("0x%llx", (unsigned long long)addr);
}

// The faulting thread's call stack, from the CPU state at the crash. No C++ objects here (structured exceptions).
int walkStack(const CONTEXT* start, DWORD64* out, int max) {
  int n = 0;
#if defined(_M_X64)
  CONTEXT c = *start;
  __try {
    while (n < max && c.Rip) {
      out[n++] = c.Rip;
      DWORD64 base = 0;
      PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
      if (!fe) { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }  // a leaf function: the return address is on top
      else { PVOID hd = nullptr; DWORD64 est = 0; RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fe, &c, &hd, &est, nullptr); }
    }
  } __except (EXCEPTION_EXECUTE_HANDLER) {}
#else
  (void)start; n = (int)CaptureStackBackTrace(0, (DWORD)max, (PVOID*)out, nullptr);
#endif
  return n;
}

// The build's identity as written in its .pdb (GUID + age): a crash report is decoded with the .pdb of exactly this
// build (tools/decode_crash.py finds it in dist/symbols).
void addBuildId() {
  const auto* base = (const uint8_t*)GetModuleHandleW(nullptr);
  const auto* dos = (const IMAGE_DOS_HEADER*)base;
  if (!base || dos->e_magic != IMAGE_DOS_SIGNATURE) return;
  const auto* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
  const auto& dd = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
  const auto* dbg = (const IMAGE_DEBUG_DIRECTORY*)(base + dd.VirtualAddress);
  for (DWORD i = 0; dd.VirtualAddress && i < dd.Size / sizeof(IMAGE_DEBUG_DIRECTORY); ++i) {
    if (dbg[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || !dbg[i].AddressOfRawData) continue;
    const uint8_t* cv = base + dbg[i].AddressOfRawData;
    if (std::memcmp(cv, "RSDS", 4)) continue;
    GUID g; std::memcpy(&g, cv + 4, sizeof g); DWORD age; std::memcpy(&age, cv + 20, 4);
    add("Build: %08lX%04X%04X", (unsigned long)g.Data1, g.Data2, g.Data3);
    for (int k = 0; k < 8; ++k) add("%02X", g.Data4[k]);
    add("%lX%s", (unsigned long)age, kEol);
    return;
  }
}

const char* exceptionName(DWORD code) {
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation (read or write of memory it does not own)";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction (the CPU lacks an instruction AirDAW used)";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error (a file it was reading became unreadable, e.g. a drive was removed)";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case 0xE06D7363: return "C++ exception not caught";
    case 0xC0000409: return "stack buffer overrun / fast fail";
    case 0xC0000374: return "heap corruption";
    default: return "exception";
  }
}
#endif

void writeCrash(void* info, const char* reason) {
  static std::atomic<bool> once{false};
  if (once.exchange(true)) return;
  used = 0;
  add("%s========== CRASH ==========%s", kEol, kEol);
#if JUCE_WINDOWS
  SYSTEMTIME t; GetLocalTime(&t);
  add("%04d-%02d-%02d %02d:%02d:%02d%s", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, kEol);
#endif
  add("%s%s%s", header, kEol, contextText);
  void* self = juce::Thread::getCurrentThreadId();
  add("Thread: %s%s", self == uiThread ? "main (user interface)" : self == audioThread.load() ? "audio" : "other (background)", kEol);
  if (reason) add("Reason: %s%s", reason, kEol);
#if JUCE_WINDOWS
  addBuildId();
  if (auto* ep = (EXCEPTION_POINTERS*)info) {
    const auto* er = ep->ExceptionRecord;
    add("Error: %s (0x%08lX) at ", exceptionName(er->ExceptionCode), (unsigned long)er->ExceptionCode);
    addAddress((DWORD64)er->ExceptionAddress); add("%s", kEol);
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
      add("  %s address 0x%llx%s", er->ExceptionInformation[0] == 1 ? "writing" : er->ExceptionInformation[0] == 8 ? "executing" : "reading",
          (unsigned long long)er->ExceptionInformation[1], kEol);
    static DWORD64 frames[48];
    const int n = walkStack(ep->ContextRecord, frames, 48);
    add("Call stack:%s", kEol);
    for (int i = 0; i < n; ++i) { add("  #%02d ", i); addAddress(frames[i]); add("%s", kEol); }
  } else {
    static DWORD64 frames[48];
    const int n = (int)CaptureStackBackTrace(1, 48, (PVOID*)frames, nullptr);
    add("Call stack:%s", kEol);
    for (int i = 0; i < n; ++i) { add("  #%02d ", i); addAddress(frames[i]); add("%s", kEol); }
  }
#else
  if (info) {
    const int sig = (int)(intptr_t)info;
    add("Error: signal %d (%s)%s", sig, sig == SIGSEGV ? "segmentation fault" : sig == SIGBUS ? "bus error (e.g. a file it was reading became unreadable)"
        : sig == SIGILL ? "illegal instruction" : sig == SIGFPE ? "arithmetic error" : sig == SIGABRT ? "abort" : "crash", kEol);
  }
  add("Call stack:%s%s", kEol, juce::SystemStats::getStackBacktrace().toRawUTF8());
#endif
  add("Last lines logged before it:%s", kEol);
  const int next = recentNext.load();
  for (int i = 0; i < kRecent; ++i) {
    const char* l = recent[(next + i) % kRecent];
    if (*l) add("  %s%s", l, kEol);
  }
  add("========== end of crash report ==========%s", kEol);
  appendRaw(report, (size_t)used);
}

void onCrash(void* info) { writeCrash(info, nullptr); }

void onTerminate() {
  const char* what = "an error that was not handled";
  static char buf[300];
  if (auto e = std::current_exception()) {
    try { std::rethrow_exception(e); }
    catch (const std::bad_alloc&) { what = "out of memory (std::bad_alloc)"; }
    catch (const std::exception& x) { std::snprintf(buf, sizeof buf, "C++ exception: %s", x.what()); what = buf; }
    catch (...) { what = "C++ exception of unknown type"; }
  }
  writeCrash(nullptr, what);
  std::abort();
}

void rebuildContext() {
  std::string s;
  for (auto& [k, v] : context) s += (k + ": " + v).toStdString() + kEol;
  std::snprintf(contextText, sizeof contextText, "%s", s.c_str());
}

void remember(const juce::String& text) {
  const int i = recentNext.load() % kRecent;
  std::snprintf(recent[i], kLineLen, "%s", text.toRawUTF8());
  recentNext.store((i + 1) % kRecent);
}

}  // namespace

juce::File file() { return logFile; }

void start(bool testRun, const juce::String& version) {
  uiThread = juce::Thread::getCurrentThreadId();
  const auto dir = testRun ? juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("airdaw-test-log") : airdawDataDir();
  dir.createDirectory();
  logFile = dir.getChildFile("AirDAW-error-log.txt");
  flagFile = dir.getChildFile("AirDAW-crashed.flag");
#if JUCE_WINDOWS
  wcsncpy_s(logPath, logFile.getFullPathName().toWideCharPointer(), _TRUNCATE);
  wcsncpy_s(flagPath, flagFile.getFullPathName().toWideCharPointer(), _TRUNCATE);
#else
  std::snprintf(logPath, sizeof logPath, "%s", logFile.getFullPathName().toRawUTF8());
  std::snprintf(flagPath, sizeof flagPath, "%s", flagFile.getFullPathName().toRawUTF8());
#endif
  crashedBefore = flagFile.existsAsFile();
  flagFile.deleteFile();
  if (logFile.getSize() > 512 * 1024) {  // keep the newest half
    const auto all = logFile.loadFileAsString();
    logFile.replaceWithText(all.substring(all.length() - 256 * 1024).fromFirstOccurrenceOf("\n", false, false));
  }
  const auto mb = juce::SystemStats::getMemorySizeInMegabytes();
  const juce::String h = "AirDAW " + version + " (built " + juce::String(__DATE__) + ") | " + juce::SystemStats::getOperatingSystemName()
      + (juce::SystemStats::isOperatingSystem64Bit() ? " 64-bit" : "") + " | " + juce::SystemStats::getCpuModel().trim()
      + " | " + juce::String(juce::SystemStats::getNumCpus()) + " cores | " + juce::String(mb / 1024.0, 1) + " GB RAM";
  std::snprintf(header, sizeof header, "%s", h.toRawUTF8());
  line("=== started: " + h);
  juce::SystemStats::setApplicationCrashHandler(onCrash);
  std::set_terminate(onTerminate);
}

void stop() { line("=== closed normally"); }

void line(const juce::String& text) {
  if (logFile == juce::File()) return;
  const auto t = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S") + "  " + text;
  std::lock_guard<std::mutex> l(mu);
  remember(t);
  logFile.appendText(t + kEol, false, false, nullptr);
}

void setContext(const juce::String& key, const juce::String& value) {
  std::lock_guard<std::mutex> l(mu);
  context[key] = value; rebuildContext();
}

void markAudioThread() {
  void* id = juce::Thread::getCurrentThreadId();
  if (audioThread.load(std::memory_order_relaxed) != id) audioThread.store(id, std::memory_order_relaxed);
}

bool crashedLastTime() { const bool c = crashedBefore; crashedBefore = false; return c; }

}  // namespace errlog
