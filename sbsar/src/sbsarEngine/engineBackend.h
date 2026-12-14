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

#include <assetPath/assetPathParser.h>
#include <sbsarEngine/sbsarAssetCache.h>
#include <sbsarEngine/sbsarPackageCache.h>

#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/pxr.h>

#include <substance/framework/framework.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

namespace adobe::usd::sbsar {

//! Key identifying one in-flight render request: package path + parsed sub-path.
using RenderCacheKey = std::pair<std::string, std::string>;

//! CPU pixel buffer an engine backend had to allocate itself (e.g. a GPU readback destination).
//! A backend that exposes its rendered buffer directly (no copy) never populates this. Owns
//! `data` via `deleter` so SbsarImage doesn't need engine-specific cleanup in its destructor.
struct EngineImageBuffer
{
    std::uint8_t* data = nullptr;
    void (*deleter)(std::uint8_t*) = nullptr;

    EngineImageBuffer() = default;
    EngineImageBuffer(const EngineImageBuffer&) = delete;
    EngineImageBuffer& operator=(const EngineImageBuffer&) = delete;
    ~EngineImageBuffer()
    {
        if (data && deleter)
            deleter(data);
    }
};

//! Pixel-format description of a rendered result. Resolved by the engine backend because the
//! underlying pixel-format enum differs per engine (Substance_PF_* vs. a GPU-texture format).
struct EngineImageDescriptor
{
    PXR_NS::HioFormat format = PXR_NS::HioFormatInvalid;
    bool isColorSpaceSRGB = false;
    int bytePerPixel = 0;
};

//! \brief Abstraction over the two mutually-exclusive substance rendering backends: one loads
//! and owns an engine DLL directly, the other renders through a GPU device injected by the host.
//! Exactly one implementation is ever compiled into the plugin -- the underlying Substance SDK
//! requires every translation unit in the binary to agree on one platform -- so this is a
//! compile-time module boundary (CMake adds exactly one backend's sources), not a
//! runtime-selectable strategy.
class IEngineBackend
{
public:
    virtual ~IEngineBackend() = default;

    //! Lazily construct the renderer on the render thread. Returns nullptr if the underlying
    //! engine could not be initialized (caller drops the request).
    virtual std::shared_ptr<SubstanceAir::Renderer> createRenderer() = 0;

    //! Render one graph instance through the shared prepareGraph() / executeGraph() /
    //! collectAndStoreResults() path and store the result in assetCache. Implementations that
    //! don't need to stay under `lock` for executeGraph() may unlock/relock it, but must
    //! guarantee `lock` is held again before returning, whatever the outcome. Never throws.
    //! Returns false on an unrecoverable error (caller drops the request).
    virtual bool renderGraph(SubstanceAir::Renderer& renderer,
                             GraphInstanceData& instanceData,
                             const ParsePathResult& sbsarParameters,
                             AssetCache& assetCache,
                             std::unique_lock<std::mutex>& lock) = 0;

    //! Whether the most recent renderGraph() failure may succeed on a later request.
    virtual bool isLastFailureRetryable() const { return false; }

    //! Resolve an image-input hash (from addImageToInputImageCache()) to an InputImage usable
    //! by this backend's renderer. Called on the render thread from prepareGraph(). Returns
    //! nullptr if the image is unavailable; graph preparation then fails.
    virtual SubstanceAir::InputImage::SPtr resolveInputImage(std::size_t hash) = 0;

    //! Release engine-owned caches/handles before the renderer itself is destroyed. No-op by
    //! default.
    virtual void prepareShutdown(AssetCache& /*assetCache*/) {}

    //! Release backend-owned cached resources without shutting down the engine.
    virtual void clearCache(AssetCache& /*assetCache*/) {}

    //! Progress deferred backend work while the render thread is idle.
    virtual void processDeferredWork() {}

    //! Bytes per pixel for a rendered texture's pixel format.
    virtual std::size_t bytesPerPixel(const SubstanceTexture& texture) const = 0;

    //! Convert a loaded HioImage into an input-image cache entry. A backend may defer GPU
    //! upload and return only a size (nullptr image) if it uploads lazily at render time.
    virtual std::pair<SubstanceAir::InputImage::SPtr, std::size_t> loadInputImageCacheEntry(
      const PXR_NS::HioImageSharedPtr& image) = 0;

    //! Size (bytes) an input-image cache entry should be accounted for during eviction. `image`
    //! is the SPtr returned by loadInputImageCacheEntry() (possibly null); `storedSize` is the
    //! size paired with it at load time.
    virtual std::size_t inputImageSize(const SubstanceAir::InputImage::SPtr& image,
                                       std::size_t storedSize) const = 0;

    //! Describe a rendered result's pixel layout for SbsarImage, performing a synchronous CPU
    //! readback into ownedBuffer first if the result isn't already CPU-resident. `debugName` is
    //! used only for diagnostics. Returns false on failure (already logged).
    virtual bool describeResult(SubstanceAir::RenderResultImage& result,
                                PXR_NS::HioImage::SourceColorSpace sourceColorSpace,
                                const std::string& debugName,
                                EngineImageDescriptor& outDescriptor,
                                EngineImageBuffer& ownedBuffer) = 0;

    //! CPU-readable pointer to the pixel data described by a prior describeResult() call on the
    //! same result / ownedBuffer pair.
    virtual const char* getResultBuffer(SubstanceAir::RenderResultImage& result,
                                        const EngineImageBuffer& ownedBuffer) const = 0;

    //! Extra metadata a backend can offer collaborating Hydra renderers (e.g. a zero-copy GPU
    //! texture handle for Eclair). `getBuffer` is a lazy accessor equivalent to getResultBuffer()
    //! -- call it only if `key` actually requires the CPU buffer, since evaluating it can be
    //! costly (or log an error) before a result is ready. Returns false if `key` isn't recognized
    //! by this backend (default: nothing is recognized, `getBuffer` is never called).
    virtual bool getExtraMetadata(SubstanceAir::RenderResultImage& /*result*/,
                                  const PXR_NS::TfToken& /*key*/,
                                  const std::function<const char*()>& /*getBuffer*/,
                                  bool formatMatches,
                                  bool hioImageIsSRGB,
                                  PXR_NS::VtValue& /*outValue*/) const
    {
        return false;
    }
};

//! The single backend implementation compiled into this build, selected by CMake
//! (e.g. blend/blendEngineBackend.cpp).
IEngineBackend&
getEngineBackend();

}
