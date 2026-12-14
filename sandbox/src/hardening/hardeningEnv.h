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

#pragma once

#include <map>
#include <string>

namespace adobe::usd::sandbox::hardening {

// Cross-platform base of the sandbox child's environment: the PXR_PLUGINPATH_NAME rewrite,
// PXR_DISABLED_PLUGIN_NAMES, and the PXR_*/USD_*/TF_DEBUG/PATH pass-through from the host
// environment. Platform BuildLaunchHardening adds loader paths / temp dirs / system vars on top.
//
// Reads the host environment directly, so no other thread may mutate it (setenv/putenv/ArchSetEnv)
// while this runs.
std::map<std::string, std::string>
BuildBaseChildEnvironment(const std::string& proxyPluginPath, const std::string& unsafePluginRoot);

} // namespace adobe::usd::sandbox::hardening
