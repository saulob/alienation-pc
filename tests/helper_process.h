// Another process of the same test program, running beside it: started, told apart by its arguments, awaited or killed.
#pragma once

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <process.h>
#else
#include <cerrno>
#include <csignal>
#include <spawn.h>
#include <sys/wait.h>
extern char** environ;
#endif

class HelperProcess {
 public:
  HelperProcess(const std::string& program, const std::vector<std::string>& arguments) {
    std::vector<std::string> all{program};
    all.insert(all.end(), arguments.begin(), arguments.end());
#ifdef _WIN32
    for (std::string& a : all) a = "\"" + a + "\"";
#endif
    std::vector<char*> args;
    for (std::string& a : all) args.push_back(a.data());
    args.push_back(nullptr);
#ifdef _WIN32
    process_ = _spawnv(_P_NOWAIT, program.c_str(), args.data());
#else
    if (posix_spawn(&process_, program.c_str(), nullptr, nullptr, args.data(), environ) != 0) process_ = -1;
#endif
  }
  ~HelperProcess() { Kill(); }
  HelperProcess(const HelperProcess&) = delete;
  HelperProcess& operator=(const HelperProcess&) = delete;

  // Its exit code; -1 when it did not start, was killed or takes longer than `limit`, which ends it.
  int Finished(std::chrono::milliseconds limit = std::chrono::seconds(60)) {
    const auto end = std::chrono::steady_clock::now() + limit;
    while (process_ != -1) {
#ifdef _WIN32
      const HANDLE handle = reinterpret_cast<HANDLE>(process_);
      if (WaitForSingleObject(handle, 10) == WAIT_OBJECT_0) {
        DWORD code = 0;
        GetExitCodeProcess(handle, &code);
        CloseHandle(handle);
        process_ = -1;
        return int(code);
      }
#else
      int status = 0;
      const pid_t ended = waitpid(process_, &status, WNOHANG);
      if (ended == process_ || (ended < 0 && errno != EINTR)) {
        process_ = -1;
        return ended > 0 && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
#endif
      if (std::chrono::steady_clock::now() >= end) Kill();
    }
    return -1;
  }

  void Kill() {
    if (process_ == -1) return;
#ifdef _WIN32
    const HANDLE handle = reinterpret_cast<HANDLE>(process_);
    TerminateProcess(handle, 9);
    WaitForSingleObject(handle, 10000);
    CloseHandle(handle);
#else
    kill(process_, SIGKILL);
    while (waitpid(process_, nullptr, 0) < 0 && errno == EINTR) {}
#endif
    process_ = -1;
  }

 private:
#ifdef _WIN32
  intptr_t process_ = -1;
#else
  pid_t process_ = -1;
#endif
};
