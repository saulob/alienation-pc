#ifndef ALN_TEST_CHILD_PROCESS_H
#define ALN_TEST_CHILD_PROCESS_H

#include "test_temp_dir.h"
#ifdef _WIN32
#include <process.h>
#else
#include <spawn.h>
#include <sys/wait.h>
extern char **environ;
#endif

inline int RunTestChild(const char* exe, const char* mode, const std::string& output) {
#ifdef _WIN32
    const std::string quoted_exe = "\"" + std::string(exe) + "\"";
    const std::string quoted_output = "\"" + output + "\"";
    const char* args[] = {quoted_exe.c_str(), mode, quoted_output.c_str(), nullptr};
    return static_cast<int>(_spawnv(_P_WAIT, exe, args));
#else
    char* args[] = {const_cast<char*>(exe), const_cast<char*>(mode), const_cast<char*>(output.c_str()), nullptr};
    pid_t child;
    if (posix_spawn(&child, exe, nullptr, nullptr, args, environ) != 0) return -1;
    int status;
    pid_t waited;
    do {
        waited = waitpid(child, &status, 0);
    } while (waited < 0 && errno == EINTR);
    return waited == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

inline bool ValidTestChildOutput(const char* argument, const char* prefix) {
    const std::filesystem::path output(argument);
    const auto root = output.parent_path().generic_string();
    const auto leaf = output.parent_path().filename().string();
    char parent[PATH_MAX];
    if (!leaf.starts_with(prefix) || !guard_temp_parent(parent, sizeof(parent), nullptr) ||
        !aln_test_root_safe(root.c_str(), leaf.c_str(), parent, ALN_SOURCE_DIR) || !guard_validate_path(argument))
        return false;
    std::error_code error;
    return !std::filesystem::exists(output, error) && !error;
}

#endif
