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

// BLEND (CPU/local-GPU) engine backend: the plugin loads and owns a substance_*.dll engine

#include <sbsarDebug.h>
#include <sbsarEngine/engineBackend.h>
#include <sbsarEngine/sbsarInputImageCache.h>
#include <sbsarEngine/sbsarRender.h>

#include <pxr/base/arch/library.h>
#include <pxr/base/arch/systemInfo.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/imaging/hio/types.h>
#include <pxr/pxr.h>

#include <substance/framework/framework.h>

#include <limits>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#ifdef _WIN32
#include <codecvt>
#include <windows.h>
EXTERN_C IMAGE_DOS_HEADER __ImageBase;
#else
#include <dlfcn.h>
#endif

#ifdef _WIN32
const char* DYLIB_PREFIX = "substance_";
const char* DYLIB_SUFFIX = ".dll";
#elif defined(__APPLE__)
const char* DYLIB_PREFIX = "libsubstance_";
const char* DYLIB_SUFFIX = ".dylib";
#else
const char* DYLIB_PREFIX = "libsubstance_";
const char* DYLIB_SUFFIX = ".so";
#endif

PXR_NAMESPACE_USING_DIRECTIVE
using namespace SubstanceAir;

#define STRINGIFY(x) #x
#define TOSTRING(x) STRINGIFY(x)

namespace adobe::usd::sbsar {

namespace {

// ---------------------------------------------------------------------------
// Engine DLL discovery
// ---------------------------------------------------------------------------

bool
algIntegrationsRendererIsEngineValid(void* module)
{
    if (module == nullptr)
        return false;
    const char* const engineCreateContextSymbol = "substanceContextInitImpl";
    const char* const engineReleaseContextSymbol = "substanceContextRelease";
    typedef unsigned int (*engineReleaseContextFunction)(SubstanceContext* context);
    typedef unsigned int (*engineCreateContextFunction)(SubstanceContext** context,
                                                        SubstanceDevice* device,
                                                        unsigned int apiVersion,
                                                        SubstanceEngineIDEnum apiPlatform);

    engineCreateContextFunction createSymbol =
      (engineCreateContextFunction)ArchLibraryGetSymbolAddress(module, engineCreateContextSymbol);
    engineReleaseContextFunction releaseSymbol =
      (engineReleaseContextFunction)ArchLibraryGetSymbolAddress(module, engineReleaseContextSymbol);

    if (createSymbol == nullptr || releaseSymbol == nullptr) {
        TF_WARN("SbsarEngine: Missing symbols in engine dll");
        return false;
    }

    SubstanceContext* context = nullptr;
    SubstanceDevice device{};
    device.gpuIndex = 0;

    const unsigned int initResult =
      createSymbol(&context, &device, SUBSTANCE_API_VERSION, SUBSTANCE_API_PLATFORM);
    bool result = false;
    if (initResult == Substance_Error_None) {
        result = (releaseSymbol(context) == Substance_Error_None);
        context = nullptr;
    } else {
        TF_WARN("SbsarEngine: Failed to initialize engine context and device");
    }
    return result;
}

#ifdef _WIN32
std::string
getCurrentDllPath()
{
    char dllPath[_MAX_PATH];
    GetModuleFileNameA((HINSTANCE)&__ImageBase, dllPath, _MAX_PATH);
    return dllPath;
}
std::string
getDirectoryFromFile(const std::string& file_path)
{
    size_t last_slash = file_path.find_last_of("\\/");
    if (last_slash == std::string::npos) {
        return "";
    } else {
        return file_path.substr(0, last_slash + 1);
    }
}
#endif // _WIN32

std::vector<std::string>
splitString(const std::string& str, const char delimiter = ';')
{
    std::istringstream ss(str);
    std::string token;
    std::vector<std::string> tokens;
    while (std::getline(ss, token, delimiter)) {
        tokens.push_back(token);
    }
    return tokens;
}

void*
getEngineDll(const std::string& searchName = "")
{
    static void* g_engineDLL = nullptr;
    if (g_engineDLL == nullptr) {
        std::vector<std::string> engineNames = splitString(TOSTRING(USDSBSAR_SUBSTANCE_ENGINES));

        std::vector<std::string> engineRoots;
        engineRoots.reserve(engineNames.size());

        for (const auto& engineName : engineNames) {
            if (!searchName.empty() && engineName.find(searchName) != std::string::npos) {
                TF_DEBUG(SBSAR_RENDER)
                  .Msg("SbsarEngine: Specific engine name is found for %s\n", engineName.c_str());
                engineRoots.clear();
                engineRoots.push_back(DYLIB_PREFIX + engineName + DYLIB_SUFFIX);
                break;
            }
            engineRoots.push_back(DYLIB_PREFIX + engineName + DYLIB_SUFFIX);
            TF_DEBUG(SBSAR_RENDER)
              .Msg("SbsarEngine: Looking for engine: %s\n", engineRoots.back().c_str());
        }

        std::vector<std::string> searchPaths;
#ifdef _WIN32
        std::string dllPath = getCurrentDllPath();
        std::string dllDir = getDirectoryFromFile(dllPath);
        searchPaths.push_back(dllDir);
#else
        std::string exePath = ArchGetExecutablePath();
        std::string exeDirPath = TfGetPathName(exePath);
        std::string pluginDir = TfAbsPath(exeDirPath + "../lib");
        searchPaths.push_back(pluginDir + "/");
#endif
        searchPaths.push_back("");

        for (const std::string& engineRoot : engineRoots) {
            for (const std::string& searchPath : searchPaths) {
                std::string dllFullPath = searchPath + engineRoot;
                TF_DEBUG(SBSAR_RENDER)
                  .Msg("SbsarEngine: Trying to load engine: %s\n", dllFullPath.c_str());
                g_engineDLL = ArchLibraryOpen(dllFullPath.c_str(), 1);
                if (g_engineDLL == nullptr) {
                    TF_DEBUG(SBSAR_RENDER)
                      .Msg("SbsarEngine: Failed to load engine: %s\n", dllFullPath.c_str());
                } else {
                    TF_DEBUG(SBSAR_RENDER)
                      .Msg("SbsarEngine: Loaded engine: %s\n", dllFullPath.c_str());
                    if (!algIntegrationsRendererIsEngineValid(g_engineDLL)) {
                        TF_WARN("SbsarEngine: Failed to initialize engine: %s",
                                dllFullPath.c_str());
                        int res = ArchLibraryClose(g_engineDLL);
                        if (res != 0) {
                            TF_WARN("SbsarEngine: Failed to close engine: %s: %s",
                                    dllFullPath.c_str(),
                                    ArchLibraryError().c_str());
                        }
                        g_engineDLL = nullptr;
                    } else {
                        TF_STATUS("SbsarEngine: Using engine: %s", dllFullPath.c_str());
                        break;
                    }
                }
            }
            if (g_engineDLL != nullptr) {
                break;
            }
        }
    }
    if (g_engineDLL == nullptr) {
        TF_WARN("SbsarEngine: Failed to dynamically load a valid substance engine");
    }
    return g_engineDLL;
}

// ---------------------------------------------------------------------------
// Input-image conversion
// ---------------------------------------------------------------------------

unsigned char
toSubstancePixelFormat(HioFormat format)
{
    switch (format) {
        case HioFormatUNorm8:
            return Substance_PF_8I | Substance_PF_L;
        case HioFormatUNorm8Vec3:
            return Substance_PF_8I | Substance_PF_RGB;
        case HioFormatUNorm8Vec4:
            return Substance_PF_8I | Substance_PF_RGBA;
        case HioFormatFloat16:
            return Substance_PF_16F | Substance_PF_L;
        case HioFormatFloat16Vec3:
            return Substance_PF_16F | Substance_PF_RGB;
        case HioFormatFloat16Vec4:
            return Substance_PF_16F | Substance_PF_RGBA;
        case HioFormatFloat32:
            return Substance_PF_32F | Substance_PF_L;
        case HioFormatFloat32Vec3:
            return Substance_PF_32F | Substance_PF_RGB;
        case HioFormatFloat32Vec4:
            return Substance_PF_32F | Substance_PF_RGBA;
        case HioFormatInt16:
            return Substance_PF_16I | Substance_PF_L;
        case HioFormatInt16Vec3:
            return Substance_PF_16I | Substance_PF_RGB;
        case HioFormatInt16Vec4:
            return Substance_PF_16I | Substance_PF_RGBA;
        case HioFormatUNorm8srgb:
            return Substance_PF_8I | Substance_PF_L | Substance_PF_sRGB;
        case HioFormatUNorm8Vec3srgb:
            return Substance_PF_8I | Substance_PF_RGB | Substance_PF_sRGB;
        case HioFormatUNorm8Vec4srgb:
            return Substance_PF_8I | Substance_PF_RGBA | Substance_PF_sRGB;
        case HioFormatSNorm8:
        case HioFormatSNorm8Vec3:
        case HioFormatSNorm8Vec4:
        case HioFormatDouble64:
        case HioFormatDouble64Vec3:
        case HioFormatDouble64Vec4:
        case HioFormatUInt16:
        case HioFormatUInt16Vec3:
        case HioFormatUInt16Vec4:
        case HioFormatUInt32:
        case HioFormatUInt32Vec3:
        case HioFormatUInt32Vec4:
        case HioFormatInt32:
        case HioFormatInt32Vec3:
        case HioFormatInt32Vec4:
        case HioFormatUNorm8Vec2:
        case HioFormatSNorm8Vec2:
        case HioFormatFloat16Vec2:
        case HioFormatFloat32Vec2:
        case HioFormatDouble64Vec2:
        case HioFormatUInt16Vec2:
        case HioFormatInt16Vec2:
        case HioFormatUInt32Vec2:
        case HioFormatInt32Vec2:
        case HioFormatUNorm8Vec2srgb:
        case HioFormatBC6FloatVec3:
        case HioFormatBC6UFloatVec3:
        case HioFormatBC7UNorm8Vec4:
        case HioFormatBC7UNorm8Vec4srgb:
        case HioFormatBC1UNorm8Vec4:
        case HioFormatBC3UNorm8Vec4:
            TF_RUNTIME_ERROR("SbsarRender: Unsupported HioFormat %i", format);
            return 0;
        case HioFormatCount:
        case HioFormatInvalid:
            TF_RUNTIME_ERROR("SbsarRender: Invalid HioFormat");
            return 0;
    }
    TF_RUNTIME_ERROR("SbsarRender: Invalid HioFormat");
    return 0;
}

std::pair<InputImage::SPtr, std::size_t>
toInputImage(const HioImageSharedPtr& img)
{
    if (img == nullptr) {
        TF_RUNTIME_ERROR("SbsarRender: Failed to convert HioImage to InputImage");
        return { nullptr, 0 };
    }
    const int width = img->GetWidth();
    const int height = img->GetHeight();
    if (width <= 0 || height <= 0 || width > std::numeric_limits<unsigned short>::max() ||
        height > std::numeric_limits<unsigned short>::max()) {
        TF_RUNTIME_ERROR("SbsarRender: Invalid image dimensions %dx%d", width, height);
        return { nullptr, 0 };
    }
    unsigned char substanceFormat = toSubstancePixelFormat(img->GetFormat());
    SubstanceTexture texture = { nullptr, // Buffer will be set later
                                 static_cast<unsigned short>(width),
                                 static_cast<unsigned short>(height),
                                 substanceFormat,
                                 Substance_ChanOrder_RGBA,
                                 1 };
    InputImage::SPtr inputImage = InputImage::create(texture);
    if (!inputImage) {
        TF_RUNTIME_ERROR("SbsarRender: Failed to create Substance input image");
        return { nullptr, 0 };
    }
    InputImage::ScopedAccess access(inputImage);
    HioImage::StorageSpec storage;
    storage.width = width;
    storage.height = height;
    storage.format = img->GetFormat();
    storage.depth = 0;
    storage.flipped = false;
    storage.data = access->buffer;
    if (!img->Read(storage)) {
        TF_RUNTIME_ERROR("SbsarRender: Failed to read HioImage");
        return { nullptr, 0 };
    }

    return { inputImage, access.getSize() };
}

// ---------------------------------------------------------------------------
// Pixel-format / buffer helpers
// ---------------------------------------------------------------------------

uint32_t
getBytePerPixel(unsigned char pixelFormat)
{
    auto rawChannels = pixelFormat & Substance_PF_MASK_RAWChannels;
    auto rawPrecision = pixelFormat & Substance_PF_MASK_RAWPrecision;

    uint32_t channelNumber = 0;
    switch (rawChannels) {
        case Substance_PF_RGBA:
        case Substance_PF_RGBx:
            channelNumber = 4;
            break;
        case Substance_PF_RGB:
            channelNumber = 3;
            break;
        case Substance_PF_L:
            channelNumber = 1;
            break;
        default:
            TF_RUNTIME_ERROR("Unsupported color format");
    }
    uint32_t bytePerChannel = 0;
    switch (rawPrecision) {
        case Substance_PF_8I:
            bytePerChannel = 1;
            break;
        case Substance_PF_16I:
        case Substance_PF_16F:
            bytePerChannel = 2;
            break;
        case Substance_PF_32F:
            bytePerChannel = 4;
            break;
        default:
            TF_RUNTIME_ERROR("Unsupported bit precision");
    }
    return channelNumber * bytePerChannel;
}

// Return a tuple composed of: 1. the hydra format, 2. whether it is in the sRGB color space.
std::tuple<HioFormat, bool>
getFormatDescription(const std::string& filename, unsigned char pixelFormat, bool isSRGB)
{
    if ((pixelFormat & Substance_PF_MASK_RAWFormat) != Substance_PF_RAW) {
        TF_RUNTIME_ERROR("Unsupported Format (only raw is supported)");
        return { HioFormat::HioFormatInvalid, false };
    }

    auto rawChannels = pixelFormat & Substance_PF_MASK_RAWChannels;
    auto rawPrecision = pixelFormat & Substance_PF_MASK_RAWPrecision;
    switch (rawChannels) {
        case Substance_PF_RGBA:
        case Substance_PF_RGBx:
            switch (rawPrecision) {
                case Substance_PF_16I:
                    return { HioFormatUInt16Vec4, isSRGB };
                case Substance_PF_8I:
                    return { isSRGB ? HioFormatUNorm8Vec4srgb : HioFormatUNorm8Vec4, isSRGB };
                case Substance_PF_16F:
                    return { HioFormatFloat16Vec4, isSRGB };
                case Substance_PF_32F:
                    return { HioFormatFloat32Vec4, isSRGB };
                default:
                    TF_RUNTIME_ERROR("Unsupported bit depth (only 16 or 8 bpp integer supported)");
                    return { HioFormat::HioFormatInvalid, false };
            }
        case Substance_PF_RGB:
            switch (rawPrecision) {
                case Substance_PF_16I:
                    return { HioFormatUInt16Vec3, isSRGB };
                case Substance_PF_8I:
                    return { isSRGB ? HioFormatUNorm8Vec3srgb : HioFormatUNorm8Vec3, isSRGB };
                case Substance_PF_16F:
                    return { HioFormatFloat16Vec3, isSRGB };
                case Substance_PF_32F:
                    return { HioFormatFloat32Vec3, isSRGB };
                default:
                    TF_RUNTIME_ERROR("Unsupported bit depth (only 16 or 8 bpp integer supported)");
                    return { HioFormat::HioFormatInvalid, false };
            }
        case Substance_PF_L:
            switch (rawPrecision) {
                case Substance_PF_16I:
                    return { HioFormatUInt16, isSRGB };
                case Substance_PF_8I:
                    return { isSRGB ? HioFormatUNorm8srgb : HioFormatUNorm8, isSRGB };
                case Substance_PF_16F:
                    return { HioFormatFloat16, isSRGB };
                case Substance_PF_32F:
                    return { HioFormatFloat32, isSRGB };
                default:
                    TF_RUNTIME_ERROR("Unsupported bit depth (only 16 or 8 bpp integer supported)");
                    return { HioFormat::HioFormatInvalid, false };
            }
        default:
            TF_RUNTIME_ERROR("Unsupported color format");
            return { HioFormat::HioFormatInvalid, false };
    }
}

// ---------------------------------------------------------------------------

class BlendEngineBackend final : public IEngineBackend
{
public:
    std::shared_ptr<Renderer> createRenderer() override
    {
        TF_DEBUG(SBSAR_RENDER).Msg("SbsarRenderThread: Initialize Substance engine\n");
        // No-op deleter: the renderer is intentionally never destroyed, so the join at atexit
        // never runs Renderer teardown under the loader lock.
        return std::shared_ptr<Renderer>(new Renderer(RenderOptions(), getEngineDll()),
                                         [](Renderer*) {});
    }

    bool renderGraph(Renderer& renderer,
                     GraphInstanceData& instanceData,
                     const ParsePathResult& sbsarParameters,
                     AssetCache& assetCache,
                     std::unique_lock<std::mutex>& lock) override
    {
        // Prepare the graph instance (fast, under lock).
        if (!prepareGraph(renderer, instanceData, sbsarParameters)) {
            return false;
        }

        // Release the lock for the expensive rendering.
        lock.unlock();
        try {
            executeGraph(renderer, instanceData.getGraphInstance());
        } catch (const std::exception& e) {
            TF_RUNTIME_ERROR("SbsarRenderThread: Render failed: %s", e.what());
            lock.lock();
            return false;
        }
        // Re-acquire the lock to store results and update shared state.
        lock.lock();

        collectAndStoreResults(instanceData, sbsarParameters, assetCache);
        return true;
    }

    InputImage::SPtr resolveInputImage(std::size_t hash) override
    {
        return getImageFromInputImageCache(hash);
    }

    std::size_t bytesPerPixel(const SubstanceTexture& texture) const override
    {
        return getBytePerPixel(texture.pixelFormat);
    }

    std::pair<InputImage::SPtr, std::size_t> loadInputImageCacheEntry(
      const HioImageSharedPtr& image) override
    {
        return toInputImage(image);
    }

    std::size_t inputImageSize(const InputImage::SPtr& image,
                               std::size_t /*storedSize*/) const override
    {
        InputImage::ScopedAccess access(image);
        return access.getSize();
    }

    bool describeResult(RenderResultImage& result,
                        HioImage::SourceColorSpace sourceColorSpace,
                        const std::string& debugName,
                        EngineImageDescriptor& outDescriptor,
                        EngineImageBuffer& /*ownedBuffer*/) override
    {
        unsigned char pixelFormat = result.getTexture().pixelFormat;
        const bool isSRGB = [&]() -> bool {
            switch (sourceColorSpace) {
                case HioImage::SourceColorSpace::Auto:
                    return (pixelFormat & Substance_PF_sRGB) != 0;
                case HioImage::SourceColorSpace::SRGB:
                    return true;
                case HioImage::SourceColorSpace::Raw:
                    return false;
                default:
                    TF_RUNTIME_ERROR("Unsupported color space");
                    return false;
            }
        }();
        std::tie(outDescriptor.format, outDescriptor.isColorSpaceSRGB) =
          getFormatDescription(debugName, pixelFormat, isSRGB);
        outDescriptor.bytePerPixel = static_cast<int>(getBytePerPixel(pixelFormat));
        if (outDescriptor.format == HioFormatInvalid || outDescriptor.bytePerPixel <= 0) {
            TF_RUNTIME_ERROR("SbsarRender: Invalid output texture format for %s",
                             debugName.c_str());
            return false;
        }
        return true;
    }

    const char* getResultBuffer(RenderResultImage& result,
                                const EngineImageBuffer& /*ownedBuffer*/) const override
    {
        return reinterpret_cast<const char*>(result.getTexture().buffer);
    }
};

} // namespace

IEngineBackend&
getEngineBackend()
{
    static BlendEngineBackend backend;
    return backend;
}

}
