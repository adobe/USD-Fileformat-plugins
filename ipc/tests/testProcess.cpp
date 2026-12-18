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

#include <ipc/platformConfig.h>
#include <ipc/process.h>

#include <pxr/base/tf/diagnostic.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if IPC_IS_WINDOWS
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

PXR_NAMESPACE_USING_DIRECTIVE
using namespace adobe::usd::ipc;

#if IPC_IS_WINDOWS
static std::string gTestExePath; // set at top of the Windows main(): gTestExePath = argv[0];

// Attempt to signal the event; the parent checks the original object's state.
static int
signalEventChildMode(int argc, char** argv)
{
    if (argc < 4) {
        TF_WARN("IPC test: --signal-event requires <handleValue> <outFile>");
        return 1;
    }
    unsigned long long raw = std::stoull(argv[2]);
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(raw));
    bool signaled = SetEvent(h) != 0;
    std::ofstream(argv[3], std::ios::binary) << (signaled ? "SIGNALED" : "ISOLATED");
    return 0;
}

// Child mode: argv = --dump-env <outFile>. Writes this process's environment to outFile, one
// KEY=VALUE per line.
static int
dumpEnvChildMode(int argc, char** argv)
{
    if (argc < 3) {
        TF_WARN("IPC test: --dump-env requires <outFile>");
        return 1;
    }
    std::ofstream out(argv[2], std::ios::binary);
    LPCH block = GetEnvironmentStringsA();
    if (block) {
        for (LPCH var = block; *var; var += std::strlen(var) + 1) {
            out << var << '\n';
        }
        FreeEnvironmentStringsA(block);
    }
    return 0;
}

// Windows provides main here (linked against GTest::gtest, not gtest_main); macOS/Linux link
// gtest_main so no main is defined on those platforms — see ipc/tests/CMakeLists.txt.
int
main(int argc, char** argv)
{
    gTestExePath =
      argv[0]; // captured for the handle-isolation and env-scrub tests to relaunch this
    if (argc == 4 && std::string(argv[1]) == "--signal-event") {
        return signalEventChildMode(argc, argv);
    }
    if (argc == 3 && std::string(argv[1]) == "--dump-env") {
        return dumpEnvChildMode(argc, argv);
    }
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
#endif // IPC_IS_WINDOWS

namespace {
#if IPC_IS_WINDOWS
std::vector<std::string>
quickExitCommand()
{
    // A child that exits 0: `ping -n 1` to loopback sends one echo, succeeds, and exits 0.
    return { "ping", "-n", "1", "127.0.0.1" };
}
std::vector<std::string>
longSleepCommand()
{
    // Windows equivalent of the POSIX `sleep`: Windows has no plain sleep command, and `timeout`
    // needs a console (it exits immediately under CI's redirected stdin), so `ping` to loopback
    // provides the delay (-n 31 ≈ 30s).
    return { "ping", "-n", "31", "127.0.0.1" };
}
#else
std::vector<std::string>
quickExitCommand()
{
    return { "/bin/sh", "-c", "exit 0" };
}
std::vector<std::string>
longSleepCommand()
{
    return { "/bin/sleep", "30" };
}
#endif

int
setEnvHost(const char* name, const char* value)
{
#if IPC_IS_WINDOWS
    return _putenv_s(name, value);
#else
    return setenv(name, value, 1);
#endif
}

void
unsetEnvHost(const char* name)
{
#if IPC_IS_WINDOWS
    _putenv_s(name, ""); // removes the variable on Windows
#else
    unsetenv(name);
#endif
}

std::string
readFile(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

// A path under the temp dir that removes its file on destruction, so a failed assertion (which
// returns early) can't leak it.
class ScopedTempFile
{
public:
    explicit ScopedTempFile(const std::string& name)
      : _path((std::filesystem::temp_directory_path() / name).string())
    {
        std::filesystem::remove(_path);
    }
    ~ScopedTempFile() { std::filesystem::remove(_path); }
    ScopedTempFile(const ScopedTempFile&) = delete;
    ScopedTempFile& operator=(const ScopedTempFile&) = delete;
    const std::string& Path() const { return _path; }

private:
    std::string _path;
};

// Child command that writes its environment to `outFile`.
std::vector<std::string>
dumpEnvCommand(const std::string& outFile)
{
#if IPC_IS_WINDOWS
    // Relaunch this binary in --dump-env mode: Launch quotes every argument, so a shell
    // redirection (`> file`) can't be used the way the POSIX branch below does.
    return { gTestExePath, "--dump-env", outFile };
#else
    return { "/bin/sh", "-c", "/usr/bin/env > \"" + outFile + "\"" };
#endif
}
} // namespace

TEST(ProcessTests, WaitReturnsExitCode)
{
    auto proc = CreateSubprocess();
    ASSERT_NE(proc, nullptr);
    LaunchOptions opts;
    opts.commandAndArgs = quickExitCommand();
    ASSERT_TRUE(proc->Launch(opts));
    int exitCode = -1;
    EXPECT_TRUE(proc->Wait(exitCode));
    EXPECT_EQ(exitCode, 0);
}

#if !IPC_IS_WINDOWS
// The pre-exec hook is POSIX-only (runs in the child between fork and exec). A hook that returns
// false must abort the child before exec, so the target command never runs: Launch still succeeds
// (fork worked), but the child exits non-zero instead of running quickExitCommand()'s `exit 0`.
TEST(ProcessTests, PreExecHookFailureAbortsChildBeforeExec)
{
    auto proc = CreateSubprocess();
    ASSERT_NE(proc, nullptr);

    auto refusingHook = []() -> bool { return false; };
    LaunchOptions opts;
    opts.commandAndArgs = quickExitCommand();
    opts.preExecHook = refusingHook;
    ASSERT_TRUE(proc->Launch(opts));

    int exitCode = 0;
    EXPECT_TRUE(proc->Wait(exitCode)); // child was reaped
    EXPECT_NE(exitCode, 0);            // hook refusal aborted the child; the command's 0 never ran
}
#endif

TEST(ProcessTests, WaitForReturnsTrueWhenChildExits)
{
    auto proc = CreateSubprocess();
    ASSERT_NE(proc, nullptr);
    LaunchOptions opts;
    opts.commandAndArgs = quickExitCommand();
    ASSERT_TRUE(proc->Launch(opts));
    int exitCode = -1;
    EXPECT_TRUE(proc->WaitFor(5000, exitCode)); // generous; child exits immediately
    EXPECT_EQ(exitCode, 0);
}

TEST(ProcessTests, TerminateLongRunningChild)
{
    auto proc = CreateSubprocess();
    ASSERT_NE(proc, nullptr);
    LaunchOptions opts;
    opts.commandAndArgs = longSleepCommand();
    ASSERT_TRUE(proc->Launch(opts));

    int exitCode = -1;
    auto start = std::chrono::steady_clock::now();
    ASSERT_FALSE(proc->WaitFor(100, exitCode)); // still running after 100ms

    // Terminate must return promptly (not hang for the full 30s sleep).
    proc->Terminate();
    auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - start)
                       .count();
    EXPECT_LT(elapsedMs, 10000) << "Terminate did not reap the worker promptly";
}

TEST(ProcessTests, LifecycleCallsAreSafeWithNoChild)
{
    auto proc = CreateSubprocess();
    ASSERT_NE(proc, nullptr);
    int exitCode = -1;
    EXPECT_FALSE(proc->WaitFor(0, exitCode)); // no child launched
    proc->Terminate();                        // no-op, must not crash
}

TEST(ProcessTests, EnvironmentScrubDropsHostSecret)
{
    ScopedTempFile outFile("ipc_env_scrub_test.txt");

    // A secret present in the HOST environment must NOT reach the child.
    ASSERT_EQ(0, setEnvHost("SANDBOX_TEST_SECRET", "canary"));

    LaunchOptions opts;
    opts.commandAndArgs = dumpEnvCommand(outFile.Path());
    opts.environment["SANDBOX_TEST_REQUIRED"] = "present";
#if IPC_IS_WINDOWS
    // The relaunched child resolves its DLLs via PATH; SystemRoot for Windows init. Not secrets.
    if (const char* p = std::getenv("PATH"))
        opts.environment["PATH"] = p;
    if (const char* sr = std::getenv("SystemRoot"))
        opts.environment["SystemRoot"] = sr;
#endif

    auto proc = CreateSubprocess();
    ASSERT_TRUE(proc->Launch(opts));
    int exitCode = -1;
    ASSERT_TRUE(proc->WaitFor(10000, exitCode));

    const std::string dumped = readFile(outFile.Path());
    EXPECT_EQ(dumped.find("SANDBOX_TEST_SECRET"), std::string::npos)
      << "host secret leaked into child environment";
    EXPECT_NE(dumped.find("SANDBOX_TEST_REQUIRED"), std::string::npos)
      << "explicitly-provided variable missing from child environment";

    unsetEnvHost("SANDBOX_TEST_SECRET"); // don't leak the canary into later tests
}

// An empty environment map means "inherit the host env", the inverse of the scrub test above.
TEST(ProcessTests, InheritsHostEnvironmentWhenUnset)
{
    ScopedTempFile outFile("ipc_env_inherit_test.txt");

    ASSERT_EQ(0, setEnvHost("SANDBOX_TEST_INHERITED", "visible"));

    LaunchOptions opts;
    opts.commandAndArgs = dumpEnvCommand(outFile.Path());
    // environment left empty => inherit the host environment.

    auto proc = CreateSubprocess();
    ASSERT_TRUE(proc->Launch(opts));
    int exitCode = -1;
    ASSERT_TRUE(proc->WaitFor(10000, exitCode));

    const std::string dumped = readFile(outFile.Path());
    EXPECT_NE(dumped.find("SANDBOX_TEST_INHERITED"), std::string::npos)
      << "child did not inherit the host environment when none was specified";

    unsetEnvHost("SANDBOX_TEST_INHERITED");
}

#if !IPC_IS_WINDOWS
TEST(ProcessTests, DescriptorIsolationClosesNonKeptFds)
{
    int keptPipe[2]; // parent reads keptPipe[0]; child writes keptPipe[1]
    int sentinel[2]; // opened without CLOEXEC; must NOT survive into the child
    ASSERT_EQ(0, pipe(keptPipe));
    ASSERT_EQ(0, pipe(sentinel));
    // Clear CLOEXEC on both write ends so, absent our close logic, they would inherit.
    fcntl(keptPipe[1], F_SETFD, 0);
    fcntl(sentinel[1], F_SETFD, 0);

    // Child: if writing to the sentinel fd succeeds, report LEAK on the kept fd, else SAFE.
    const std::string script = "if printf x >&" + std::to_string(sentinel[1]) +
                               " 2>/dev/null; then "
                               "printf LEAK >&" +
                               std::to_string(keptPipe[1]) +
                               "; else "
                               "printf SAFE >&" +
                               std::to_string(keptPipe[1]) + "; fi";

    LaunchOptions opts;
    opts.commandAndArgs = { "/bin/sh", "-c", script };
    opts.inheritHandles = { keptPipe[1] }; // only the kept write end may cross

    auto proc = CreateSubprocess();
    ASSERT_TRUE(proc->Launch(opts));

    // Parent no longer needs the child-side write ends.
    close(keptPipe[1]);
    close(sentinel[1]);
    close(sentinel[0]);

    char buf[8] = { 0 };
    ssize_t n = read(keptPipe[0], buf, sizeof(buf) - 1);
    close(keptPipe[0]);
    int exitCode = -1;
    proc->WaitFor(10000, exitCode);

    ASSERT_GT(n, 0) << "child did not report via the kept fd";
    EXPECT_STREQ(buf, "SAFE") << "sentinel fd leaked across exec (got: " << buf << ")";
}

// An empty inheritHandles list means "no fd restriction", the inverse of the test above. The
// non-CLOEXEC sentinel fd survives into the child.
TEST(ProcessTests, KeepsFdsOpenWhenNoInheritList)
{
    int keptPipe[2]; // parent reads keptPipe[0]; child writes keptPipe[1]
    int sentinel[2]; // opened without CLOEXEC; with no inherit list it must SURVIVE into the child
    ASSERT_EQ(0, pipe(keptPipe));
    ASSERT_EQ(0, pipe(sentinel));
    fcntl(keptPipe[1], F_SETFD, 0);
    fcntl(sentinel[1], F_SETFD, 0);

    // Child: if writing to the sentinel fd succeeds, report LEAK on the kept fd, else SAFE.
    const std::string script = "if printf x >&" + std::to_string(sentinel[1]) +
                               " 2>/dev/null; then "
                               "printf LEAK >&" +
                               std::to_string(keptPipe[1]) +
                               "; else "
                               "printf SAFE >&" +
                               std::to_string(keptPipe[1]) + "; fi";

    LaunchOptions opts;
    opts.commandAndArgs = { "/bin/sh", "-c", script };
    // inheritHandles left empty => no fd restriction; every inherited fd stays open.

    auto proc = CreateSubprocess();
    ASSERT_TRUE(proc->Launch(opts));

    close(keptPipe[1]);
    close(sentinel[1]);
    close(sentinel[0]);

    char buf[8] = { 0 };
    ssize_t n = read(keptPipe[0], buf, sizeof(buf) - 1);
    close(keptPipe[0]);
    int exitCode = -1;
    proc->WaitFor(10000, exitCode);

    ASSERT_GT(n, 0) << "child did not report via the kept fd";
    EXPECT_STREQ(buf, "LEAK") << "sentinel fd was closed even though no inherit list was set";
}
#endif

#if IPC_IS_WINDOWS
TEST(ProcessTests, HandleIsolationBlocksSentinelHandle)
{
    ScopedTempFile outFile("ipc_handle_iso.txt");

    // Inheritable sentinel handle in the host.
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE sentinel = CreateEventA(&sa, TRUE, FALSE, NULL);
    ASSERT_NE(sentinel, nullptr);

    // A separate inheritable handle we DO intend to pass, so inheritHandles is non-empty and the
    // restriction path is exercised.
    HANDLE kept = CreateEventA(&sa, TRUE, FALSE, NULL);
    ASSERT_NE(kept, nullptr);

    const std::string handleValue = std::to_string(reinterpret_cast<uintptr_t>(sentinel));

    LaunchOptions opts;
    opts.commandAndArgs = { gTestExePath, "--signal-event", handleValue, outFile.Path() };
    opts.inheritHandles = { kept }; // sentinel is deliberately NOT listed
    if (const char* sr = std::getenv("SystemRoot"))
        opts.environment["SystemRoot"] = sr;
    if (const char* p = std::getenv("PATH"))
        opts.environment["PATH"] = p;

    auto proc = CreateSubprocess();
    ASSERT_TRUE(proc->Launch(opts));
    int exitCode = -1;
    ASSERT_TRUE(proc->WaitFor(10000, exitCode));
    EXPECT_EQ(exitCode, 0);

    std::string result = readFile(outFile.Path());
    EXPECT_TRUE(result == "SIGNALED" || result == "ISOLATED") << "child did not report: " << result;
    // The child may reuse the handle value for a different object.
    EXPECT_EQ(WaitForSingleObject(sentinel, 0), WAIT_TIMEOUT)
      << "sentinel event was signaled by the restricted child";
    CloseHandle(sentinel);
    CloseHandle(kept);
}

// An empty inheritHandles list means "no handle restriction", the inverse of the test above. An
// inheritable handle crosses into the child.
TEST(ProcessTests, InheritsHandlesWhenNoInheritList)
{
    ScopedTempFile outFile("ipc_handle_inherit.txt");

    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    HANDLE sentinel = CreateEventA(&sa, TRUE, FALSE, NULL);
    ASSERT_NE(sentinel, nullptr);

    const std::string handleValue = std::to_string(reinterpret_cast<uintptr_t>(sentinel));

    LaunchOptions opts;
    opts.commandAndArgs = { gTestExePath, "--signal-event", handleValue, outFile.Path() };
    // inheritHandles left empty => no restriction; the inheritable sentinel crosses.
    if (const char* sr = std::getenv("SystemRoot"))
        opts.environment["SystemRoot"] = sr;
    if (const char* p = std::getenv("PATH"))
        opts.environment["PATH"] = p;

    auto proc = CreateSubprocess();
    ASSERT_TRUE(proc->Launch(opts));
    int exitCode = -1;
    ASSERT_TRUE(proc->WaitFor(10000, exitCode));
    EXPECT_EQ(exitCode, 0);

    EXPECT_EQ(readFile(outFile.Path()), "SIGNALED");
    EXPECT_EQ(WaitForSingleObject(sentinel, 0), WAIT_OBJECT_0)
      << "sentinel event was not signaled when no inherit list was set";
    CloseHandle(sentinel);
}
#endif
