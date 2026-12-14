/*
Copyright 2025 Adobe. All rights reserved.
This file is licensed to you under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License. You may obtain a copy
of the License at http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software distributed under
the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR REPRESENTATIONS
OF ANY KIND, either express or implied. See the License for the specific language
governing permissions and limitations under the License.
*/

#include "processPosix.h"

#include <pxr/base/tf/diagnostic.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

PXR_NAMESPACE_USING_DIRECTIVE

namespace adobe::usd::ipc {

// Interpret a reaped child's waitpid status. Returns true on clean exit (sets exitCode to the
// exit status); false if the child was signalled or exited abnormally (sets exitCode to -1).
static bool
interpretWaitStatus(int status, int& exitCode)
{
    if (WIFEXITED(status)) {
        exitCode = WEXITSTATUS(status);
        return true;
    }
    if (WIFSIGNALED(status)) {
        TF_WARN("IPC: Child process terminated by signal %d", WTERMSIG(status));
    }
    exitCode = -1;
    return false;
}

namespace {
// Close every fd in [low, high] EXCEPT those in keep (sorted). Async-signal-safe: only close /
// close_range. Uses close_range where available (Linux), else a close() loop (macOS).
void
closeFdRangeExcept(int low, int high, const int* keptSorted, size_t keptCount)
{
    auto closeGap = [](int a, int b) {
        if (a > b)
            return;
#if IPC_IS_LINUX && defined(SYS_close_range)
        // close_range is a syscall (async-signal-safe). Fall through to loop on ENOSYS.
        if (::syscall(SYS_close_range, (unsigned)a, (unsigned)b, 0u) == 0)
            return;
#endif
        for (int fd = a; fd <= b; ++fd)
            ::close(fd);
    };
    int gapStart = low;
    for (size_t i = 0; i < keptCount; ++i) {
        // Sorted ascending: once a kept fd is past high, no later one is in range either. Stop so a
        // stray large fd can't make closeGap sweep an enormous range; the tail below still closes
        // (gapStart..high].
        if (keptSorted[i] > high)
            break;
        if (keptSorted[i] > gapStart)
            closeGap(gapStart, keptSorted[i] - 1);
        if (keptSorted[i] >= gapStart)
            gapStart = keptSorted[i] + 1;
    }
    if (gapStart <= high)
        closeGap(gapStart, high);
}
} // namespace

bool
ProcessPosix::Launch(const LaunchOptions& options)
{
    const auto& commandAndArgs = options.commandAndArgs;
    const auto& preExecHook = options.preExecHook;
    if (commandAndArgs.empty()) {
        TF_WARN("IPC: Cannot launch process with empty command");
        return false;
    }

    // Note: after the process calls fork(), the child process must only use async-signal-safe
    // functions until exec() is called. (See https://man7.org/linux/man-pages/man2/fork.2.html
    // and https://man7.org/linux/man-pages/man7/signal-safety.7.html).

    // Build the arguments used to exec the child before forking. std::vector allocation is not
    // async safe, since it may use already-held locks, deadlocking the child. The c_str()
    // pointers stay valid in the child via copy-on-write.
    std::vector<char*> argv;
    argv.reserve(commandAndArgs.size() + 1);
    for (const auto& arg : commandAndArgs) {
        argv.push_back(const_cast<char*>(arg.c_str()));
    }
    argv.push_back(nullptr);

    // Build envp before fork (allocation is not async-signal-safe). Empty map => inherit: pass the
    // host environ through unchanged.
    std::vector<std::string> envStrings;
    std::vector<char*> envp;
    const bool useExplicitEnv = !options.environment.empty();
    if (useExplicitEnv) {
        envStrings.reserve(options.environment.size());
        envp.reserve(options.environment.size() + 1);
        for (const auto& [k, v] : options.environment) {
            envStrings.push_back(k + "=" + v);
        }
        for (auto& s : envStrings) {
            envp.push_back(const_cast<char*>(s.c_str()));
        }
        envp.push_back(nullptr);
    }

    // Precompute the fd close plan before fork (no allocation in the child window).
    std::vector<int> keptFds;
    if (!options.inheritHandles.empty()) {
        keptFds.assign(options.inheritHandles.begin(), options.inheritHandles.end());
        std::sort(keptFds.begin(), keptFds.end());
    }
    // Highest fd that can be open is RLIMIT_NOFILE - 1, which bounds the range we sweep closed.
    struct rlimit rl;
    rlim_t lim = (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY)
                   ? rl.rlim_cur
                   : 4096; // sane fallback when the limit is unavailable or unbounded
    int maxFd = static_cast<int>(std::min<rlim_t>(lim, INT_MAX)) - 1;

    _pid = fork();
    if (_pid == -1) {
        TF_WARN("IPC: fork() failed: %s", strerror(errno));
        return false;
    }

    if (_pid == 0) {
        // Child process: between fork() and exec() only async-signal-safe calls are permitted.
        // Diagnostics use a bare write(); argv was built above.
        if (preExecHook && !preExecHook()) {
            const char msg[] = "IPC: pre-exec hook failed in child; not exec'ing\n";
            // "Use" the result (negating it) and then discard it (with void cast) to avoid unused
            // result compiler warning
            (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
            _exit(EXIT_FAILURE);
        }

        // Least-privilege: close every fd the worker did not explicitly need before exec. This
        // runs in the child only, so the host keeps all of its own fds; stdin/out/err (0-2) are
        // preserved. The exec'd worker needs only the pipe fds in the keep-list (handed to it by
        // number in argv) and re-opens shared memory by name, so every other inherited fd is host
        // state the untrusted worker must not see. Contract: any fd the worker legitimately needs
        // must be listed in inheritHandles, or it will be closed here.
        if (!keptFds.empty()) {
            closeFdRangeExcept(3, maxFd, keptFds.data(), keptFds.size());
        }

        // execve: callers must pass an absolute path, since there can be no PATH search to resolve
        // commands. This is because a PATH search (i.e. execvp) can allocate and is not async-
        // signal-safe. The command will always be absolute (on Linux, the executable's resolved
        // path; on macOS, "/usr/bin/sandbox-exec" from hardeningMac).
        if (useExplicitEnv) {
            execve(argv[0], argv.data(), envp.data());
        } else {
            // Empty map => inherit: execv uses the current environ implicitly, avoiding a direct
            // `environ` reference (which is awkward from a shared library on macOS).
            execv(argv[0], argv.data());
        }

        // exec only returns on failure.
        const char msg[] = "IPC: exec failed in child; not launching worker\n";
        (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
        _exit(EXIT_FAILURE);
    }

    // Parent process continues
    return true;
}

bool
ProcessPosix::Wait(int& exitCode)
{
    if (_pid <= 0) {
        TF_WARN("IPC: No child process to wait for");
        return false;
    }

    int status = 0;
    if (waitpid(_pid, &status, 0) == -1) {
        TF_WARN("IPC: waitpid() failed: %s", strerror(errno));
        return false;
    }

    _pid = -1;
    return interpretWaitStatus(status, exitCode);
}

bool
ProcessPosix::WaitFor(int timeoutMs, int& exitCode)
{
    if (_pid <= 0) {
        return false;
    }

    const int kPollIntervalMs = 10;
    for (int64_t elapsed = 0;; elapsed += kPollIntervalMs) {
        int status = 0;
        int waitResult = waitpid(_pid, &status, WNOHANG);
        if (waitResult == _pid) {
            _pid = -1;
            return interpretWaitStatus(status, exitCode);
        }
        if (waitResult == -1) {
            // EINTR: a signal interrupted the poll; retry. Anything else: the child is gone.
            if (errno == EINTR) {
                continue;
            }
            _pid = -1;
            return false;
        }
        if (elapsed >= timeoutMs) {
            return false; // still running
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
    }
}

void
ProcessPosix::Terminate()
{
    if (_pid <= 0) {
        return;
    }
    kill(_pid, SIGKILL);
    waitpid(_pid, nullptr, 0);
    _pid = -1;
}

} // namespace adobe::usd::ipc
