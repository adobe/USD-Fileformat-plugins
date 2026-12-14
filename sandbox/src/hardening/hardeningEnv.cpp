/*
Copyright 2026 Adobe. All rights reserved.
This file is licensed to you under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License. You may obtain a copy
of the License at http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software distributed under
the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR REPRESENTATIONS
OF ANY KIND, either express or implied. See the License for the specific language
governing permissions and limitations under the License.
*/

#include "hardeningEnv.h"

#include <sandbox/platformConfig.h>
#include <sandbox/utilities/utilities.h> // BuildNewPluginPath

#include <pxr/base/arch/env.h>

#include <cstdlib>
#include <cstring>

#if SANDBOX_IS_MACOS
#include <crt_externs.h> // _NSGetEnviron: direct `environ` is unavailable in a dylib on macOS
#elif SANDBOX_IS_LINUX
extern char** environ;
#endif
// Windows needs neither: _environ is declared by <cstdlib>.

PXR_NAMESPACE_USING_DIRECTIVE

namespace adobe::usd::sandbox::hardening {

namespace {
bool
hasPrefix(const char* s, const char* prefix)
{
    return std::strncmp(s, prefix, std::strlen(prefix)) == 0;
}

// Portable access to the environment block for prefix enumeration. Reads the raw process
// environment: the caller must ensure no other thread mutates it (setenv/putenv) while it is
// walked.
// TODO: snapshot the environment under a lock shared with env mutation
char**
currentEnviron()
{
#if SANDBOX_IS_MACOS
    return *_NSGetEnviron();
#elif SANDBOX_IS_WINDOWS
    return _environ;
#else
    return environ;
#endif
}
} // namespace

std::map<std::string, std::string>
BuildBaseChildEnvironment(const std::string& proxyPluginPath, const std::string& unsafePluginRoot)
{
    std::map<std::string, std::string> env;

    // Allow-list pass-through: forward PXR_*, USD_*, and TF_DEBUG (USD reads these at runtime).
    for (char** e = currentEnviron(); e && *e; ++e) {
        const char* eq = std::strchr(*e, '=');
        if (!eq)
            continue;
        const std::string name(*e, eq - *e);
        if (hasPrefix(name.c_str(), "PXR_") || hasPrefix(name.c_str(), "USD_") ||
            name == "TF_DEBUG") {
            env.emplace(name, std::string(eq + 1));
        }
    }
    if (const char* path = std::getenv("PATH")) {
        env["PATH"] = path;
    }

    // Rewrite the plugin path to the sandboxed root (overwriting any value copied above) so the
    // child loads the unsafe plugins, not this proxy.
    env["PXR_PLUGINPATH_NAME"] =
      BuildNewPluginPath(ArchGetEnv("PXR_PLUGINPATH_NAME"), proxyPluginPath, unsafePluginRoot);

#if SANDBOX_IS_WINDOWS
    const std::string sep = ";";
#else
    const std::string sep = ":";
#endif
    const std::string existingDisabled = ArchGetEnv("PXR_DISABLED_PLUGIN_NAMES");
    env["PXR_DISABLED_PLUGIN_NAMES"] = existingDisabled.empty()
                                         ? "usdSandboxProxy_plugin"
                                         : existingDisabled + sep + "usdSandboxProxy_plugin";

    return env;
}

} // namespace adobe::usd::sandbox::hardening
