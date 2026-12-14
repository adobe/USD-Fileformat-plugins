/*
Copyright 2024 Adobe. All rights reserved.
This file is licensed to you under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License. You may obtain a copy
of the License at http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software distributed under
the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR REPRESENTATIONS
OF ANY KIND, either express or implied. See the License for the specific language
governing permissions and limitations under the License.
*/
#include <sbsarDebug.h>
#include <sbsarEngine/engineBackend.h>
#include <sbsarEngine/sbsarInputImageCache.h>
#include <sbsarEngine/sbsarRenderThread.h>

#include <config/sbsarConfig.h>

#include <pxr/base/tf/diagnosticLite.h>
#include <pxr/imaging/hio/image.h>
#include <pxr/imaging/hio/types.h>

#include <mutex>
#include <unordered_map>

using namespace SubstanceAir;
PXR_NAMESPACE_USING_DIRECTIVE

namespace adobe::usd::sbsar {
namespace {
//! Data stucture to store input image in the cache.
struct InputImageCacheData
{
    //! Input image.
    InputImage::SPtr image;
    //! Resolved file path stored so callers can re-load the image with a GPU-compatible API.
    std::string path;
    //! Creation time of the image, or last access time.
    std::chrono::time_point<std::chrono::steady_clock> lastAccessTime;
    //! Image size in bytes.
    std::size_t size;
    explicit InputImageCacheData()
      : lastAccessTime(std::chrono::steady_clock::now())
    {}

    void updateLastAccessTime() { lastAccessTime = std::chrono::steady_clock::now(); }
};

struct InputImageCache
{
    std::unordered_map<std::size_t, InputImageCacheData> cache;
    //! Total size of the cache in bytes.
    std::size_t size = 0;
};

//! Clean the cache by removing the oldest 10% of the images.
void
_cleanCache(InputImageCache& inputImageCache)
{
    TF_DEBUG(SBSAR_RENDER).Msg("InputImageCache: Cleaning cache\n");
    // Sort input image by creation time and delete the oldest 10%.
    std::chrono::time_point<std::chrono::steady_clock> oldtestTimeToRemove;
    std::map<std::chrono::time_point<std::chrono::steady_clock>, std::size_t> timeSizeMap;
    for (auto& [hash, imageData] : inputImageCache.cache) {
        timeSizeMap[imageData.lastAccessTime] =
          getEngineBackend().inputImageSize(imageData.image, imageData.size);
    }
    std::size_t currentSize = 0;
    std::size_t toDeleteSize = inputImageCache.size / 10;
    for (auto& [time, size] : timeSizeMap) {
        if (currentSize >= toDeleteSize)
            break;
        currentSize += size;
        oldtestTimeToRemove = time;
    }

    std::size_t nbImageDeleted = 0;
    for (auto it = inputImageCache.cache.begin(); it != inputImageCache.cache.end();) {
        if (it->second.lastAccessTime <= oldtestTimeToRemove) {
            inputImageCache.size -= it->second.size;
            ++nbImageDeleted;
            it = inputImageCache.cache.erase(it);
        } else
            ++it;
    }

    getCacheStats().inputImageDeleted += nbImageDeleted;
    TF_DEBUG(SBSAR_RENDER)
      .Msg("InputImageCache: end of cleaning cache, Image deleted: %zu, for %zu memory save\n",
           nbImageDeleted,
           currentSize);
}

//! Load and add an image in the cache.
std::size_t
_loadAndAddInputImageData(InputImageCache& inputImageCache, const std::string& resolvedAssetPath)
{
    if (resolvedAssetPath.empty())
        return 0;

    std::size_t hash = std::hash<std::string>{}(resolvedAssetPath);
    auto it = inputImageCache.cache.find(hash);
    if (it != inputImageCache.cache.end())
        // Already in the cache.
        return it->first;

    HioImageSharedPtr image = HioImage::OpenForReading(resolvedAssetPath);
    if (!image) {
        TF_RUNTIME_ERROR("Failed to load image: %s", resolvedAssetPath.c_str());
        return 0;
    }

    auto [inputImage, size] = getEngineBackend().loadInputImageCacheEntry(image);
    // A null image with zero size signals a genuine conversion failure. A null image with a
    // nonzero size is a deliberately deferred entry, not a failure.
    if (inputImage == nullptr && size == 0)
        return 0;

    InputImageCacheData data;
    data.image = inputImage;
    data.path = resolvedAssetPath;
    data.size = size;
    inputImageCache.cache[hash] = data;
    inputImageCache.size += size;
    ++getCacheStats().inputImageCreated;

    if (inputImageCache.size > getSbsarConfig()->getInputImageCacheSize())
        _cleanCache(inputImageCache);

    return hash;
}

//! Get an image from the cache if it exist.
InputImage::SPtr
_getInputImageCacheData(InputImageCache& inputImageCache, std::size_t hash)
{
    auto it = inputImageCache.cache.find(hash);
    if (it == inputImageCache.cache.end()) {
        TF_RUNTIME_ERROR("Image not found in cache");
        return nullptr;
    }
    it->second.updateLastAccessTime();
    return it->second.image;
}
//! Static structure to store the input image cache.
struct GlobalInputImageCache
{
    std::mutex mutex;
    InputImageCache inputImageCache;
};

GlobalInputImageCache&
_getGlobalInputImageCache()
{
    static GlobalInputImageCache globalInputImageCache;
    return globalInputImageCache;
}

} // end anonymous namespace

void
initializeInputImageCache()
{
    (void)_getGlobalInputImageCache();
}

std::size_t
addImageToInputImageCache(const std::string& resolvedAssetPath)
{
    GlobalInputImageCache& globalInputImageCache = _getGlobalInputImageCache();
    std::lock_guard guard(globalInputImageCache.mutex);
    return _loadAndAddInputImageData(globalInputImageCache.inputImageCache, resolvedAssetPath);
}

InputImage::SPtr
getImageFromInputImageCache(std::size_t hash)
{
    GlobalInputImageCache& globalInputImageCache = _getGlobalInputImageCache();
    std::lock_guard guard(globalInputImageCache.mutex);
    return _getInputImageCacheData(globalInputImageCache.inputImageCache, hash);
}

std::string
getPathFromInputImageCache(std::size_t hash)
{
    GlobalInputImageCache& globalInputImageCache = _getGlobalInputImageCache();
    std::lock_guard guard(globalInputImageCache.mutex);
    auto it = globalInputImageCache.inputImageCache.cache.find(hash);
    if (it == globalInputImageCache.inputImageCache.cache.end())
        return {};
    return it->second.path;
}

void
clearInputImageCache()
{
    GlobalInputImageCache& globalInputImageCache = _getGlobalInputImageCache();
    std::lock_guard guard(globalInputImageCache.mutex);
    globalInputImageCache.inputImageCache.cache.clear();
    globalInputImageCache.inputImageCache.size = 0;
}

}
