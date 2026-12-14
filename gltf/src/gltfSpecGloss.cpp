/*
Copyright 2023 Adobe. All rights reserved.
This file is licensed to you under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License. You may obtain a copy
of the License at http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software distributed under
the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR REPRESENTATIONS
OF ANY KIND, either express or implied. See the License for the specific language
governing permissions and limitations under the License.
*/
#include "gltfSpecGloss.h"
#include "debugCodes.h"
#include "gltfImport.h"
#include "importGltfContext.h"
#include <fileformatutils/common.h>
#include <fileformatutils/images.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

using namespace PXR_NS;

namespace adobe::usd {

namespace { // anonymous

inline float
_clamp01(float value)
{
    return std::min(1.0f, std::max(0.0f, value));
}

inline float
_lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

inline float
_getBrightness(const float* color)
{
    return std::sqrt(0.299f * color[0] * color[0] + 0.587f * color[1] * color[1] +
                     0.114f * color[2] * color[2]);
}

constexpr float dielectricSpecularReflectance = 0.04f;

bool
_hasMetalness(const float* specular)
{
    float specularBrightness = _getBrightness(specular);
    return specularBrightness >= dielectricSpecularReflectance;
}

float
_solveMetallic(const float* diffuse, const float* specular, float oneMinusSpecularStrength)
{
    // The formula to compute the metallic value was taken from
    // https://learn.microsoft.com/en-us/azure/remote-rendering/reference/material-mapping
    float specularBrightness = _getBrightness(specular);
    if (specularBrightness < dielectricSpecularReflectance) {
        return 0.0f;
    }
    float diffuseBrightness = _getBrightness(diffuse);
    float a = dielectricSpecularReflectance;
    float b =
      diffuseBrightness * oneMinusSpecularStrength / (1.0f - dielectricSpecularReflectance) +
      specularBrightness - 2.0f * dielectricSpecularReflectance;
    float c = dielectricSpecularReflectance - specularBrightness;
    float D = std::max(0.0f, b * b - 4.0f * a * c);
    float d = std::sqrt(D);
    float v = (-b + d) / (2.0f * a);
    return _clamp01(v);
}

void
_convertToMetallicRoughness(const float* diffuse,
                            const float* specular,
                            float* newDiffuse,
                            float* metallic)
{
    // Use formala defined by "KHR_materials_pbrSpecularGlossiness" spec for converting
    // from SpecularGlossiness to MetallicRoughness.
    // The formula was taken from the PbrUtilities.ConvertToMetallicRoughness Javascript
    // function found in
    // https://kcoley.github.io/glTF/extensions/2.0/Khronos/KHR_materials_pbrSpecularGlossiness/examples/convert-between-workflows-bjs/
    // and also documented in
    // https://learn.microsoft.com/en-us/azure/remote-rendering/reference/material-mapping

    constexpr float epsilon = 1e-4f;
    float specularStrength = std::max({ specular[0], specular[1], specular[2] });
    float oneMinusSpecularStrength = 1.0f - specularStrength;
    float m = _solveMetallic(diffuse, specular, oneMinusSpecularStrength);

    float diffuseScale = oneMinusSpecularStrength / (1.0f - dielectricSpecularReflectance) /
                         std::max(epsilon, 1.0f - m);
    float specularDiff = dielectricSpecularReflectance * (1.0f - m);
    float specularScale = 1.0f / std::max(epsilon, m);

    float m2 = m * m; // metallic squared
    *metallic = m;
    newDiffuse[0] =
      _clamp01(_lerp(diffuse[0] * diffuseScale, (specular[0] - specularDiff) * specularScale, m2));
    newDiffuse[1] =
      _clamp01(_lerp(diffuse[1] * diffuseScale, (specular[1] - specularDiff) * specularScale, m2));
    newDiffuse[2] =
      _clamp01(_lerp(diffuse[2] * diffuseScale, (specular[2] - specularDiff) * specularScale, m2));
}

std::string
_toHexString(unsigned int val)
{
    std::ostringstream oss;
    oss << std::hex << val;
    return oss.str();
}

std::string
_genImageName(const std::string& basename, int image1, int image2)
{
    return basename + "-" + _toHexString(image1) + "-" + _toHexString(image2);
}

// Returns a suffix identifying a factor exactly, by the bits of its components, for the names of
// generated images, which have the factors baked in. tag distinguishes the factors of a name. The
// default unit factor has no suffix, which keeps the names of the most common conversions short.
std::string
_factorSuffix(const char* tag, const GfVec4f& factor)
{
    if (factor == GfVec4f(1.0f)) {
        return std::string();
    }
    std::string suffix = std::string("-") + tag;
    for (size_t i = 0; i < 4; ++i) {
        uint32_t bits = 0;
        std::memcpy(&bits, &factor[i], sizeof(bits));
        suffix += (i == 0 ? "" : "_") + _toHexString(bits);
    }
    return suffix;
}

// Maps a texture wrap mode token to the matching resampling wrap mode. glTF textures repeat by
// default.
ImageWrap
_imageWrap(const TfToken& wrap)
{
    if (wrap == AdobeTokens->clamp) {
        return ImageWrap::Clamp;
    }
    if (wrap == AdobeTokens->mirror) {
        return ImageWrap::Mirror;
    }
    return ImageWrap::Repeat;
}

// Makes input, a copy of a source texture input, read the given channel of a generated image. The
// texture coordinate set, wrap modes and transform of the source are kept, as the generated image
// is laid out like its source. The scale and bias are reset, as the factors are baked into the
// generated image.
void
_setGeneratedImage(Input& input, int imageIndex, const TfToken& channel, const TfToken& colorspace)
{
    input.image = imageIndex;
    input.value = VtValue();
    input.channel = channel;
    input.colorspace = colorspace;
    input.scale = kDefaultTexScale;
    input.bias = kDefaultTexBias;
}

// Converts the rgb channels of an sRGB encoded image to linear space, in place, and multiplies
// them by the rgb components of factor, a linear space RGBA multiplier such as the glTF
// diffuseFactor, or the specularFactor with the glossinessFactor in alpha. The alpha channel, if
// any, is multiplied by the alpha factor without color space conversion, since opacity and
// glossiness are linear. Any further channels are left untouched.
void
_linearizeAndScale(Image& image, const GfVec4f& factor)
{
    const size_t numPixels = static_cast<size_t>(image.width) * image.height;
    const int channels = image.channels;
    float* pixel = image.pixels.data();
    for (size_t i = 0; i < numPixels; ++i, pixel += channels) {
        pixel[0] = srgbToLinear(pixel[0]) * factor[0];
        pixel[1] = srgbToLinear(pixel[1]) * factor[1];
        pixel[2] = srgbToLinear(pixel[2]) * factor[2];
        if (channels >= 4) {
            pixel[3] *= factor[3];
        }
    }
}

// Applies the specular-glossiness to metallic-roughness conversion to numPixels pixels. The
// diffuse and specular sources are in linear space, already scaled by their factors, and a source
// step of 0 repeats a single constant value. Either destination may be null to skip it; the
// opacity source is only read when writing the diffuse destination. Results are converted back to
// sRGB as they are written, since unlike the sources they are never resampled.
void
_convertPixelsToMetallicRoughness(size_t numPixels,
                                  const float* diffuseSrc,
                                  int diffuseSrcStep,
                                  const float* opacitySrc,
                                  int opacitySrcStep,
                                  const float* specularSrc,
                                  int specularSrcStep,
                                  float* diffuseDst,
                                  int diffuseDstChannels,
                                  float* mrDst,
                                  bool& hasTransparency)
{
    for (size_t i = 0; i < numPixels; ++i) {
        float diffuseResult[3];
        float metallic;
        _convertToMetallicRoughness(diffuseSrc, specularSrc, diffuseResult, &metallic);

        if (diffuseDst) {
            // convert diffuse back to sRGB
            diffuseDst[0] = linearToSRGB(diffuseResult[0]);
            diffuseDst[1] = linearToSRGB(diffuseResult[1]);
            diffuseDst[2] = linearToSRGB(diffuseResult[2]);
            if (*opacitySrc < 1.0f)
                hasTransparency = true;
            if (diffuseDstChannels == 4)
                diffuseDst[3] = *opacitySrc; // preserve opacity
            diffuseDst += diffuseDstChannels;
        }
        if (mrDst) {
            // The alpha channel of specularSrc contains glossiness, convert it to roughness and
            // assign to green channel. Assign metallic to the blue channel. Yes, we do need to
            // convert metallic from linear to srgb.
            mrDst[0] = 0.0f;
            mrDst[1] = 1.0f - specularSrc[3];
            mrDst[2] = linearToSRGB(metallic);
            mrDst += 3;
        }

        diffuseSrc += diffuseSrcStep;
        opacitySrc += opacitySrcStep;
        specularSrc += specularSrcStep;
    }
}

// Computes the new diffuse and metallic-roughness images from the specular-glossiness inputs.
// At least one of the diffuse or specular images must be non empty. The new diffuse image has the
// size of the diffuse source and the metallic-roughness image has the size of the specular source
// (or both have the size of the only source present). Diffuse and specular texels are paired by
// their normalized texture coordinates, so when both sources are present with different sizes,
// each one is resampled to the size of the other, with its own wrap modes, to compute the result
// at that size.
// The source images are modified: they are linearized and scaled by the factors.
// The factors are the linear space KHR_materials_pbrSpecularGlossiness material factors:
// diffuseFactor is the RGBA diffuseFactor, and specularGlossFactor holds the specularFactor in rgb
// and the glossinessFactor in alpha. Each factor multiplies its image, or replaces it if absent,
// so the alpha factors scale the opacity and glossiness of an image with an alpha channel, and
// provide them for an image without one.
bool
_convertSpecularGlossToMetalicRough(Image& diffuseSrcImage,       // image is in srgb space
                                    const GfVec4f& diffuseFactor, // factors are linear
                                    ImageWrap diffuseWrapS,
                                    ImageWrap diffuseWrapT,
                                    Image& specularSrcImage,            // image is in srgb space
                                    const GfVec4f& specularGlossFactor, // factors are linear
                                    ImageWrap specularWrapS,
                                    ImageWrap specularWrapT,
                                    Image& diffuseDstImage,
                                    Image& mrDstImage,
                                    bool& hasTransparency)
{
    const bool hasDiffuseTexture = !diffuseSrcImage.isEmpty();
    const bool hasSpecularTexture = !specularSrcImage.isEmpty();

    if (!hasDiffuseTexture && !hasSpecularTexture) {
        return false;
    }

    if (hasDiffuseTexture)
        _linearizeAndScale(diffuseSrcImage, diffuseFactor);
    if (hasSpecularTexture)
        _linearizeAndScale(specularSrcImage, specularGlossFactor);

    const Image& diffuseGrid = hasDiffuseTexture ? diffuseSrcImage : specularSrcImage;
    const Image& mrGrid = hasSpecularTexture ? specularSrcImage : diffuseSrcImage;

    const bool srcHasAlpha = hasDiffuseTexture && diffuseSrcImage.channels == 4;

    // If there is constant unit opactiy, we only need 3 channels for the diffuse dst image
    const bool dstHasAlpha = srcHasAlpha || diffuseFactor[3] != 1.0f;
    const int dstImageChannels = dstHasAlpha ? 4 : 3;

    if (!diffuseDstImage.allocate(diffuseGrid.width, diffuseGrid.height, dstImageChannels) ||
        !mrDstImage.allocate(mrGrid.width, mrGrid.height, 3)) {
        return false;
    }

    // Get pointers to the src pixels. Missing textures are replaced by their constant factor, and
    // a missing opacity channel by the constant opacity factor, with a step of 0.
    const float* diffuseSrc =
      hasDiffuseTexture ? diffuseSrcImage.pixels.data() : diffuseFactor.data();
    const int diffuseSrcStep = hasDiffuseTexture ? diffuseSrcImage.channels : 0;
    const float constOpacityValue = diffuseFactor[3];
    const float* opacitySrc = srcHasAlpha ? diffuseSrc + 3 : &constOpacityValue;
    const int opacitySrcStep = srcHasAlpha ? diffuseSrcImage.channels : 0;
    const float* specularSrc =
      hasSpecularTexture ? specularSrcImage.pixels.data() : specularGlossFactor.data();
    const int specularSrcStep = hasSpecularTexture ? specularSrcImage.channels : 0;

    hasTransparency = false;

    if (diffuseGrid.width == mrGrid.width && diffuseGrid.height == mrGrid.height) {
        _convertPixelsToMetallicRoughness(static_cast<size_t>(diffuseGrid.width) *
                                            diffuseGrid.height,
                                          diffuseSrc,
                                          diffuseSrcStep,
                                          opacitySrc,
                                          opacitySrcStep,
                                          specularSrc,
                                          specularSrcStep,
                                          diffuseDstImage.pixels.data(),
                                          dstImageChannels,
                                          mrDstImage.pixels.data(),
                                          hasTransparency);
        return true;
    }

    // Both textures are present but their sizes differ. Compute each result in its own pass, at
    // the size of its source, releasing each resampled image before allocating the next one.
    // Resampling into a temporary copy, rather than sampling the other source in place for each
    // output pixel, costs one extra image the size of the output being computed, but keeps the
    // filtering in imageResample(). Along an enlarged axis this gives the same values as linear
    // interpolation in place, and along a shrunk axis it's properly filtered, which in place
    // sampling would need its own area filter for. If the memory becomes a problem for very large
    // textures, sampling in place (not implemented) could replace the copies.
    // Each source is resampled with its own texture wrap modes.
    {
        Image specularResampled;
        if (!imageResample(specularSrcImage,
                           diffuseSrcImage.width,
                           diffuseSrcImage.height,
                           specularResampled,
                           specularWrapS,
                           specularWrapT)) {
            return false;
        }
        _convertPixelsToMetallicRoughness(static_cast<size_t>(diffuseSrcImage.width) *
                                            diffuseSrcImage.height,
                                          diffuseSrc,
                                          diffuseSrcStep,
                                          opacitySrc,
                                          opacitySrcStep,
                                          specularResampled.pixels.data(),
                                          specularResampled.channels,
                                          diffuseDstImage.pixels.data(),
                                          dstImageChannels,
                                          nullptr,
                                          hasTransparency);
    }
    {
        Image diffuseResampled;
        if (!imageResample(diffuseSrcImage,
                           specularSrcImage.width,
                           specularSrcImage.height,
                           diffuseResampled,
                           diffuseWrapS,
                           diffuseWrapT)) {
            return false;
        }
        _convertPixelsToMetallicRoughness(static_cast<size_t>(specularSrcImage.width) *
                                            specularSrcImage.height,
                                          diffuseResampled.pixels.data(),
                                          diffuseResampled.channels,
                                          nullptr,
                                          0,
                                          specularSrc,
                                          specularSrcStep,
                                          nullptr,
                                          0,
                                          mrDstImage.pixels.data(),
                                          hasTransparency);
    }
    return true;
}

// convert color component expected to be in the range [0,1] to the range [0,255]
inline int
_toint255(float f)
{
    return (int)(f * 255);
}

// convert rgb components of color to 24 bit int. This will be used as a uniqueness key
// for naming the generated textures
int
_getIntegerKey(const GfVec4f& color)
{
    return (_toint255(color[0]) << 16) + (_toint255(color[1]) << 8) + _toint255(color[2]);
}

} // end anonymous namespace

bool
translateSpecularGlossinessToMetallicRoughness(ImportGltfContext& ctx,
                                               std::unordered_map<std::string, int>& cache,
                                               const Input& diffuseIn,
                                               const Input& specularIn,
                                               const Input& opacityIn,
                                               const std::string& alphaMode,
                                               Input& diffuseOut,
                                               Input& opacityOut,
                                               Input& metallicOut,
                                               Input& roughnessOut)
{
    // we expect the diffuse and specular factors are stored in the value of the diffuse and
    // specular inputs
    if (!diffuseIn.value.IsEmpty() && !diffuseIn.value.IsHolding<GfVec4f>())
        return false;
    if (!specularIn.value.IsEmpty() && !specularIn.value.IsHolding<GfVec4f>())
        return false;

    GfVec4f diffuseFactor = diffuseIn.value.Get<GfVec4f>();
    GfVec4f specularGlossFactor = specularIn.value.Get<GfVec4f>();

    // Use the diffuse and opacity inputs, with no metalness and a roughness based on the
    // glossiness factor alone. A diffuse texture input doesn't include the RGB diffuse factor,
    // which is applied as its scale. Without a diffuse texture, the diffuse input only holds the
    // RGBA diffuse factor, which is split into a color and an opacity like for solid colors below.
    auto useDiffuseOnly = [&]() {
        if (diffuseIn.image >= 0) {
            diffuseOut = diffuseIn;
            diffuseOut.scale[0] *= diffuseFactor[0];
            diffuseOut.scale[1] *= diffuseFactor[1];
            diffuseOut.scale[2] *= diffuseFactor[2];
            opacityOut = opacityIn;
        } else {
            diffuseOut.image = -1;
            diffuseOut.value = GfVec3f(diffuseFactor[0], diffuseFactor[1], diffuseFactor[2]);
            opacityOut.image = -1;
            opacityOut.value = diffuseFactor[3];
        }
        metallicOut.image = -1;
        metallicOut.value = 0.0f;
        roughnessOut.image = -1;
        roughnessOut.value = 1.0f - specularGlossFactor[3];
    };

    if (diffuseIn.image < 0 && specularIn.image < 0) {

        // Handle simple case of solid colors only
        GfVec3f newDiffuse;
        float newMetallic;
        _convertToMetallicRoughness(
          diffuseFactor.data(), specularGlossFactor.data(), newDiffuse.data(), &newMetallic);
        diffuseOut.image = -1;
        diffuseOut.value = newDiffuse;
        opacityOut.image = -1;
        opacityOut.value = diffuseFactor[3];
        metallicOut.image = -1;
        metallicOut.value = linearToSRGB(newMetallic);
        roughnessOut.image = -1;
        roughnessOut.value = 1.0f - specularGlossFactor[3];
        return true;

    } else if (specularIn.image < 0 && !_hasMetalness(specularGlossFactor.data())) {

        // This case is for when specular factors are all near zero. We simply use the diffuse and
        // opacity inputs
        useDiffuseOnly();
        return true;

    } else if (diffuseIn.image >= 0 && specularIn.image >= 0 &&
               (diffuseIn.uvIndex != specularIn.uvIndex ||
                diffuseIn.uvRotation != specularIn.uvRotation ||
                diffuseIn.uvScale != specularIn.uvScale ||
                diffuseIn.uvTranslation != specularIn.uvTranslation)) {

        // The conversion pairs diffuse and specular texels at the same texture coordinates, which
        // is only meaningful if both textures are mapped the same way
        TF_WARN("Diffuse and specular textures use different texture coordinates or transforms. "
                "Cannot convert from specular-gloss to metallic-roughness. Dropping specular");
        useDiffuseOnly();
        return true;

    } else {

        Image diffuseSrcImage;
        Image specularSrcImage;

        // read the diffuse image (if present)
        if (diffuseIn.image >= 0) {
            const ImageAsset& diffuseImageAsset = ctx.usd->images[diffuseIn.image];
            diffuseSrcImage.read(diffuseImageAsset);
            // if the diffuse image is not rgb, read it again with a forced set of channels
            if (diffuseSrcImage.channels < 3) {
                diffuseSrcImage.read(diffuseImageAsset, diffuseSrcImage.channels < 2 ? 3 : 4);
            }
        }

        // read the specular image (if present)
        if (specularIn.image >= 0) {
            const ImageAsset& specularImageAsset = ctx.usd->images[specularIn.image];
            specularSrcImage.read(specularImageAsset, 4);
        }

        // define keys for diffuse and specular components
        int diffuseKey = diffuseIn.image >= 0 ? diffuseIn.image : _getIntegerKey(diffuseFactor);
        int specularKey =
          specularIn.image >= 0 ? specularIn.image : _getIntegerKey(specularGlossFactor);

        // create texture names. We will use these to determine uniqueness and detect
        // previous conversions. The factors are baked into the generated images, so they are part
        // of the names, exactly, even when textures are present. Textures of different sizes are
        // resampled with their wrap modes, which affect the edge pixels, so then those are too.
        const bool resampled = !diffuseSrcImage.isEmpty() && !specularSrcImage.isEmpty() &&
                               (diffuseSrcImage.width != specularSrcImage.width ||
                                diffuseSrcImage.height != specularSrcImage.height);
        const std::string wrapSuffix =
          resampled ? "-w" + std::to_string(static_cast<int>(_imageWrap(diffuseIn.wrapS))) +
                        std::to_string(static_cast<int>(_imageWrap(diffuseIn.wrapT))) +
                        std::to_string(static_cast<int>(_imageWrap(specularIn.wrapS))) +
                        std::to_string(static_cast<int>(_imageWrap(specularIn.wrapT)))
                    : std::string();
        const std::string factorSuffix =
          _factorSuffix("d", diffuseFactor) + _factorSuffix("s", specularGlossFactor) + wrapSuffix;
        std::string diffuseTextureName =
          _genImageName("specgloss-diffuse", diffuseKey, specularKey) + factorSuffix;
        std::string metallicRoughnessTextureName =
          _genImageName("specgloss-mr", diffuseKey, specularKey) + factorSuffix;
        // Whether the generated diffuse image has transparency is cached along with the images
        const std::string transparencyKey = diffuseTextureName + ":hasTransparency";

        // lookup texture names in cache to see if the combination of diffuse and specular
        // textures/factors have already been processed
        int diffuseImageIndex = lookupTexture(cache, diffuseTextureName);
        int mrImageIndex = lookupTexture(cache, metallicRoughnessTextureName);

        bool hasTransparency = lookupTexture(cache, transparencyKey) == 1;

        // the textures are not in the cache so we need to create them
        if (diffuseImageIndex < 0 || mrImageIndex < 0) {
            Image diffuseDstImage;
            Image metallicRoughnessDstImage;

            if (!_convertSpecularGlossToMetalicRough(diffuseSrcImage,
                                                     diffuseFactor,
                                                     _imageWrap(diffuseIn.wrapS),
                                                     _imageWrap(diffuseIn.wrapT),
                                                     specularSrcImage,
                                                     specularGlossFactor,
                                                     _imageWrap(specularIn.wrapS),
                                                     _imageWrap(specularIn.wrapT),
                                                     diffuseDstImage,
                                                     metallicRoughnessDstImage,
                                                     hasTransparency)) {
                TF_WARN("Failed to convert the diffuse and specular textures from specular-gloss "
                        "to metallic-roughness. Dropping specular");
                useDiffuseOnly();
                return true;
            }

            // create the new diffuse USD image
            ctx.usd->reserveImages(2);
            auto [usdDiffuseImageIndex, usdDiffuseImage] = ctx.usd->addImage();
            usdDiffuseImage.name = diffuseTextureName;
            usdDiffuseImage.uri = diffuseTextureName + ".png";
            usdDiffuseImage.format = ImageFormatPng;
            diffuseDstImage.write(usdDiffuseImage);
            cache[diffuseTextureName] = usdDiffuseImageIndex;
            diffuseImageIndex = usdDiffuseImageIndex;

            // create the new metallicRoughness USD image
            auto [usdMetallicImageIndex, usdMRImage] = ctx.usd->addImage();
            usdMRImage.name = metallicRoughnessTextureName;
            usdMRImage.uri = metallicRoughnessTextureName + ".png";
            usdMRImage.format = ImageFormatPng;
            metallicRoughnessDstImage.write(usdMRImage);
            cache[metallicRoughnessTextureName] = usdMetallicImageIndex;
            mrImageIndex = usdMetallicImageIndex;
            cache[transparencyKey] = hasTransparency ? 1 : 0;
        }

        // for the new diffuse and opacity Inputs, use the texture coordinates, wrapping and 2d
        // transforms of one of the diffuse or specular inputs (preferably the diffuse input)
        diffuseOut = diffuseIn.image >= 0 ? diffuseIn : specularIn;
        _setGeneratedImage(diffuseOut, diffuseImageIndex, AdobeTokens->rgb, AdobeTokens->sRGB);

        if (hasTransparency && alphaMode != "OPAQUE") {
            opacityOut = diffuseOut;
            _setGeneratedImage(opacityOut, diffuseImageIndex, AdobeTokens->a, AdobeTokens->raw);
        } else {
            opacityOut.image = -1;
            opacityOut.value = VtValue();
        }

        // for the new metallic and roughness Inputs, use the texture coordinates, wrapping and 2d
        // transforms of one of the diffuse or specular inputs (preferably the specular input)
        metallicOut = specularIn.image >= 0 ? specularIn : diffuseIn;
        roughnessOut = specularIn.image >= 0 ? specularIn : diffuseIn;

        // metallic uses the b channel
        _setGeneratedImage(metallicOut, mrImageIndex, AdobeTokens->b, AdobeTokens->raw);

        // roughness uses the g channel
        _setGeneratedImage(roughnessOut, mrImageIndex, AdobeTokens->g, AdobeTokens->raw);
    }

    return true;
}

} // end namespace adobe::usd
