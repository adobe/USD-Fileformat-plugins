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

#include <assetResolver/sbsarImage.h>

#include <assetPath/assetPathParser.h>
#include <assetResolver/sbsarPackageResolver.h>
#include <sbsarDebug.h>
#include <sbsarEngine/engineBackend.h>
#include <sbsarEngine/sbsarRenderThread.h>

#include <substance/engineid.h>

#include "pxr/base/tf/diagnostic.h"
#include "pxr/base/tf/pathUtils.h"
#include "pxr/imaging/hio/types.h"
#include "pxr/usd/ar/asset.h"
#include "pxr/usd/ar/packageUtils.h"
#include "pxr/usd/ar/resolver.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdlib.h>
#include <tuple>

PXR_NAMESPACE_USING_DIRECTIVE

namespace {
//! Metadata tokens used to collaborate with the Renderer.
//! Allow to share the internal pixel buffer with the renderer.
const PXR_NS::TfToken cTfToken_internalPixelBuffer("internalPixelBuffer");
}

SbsarImage::SbsarImage()
  : mFilename()
{}

SbsarImage::~SbsarImage() = default;

const std::string&
SbsarImage::GetFilename() const
{
    return mFilename;
}

int
SbsarImage::GetWidth() const
{
    return mRenderResultImage->getTexture().level0Width;
}

int
SbsarImage::GetHeight() const
{
    return mRenderResultImage->getTexture().level0Height;
}

PXR_NS::HioFormat
SbsarImage::GetFormat() const
{
#ifdef FIX_STORM_16BIT
    if (mFormat == PXR_NS::HioFormatUInt16Vec4)
        return PXR_NS::HioFormatUNorm8Vec4;
    if (mFormat == PXR_NS::HioFormatUInt16Vec3)
        return PXR_NS::HioFormatUNorm8Vec3;
    if (mFormat == PXR_NS::HioFormatUInt16)
        return PXR_NS::HioFormatUNorm8;
#endif

    return mFormat;
}

int
SbsarImage::GetBytesPerPixel() const
{
#ifdef FIX_STORM_16BIT
    if (mFormat == PXR_NS::HioFormatUInt16Vec4 || mFormat == PXR_NS::HioFormatUInt16Vec3 ||
        mFormat == PXR_NS::HioFormatUInt16)
        return mBytePerPixel / 2;
#endif
    return mBytePerPixel;
}

int
SbsarImage::GetNumMipLevels() const
{
    return 1;
}

bool
SbsarImage::IsColorSpaceSRGB() const
{
    return mIsColorSpaceSRGB;
}

bool
SbsarImage::GetMetadata(const PXR_NS::TfToken& key, PXR_NS::VtValue* value) const
{
    if (key == cTfToken_internalPixelBuffer) {
        *value = VtValue(_GetBuffer());
        return true;
    }
    if (!mRenderResultImage) {
        return false;
    }
    return adobe::usd::sbsar::getEngineBackend().getExtraMetadata(
      *mRenderResultImage,
      key,
      [this] { return _GetBuffer(); },
      mFormat == GetFormat(),
      mIsColorSpaceSRGB,
      *value);
}

bool
SbsarImage::GetSamplerMetadata(PXR_NS::HioAddressDimension /*dim*/,
                               PXR_NS::HioAddressMode* /*param*/) const
{
    return false;
}

bool
SbsarImage::Read(const StorageSpec& storage)
{
    if (storage.width != GetWidth() || storage.height != GetHeight()) {
        TF_RUNTIME_ERROR("storage size does not match image size");
        return false;
    }

    assert(storage.format == GetFormat());
    if (storage.format != GetFormat()) {
        TF_RUNTIME_ERROR("format does not match");
        return false;
    }

    const char* buffer = _GetBuffer();
    if (!storage.data || !buffer || storage.width <= 0 || storage.height <= 0 ||
        mBytePerPixel <= 0) {
        TF_RUNTIME_ERROR("image storage is invalid");
        return false;
    }

    const std::size_t width = static_cast<std::size_t>(storage.width);
    const std::size_t height = static_cast<std::size_t>(storage.height);
    const std::size_t bytesPerPixel = static_cast<std::size_t>(mBytePerPixel);
    if (width > std::numeric_limits<std::size_t>::max() / bytesPerPixel) {
        TF_RUNTIME_ERROR("image row size exceeds addressable memory");
        return false;
    }
    const std::size_t rowSize = width * bytesPerPixel;
    if (height > std::numeric_limits<std::size_t>::max() / rowSize) {
        TF_RUNTIME_ERROR("image size exceeds addressable memory");
        return false;
    }
    const std::size_t imageSize = height * rowSize;

// Storm does not seems to support 16 bits integer inputs
#ifdef FIX_STORM_16BIT
    if (mFormat == PXR_NS::HioFormatUInt16Vec4 || mFormat == PXR_NS::HioFormatUInt16Vec3 ||
        mFormat == PXR_NS::HioFormatUInt16) {
        uint8_t* dstData = reinterpret_cast<uint8_t*>(storage.data);
        const uint16_t* srcData = reinterpret_cast<const uint16_t*>(buffer);
        const std::size_t channelCount = bytesPerPixel / sizeof(uint16_t);
        const std::size_t rowChannelCount = width * channelCount;
        for (std::size_t row = 0; row < height; ++row) {
            const std::size_t sourceRow = storage.flipped ? height - 1 - row : row;
            for (std::size_t column = 0; column < rowChannelCount; ++column) {
                float f = static_cast<float>(srcData[column + sourceRow * rowChannelCount]) /
                          std::numeric_limits<uint16_t>::max();
                dstData[column + row * rowChannelCount] =
                  static_cast<uint8_t>(std::round(std::numeric_limits<uint8_t>::max() * f));
            }
        }
        return true;
    }
#endif

    if (storage.flipped) {
        // copy line by line in a reverse order
        uint8_t* dstData = reinterpret_cast<uint8_t*>(storage.data);
        const uint8_t* srcData = reinterpret_cast<const uint8_t*>(buffer);
        for (std::size_t row = 0; row < height; ++row) {
            memcpy(dstData + row * rowSize, srcData + (height - 1 - row) * rowSize, rowSize);
        }
    } else {
        memcpy(storage.data, buffer, imageSize);
    }

    return true;
}

bool
SbsarImage::ReadCropped(int const /*cropTop*/,
                        int const /*cropBottom*/,
                        int const /*cropLeft*/,
                        int const /*cropRight*/,
                        const StorageSpec& /*storage*/)
{
    TF_RUNTIME_ERROR("SbsarImage::ReadCropped not implemented");
    // NOT implemented
    return false;
}

bool
SbsarImage::Write(const StorageSpec& /*storage*/, const PXR_NS::VtDictionary& /*metadata*/)
{
    TF_RUNTIME_ERROR("SbsarImage::Write not implemented");
    // NOT implemented
    return false;
}

bool
SbsarImage::_OpenForReading(const std::string& filename,
                            int /*subimage*/,
                            int /*mip*/,
                            SourceColorSpace sourceColorSpace,
                            bool /*suppressErrors*/)
{
    std::shared_ptr<ArAsset> asset =
      PXR_NS::ArGetResolver().OpenAsset(PXR_NS::ArResolvedPath(filename));
    if (!asset) {
        TF_RUNTIME_ERROR("Fail to retrieve asset %s", filename.c_str());
        return false;
    }

    mSbsarAsset = std::dynamic_pointer_cast<adobe::usd::sbsar::SbsarAsset>(asset);
    if (!mSbsarAsset) {
        TF_RUNTIME_ERROR("Fail to cast file %s to SbsarAsset", filename.c_str());
        return false;
    }

    // Store the file name
    mFilename = filename;

    // Render the textures
    mRenderResultImage = adobe::usd::sbsar::renderSbsarAsset(mSbsarAsset->GetPackagePath(),
                                                             mSbsarAsset->GetPackagedPathNoExt());
    if (!mRenderResultImage) {
        // No error logged here intentionally. File-missing failures are already caught and
        // reported above (OpenAsset / dynamic_pointer_cast). If we reach this point the sbsar
        // package exists but the render returned no result — this is the expected outcome when
        // an sbsar image input has no image connected (empty/undefined). Genuine render failures
        // (engine errors, shutdown, timeout) are already logged inside renderSbsarAsset /
        // requestRender, so a second log here would be redundant noise for both cases.
        return false;
    }

    adobe::usd::sbsar::EngineImageDescriptor descriptor;
    if (!adobe::usd::sbsar::getEngineBackend().describeResult(
          *mRenderResultImage, sourceColorSpace, filename, descriptor, mOwnedBuffer)) {
        return false;
    }
    mFormat = descriptor.format;
    mIsColorSpaceSRGB = descriptor.isColorSpaceSRGB;
    mBytePerPixel = descriptor.bytePerPixel;
    return true;
}

bool
SbsarImage::_OpenForWriting(const std::string& /*filename*/)
{
    TF_RUNTIME_ERROR("SbsarImage::_OpenForWriting not implemented");
    // NOT implemented
    return false;
}

const char*
SbsarImage::_GetBuffer() const
{
    return adobe::usd::sbsar::getEngineBackend().getResultBuffer(*mRenderResultImage, mOwnedBuffer);
}

TF_REGISTRY_FUNCTION(TfType)
{
    // TODO namespace
    using Image = SbsarImage;
    TfType t = TfType::Define<Image, TfType::Bases<Image::Base>>();
    t.SetFactory<HioImageFactory<Image>>();
}
