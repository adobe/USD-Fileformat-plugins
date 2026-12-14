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

// Minimal, dependency-free host-bridge API: the entry points a host application calls to control
// engine-shutdown ordering. Kept deliberately free of rendering-backend SDK
// includes and of the plugin's generic <api.h> (whose filename collides with other USD plugins'
// api.h on a host's include path), so a host can consume this header without the plugin's heavy
// transitive headers. BeginShutdownEngine() / ShutdownEngine() are defined in
// sbsarRenderThread.cpp; the plugin's own TUs never see two conflicting declarations.

#include <cstdint>

#include <pxr/base/arch/export.h>

// ARCH_EXPORT/ARCH_IMPORT mirror the plugin's api.h logic (USDSBSAR_EXPORTS is defined only when
// building the plugin -- see sbsar/src/CMakeLists.txt and META/plugins/sbsar.meta.py).
#if defined(PXR_STATIC)
#define USDSBSAR_HOST_API
#elif defined(USDSBSAR_EXPORTS)
#define USDSBSAR_HOST_API ARCH_EXPORT
#else
#define USDSBSAR_HOST_API ARCH_IMPORT
#endif

namespace adobe::usd::sbsar {

//! \brief Begin engine shutdown without joining the render thread (sets the stop flag and wakes any
//! synchronous render waiter). Call before tearing down host subsystems that may still resolve
//! sbsar textures on the main thread, to avoid a teardown deadlock. Idempotent. See
//! sbsarRenderThread.h.
USDSBSAR_HOST_API void
BeginShutdownEngine();

//! \brief Complete engine shutdown: joins the render thread and releases the renderer. Safe to call
//! more than once and without BeginShutdownEngine() first. See sbsarRenderThread.h.
USDSBSAR_HOST_API void
ShutdownEngine();

}
