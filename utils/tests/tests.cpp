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
#include <common_gtest_main.h>
#include <fileformatutils/test.h>
#include <gtest/gtest.h>

#include <fileformatutils/featureFlags.h>
#include <fileformatutils/geometry.h>
#include <fileformatutils/images.h>
#include <fileformatutils/layerRead.h>
#include <fileformatutils/layerReadMaterial.h>
#include <fileformatutils/layerWriteSdfData.h>
#include <fileformatutils/layerWriteShared.h>
#include <fileformatutils/materials.h>
#include <fileformatutils/naming.h>
#include <fileformatutils/sdfUtils.h>
#include <fileformatutils/usdData.h>

#include <pxr/base/arch/fileSystem.h>
#include <pxr/base/gf/math.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/base/work/threadLimits.h>
#include <pxr/usd/sdf/abstractData.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/data.h>
#include <pxr/usd/sdf/fileFormat.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/xformOp.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdShade/input.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdShade/utils.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <random>
#include <tuple>

// Set to true to (re-)generate USDA baselines, false to compare against them
constexpr bool UPDATE_USDA_BASELINES = false;

// Set to true to dump the output next to the baselines if a comparison fails
constexpr bool DUMP_FAILED_USDA_OUTPUT = false;

// Macro to compare against or generate a USDA baseline
#define ASSERT_USDA(usdaLayer, baselinePath) \
    ASSERT_TRUE(assertUsda(usdaLayer, baselinePath, UPDATE_USDA_BASELINES, DUMP_FAILED_USDA_OUTPUT))

// assetDir comes from common_gtest_args.h: "./" by default, or the "-a <dir>" argument.
// When running outside ctest (e.g. from VSCode), pass "-a <repo>/utils/tests/".

PXR_NAMESPACE_USING_DIRECTIVE

using namespace adobe::usd;

// This class is here to expose the protected SdfFileFormat::_SetLayerData function to this test
class TestFileFormat : public SdfFileFormat
{
public:
    static void SetLayerData(SdfLayer* layer, SdfAbstractDataRefPtr& data)
    {
        SdfFileFormat::_SetLayerData(layer, data);
    }
};

Material&
fillGeneralTestMaterial(UsdData& data)
{
    Material& m = data.addMaterial().second;
    m.name = "GeneralTestMaterial";
    m.displayName = "General Test Material";

    // Set every input to a constant value
    m.useSpecularWorkflow = Input{ VtValue(1) };
    m.diffuseColor = Input{ VtValue(GfVec3f(1.0f, 0.5f, 0.25f)) };
    m.emissiveColor = Input{ VtValue(GfVec3f(1.0f, 0.5f, 0.25f)) };
    m.specularLevel = Input{ VtValue(0.5f) };
    m.specularColor = Input{ VtValue(GfVec3f(1.0f, 0.0f, 1.0f)) };
    m.normal = Input{ VtValue(GfVec3f(0.5f, 0.5f, 0.5f)) };
    m.normalScale = Input{ VtValue(0.5f) };
    m.metallic = Input{ VtValue(0.22f) };
    m.roughness = Input{ VtValue(0.66f) };
    m.clearcoat = Input{ VtValue(0.55f) };
    m.clearcoatColor = Input{ VtValue(GfVec3f(1.0f, 1.0f, 0.0f)) };
    m.clearcoatRoughness = Input{ VtValue(0.44f) };
    m.clearcoatIor = Input{ VtValue(1.33f) };
    m.clearcoatSpecular = Input{ VtValue(0.88f) };
    m.clearcoatNormal = Input{ VtValue(GfVec3f(0.66f, 0.0f, 0.66f)) };
    m.sheenColor = Input{ VtValue(GfVec3f(0.0f, 1.0f, 1.0f)) };
    m.sheenRoughness = Input{ VtValue(0.5f) };
    m.anisotropyLevel = Input{ VtValue(0.321f) };
    m.anisotropyAngle = Input{ VtValue(0.777f) };
    m.opacity = Input{ VtValue(0.8f) };
    m.opacityThreshold = Input{ VtValue(0.75f) };
    m.displacement = Input{ VtValue(1.23f) };
    m.occlusion = Input{ VtValue(0.01f) };
    m.ior = Input{ VtValue(1.55f) };
    m.transmission = Input{ VtValue(0.123f) };
    m.volumeThickness = Input{ VtValue(0.987f) };
    m.absorptionDistance = Input{ VtValue(111.0f) };
    m.absorptionColor = Input{ VtValue(GfVec3f(0.25f, 0.5f, 1.0f)) };
    m.scatteringDistance = Input{ VtValue(222.0f) };
    m.scatteringColor = Input{ VtValue(GfVec3f(1.0f, 0.5f, 1.0f)) };
    m.clearcoatModelsTransmissionTint = true;
    m.isUnlit = true;
    return m;
}

void
fillTextureTestMaterial(UsdData& data)
{
    // Add some images to use
    auto [colorId, colorImage] = data.addImage();
    colorImage.name = "color";
    colorImage.uri = "textures/color.png";
    colorImage.format = ImageFormat::ImageFormatPng;
    auto [normalId, normalImage] = data.addImage();
    normalImage.name = "normal";
    normalImage.uri = "textures/normal.png";
    normalImage.format = ImageFormat::ImageFormatPng;
    auto [greyscaleId, greyscaleImage] = data.addImage();
    greyscaleImage.name = "greyscale";
    greyscaleImage.uri = "textures/greyscale.png";
    greyscaleImage.format = ImageFormat::ImageFormatPng;
    auto [occlusionId, occlusionImage] = data.addImage();
    occlusionImage.name = "occlusion";
    occlusionImage.uri = "textures/occlusion.png";
    occlusionImage.format = ImageFormat::ImageFormatPng;

    Material& m = data.addMaterial().second;
    m.name = "TextureTestMaterial";
    m.displayName = "Texture Test Material";

    // Set different inputs to specific texture setups

    // Color textures
    {
        Input input;
        input.image = colorId;
        input.channel = AdobeTokens->rgb;
        input.colorspace = AdobeTokens->sRGB;
        m.diffuseColor = input;

        // Wrap mode, scale & bias, UV transform
        input.wrapS = AdobeTokens->clamp;
        input.wrapT = AdobeTokens->mirror;
        input.scale = GfVec4f(1.0f, 2.0f, 0.5f, 1.0f);
        input.bias = GfVec4f(0.1f, 0.2f, 0.3f, 0.0f);
        input.uvRotation = 15.0f;
        input.uvScale = GfVec2f(1.5f, 0.75f);
        input.uvTranslation = GfVec2f(0.12f, 3.45f);
        m.emissiveColor = input;
    }

    // Normal maps
    {
        Input input;
        input.image = normalId;
        input.channel = AdobeTokens->rgb;
        input.colorspace = AdobeTokens->raw;
        input.scale = kOpenGLNormalTexScale;
        input.bias = kOpenGLNormalTexBias;
        m.normal = input;
        m.clearcoatNormal = input;
        // Put DirectX convention decoding values on the clearcoat normals
        m.clearcoatNormal.scale = kDirectXNormalTexScale;
        m.clearcoatNormal.bias = kDirectXNormalTexBias;
    }

    // Greyscale maps
    {
        Input input;
        input.image = greyscaleId;
        input.channel = AdobeTokens->r;
        input.colorspace = AdobeTokens->raw;

        // Wrap mode, scale & bias, UV transform for the single channel case
        input.wrapS = AdobeTokens->black;
        input.wrapT = AdobeTokens->black;
        input.scale = GfVec4f(0.55f, 1.0f, 1.0f, 1.0f);
        input.bias = GfVec4f(0.1f, 0.0f, 0.0f, 0.0f);
        input.uvRotation = 15.0f;
        input.uvScale = GfVec2f(1.5f, 0.75f);
        input.uvTranslation = GfVec2f(0.12f, 3.45f);
        m.roughness = input;
    }

    // Occlusion maps
    {
        Input input;
        input.image = occlusionId;
        input.channel = AdobeTokens->r;
        input.colorspace = AdobeTokens->raw;

        m.occlusion = input;
    }

    // Single channel from RGB map
    {
        Input input;
        input.image = colorId;
        input.channel = AdobeTokens->g;
        input.colorspace = AdobeTokens->raw;
        m.clearcoat = input;
    }
}

void
fillScaledNormalTestMaterial(UsdData& data)
{
    auto [normalId, normalImage] = data.addImage();
    normalImage.name = "normal";
    normalImage.uri = "textures/normal.png";
    normalImage.format = ImageFormat::ImageFormatPng;

    Material& m = data.addMaterial().second;
    m.name = "ScaledNormalTestMaterial";
    m.displayName = "Scaled Normal Test Material";

    // Scaled OpenGL convention normals on both the primary and clearcoat normal slots. This
    // exercises the OpenPBR write path's extraction of normalScale onto ND_normalmap's scale
    // input (the standard MaterialX normal strength pattern, e.g. glTF KHR_materials_normalTexture
    // scale).
    Input input;
    input.image = normalId;
    input.channel = AdobeTokens->rgb;
    input.colorspace = AdobeTokens->raw;
    const float nmScale = 0.75f;
    input.scale = kOpenGLNormalTexScale * nmScale;
    input.bias = kOpenGLNormalTexBias * nmScale;
    m.normal = input;
    m.clearcoatNormal = input;
}

void
fillTransmissionMaterial(UsdData& data)
{
    Material& m = data.addMaterial().second;
    m.name = "TransmissionTestMaterial";
    m.displayName = "Transmission Test Material";

    // Set transmission, but NOT opacity. For UsdPreviewSurface this should be mapped as an inverse
    // to opacity
    m.transmission = Input{ VtValue(0.543f) };
}

void
fillTransmissionMaterialAsUsdPreviewSurfaceBaseline(UsdData& data)
{
    Material& m = data.addMaterial().second;
    m.name = "TransmissionTestMaterial";
    m.displayName = "Transmission Test Material";

    // Set opacity to the inverse of the above transmission, since this is how this should be read
    // from a UsdPreviewSurface representation
    m.opacity = Input{ VtValue(1.0f - 0.543f) };
}

OpenPbrMaterial&
fillGeneralTestOpenPbrMaterial(UsdData& data)
{
    OpenPbrMaterial& m = data.addOpenPbrMaterial().second;
    m.name = "GeneralTestMaterial";
    m.displayName = "General Test Material";

    m.useSpecularWorkflow = true;
    m.base_color = Input{ VtValue(GfVec3f(1.0f, 0.5f, 0.25f)) };
    m.emission_color = Input{ VtValue(GfVec3f(1.0f, 0.5f, 0.25f)) };
    m.emission_luminance = Input{ VtValue(kAsmToOpenPbrEmissionFactor) };
    m.specular_weight = Input{ VtValue(0.5f) };
    m.specular_color = Input{ VtValue(GfVec3f(1.0f, 0.0f, 1.0f)) };
    m.geometry_normal = Input{ VtValue(GfVec3f(0.5f, 0.5f, 0.5f)) };
    m.normalScale = 0.5f;
    m.base_metalness = Input{ VtValue(0.22f) };
    m.specular_roughness = Input{ VtValue(0.66f) };
    m.coat_weight = Input{ VtValue(0.55f) };
    m.coat_color = Input{ VtValue(GfVec3f(1.0f, 1.0f, 0.0f)) };
    m.coat_roughness = Input{ VtValue(0.44f) };
    m.coat_ior = Input{ VtValue(1.33f) };
    m.coatSpecularLevel = Input{ VtValue(0.88f) };
    m.geometry_coat_normal = Input{ VtValue(GfVec3f(0.66f, 0.0f, 0.66f)) };
    m.fuzz_weight = Input{ VtValue(1.0f) };
    m.fuzz_color = Input{ VtValue(GfVec3f(0.0f, 1.0f, 1.0f)) };
    m.fuzz_roughness = Input{ VtValue(0.5f) };
    m.specular_roughness_anisotropy = Input{ VtValue(0.321f) };
    m.anisotropyAngle = Input{ VtValue(0.777f) };
    m.geometry_opacity = Input{ VtValue(0.8f) };
    m.opacityThreshold = 0.75f;
    m.displacement = Input{ VtValue(1.23f) };
    m.occlusion = Input{ VtValue(0.01f) };
    m.specular_ior = Input{ VtValue(1.55f) };
    m.transmission_weight = Input{ VtValue(0.123f) };
    m.volumeThickness = Input{ VtValue(0.987f) };
    m.transmission_depth = Input{ VtValue(111.0f) };
    m.transmission_color = Input{ VtValue(GfVec3f(0.25f, 0.5f, 1.0f)) };
    m.subsurface_weight = Input{ VtValue(1.0f) };
    m.subsurface_radius = Input{ VtValue(222.0f) };
    m.subsurface_color = Input{ VtValue(GfVec3f(1.0f, 0.5f, 1.0f)) };
    m.clearcoatModelsTransmissionTint = true;
    m.isUnlit = true;
    return m;
}

void
fillTextureTestOpenPbrMaterial(UsdData& data)
{
    auto [colorId, colorImage] = data.addImage();
    colorImage.name = "color";
    colorImage.uri = "textures/color.png";
    colorImage.format = ImageFormat::ImageFormatPng;
    auto [normalId, normalImage] = data.addImage();
    normalImage.name = "normal";
    normalImage.uri = "textures/normal.png";
    normalImage.format = ImageFormat::ImageFormatPng;
    auto [greyscaleId, greyscaleImage] = data.addImage();
    greyscaleImage.name = "greyscale";
    greyscaleImage.uri = "textures/greyscale.png";
    greyscaleImage.format = ImageFormat::ImageFormatPng;
    auto [occlusionId, occlusionImage] = data.addImage();
    occlusionImage.name = "occlusion";
    occlusionImage.uri = "textures/occlusion.png";
    occlusionImage.format = ImageFormat::ImageFormatPng;

    OpenPbrMaterial& m = data.addOpenPbrMaterial().second;
    m.name = "TextureTestMaterial";
    m.displayName = "Texture Test Material";

    // Color textures
    {
        Input input;
        input.image = colorId;
        input.channel = AdobeTokens->rgb;
        input.colorspace = AdobeTokens->sRGB;
        m.base_color = input;

        input.wrapS = AdobeTokens->clamp;
        input.wrapT = AdobeTokens->mirror;
        input.scale = GfVec4f(1.0f, 2.0f, 0.5f, 1.0f);
        input.bias = GfVec4f(0.1f, 0.2f, 0.3f, 0.0f);
        input.uvRotation = 15.0f;
        input.uvScale = GfVec2f(1.5f, 0.75f);
        input.uvTranslation = GfVec2f(0.12f, 3.45f);
        m.emission_color = input;
    }
    m.emission_luminance = Input{ VtValue(kAsmToOpenPbrEmissionFactor) };

    // Normal maps
    {
        Input input;
        input.image = normalId;
        input.channel = AdobeTokens->rgb;
        input.colorspace = AdobeTokens->raw;
        input.scale = kOpenGLNormalTexScale;
        input.bias = kOpenGLNormalTexBias;
        m.geometry_normal = input;
        m.geometry_coat_normal = input;
        // Put DirectX convention decoding values on the clearcoat normals
        m.geometry_coat_normal.scale = kDirectXNormalTexScale;
        m.geometry_coat_normal.bias = kDirectXNormalTexBias;
    }

    // Greyscale maps
    {
        Input input;
        input.image = greyscaleId;
        input.channel = AdobeTokens->r;
        input.colorspace = AdobeTokens->raw;

        input.wrapS = AdobeTokens->black;
        input.wrapT = AdobeTokens->black;
        input.scale = GfVec4f(0.55f, 1.0f, 1.0f, 1.0f);
        input.bias = GfVec4f(0.1f, 0.0f, 0.0f, 0.0f);
        input.uvRotation = 15.0f;
        input.uvScale = GfVec2f(1.5f, 0.75f);
        input.uvTranslation = GfVec2f(0.12f, 3.45f);
        m.specular_roughness = input;
    }

    // Occlusion maps
    {
        Input input;
        input.image = occlusionId;
        input.channel = AdobeTokens->r;
        input.colorspace = AdobeTokens->raw;

        m.occlusion = input;
    }

    // Single channel from RGB map
    {
        Input input;
        input.image = colorId;
        input.channel = AdobeTokens->g;
        input.colorspace = AdobeTokens->raw;
        m.coat_weight = input;
    }
}

void
fillScaledNormalTestOpenPbrMaterial(UsdData& data)
{
    auto [normalId, normalImage] = data.addImage();
    normalImage.name = "normal";
    normalImage.uri = "textures/normal.png";
    normalImage.format = ImageFormat::ImageFormatPng;

    OpenPbrMaterial& m = data.addOpenPbrMaterial().second;
    m.name = "ScaledNormalTestMaterial";
    m.displayName = "Scaled Normal Test Material";

    // Scaled OpenGL convention normals on both geometry_normal and geometry_coat_normal. The
    // OpenPBR write path should extract the normalScale factor onto ND_normalmap's scale input
    // for each, leaving the texture reader at identity.
    Input input;
    input.image = normalId;
    input.channel = AdobeTokens->rgb;
    input.colorspace = AdobeTokens->raw;
    const float nmScale = 0.75f;
    input.scale = kOpenGLNormalTexScale * nmScale;
    input.bias = kOpenGLNormalTexBias * nmScale;
    m.geometry_normal = input;
    m.geometry_coat_normal = input;
}

void
fillTransmissionOpenPbrMaterial(UsdData& data)
{
    OpenPbrMaterial& m = data.addOpenPbrMaterial().second;
    m.name = "TransmissionTestMaterial";
    m.displayName = "Transmission Test Material";

    m.transmission_weight = Input{ VtValue(0.543f) };
}

void
fillTransmissionOpenPbrMaterialAsUsdPreviewSurfaceBaseline(UsdData& data)
{
    OpenPbrMaterial& m = data.addOpenPbrMaterial().second;
    m.name = "TransmissionTestMaterial";
    m.displayName = "Transmission Test Material";

    m.geometry_opacity = Input{ VtValue(1.0f - 0.543f) };
}

void
compareInputs(const std::string& inputName,
              const Input& input,
              const Input& baseline,
              const UsdData& data,
              const UsdData& baselineData)
{
    EXPECT_EQ(input.value, baseline.value) << inputName;
    // Comparing the `image` member is a bit involved, since it is an index into the owning UsdData
    // Either both image indices are invalid or both are valid
    EXPECT_EQ(input.image == -1, baseline.image == -1) << inputName;
    if (input.image != -1 && baseline.image != -1) {
        ASSERT_TRUE(input.image < static_cast<int>(data.images.size())) << inputName;
        ASSERT_TRUE(baseline.image < static_cast<int>(baselineData.images.size())) << inputName;
        const ImageAsset& image = data.images[input.image];
        const ImageAsset& baselineImage = baselineData.images[baseline.image];
        EXPECT_EQ(image.name, baselineImage.name) << inputName;
        EXPECT_EQ(image.uri, baselineImage.uri) << inputName;
        EXPECT_EQ(image.format, baselineImage.format) << inputName;
    }
    EXPECT_EQ(input.uvIndex, baseline.uvIndex) << inputName;
    EXPECT_EQ(input.channel, baseline.channel) << inputName;
    EXPECT_EQ(input.wrapS, baseline.wrapS) << inputName;
    EXPECT_EQ(input.wrapT, baseline.wrapT) << inputName;
    EXPECT_EQ(input.minFilter, baseline.minFilter) << inputName;
    EXPECT_EQ(input.magFilter, baseline.magFilter) << inputName;
    EXPECT_EQ(input.colorspace, baseline.colorspace) << inputName;
    EXPECT_EQ(input.scale, baseline.scale) << inputName;
    EXPECT_EQ(input.bias, baseline.bias) << inputName;
    EXPECT_EQ(input.uvRotation, baseline.uvRotation) << inputName;
    EXPECT_EQ(input.uvScale, baseline.uvScale) << inputName;
    EXPECT_EQ(input.uvTranslation, baseline.uvTranslation) << inputName;
}

void
compareMaterials(const Material& material,
                 const Material& baseline,
                 const UsdData& data,
                 const UsdData& baselineData)
{
    EXPECT_EQ(material.name, baseline.name);
    EXPECT_EQ(material.displayName, baseline.displayName);

    EXPECT_EQ(material.clearcoatModelsTransmissionTint, baseline.clearcoatModelsTransmissionTint);
    EXPECT_EQ(material.isUnlit, baseline.isUnlit);

#define COMP_INPUT(x) compareInputs(#x, material.x, baseline.x, data, baselineData);
    COMP_INPUT(useSpecularWorkflow)
    COMP_INPUT(diffuseColor)
    COMP_INPUT(emissiveColor)
    COMP_INPUT(specularLevel)
    COMP_INPUT(specularColor)
    COMP_INPUT(normal)
    COMP_INPUT(normalScale)
    COMP_INPUT(metallic)
    COMP_INPUT(roughness)
    COMP_INPUT(clearcoat)
    COMP_INPUT(clearcoatColor)
    COMP_INPUT(clearcoatRoughness)
    COMP_INPUT(clearcoatIor)
    COMP_INPUT(clearcoatSpecular)
    COMP_INPUT(clearcoatNormal)
    COMP_INPUT(sheenColor)
    COMP_INPUT(sheenRoughness)
    COMP_INPUT(anisotropyLevel)
    COMP_INPUT(anisotropyAngle)
    COMP_INPUT(opacity)
    COMP_INPUT(opacityThreshold)
    COMP_INPUT(displacement)
    COMP_INPUT(occlusion)
    COMP_INPUT(ior)
    COMP_INPUT(transmission)
    COMP_INPUT(volumeThickness)
    COMP_INPUT(absorptionDistance)
    COMP_INPUT(absorptionColor)
    COMP_INPUT(scatteringDistance)
    COMP_INPUT(scatteringColor)
#undef COMP_INPUT
}

void
compareOpenPbrMaterials(const OpenPbrMaterial& material,
                        const OpenPbrMaterial& baseline,
                        const UsdData& data,
                        const UsdData& baselineData)
{
    EXPECT_EQ(material.name, baseline.name);
    EXPECT_EQ(material.displayName, baseline.displayName);

    EXPECT_EQ(material.clearcoatModelsTransmissionTint, baseline.clearcoatModelsTransmissionTint);
    EXPECT_EQ(material.isUnlit, baseline.isUnlit);
    EXPECT_EQ(material.useSpecularWorkflow, baseline.useSpecularWorkflow);
    EXPECT_FLOAT_EQ(material.normalScale, baseline.normalScale);
    EXPECT_FLOAT_EQ(material.opacityThreshold, baseline.opacityThreshold);

#define COMP_INPUT(x) compareInputs(#x, material.x, baseline.x, data, baselineData);
    COMP_INPUT(base_color)
    COMP_INPUT(base_metalness)
    COMP_INPUT(specular_weight)
    COMP_INPUT(specular_color)
    COMP_INPUT(specular_roughness)
    COMP_INPUT(specular_ior)
    COMP_INPUT(specular_roughness_anisotropy)
    COMP_INPUT(transmission_weight)
    COMP_INPUT(transmission_color)
    COMP_INPUT(transmission_depth)
    COMP_INPUT(subsurface_weight)
    COMP_INPUT(subsurface_color)
    COMP_INPUT(subsurface_radius)
    COMP_INPUT(subsurface_radius_scale)
    COMP_INPUT(fuzz_weight)
    COMP_INPUT(fuzz_color)
    COMP_INPUT(fuzz_roughness)
    COMP_INPUT(coat_weight)
    COMP_INPUT(coat_color)
    COMP_INPUT(coat_roughness)
    COMP_INPUT(coat_ior)
    COMP_INPUT(emission_luminance)
    COMP_INPUT(emission_color)
    COMP_INPUT(geometry_opacity)
    COMP_INPUT(geometry_normal)
    COMP_INPUT(geometry_coat_normal)
    COMP_INPUT(displacement)
    COMP_INPUT(occlusion)
    COMP_INPUT(anisotropyAngle)
    COMP_INPUT(coatSpecularLevel)
    COMP_INPUT(volumeThickness)
#undef COMP_INPUT
}

TEST(FileFormatUtilsTests, materialStructConversions)
{
    // Note, only Material -> OpenPbrMaterial -> Material needs to be preserving all information
    // OpenPbrMaterial can carry additional information that would not correctly round trip

    {
        UsdData data;
        fillGeneralTestMaterial(data);
        ASSERT_EQ(data.materials.size(), 1);
        Material& baselineMaterial = data.materials[0];

        OpenPbrMaterial openPbrMaterial =
          mapMaterialStructToOpenPbrMaterialStruct(baselineMaterial);
        Material outputMaterial = mapOpenPbrMaterialStructToMaterialStruct(openPbrMaterial);

        compareMaterials(outputMaterial, baselineMaterial, data, data);
    }

    {
        UsdData data;
        fillTextureTestMaterial(data);
        ASSERT_EQ(data.materials.size(), 1);
        Material& baselineMaterial = data.materials[0];

        OpenPbrMaterial openPbrMaterial =
          mapMaterialStructToOpenPbrMaterialStruct(baselineMaterial);
        Material outputMaterial = mapOpenPbrMaterialStructToMaterialStruct(openPbrMaterial);

        compareMaterials(outputMaterial, baselineMaterial, data, data);
    }

    {
        UsdData data;
        fillTransmissionMaterial(data);
        ASSERT_EQ(data.materials.size(), 1);
        Material& baselineMaterial = data.materials[0];

        OpenPbrMaterial openPbrMaterial =
          mapMaterialStructToOpenPbrMaterialStruct(baselineMaterial);
        Material outputMaterial = mapOpenPbrMaterialStructToMaterialStruct(openPbrMaterial);

        compareMaterials(outputMaterial, baselineMaterial, data, data);
    }
}

TEST(FileFormatUtilsTests, writeUsdPreviewSurface)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        fillGeneralTestOpenPbrMaterial(data);
        fillTextureTestOpenPbrMaterial(data);
        fillScaledNormalTestOpenPbrMaterial(data);
        fillTransmissionOpenPbrMaterial(data);
    } else {
        fillGeneralTestMaterial(data);
        fillTextureTestMaterial(data);
        fillScaledNormalTestMaterial(data);
        fillTransmissionMaterial(data);
    }

    WriteLayerOptions options;
    options.writeUsdPreviewSurface = true;
    options.writeASM = false;
    options.writeOpenPBR = false;

    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    // Clear the doc string, since it contains the date and version number and hence would have to
    // be updated all the time
    layer->SetDocumentation("");

    ASSERT_USDA(layer, assetDir + "data/baseline_writeUsdPreviewSurface.usda");
}

// image.uri can originate in untrusted file content, so the assetsPath write
// loop must refuse any uri that resolves outside the chosen export directory.
TEST(FileFormatUtilsTests, assetsPathRejectsTraversalUris)
{
    namespace fs = std::filesystem;
    const fs::path outDir = fs::temp_directory_path() / "fileformatutils-assetspath-traversal";
    const fs::path sentinelDir = outDir.parent_path();
    const fs::path escapedRel = sentinelDir / "fileformatutils-escape-rel.png";
    const fs::path escapedAbs = sentinelDir / "fileformatutils-escape-abs.png";
    fs::remove_all(outDir);
    fs::remove(escapedRel);
    fs::remove(escapedAbs);

    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    const std::vector<uint8_t> bytes = { 1, 2, 3, 4 };
    // A benign nested uri (must be written) plus two hostile ones that try to
    // escape assetsPath via "../" and via an absolute path (must be refused).
    ImageAsset& safeImg = data.addImage().second;
    safeImg.uri = "nested/safe.png";
    safeImg.image = bytes;
    ImageAsset& relImg = data.addImage().second;
    relImg.uri = "../fileformatutils-escape-rel.png";
    relImg.image = bytes;
    ImageAsset& absImg = data.addImage().second;
    absImg.uri = escapedAbs.string();
    absImg.image = bytes;

    WriteLayerOptions options;
    options.assetsPath = outDir.string();
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);

    // The benign image lands inside assetsPath...
    EXPECT_TRUE(fs::exists(outDir / "nested" / "safe.png"));
    // ...and neither hostile uri escaped the export directory.
    EXPECT_FALSE(fs::exists(escapedRel)) << "\"../\" traversal escaped assetsPath";
    EXPECT_FALSE(fs::exists(escapedAbs)) << "absolute uri escaped assetsPath";

    // Remove the escape targets too, so a guard regression doesn't leave stray
    // files in the temp dir's parent on failure.
    fs::remove_all(outDir);
    fs::remove(escapedRel);
    fs::remove(escapedAbs);
}

#ifdef USD_FILEFORMATS_ENABLE_ASM
TEST(FileFormatUtilsTests, writeASM)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        fillGeneralTestOpenPbrMaterial(data);
        fillTextureTestOpenPbrMaterial(data);
        fillScaledNormalTestOpenPbrMaterial(data);
        fillTransmissionOpenPbrMaterial(data);
    } else {
        fillGeneralTestMaterial(data);
        fillTextureTestMaterial(data);
        fillScaledNormalTestMaterial(data);
        fillTransmissionMaterial(data);
    }

    WriteLayerOptions options;
    options.writeUsdPreviewSurface = false;
    options.writeASM = true;
    options.writeOpenPBR = false;

    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    // Clear the doc string, since it contains the date and version number and hence would have to
    // be updated all the time
    layer->SetDocumentation("");

    ASSERT_USDA(layer, assetDir + "data/baseline_writeASM.usda");
}

namespace {

// One row per texturable AdobeStandardMaterial 4.0 input: the Material field that feeds it, a
// distinct constant, and the texture output the input reads from.
struct AsmInputCase
{
    Input Material::*field;
    TfToken asmInput;
    VtValue constant;
    TfToken channel;
};

const std::vector<AsmInputCase>&
asmInputCases()
{
    // clang-format off
    static const std::vector<AsmInputCase> cases = {
        { &Material::diffuseColor, AsmTokens->baseColor, VtValue(GfVec3f(0.11f, 0.12f, 0.13f)), AdobeTokens->rgb },
        { &Material::roughness, AsmTokens->roughness, VtValue(0.21f), AdobeTokens->r },
        { &Material::metallic, AsmTokens->metallic, VtValue(0.22f), AdobeTokens->r },
        { &Material::opacity, AsmTokens->opacity, VtValue(0.23f), AdobeTokens->r },
        { &Material::specularLevel, AsmTokens->specularLevel, VtValue(0.24f), AdobeTokens->r },
        { &Material::specularColor, AsmTokens->specularEdgeColor, VtValue(GfVec3f(0.31f, 0.32f, 0.33f)), AdobeTokens->rgb },
        { &Material::normal, AsmTokens->normal, VtValue(GfVec3f(0.41f, 0.42f, 0.43f)), AdobeTokens->rgb },
        { &Material::normalScale, AsmTokens->normalScale, VtValue(0.44f), AdobeTokens->r },
        { &Material::displacement, AsmTokens->height, VtValue(0.45f), AdobeTokens->r },
        { &Material::displacementScale, AsmTokens->heightScale, VtValue(0.46f), AdobeTokens->r },
        { &Material::displacementLevel, AsmTokens->heightLevel, VtValue(0.47f), AdobeTokens->r },
        { &Material::anisotropyLevel, AsmTokens->anisotropyLevel, VtValue(0.51f), AdobeTokens->r },
        { &Material::anisotropyAngle, AsmTokens->anisotropyAngle, VtValue(0.52f), AdobeTokens->r },
        { &Material::emissiveIntensity, AsmTokens->emissiveIntensity, VtValue(2.5f), AdobeTokens->r },
        { &Material::emissiveColor, AsmTokens->emissive, VtValue(GfVec3f(0.61f, 0.62f, 0.63f)), AdobeTokens->rgb },
        { &Material::sheenOpacity, AsmTokens->sheenOpacity, VtValue(0.64f), AdobeTokens->r },
        { &Material::sheenColor, AsmTokens->sheenColor, VtValue(GfVec3f(0.65f, 0.66f, 0.67f)), AdobeTokens->rgb },
        { &Material::sheenRoughness, AsmTokens->sheenRoughness, VtValue(0.68f), AdobeTokens->r },
        { &Material::transmission, AsmTokens->translucency, VtValue(0.71f), AdobeTokens->r },
        { &Material::ior, AsmTokens->IOR, VtValue(1.72f), AdobeTokens->r },
        { &Material::dispersion, AsmTokens->dispersion, VtValue(0.73f), AdobeTokens->r },
        { &Material::absorptionColor, AsmTokens->absorptionColor, VtValue(GfVec3f(0.74f, 0.75f, 0.76f)), AdobeTokens->rgb },
        { &Material::absorptionDistance, AsmTokens->absorptionDistance, VtValue(7.7f), AdobeTokens->r },
        { &Material::scatteringColor, AsmTokens->scatteringColor, VtValue(GfVec3f(0.81f, 0.82f, 0.83f)), AdobeTokens->rgb },
        { &Material::scatteringDistance, AsmTokens->scatteringDistance, VtValue(8.4f), AdobeTokens->r },
        { &Material::scatteringDistanceScale, AsmTokens->scatteringDistanceScale, VtValue(GfVec3f(0.85f, 0.86f, 0.87f)), AdobeTokens->rgb },
        { &Material::scatteringRedShift, AsmTokens->scatteringRedShift, VtValue(0.88f), AdobeTokens->r },
        { &Material::scatteringRayleigh, AsmTokens->scatteringRayleigh, VtValue(0.89f), AdobeTokens->r },
        { &Material::clearcoat, AsmTokens->coatOpacity, VtValue(0.91f), AdobeTokens->r },
        { &Material::clearcoatColor, AsmTokens->coatColor, VtValue(GfVec3f(0.92f, 0.93f, 0.94f)), AdobeTokens->rgb },
        { &Material::clearcoatRoughness, AsmTokens->coatRoughness, VtValue(0.95f), AdobeTokens->r },
        { &Material::clearcoatIor, AsmTokens->coatIOR, VtValue(1.96f), AdobeTokens->r },
        { &Material::clearcoatSpecular, AsmTokens->coatSpecularLevel, VtValue(0.97f), AdobeTokens->r },
        { &Material::clearcoatNormal, AsmTokens->coatNormal, VtValue(GfVec3f(0.98f, 0.99f, 0.5f)), AdobeTokens->rgb },
        { &Material::clearcoatNormalScale, AsmTokens->coatNormalScale, VtValue(0.33f), AdobeTokens->r },
        { &Material::occlusion, AsmTokens->ambientOcclusion, VtValue(0.34f), AdobeTokens->r },
        { &Material::volumeThickness, AsmTokens->volumeThickness, VtValue(0.35f), AdobeTokens->r },
        { &Material::volumeThicknessScale, AsmTokens->volumeThicknessScale, VtValue(0.36f), AdobeTokens->r },
    };
    // clang-format on
    return cases;
}

std::string
exportAsmOnly(UsdData& data)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    WriteLayerOptions options;
    options.writeUsdPreviewSurface = false;
    options.writeASM = true;
    options.writeOpenPBR = false;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    layer->SetDocumentation("");
    std::string text;
    layer->ExportToString(&text);
    return text;
}

UsdStageRefPtr
writeAsmOnlyStage(UsdData& data)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    WriteLayerOptions options;
    options.writeUsdPreviewSurface = false;
    options.writeASM = true;
    options.writeOpenPBR = false;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    return UsdStage::Open(layer);
}

UsdShadeShader
findAsmShader(const UsdStageRefPtr& stage, const std::string& materialName)
{
    for (const UsdPrim& prim : stage->Traverse()) {
        UsdShadeShader shader(prim);
        TfToken id;
        if (shader && shader.GetShaderId(&id) && id == AdobeTokens->adobeStandardMaterial &&
            prim.GetParent().GetParent().GetName() == materialName) {
            return shader;
        }
    }
    return UsdShadeShader();
}

// Value an input resolves to, following connections to the material interface.
VtValue
resolvedValue(const UsdShadeShader& shader, const TfToken& name)
{
    UsdShadeInput input = shader.GetInput(name);
    if (!input) {
        return VtValue();
    }
    UsdShadeAttributeVector attrs = input.GetValueProducingAttributes();
    VtValue value;
    if (attrs.size() == 1) {
        attrs[0].Get(&value);
    }
    return value;
}

// Shader output that drives an input, or an invalid attribute.
UsdAttribute
drivingOutput(const UsdShadeShader& shader, const TfToken& name)
{
    UsdShadeInput input = shader.GetInput(name);
    if (!input) {
        return UsdAttribute();
    }
    UsdShadeAttributeVector attrs = input.GetValueProducingAttributes(/*shaderOutputsOnly=*/true);
    return attrs.size() == 1 ? attrs[0] : UsdAttribute();
}

Material&
addNamedMaterial(UsdData& data, const std::string& name)
{
    Material& m = data.addMaterial().second;
    m.name = name;
    return m;
}

} // namespace

TEST(FileFormatUtilsTests, writeAsmFromMaterialConstants)
{
    UsdData data;
    Material& m = addNamedMaterial(data, "AsmConstants");
    for (const AsmInputCase& c : asmInputCases()) {
        m.*c.field = Input{ c.constant };
    }
    m.combineNormalAndHeight = Input{ VtValue(true) };
    // Explicit false must win over the scatter implied by the scattering inputs above.
    m.scatter = Input{ VtValue(false) };

    UsdStageRefPtr stage = writeAsmOnlyStage(data);
    UsdShadeShader shader = findAsmShader(stage, "AsmConstants");
    ASSERT_TRUE(shader);
    for (const AsmInputCase& c : asmInputCases()) {
        EXPECT_EQ(resolvedValue(shader, c.asmInput), c.constant) << c.asmInput;
    }
    EXPECT_EQ(resolvedValue(shader, AsmTokens->combineNormalAndHeight), VtValue(true));
    EXPECT_EQ(resolvedValue(shader, AsmTokens->scatter), VtValue(false));
}

TEST(FileFormatUtilsTests, writeAsmFromMaterialTextures)
{
    UsdData data;
    for (const AsmInputCase& c : asmInputCases()) {
        auto [imageId, image] = data.addImage();
        image.name = c.asmInput.GetString();
        image.uri = "textures/" + c.asmInput.GetString() + ".png";
        image.format = ImageFormat::ImageFormatPng;
    }
    Material& m = addNamedMaterial(data, "AsmTextures");
    int imageId = 0;
    for (const AsmInputCase& c : asmInputCases()) {
        Input input;
        input.image = imageId++;
        input.channel = c.channel;
        input.colorspace = AdobeTokens->raw;
        m.*c.field = input;
    }

    UsdStageRefPtr stage = writeAsmOnlyStage(data);
    UsdShadeShader shader = findAsmShader(stage, "AsmTextures");
    ASSERT_TRUE(shader);
    for (const AsmInputCase& c : asmInputCases()) {
        UsdAttribute output = drivingOutput(shader, c.asmInput);
        ASSERT_TRUE(output) << c.asmInput;
        EXPECT_EQ(UsdShadeUtils::GetBaseNameAndType(output.GetName()).first, c.channel)
          << c.asmInput;
        VtValue file = resolvedValue(UsdShadeShader(output.GetPrim()), TfToken("file"));
        ASSERT_TRUE(file.IsHolding<SdfAssetPath>()) << c.asmInput;
        EXPECT_EQ(file.UncheckedGet<SdfAssetPath>().GetAssetPath(),
                  "textures/" + c.asmInput.GetString() + ".png")
          << c.asmInput;
    }
}

TEST(FileFormatUtilsTests, writeAsmFromMaterialImpliedInputs)
{
    UsdData data;
    auto setLobeColors = [](Material& m) {
        m.emissiveColor = Input{ VtValue(GfVec3f(1.0f, 0.5f, 0.25f)) };
        m.sheenColor = Input{ VtValue(GfVec3f(0.0f, 1.0f, 1.0f)) };
        m.scatteringColor = Input{ VtValue(GfVec3f(1.0f, 0.5f, 1.0f)) };
    };
    {
        Material& m = addNamedMaterial(data, "Implied");
        setLobeColors(m);
        m.normalScale = Input{ VtValue(1.0f) };
    }
    {
        Material& m = addNamedMaterial(data, "Explicit");
        setLobeColors(m);
        m.emissiveIntensity = Input{ VtValue(2.5f) };
        m.sheenOpacity = Input{ VtValue(0.0f) };
        m.scatter = Input{ VtValue(false) };
        m.normalScale = Input{ VtValue(0.24f) };
    }
    {
        auto [imageId, image] = data.addImage();
        image.name = "flag";
        image.uri = "textures/flag.png";
        image.format = ImageFormat::ImageFormatPng;
        Material& m = addNamedMaterial(data, "TexturedFlag");
        Input flag;
        flag.image = imageId;
        flag.channel = AdobeTokens->r;
        m.scatter = flag;
        m.combineNormalAndHeight = flag;
    }
    UsdStageRefPtr stage = writeAsmOnlyStage(data);

    const float legacyEmissiveIntensity = kAsmToOpenPbrEmissionFactor * kOpenPbrToAsmEmissionFactor;
    UsdShadeShader implied = findAsmShader(stage, "Implied");
    ASSERT_TRUE(implied);
    EXPECT_EQ(resolvedValue(implied, AsmTokens->emissiveIntensity),
              VtValue(legacyEmissiveIntensity));
    EXPECT_EQ(resolvedValue(implied, AsmTokens->sheenOpacity), VtValue(1.0f));
    EXPECT_EQ(resolvedValue(implied, AsmTokens->scatter), VtValue(true));
    EXPECT_FALSE(implied.GetInput(AsmTokens->normalScale));

    UsdShadeShader explicitShader = findAsmShader(stage, "Explicit");
    ASSERT_TRUE(explicitShader);
    EXPECT_EQ(resolvedValue(explicitShader, AsmTokens->emissiveIntensity), VtValue(2.5f));
    EXPECT_EQ(resolvedValue(explicitShader, AsmTokens->sheenOpacity), VtValue(0.0f));
    EXPECT_EQ(resolvedValue(explicitShader, AsmTokens->scatter), VtValue(false));
    EXPECT_EQ(resolvedValue(explicitShader, AsmTokens->normalScale), VtValue(0.24f));

    UsdShadeShader texturedFlag = findAsmShader(stage, "TexturedFlag");
    ASSERT_TRUE(texturedFlag);
    EXPECT_FALSE(texturedFlag.GetInput(AsmTokens->scatter));
    EXPECT_FALSE(texturedFlag.GetInput(AsmTokens->combineNormalAndHeight));
}

// The direct Material writer must author exactly what the Material -> OpenPBR -> ASM path did for
// inputs both paths can express.
TEST(FileFormatUtilsTests, writeAsmFromMaterialMatchesOpenPbrRoundTrip)
{
    auto fill = [](UsdData& data) {
        fillGeneralTestMaterial(data);
        fillTextureTestMaterial(data);
        fillScaledNormalTestMaterial(data);
        fillTransmissionMaterial(data);
    };
    UsdData direct;
    fill(direct);
    UsdData roundTrip;
    fill(roundTrip);
    for (const Material& m : roundTrip.materials) {
        roundTrip.openPbrMaterials.push_back(mapMaterialStructToOpenPbrMaterialStruct(m));
    }
    roundTrip.materials.clear();

    EXPECT_EQ(exportAsmOnly(direct), exportAsmOnly(roundTrip));
}
#endif // USD_FILEFORMATS_ENABLE_ASM

TEST(FileFormatUtilsTests, writeOpenPBR)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        fillGeneralTestOpenPbrMaterial(data);
        fillTextureTestOpenPbrMaterial(data);
        fillScaledNormalTestOpenPbrMaterial(data);
        fillTransmissionOpenPbrMaterial(data);
    } else {
        fillGeneralTestMaterial(data);
        fillTextureTestMaterial(data);
        fillScaledNormalTestMaterial(data);
        fillTransmissionMaterial(data);
    }

    WriteLayerOptions options;
    options.writeUsdPreviewSurface = false;
    options.writeASM = false;
    options.writeOpenPBR = true;

    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    // Clear the doc string, since it contains the date and version number and hence would have to
    // be updated all the time
    layer->SetDocumentation("");

    ASSERT_USDA(layer, assetDir + "data/baseline_writeOpenPBR.usda");
}

TEST(FileFormatUtilsTests, writeNodeCustomProperties)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    auto [rootIdx, root] = data.addNode(-1); // addNode(-1) pushes to rootNodes
    root.name = "Root";
    root.customProperties["test:str"] = VtValue(std::string("hello"));
    root.customProperties["test:flag"] = VtValue(true);
    root.customProperties["test:count"] = VtValue(int(7));
    root.customProperties["test:scale"] = VtValue(2.5f);
    root.customProperties["test:vec"] = VtValue(GfVec3f(1.0f, 2.0f, 3.0f));
    root.customProperties["test:arr"] = VtValue(VtArray<int>({ 1, 2, 3 }));
    root.customProperties["test:nested"] =
      VtValue(VtDictionary{ { "a", VtValue(int(1)) }, { "b", VtValue(int(2)) } });

    // writeLayer nests UsdData root nodes under a prim named from the layer's display name,
    // so "Root" is authored at "/Scene/Root".
    WriteLayerOptions options;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);

    SdfPrimSpecHandle prim = layer->GetPrimAtPath(SdfPath("/Scene/Root"));
    ASSERT_TRUE(prim);
    VtDictionary customData = prim->GetCustomData();

    // Each entry lands verbatim in customData: values hold their native type directly (no
    // SdfValueTypeName wrapping), and a nested dictionary round-trips intact.
    EXPECT_EQ(customData.size(), 7u);
    EXPECT_EQ(customData["test:str"], VtValue(std::string("hello")));
    EXPECT_EQ(customData["test:flag"], VtValue(true));
    EXPECT_EQ(customData["test:count"], VtValue(int(7)));
    EXPECT_EQ(customData["test:scale"], VtValue(2.5f));
    EXPECT_EQ(customData["test:vec"], VtValue(GfVec3f(1, 2, 3)));
    EXPECT_EQ(customData["test:arr"], VtValue(VtArray<int>({ 1, 2, 3 })));
    EXPECT_EQ(customData["test:nested"],
              VtValue(VtDictionary{ { "a", VtValue(int(1)) }, { "b", VtValue(int(2)) } }));
}

TEST(FileFormatUtilsTests, writeNodeCustomPropertiesEmpty)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    // customProperties left empty.

    WriteLayerOptions options;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);

    SdfPrimSpecHandle prim = layer->GetPrimAtPath(SdfPath("/Scene/Root"));
    ASSERT_TRUE(prim);
    EXPECT_TRUE(prim->GetCustomData().empty());
}

TEST(FileFormatUtilsTests, writeNodeCustomPropertiesAuthorsVerbatim)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    // customData is opaque metadata, not typed attributes, so nothing is filtered: keys that are
    // not valid attribute names and empty values are authored as-is.
    root.customProperties["test:ok"] = VtValue(true);
    root.customProperties["bad name"] = VtValue(int(5));
    root.customProperties["test:empty"] = VtValue();

    WriteLayerOptions options;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);

    SdfPrimSpecHandle prim = layer->GetPrimAtPath(SdfPath("/Scene/Root"));
    ASSERT_TRUE(prim);
    VtDictionary customData = prim->GetCustomData();
    EXPECT_EQ(customData.size(), 3u);
    EXPECT_EQ(customData["test:ok"], VtValue(true));
    EXPECT_EQ(customData["bad name"], VtValue(int(5)));
    ASSERT_GT(customData.count("test:empty"), 0u) << "empty value should still be authored";
    EXPECT_TRUE(customData["test:empty"].IsEmpty());
}

// customAttributes become real custom attributes on the node prim, keeping their type,
// variability and default value, and are separate from customData.
TEST(FileFormatUtilsTests, writeNodeCustomAttributes)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    root.customAttributes["test:locked"] =
      CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true), SdfVariabilityUniform };
    root.customAttributes["test:scale"] =
      CustomAttribute{ SdfValueTypeNames->Float, VtValue(2.5f) };
    root.customAttributes["test:mode"] =
      CustomAttribute{ SdfValueTypeNames->Token, VtValue(TfToken("on")), SdfVariabilityUniform };

    WriteLayerOptions options;
    ASSERT_TRUE(writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData));

    const SdfPath rootPath("/Scene/Root");
    SdfPrimSpecHandle prim = layer->GetPrimAtPath(rootPath);
    ASSERT_TRUE(prim);
    EXPECT_TRUE(prim->GetCustomData().empty()) << "attributes must not leak into customData";

    const SdfAttributeSpecHandle locked =
      layer->GetAttributeAtPath(rootPath.AppendProperty(TfToken("test:locked")));
    ASSERT_TRUE(locked);
    EXPECT_TRUE(locked->IsCustom());
    EXPECT_EQ(locked->GetTypeName(), SdfValueTypeNames->Bool);
    EXPECT_EQ(locked->GetVariability(), SdfVariabilityUniform);
    EXPECT_EQ(locked->GetDefaultValue(), VtValue(true));

    const SdfAttributeSpecHandle scale =
      layer->GetAttributeAtPath(rootPath.AppendProperty(TfToken("test:scale")));
    ASSERT_TRUE(scale);
    EXPECT_TRUE(scale->IsCustom());
    EXPECT_EQ(scale->GetTypeName(), SdfValueTypeNames->Float);
    EXPECT_EQ(scale->GetVariability(), SdfVariabilityVarying);
    EXPECT_EQ(scale->GetDefaultValue(), VtValue(2.5f));

    const SdfAttributeSpecHandle mode =
      layer->GetAttributeAtPath(rootPath.AppendProperty(TfToken("test:mode")));
    ASSERT_TRUE(mode);
    EXPECT_EQ(mode->GetTypeName(), SdfValueTypeNames->Token);
    EXPECT_EQ(mode->GetDefaultValue(), VtValue(TfToken("on")));
}

// Entries that can't be authored safely are skipped: an invalid name, a value that doesn't match
// its type name, and a name the writer already authored (which must keep the writer's value).
TEST(FileFormatUtilsTests, writeNodeCustomAttributesSkipsInvalid)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    root.markedInvisible = true;
    root.customAttributes["bad name"] = CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true) };
    root.customAttributes["test:mismatch"] =
      CustomAttribute{ SdfValueTypeNames->Bool, VtValue(int(1)) };
    root.customAttributes["visibility"] = CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true) };
    root.customAttributes["test:ok"] = CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true) };

    WriteLayerOptions options;
    {
        TfErrorMark mark;
        ASSERT_TRUE(writeLayer(
          options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData));
        EXPECT_FALSE(mark.IsClean()) << "type mismatch was not reported as a coding error";
        mark.Clear();
    }

    const SdfPath rootPath("/Scene/Root");
    SdfPrimSpecHandle prim = layer->GetPrimAtPath(rootPath);
    ASSERT_TRUE(prim);
    EXPECT_FALSE(layer->GetAttributeAtPath(rootPath.AppendProperty(TfToken("test:mismatch"))));
    EXPECT_TRUE(layer->GetAttributeAtPath(rootPath.AppendProperty(TfToken("test:ok"))));

    const SdfAttributeSpecHandle visibility =
      layer->GetAttributeAtPath(rootPath.AppendProperty(UsdGeomTokens->visibility));
    ASSERT_TRUE(visibility);
    EXPECT_FALSE(visibility->IsCustom());
    EXPECT_EQ(visibility->GetTypeName(), SdfValueTypeNames->Token);
    EXPECT_EQ(visibility->GetDefaultValue(), VtValue(UsdGeomTokens->invisible));

    // Only the valid attribute was added next to the writer's own visibility attribute.
    EXPECT_EQ(prim->GetProperties().size(), 2u);
}

// A material's customAttributes become custom attributes on the Material prim, written after the
// material networks: invalid entries and names the writer already authored are skipped.
TEST(FileFormatUtilsTests, writeMaterialCustomAttributes)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    UsdData data;

    Material& m = data.addMaterial().second;
    m.name = "Mat";
    m.customAttributes["test:offset"] =
      CustomAttribute{ SdfValueTypeNames->Float2, VtValue(GfVec2f(0.25f, -0.5f)) };
    m.customAttributes["test:locked"] =
      CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true), SdfVariabilityUniform };
    m.customAttributes["bad name"] = CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true) };
    m.customAttributes["test:mismatch"] =
      CustomAttribute{ SdfValueTypeNames->Float, VtValue(int(1)) };
    m.customAttributes["outputs:surface"] =
      CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true) };

    WriteLayerOptions options;
    {
        TfErrorMark mark;
        ASSERT_TRUE(writeLayer(
          options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData));
        EXPECT_FALSE(mark.IsClean()) << "type mismatch was not reported as a coding error";
        mark.Clear();
    }

    const SdfPath materialPath("/Scene/Materials/Mat");
    ASSERT_TRUE(layer->GetPrimAtPath(materialPath));

    const SdfAttributeSpecHandle offset =
      layer->GetAttributeAtPath(materialPath.AppendProperty(TfToken("test:offset")));
    ASSERT_TRUE(offset);
    EXPECT_TRUE(offset->IsCustom());
    EXPECT_EQ(offset->GetTypeName(), SdfValueTypeNames->Float2);
    EXPECT_EQ(offset->GetVariability(), SdfVariabilityVarying);
    EXPECT_EQ(offset->GetDefaultValue(), VtValue(GfVec2f(0.25f, -0.5f)));

    const SdfAttributeSpecHandle locked =
      layer->GetAttributeAtPath(materialPath.AppendProperty(TfToken("test:locked")));
    ASSERT_TRUE(locked);
    EXPECT_TRUE(locked->IsCustom());
    EXPECT_EQ(locked->GetVariability(), SdfVariabilityUniform);
    EXPECT_EQ(locked->GetDefaultValue(), VtValue(true));

    EXPECT_FALSE(layer->GetAttributeAtPath(materialPath.AppendProperty(TfToken("test:mismatch"))));

    // The writer's own surface output keeps its type and isn't turned into a custom attribute.
    const SdfAttributeSpecHandle surface =
      layer->GetAttributeAtPath(materialPath.AppendProperty(TfToken("outputs:surface")));
    ASSERT_TRUE(surface);
    EXPECT_FALSE(surface->IsCustom());
    EXPECT_EQ(surface->GetTypeName(), SdfValueTypeNames->Token);
}

// Mapping a legacy Material to OpenPBR and back keeps its custom attributes.
TEST(FileFormatUtilsTests, materialCustomAttributesSurviveOpenPbrMapping)
{
    Material material;
    material.customAttributes["test:scale"] =
      CustomAttribute{ SdfValueTypeNames->Float, VtValue(2.0f), SdfVariabilityUniform };
    material.customAttributes["test:offset"] =
      CustomAttribute{ SdfValueTypeNames->Float2, VtValue(GfVec2f(0.25f, -0.5f)) };

    const auto expectSame = [&](const std::map<std::string, CustomAttribute>& actual) {
        ASSERT_EQ(actual.size(), material.customAttributes.size());
        for (const auto& [name, expected] : material.customAttributes) {
            const auto it = actual.find(name);
            ASSERT_NE(it, actual.end()) << name;
            EXPECT_EQ(it->second.typeName, expected.typeName) << name;
            EXPECT_EQ(it->second.value, expected.value) << name;
            EXPECT_EQ(it->second.variability, expected.variability) << name;
        }
    };

    const OpenPbrMaterial pbr = mapMaterialStructToOpenPbrMaterialStruct(material);
    expectSame(pbr.customAttributes);
    expectSame(mapOpenPbrMaterialStructToMaterialStruct(pbr).customAttributes);
}

namespace {

// Writes `data` (a single root node named "Root") and opens it as a stage; the node is authored at
// /Scene/Root. The caller keeps the stage alive while it uses the node's xform ops.
UsdStageRefPtr
writeToStage(UsdData& data)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    WriteLayerOptions options;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    return UsdStage::Open(layer);
}

UsdGeomXformable
rootXformable(const UsdStageRefPtr& stage)
{
    UsdGeomXformable xformable(stage->GetPrimAtPath(SdfPath("/Scene/Root")));
    EXPECT_TRUE(xformable) << "/Scene/Root is not xformable";
    return xformable;
}

std::vector<UsdGeomXformOp>
orderedXformOps(const UsdGeomXformable& xformable)
{
    bool resetsXformStack = false;
    return xformable.GetOrderedXformOps(&resetsXformStack);
}

std::vector<std::string>
opNames(const std::vector<UsdGeomXformOp>& ops)
{
    std::vector<std::string> names;
    for (const UsdGeomXformOp& op : ops) {
        names.push_back(op.GetOpName().GetString());
    }
    return names;
}

} // namespace

// The optional pivot, Euler-rotation and shear ops are authored in the pivot stack order with
// these precisions, and the composed transform applies the pivot around rotation, shear and scale.
TEST(FileFormatUtilsTests, writeNodePivotXformStack)
{
    UsdData data;
    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    root.translation = GfVec3d(1.0, 2.0, 3.0);
    root.pivot = GfVec3f(0.5f, -1.0f, 2.0f);
    root.rotationXYZ = GfVec3f(10.0f, 20.0f, 30.0f);
    root.shear = GfVec3d(0.25, -0.5, 0.125);
    root.scale = GfVec3f(2.0f, 1.0f, 0.5f);

    UsdStageRefPtr stage = writeToStage(data);
    const UsdGeomXformable xformable = rootXformable(stage);
    const std::vector<UsdGeomXformOp> ops = orderedXformOps(xformable);
    GfMatrix4d local;
    bool resetsXformStack = false;
    ASSERT_TRUE(
      xformable.GetLocalTransformation(&local, &resetsXformStack, UsdTimeCode::Default()));

    const std::vector<std::string> expectedOrder = {
        "xformOp:translate",       "xformOp:translate:pivot", "xformOp:rotateXYZ",
        "xformOp:transform:shear", "xformOp:scale",           "!invert!xformOp:translate:pivot",
    };
    ASSERT_EQ(opNames(ops), expectedOrder);
    EXPECT_EQ(ops[0].GetPrecision(), UsdGeomXformOp::PrecisionDouble);
    EXPECT_EQ(ops[1].GetPrecision(), UsdGeomXformOp::PrecisionFloat);
    EXPECT_EQ(ops[2].GetPrecision(), UsdGeomXformOp::PrecisionFloat);
    EXPECT_EQ(ops[4].GetPrecision(), UsdGeomXformOp::PrecisionFloat);
    EXPECT_TRUE(ops[5].IsInverseOp());

    // The (xy, xz, yz) factors land below the diagonal of an otherwise identity matrix.
    GfMatrix4d shear(1.0);
    shear[1][0] = 0.25;
    shear[2][0] = -0.5;
    shear[2][1] = 0.125;
    GfMatrix4d storedShear;
    ASSERT_TRUE(ops[3].Get(&storedShear));
    EXPECT_EQ(storedShear, shear);

    // Row-vector composition, read left (closest to local) to right (closest to world).
    GfMatrix4d pivotM;
    pivotM.SetTranslate(GfVec3d(0.5, -1.0, 2.0));
    GfMatrix4d scaleM;
    scaleM.SetScale(GfVec3d(2.0, 1.0, 0.5));
    GfMatrix4d translateM;
    translateM.SetTranslate(GfVec3d(1.0, 2.0, 3.0));
    const GfMatrix4d rotateM = UsdGeomXformOp::GetOpTransform(
      UsdGeomXformOp::TypeRotateXYZ, VtValue(GfVec3f(10.0f, 20.0f, 30.0f)));
    const GfMatrix4d expected =
      pivotM.GetInverse() * scaleM * shear * rotateM * pivotM * translateM;
    EXPECT_TRUE(GfIsClose(local, expected, 1e-5)) << "local:\n"
                                                  << local << "\nexpected:\n"
                                                  << expected;
}

// Without the optional pivot fields, the authored stack is unchanged: translate, orient, scale.
TEST(FileFormatUtilsTests, writeNodeDefaultXformStackUnchanged)
{
    UsdData data;
    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    root.translation = GfVec3d(1.0, 2.0, 3.0);
    root.rotation = GfQuatf(0.7071068f, 0.0f, 0.7071068f, 0.0f);
    root.scale = GfVec3f(2.0f, 2.0f, 2.0f);

    UsdStageRefPtr stage = writeToStage(data);
    const std::vector<UsdGeomXformOp> ops = orderedXformOps(rootXformable(stage));
    const std::vector<std::string> expectedOrder = { "xformOp:translate",
                                                     "xformOp:orient",
                                                     "xformOp:scale" };
    EXPECT_EQ(opNames(ops), expectedOrder);
}

// rotationXYZ cannot be combined with an orient rotation: the conflict is a coding error and the
// orient op wins.
TEST(FileFormatUtilsTests, writeNodeRotationXYZConflictsWithOrient)
{
    UsdData data;
    auto [rootIdx, root] = data.addNode(-1);
    root.name = "Root";
    root.rotation = GfQuatf(0.7071068f, 0.0f, 0.7071068f, 0.0f);
    root.rotationXYZ = GfVec3f(0.0f, 90.0f, 0.0f);

    TfErrorMark mark;
    UsdStageRefPtr stage = writeToStage(data);
    EXPECT_FALSE(mark.IsClean()) << "rotationXYZ + orient conflict was not flagged";
    mark.Clear();

    const std::vector<UsdGeomXformOp> ops = orderedXformOps(rootXformable(stage));
    const std::vector<std::string> expectedOrder = { "xformOp:orient" };
    EXPECT_EQ(opNames(ops), expectedOrder);
}

// Guards that writeCustomProperties composes recursively (VtDictionaryOverRecursive), not
// shallowly: overlaying a partial update under a nested key must preserve the untouched siblings
// rather than replacing the whole sub-dictionary.
TEST(SdfUtilsTest, writeCustomPropertiesRecursivelyMergesPreservingSiblings)
{
    SdfAbstractDataRefPtr data(new SdfData());
    createPseudoRootSpec(&*data);
    const SdfPath prim = createPrimSpec(&*data, SdfPath::AbsoluteRootPath(), TfToken("Node"));

    // Seed existing customData with a nested sub-dictionary and a top-level sibling.
    VtDictionary seed{ { "test",
                         VtValue(VtDictionary{ { "keep", VtValue(int(1)) },
                                               { "x", VtValue(std::string("old")) } }) },
                       { "otherTop", VtValue(int(9)) } };
    setPrimMetadata(&*data, prim, SdfFieldKeys->CustomData, VtValue(seed));

    // Overlay a partial update under the same nested key.
    writeCustomProperties(
      &*data,
      prim,
      VtDictionary{ { "test",
                      VtValue(VtDictionary{ { "x", VtValue(std::string("new")) },
                                            { "y", VtValue(int(2)) } }) } });

    VtDictionary result;
    SdfAbstractDataTypedValue<VtDictionary> getter(&result);
    ASSERT_TRUE(data->Has(prim, SdfFieldKeys->CustomData, &getter));

    // Top-level sibling survives; "test" remains a dictionary.
    EXPECT_EQ(result.size(), 2u);
    EXPECT_EQ(result["otherTop"], VtValue(int(9)));
    ASSERT_TRUE(result["test"].IsHolding<VtDictionary>());

    // Within "test": untouched key preserved, overlapping key overwritten, new key added. A shallow
    // merge would have replaced the whole sub-dict, dropping "keep".
    VtDictionary nested = result["test"].UncheckedGet<VtDictionary>();
    EXPECT_EQ(nested.size(), 3u);
    EXPECT_EQ(nested["keep"], VtValue(int(1)));
    EXPECT_EQ(nested["x"], VtValue(std::string("new")));
    EXPECT_EQ(nested["y"], VtValue(int(2)));
}

// The single-key convenience setter must accumulate, not clobber: a second write keeps the first.
TEST(SdfUtilsTest, writeCustomPropertySingleKeyPreservesExisting)
{
    SdfAbstractDataRefPtr data(new SdfData());
    createPseudoRootSpec(&*data);
    const SdfPath prim = createPrimSpec(&*data, SdfPath::AbsoluteRootPath(), TfToken("Node"));

    writeCustomProperty(&*data, prim, "test:first", VtValue(int(1)));
    writeCustomProperty(&*data, prim, "test:second", VtValue(int(2)));

    VtDictionary result;
    SdfAbstractDataTypedValue<VtDictionary> getter(&result);
    ASSERT_TRUE(data->Has(prim, SdfFieldKeys->CustomData, &getter));

    EXPECT_EQ(result.size(), 2u);
    EXPECT_EQ(result["test:first"], VtValue(int(1)));
    EXPECT_EQ(result["test:second"], VtValue(int(2)));
}

const SdfPath generalTestMaterialPath("/Scene/Materials/GeneralTestMaterial");
const SdfPath textureTestMaterialPath("/Scene/Materials/TextureTestMaterial");
const SdfPath scaledNormalTestMaterialPath("/Scene/Materials/ScaledNormalTestMaterial");
const SdfPath transmissionTestMaterialPath("/Scene/Materials/TransmissionTestMaterial");

void
defaultBaselineProcessor(Material&)
{}

// The OpenPBR write path extracts normalScale from the texture reader's scale/bias and passes it
// to ND_normalmap's scale input. The read path reconstructs standard GL decode values, so the
// round-trip normalizes the normal map scale/bias to standard OpenGL convention.
void
normalScaleRoundTripMaterialProcessor(Material& m)
{
    m.normal.scale = kOpenGLNormalTexScale;
    m.normal.bias = kOpenGLNormalTexBias;
}

// Same rationale as normalScaleRoundTripMaterialProcessor, applied to both normal slots of the
// scaled-normal test material.
void
scaledNormalRoundTripMaterialProcessor(Material& m)
{
    m.normal.scale = kOpenGLNormalTexScale;
    m.normal.bias = kOpenGLNormalTexBias;
    m.clearcoatNormal.scale = kOpenGLNormalTexScale;
    m.clearcoatNormal.bias = kOpenGLNormalTexBias;
}

template<typename BaselineGenerator, typename BaselineProcessor>
void
readAndCompareMaterial(const UsdStageRefPtr& stage,
                       const SdfPath& materialPath,
                       BaselineGenerator baselineGenerator,
                       BaselineProcessor baselineProcessor)
{
    UsdPrim materialPrim = stage->GetPrimAtPath(materialPath);
    ASSERT_TRUE(materialPrim);

    UsdData usdData;

    ReadLayerOptions options;
    ReadLayerContext ctx;
    ctx.stage = stage;
    ctx.usd = &usdData;
    ctx.options = &options;
    ctx.debugTag = "Test";
    ctx.warnAboutMissingAssets = false;
    EXPECT_TRUE(readMaterial(ctx, materialPrim));

    ASSERT_EQ(usdData.materials.size(), 1);
    const Material& material = usdData.materials[0];

    UsdData baselineData;
    baselineGenerator(baselineData);
    ASSERT_EQ(baselineData.materials.size(), 1);
    Material& baselineMaterial = baselineData.materials[0];
    baselineProcessor(baselineMaterial);

    compareMaterials(material, baselineMaterial, usdData, baselineData);
}

void
defaultOpenPbrBaselineProcessor(OpenPbrMaterial&)
{}

void
normalScaleRoundTripOpenPbrProcessor(OpenPbrMaterial& m)
{
    m.geometry_normal.scale = kOpenGLNormalTexScale;
    m.geometry_normal.bias = kOpenGLNormalTexBias;
}

// Scaled-normal test has scaled-OpenGL on both geometry_normal and geometry_coat_normal.
void
scaledNormalRoundTripOpenPbrProcessor(OpenPbrMaterial& m)
{
    m.geometry_normal.scale = kOpenGLNormalTexScale;
    m.geometry_normal.bias = kOpenGLNormalTexBias;
    m.geometry_coat_normal.scale = kOpenGLNormalTexScale;
    m.geometry_coat_normal.bias = kOpenGLNormalTexBias;
}

template<typename BaselineGenerator, typename BaselineProcessor>
void
readAndCompareOpenPbrMaterial(const UsdStageRefPtr& stage,
                              const SdfPath& materialPath,
                              BaselineGenerator baselineGenerator,
                              BaselineProcessor baselineProcessor)
{
    UsdPrim materialPrim = stage->GetPrimAtPath(materialPath);
    ASSERT_TRUE(materialPrim);

    UsdData usdData;

    ReadLayerOptions options;
    ReadLayerContext ctx;
    ctx.stage = stage;
    ctx.usd = &usdData;
    ctx.options = &options;
    ctx.debugTag = "Test";
    ctx.warnAboutMissingAssets = false;
    EXPECT_TRUE(readMaterial(ctx, materialPrim));

    ASSERT_EQ(usdData.openPbrMaterials.size(), 1);
    const OpenPbrMaterial& material = usdData.openPbrMaterials[0];

    UsdData baselineData;
    baselineGenerator(baselineData);
    ASSERT_EQ(baselineData.openPbrMaterials.size(), 1);
    OpenPbrMaterial& baselineMaterial = baselineData.openPbrMaterials[0];
    baselineProcessor(baselineMaterial);

    compareOpenPbrMaterials(material, baselineMaterial, usdData, baselineData);
}

TEST(FileFormatUtilsTests, readUsdPreviewSurface)
{
    UsdStageRefPtr stage = openAssetStage(assetDir + "data/baseline_writeUsdPreviewSurface.usda");
    ASSERT_TRUE(stage);

    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        // UsdPreviewSurface doesn't support a number of inputs, so we clear them
        // from the baseline before comparison
        auto processor = [](OpenPbrMaterial& m) {
            m.specular_weight = {};
            m.normalScale = 1.0f;
            m.coat_color = {};
            m.coat_ior = {};
            m.coatSpecularLevel = {};
            m.geometry_coat_normal = {};
            m.fuzz_weight = {};
            m.fuzz_color = {};
            m.fuzz_roughness = {};
            m.specular_roughness_anisotropy = {};
            m.anisotropyAngle = {};
            m.transmission_weight = {};
            m.volumeThickness = {};
            m.transmission_depth = {};
            m.transmission_color = {};
            m.subsurface_weight = {};
            m.subsurface_radius = {};
            m.subsurface_color = {};
            m.emission_luminance = {};
            m.clearcoatModelsTransmissionTint = false;
            m.isUnlit = false;
        };
        readAndCompareOpenPbrMaterial(
          stage, generalTestMaterialPath, fillGeneralTestOpenPbrMaterial, processor);
        readAndCompareOpenPbrMaterial(
          stage, textureTestMaterialPath, fillTextureTestOpenPbrMaterial, processor);
        readAndCompareOpenPbrMaterial(
          stage, scaledNormalTestMaterialPath, fillScaledNormalTestOpenPbrMaterial, processor);
        readAndCompareOpenPbrMaterial(stage,
                                      transmissionTestMaterialPath,
                                      fillTransmissionOpenPbrMaterialAsUsdPreviewSurfaceBaseline,
                                      processor);
    } else {
        // UsdPreviewSurface doesn't support a number of inputs, so we clear them
        // from the baseline before comparison
        auto processor = [](Material& baselineMaterial) {
            baselineMaterial.specularLevel = {};
            baselineMaterial.normalScale = {};
            baselineMaterial.clearcoatColor = {};
            baselineMaterial.clearcoatIor = {};
            baselineMaterial.clearcoatSpecular = {};
            baselineMaterial.clearcoatNormal = {};
            baselineMaterial.sheenColor = {};
            baselineMaterial.sheenRoughness = {};
            baselineMaterial.anisotropyLevel = {};
            baselineMaterial.anisotropyAngle = {};
            baselineMaterial.transmission = {};
            baselineMaterial.volumeThickness = {};
            baselineMaterial.absorptionDistance = {};
            baselineMaterial.absorptionColor = {};
            baselineMaterial.scatteringDistance = {};
            baselineMaterial.scatteringColor = {};
            baselineMaterial.clearcoatModelsTransmissionTint = false;
            baselineMaterial.isUnlit = false;
        };
        readAndCompareMaterial(stage, generalTestMaterialPath, fillGeneralTestMaterial, processor);
        readAndCompareMaterial(stage, textureTestMaterialPath, fillTextureTestMaterial, processor);
        readAndCompareMaterial(
          stage, scaledNormalTestMaterialPath, fillScaledNormalTestMaterial, processor);
        readAndCompareMaterial(stage,
                               transmissionTestMaterialPath,
                               fillTransmissionMaterialAsUsdPreviewSurfaceBaseline,
                               processor);
    }
}

TEST(FileFormatUtilsTests, readASM)
{
    // ASM-specific: this test reads an ASM-network golden USDA. Remove this skip (and the
    // test) when ASM is fully retired.
    if (!isWriteAsmEnabled()) {
        GTEST_SKIP() << "ASM writer is disabled; ASM-specific test will be removed with ASM";
    }

    UsdStageRefPtr stage = openAssetStage(assetDir + "data/baseline_writeASM.usda");
    ASSERT_TRUE(stage);

    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        readAndCompareOpenPbrMaterial(stage,
                                      generalTestMaterialPath,
                                      fillGeneralTestOpenPbrMaterial,
                                      defaultOpenPbrBaselineProcessor);
        readAndCompareOpenPbrMaterial(stage,
                                      textureTestMaterialPath,
                                      fillTextureTestOpenPbrMaterial,
                                      defaultOpenPbrBaselineProcessor);
        readAndCompareOpenPbrMaterial(stage,
                                      scaledNormalTestMaterialPath,
                                      fillScaledNormalTestOpenPbrMaterial,
                                      defaultOpenPbrBaselineProcessor);
        readAndCompareOpenPbrMaterial(stage,
                                      transmissionTestMaterialPath,
                                      fillTransmissionOpenPbrMaterial,
                                      defaultOpenPbrBaselineProcessor);
    } else {
        readAndCompareMaterial(
          stage, generalTestMaterialPath, fillGeneralTestMaterial, defaultBaselineProcessor);
        readAndCompareMaterial(
          stage, textureTestMaterialPath, fillTextureTestMaterial, defaultBaselineProcessor);
        readAndCompareMaterial(stage,
                               scaledNormalTestMaterialPath,
                               fillScaledNormalTestMaterial,
                               defaultBaselineProcessor);
        readAndCompareMaterial(
          stage, transmissionTestMaterialPath, fillTransmissionMaterial, defaultBaselineProcessor);
    }
}

TEST(FileFormatUtilsTests, readOpenPBR)
{
    UsdStageRefPtr stage = openAssetStage(assetDir + "data/baseline_writeOpenPBR.usda");
    ASSERT_TRUE(stage);

    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        readAndCompareOpenPbrMaterial(stage,
                                      generalTestMaterialPath,
                                      fillGeneralTestOpenPbrMaterial,
                                      defaultOpenPbrBaselineProcessor);
        readAndCompareOpenPbrMaterial(stage,
                                      textureTestMaterialPath,
                                      fillTextureTestOpenPbrMaterial,
                                      normalScaleRoundTripOpenPbrProcessor);
        readAndCompareOpenPbrMaterial(stage,
                                      scaledNormalTestMaterialPath,
                                      fillScaledNormalTestOpenPbrMaterial,
                                      scaledNormalRoundTripOpenPbrProcessor);
        readAndCompareOpenPbrMaterial(stage,
                                      transmissionTestMaterialPath,
                                      fillTransmissionOpenPbrMaterial,
                                      defaultOpenPbrBaselineProcessor);
    } else {
        readAndCompareMaterial(
          stage, generalTestMaterialPath, fillGeneralTestMaterial, defaultBaselineProcessor);
        readAndCompareMaterial(stage,
                               textureTestMaterialPath,
                               fillTextureTestMaterial,
                               normalScaleRoundTripMaterialProcessor);
        readAndCompareMaterial(stage,
                               scaledNormalTestMaterialPath,
                               fillScaledNormalTestMaterial,
                               scaledNormalRoundTripMaterialProcessor);
        readAndCompareMaterial(
          stage, transmissionTestMaterialPath, fillTransmissionMaterial, defaultBaselineProcessor);
    }
}

// A place2d node rotates clockwise and subtracts its offset, so it must hold the negated
// UsdTransform2d rotation and translation to map texture coordinates the same way.
TEST(FileFormatUtilsTests, place2dMatchesUsdTransform2d)
{
    const float rotation = 30.0f;
    const GfVec2f scale(2.0f, 1.0f);
    const GfVec2f translation(0.2f, 0.1f);

    UsdData data;
    auto [imageId, image] = data.addImage();
    image.name = "color";
    image.uri = "textures/color.png";
    image.format = ImageFormat::ImageFormatPng;
    Input input;
    input.image = imageId;
    input.channel = AdobeTokens->rgb;
    input.colorspace = AdobeTokens->sRGB;
    input.uvRotation = rotation;
    input.uvScale = scale;
    input.uvTranslation = translation;
    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    if (useOpenPbr) {
        OpenPbrMaterial& m = data.addOpenPbrMaterial().second;
        m.name = "UvTransformMaterial";
        m.emission_color = input;
        m.emission_luminance = Input{ VtValue(kAsmToOpenPbrEmissionFactor) };
    } else {
        Material& m = data.addMaterial().second;
        m.name = "UvTransformMaterial";
        m.emissiveColor = input;
    }

    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());
    WriteLayerOptions options;
    options.writeUsdPreviewSurface = true;
    options.writeASM = false;
    options.writeOpenPBR = true;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);
    UsdStageRefPtr stage = UsdStage::Open(layer);
    ASSERT_TRUE(stage);

    const SdfPath materialPath("/Scene/Materials/UvTransformMaterial");
    UsdPrim place2d =
      stage->GetPrimAtPath(materialPath.AppendPath(SdfPath("OpenPBR/emission_color_uv_transform")));
    ASSERT_TRUE(place2d);
    UsdShadeShader place2dShader(place2d);
    float rotate = 0.0f;
    GfVec2f place2dScale(0.0f);
    GfVec2f offset(0.0f);
    ASSERT_TRUE(place2dShader.GetInput(TfToken("rotate")).Get(&rotate));
    ASSERT_TRUE(place2dShader.GetInput(TfToken("scale")).Get(&place2dScale));
    ASSERT_TRUE(place2dShader.GetInput(TfToken("offset")).Get(&offset));
    EXPECT_FLOAT_EQ(rotate, -30.0f);
    EXPECT_TRUE(GfIsClose(place2dScale, GfVec2f(0.5f, 1.0f), 1e-6));
    EXPECT_TRUE(GfIsClose(offset, GfVec2f(-0.2f, -0.1f), 1e-6));

    // Both the UsdTransform2d and the place2d node map texture coordinates the same way.
    EXPECT_TRUE(
      assertUvTransformNodesMatch(stage->GetPrimAtPath(materialPath), [&](const GfVec2f& uv) {
          return evalUsdTransform2d(uv, rotation, scale, translation);
      }));

    // Reading prefers the OpenPBR network, so this reads the place2d node back.
    UsdData readData;
    ReadLayerOptions readOptions;
    ReadLayerContext ctx;
    ctx.stage = stage;
    ctx.usd = &readData;
    ctx.options = &readOptions;
    ctx.debugTag = "Test";
    ctx.warnAboutMissingAssets = false;
    ASSERT_TRUE(readMaterial(ctx, stage->GetPrimAtPath(materialPath)));
    const Input* readInput = nullptr;
    if (useOpenPbr) {
        ASSERT_EQ(readData.openPbrMaterials.size(), 1);
        readInput = &readData.openPbrMaterials[0].emission_color;
    } else {
        ASSERT_EQ(readData.materials.size(), 1);
        readInput = &readData.materials[0].emissiveColor;
    }
    EXPECT_FLOAT_EQ(readInput->uvRotation, rotation);
    EXPECT_TRUE(GfIsClose(readInput->uvScale, scale, 1e-6));
    EXPECT_TRUE(GfIsClose(readInput->uvTranslation, translation, 1e-6));
}

namespace {
GfMatrix2d
uvRotationMatrix(double degrees)
{
    const double r = GfDegreesToRadians(degrees);
    return GfMatrix2d(std::cos(r), -std::sin(r), std::sin(r), std::cos(r));
}

GfMatrix2d
uvScaleMatrix(double x, double y)
{
    return GfMatrix2d(x, 0.0, 0.0, y);
}
}

TEST(FileFormatUtilsTests, decomposeUvTransform)
{
    // A material-wide (1, 2) scale over a texture rotated by 45 degrees has no exact
    // UsdTransform2d equivalent; the nearest one drops the shear.
    UvTransformDecomposition d;
    ASSERT_TRUE(decomposeUvTransform(uvScaleMatrix(1.0, 2.0) * uvRotationMatrix(45.0), d));
    EXPECT_NEAR(d.rotation, 63.4349f, 1e-3f);
    EXPECT_NEAR(d.scale[0], 1.5811f, 1e-4f);
    EXPECT_NEAR(d.scale[1], 1.2649f, 1e-4f);
    EXPECT_NEAR(d.shear, 0.9487f, 1e-4f);
    EXPECT_TRUE(d.shearDropped);

    // Rotating after scaling is what UsdTransform2d expresses, so it decomposes exactly.
    ASSERT_TRUE(decomposeUvTransform(uvRotationMatrix(30.0) * uvScaleMatrix(2.0, 1.0), d));
    EXPECT_NEAR(d.rotation, 30.0f, 1e-4f);
    EXPECT_TRUE(GfIsClose(d.scale, GfVec2f(2.0f, 1.0f), 1e-6));
    EXPECT_FALSE(d.shearDropped);

    // A mirror keeps its orientation through a negative Y scale.
    const GfMatrix2d mirror = uvScaleMatrix(-1.0, 3.0);
    ASSERT_TRUE(decomposeUvTransform(mirror, d));
    EXPECT_FALSE(d.shearDropped);
    EXPECT_TRUE(GfIsClose(
      uvRotationMatrix(d.rotation) * uvScaleMatrix(d.scale[0], d.scale[1]), mirror, 1e-6));

    // No X extent: the second column defines the rotation.
    ASSERT_TRUE(decomposeUvTransform(uvRotationMatrix(20.0) * uvScaleMatrix(0.0, 2.0), d));
    EXPECT_NEAR(d.rotation, 20.0f, 1e-4f);
    EXPECT_TRUE(GfIsClose(d.scale, GfVec2f(0.0f, 2.0f), 1e-6));

    const double nan = std::numeric_limits<double>::quiet_NaN();
    EXPECT_FALSE(decomposeUvTransform(GfMatrix2d(nan, 0.0, 0.0, 1.0), d));
    // Finite input whose X scale overflows a float
    EXPECT_FALSE(decomposeUvTransform(GfMatrix2d(3e38, 0.0, 3e38, 1.0), d));
}

// A texture reader's fallback/default must not surface as the input's constant value; consumers
// apply that value alongside the texture (e.g. a hot-pink fallback tinting the exported material).
TEST(FileFormatUtilsTests, readOpenPBRIgnoresTextureReaderFallback)
{
    if (!isNativeOpenPbrProcessingEnabled()) {
        GTEST_SKIP() << "Requires native OpenPBR processing";
    }

    UsdStageRefPtr stage = openAssetStage(assetDir + "data/test_textureFallback.usda");
    ASSERT_TRUE(stage);

    UsdPrim materialPrim = stage->GetPrimAtPath(SdfPath("/Scene/Materials/FallbackTestMaterial"));
    ASSERT_TRUE(materialPrim);

    UsdData usdData;
    ReadLayerOptions options;
    ReadLayerContext ctx;
    ctx.stage = stage;
    ctx.usd = &usdData;
    ctx.options = &options;
    ctx.debugTag = "Test";
    ctx.warnAboutMissingAssets = false;
    ASSERT_TRUE(readMaterial(ctx, materialPrim));
    ASSERT_EQ(usdData.openPbrMaterials.size(), 1);
    const OpenPbrMaterial& m = usdData.openPbrMaterials[0];

    auto expectTexturedWithoutValue =
      [](const char* name, const Input& input, const TfToken& channel) {
          EXPECT_GE(input.image, 0) << name;
          EXPECT_EQ(input.channel, channel) << name;
          EXPECT_TRUE(input.value.IsEmpty()) << name << " holds " << input.value;
      };
    // ND_UsdUVTexture_23 (fallback), ND_image_color3 (default) and ND_image_vector4 (default)
    expectTexturedWithoutValue("base_color", m.base_color, AdobeTokens->rgb);
    expectTexturedWithoutValue("specular_roughness", m.specular_roughness, AdobeTokens->r);
    expectTexturedWithoutValue("emission_color", m.emission_color, AdobeTokens->rgb);
    expectTexturedWithoutValue("coat_weight", m.coat_weight, AdobeTokens->g);
    expectTexturedWithoutValue("occlusion", m.occlusion, AdobeTokens->r);

    // Without a resolved texture the fallback is the only content and stays a constant.
    UsdData noFileData;
    ctx.usd = &noFileData;
    UsdPrim noFilePrim = stage->GetPrimAtPath(SdfPath("/Scene/Materials/NoFileFallbackMaterial"));
    ASSERT_TRUE(noFilePrim);
    ASSERT_TRUE(readMaterial(ctx, noFilePrim));
    ASSERT_EQ(noFileData.openPbrMaterials.size(), 1);
    const Input& noFileInput = noFileData.openPbrMaterials[0].base_color;
    EXPECT_LT(noFileInput.image, 0);
    ASSERT_TRUE(noFileInput.value.IsHolding<GfVec3f>());
    EXPECT_EQ(noFileInput.value.UncheckedGet<GfVec3f>(), GfVec3f(1.0f, 0.2f, 0.7f));
}

TEST(FileFormatUtilsTests, invalidNetworkReading)
{
    UsdStageRefPtr stage = openAssetStage(assetDir + "data/test_invalidNetworks.usda");
    ASSERT_TRUE(stage);

    UsdPrim materials = stage->GetPrimAtPath(SdfPath("/Scene/Materials"));
    ASSERT_TRUE(materials);

    for (UsdPrim materialPrim : materials.GetChildren()) {
        UsdShadeMaterial material(materialPrim);
        ASSERT_TRUE(material);

        std::cout << "Reading bad network at " << materialPrim.GetPath().GetText() << std::endl;

        UsdData usdData;

        ReadLayerOptions options;
        ReadLayerContext ctx;
        ctx.stage = stage;
        ctx.usd = &usdData;
        ctx.options = &options;
        ctx.debugTag = "Test";
        ctx.warnAboutMissingAssets = false;
        // This material is bad and we expect a failure to read the network
        EXPECT_FALSE(readMaterial(ctx, materialPrim));

        // XXX This is worth debating, whether or not we should have a partial material in the scene
        // We current continue with a partial material
        if (isNativeOpenPbrProcessingEnabled()) {
            ASSERT_EQ(usdData.openPbrMaterials.size(), 1);
        } else {
            ASSERT_EQ(usdData.materials.size(), 1);
        }
    }
}

namespace {
int
countWarningsMentioning(const std::vector<std::string>& warnings, const std::string& needle)
{
    int count = 0;
    for (const auto& w : warnings) {
        if (w.find(needle) != std::string::npos) {
            ++count;
        }
    }
    return count;
}
}

TEST(FileFormatUtilsTests, deprecatedMaterialSettingsWarnOncePerProcess)
{
    resetDeprecationWarningOnceFlagsForTesting();

    UsdDiagnosticDelegate delegate;

    // Three calls with both deprecated settings enabled — expect exactly one
    // warning per setting regardless of call count.
    warnOnceOnDeprecatedMaterialSettings(/*writeASM*/ true, /*writeUsdPreviewSurface*/ true);
    warnOnceOnDeprecatedMaterialSettings(/*writeASM*/ true, /*writeUsdPreviewSurface*/ true);
    warnOnceOnDeprecatedMaterialSettings(/*writeASM*/ true, /*writeUsdPreviewSurface*/ true);

    EXPECT_EQ(countWarningsMentioning(delegate.GetWarnings(), "USD_FILEFORMATS_WRITE_ASM"), 1);
    EXPECT_EQ(
      countWarningsMentioning(delegate.GetWarnings(), "USD_FILEFORMATS_WRITE_USDPREVIEWSURFACE"),
      1);

    // Each warning should tell the user how to suppress it by setting the deprecated
    // flag to 0.
    for (const auto& w : delegate.GetWarnings()) {
        EXPECT_NE(w.find("=0"), std::string::npos);
    }

    // After reset, a call with both settings false must stay silent.
    resetDeprecationWarningOnceFlagsForTesting();
    UsdDiagnosticDelegate silent;
    warnOnceOnDeprecatedMaterialSettings(/*writeASM*/ false, /*writeUsdPreviewSurface*/ false);
    EXPECT_EQ(countWarningsMentioning(silent.GetWarnings(), "USD_FILEFORMATS_WRITE_ASM"), 0);
    EXPECT_EQ(
      countWarningsMentioning(silent.GetWarnings(), "USD_FILEFORMATS_WRITE_USDPREVIEWSURFACE"), 0);
}

/// InputTranslator tests //////////////////////////////////////////////////////////////////////////

// Verify translateMax with constant scalar inputs returns the per-element maximum.
TEST(InputTranslatorTests, TranslateMaxConstantScalar)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/false, images, "test");

    Input a, b, out;
    a.value = VtValue(0.3f);
    b.value = VtValue(0.7f);

    ASSERT_TRUE(translator.translateMax("ab", a, b, out));
    ASSERT_TRUE(out.value.IsHolding<float>());
    EXPECT_FLOAT_EQ(out.value.UncheckedGet<float>(), 0.7f);

    // Swap inputs — result is the same
    ASSERT_TRUE(translator.translateMax("ba", b, a, out));
    ASSERT_TRUE(out.value.IsHolding<float>());
    EXPECT_FLOAT_EQ(out.value.UncheckedGet<float>(), 0.7f);

    // Equal inputs
    ASSERT_TRUE(translator.translateMax("aa", a, a, out));
    EXPECT_FLOAT_EQ(out.value.UncheckedGet<float>(), 0.3f);

    // Empty input must return false
    Input empty;
    EXPECT_FALSE(translator.translateMax("emptyLeft", empty, a, out));
    EXPECT_FALSE(translator.translateMax("emptyRight", a, empty, out));
}

// Verify translateMax with constant GfVec3f inputs operates per-channel.
TEST(InputTranslatorTests, TranslateMaxConstantVec3)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/false, images, "test");

    Input a, b, out;
    a.value = VtValue(GfVec3f(0.1f, 0.8f, 0.3f));
    b.value = VtValue(GfVec3f(0.5f, 0.2f, 0.9f));

    ASSERT_TRUE(translator.translateMax("vec3", a, b, out));
    ASSERT_TRUE(out.value.IsHolding<GfVec3f>());
    GfVec3f result = out.value.UncheckedGet<GfVec3f>();
    EXPECT_FLOAT_EQ(result[0], 0.5f); // max(0.1, 0.5)
    EXPECT_FLOAT_EQ(result[1], 0.8f); // max(0.8, 0.2)
    EXPECT_FLOAT_EQ(result[2], 0.9f); // max(0.3, 0.9)
}

// Verify translateMax with image inputs produces the correct per-pixel per-channel maximum.
// Images are injected as intermediates (decoded pixels in mImagesSrc) so no PNG encoding
// is needed on the input side; only the output is encoded.
TEST(InputTranslatorTests, TranslateMaxImages)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");

    // Image A: 2×2 RGB, every pixel = (0.2, 0.8, 0.4)
    // Image B: 2×2 RGB, every pixel = (0.6, 0.3, 0.7)
    // Expected max:                   (0.6, 0.8, 0.7) at every pixel
    Image imgA, imgB;
    imgA.allocate(2, 2, 3);
    imgB.allocate(2, 2, 3);
    for (int i = 0; i < 4; ++i) {
        imgA.pixels[i * 3 + 0] = 0.2f;
        imgA.pixels[i * 3 + 1] = 0.8f;
        imgA.pixels[i * 3 + 2] = 0.4f;
        imgB.pixels[i * 3 + 0] = 0.6f;
        imgB.pixels[i * 3 + 1] = 0.3f;
        imgB.pixels[i * 3 + 2] = 0.7f;
    }

    Input inA, inB;
    inA.image = translator.addImage(
      std::move(imgA), "imgA", "imgA.png", ImageFormatPng, /*intermediate=*/true);
    inA.channel = AdobeTokens->rgb;
    inB.image = translator.addImage(
      std::move(imgB), "imgB", "imgB.png", ImageFormatPng, /*intermediate=*/true);
    inB.channel = AdobeTokens->rgb;

    Input out;
    ASSERT_TRUE(translator.translateMax("maxAB", inA, inB, out));
    ASSERT_GE(out.image, 0);

    // Only the final output image should appear in getImages() — no intermediates
    const std::vector<ImageAsset>& outImages = translator.getImages();
    ASSERT_EQ(outImages.size(), 1u);

    // Decode the output PNG and verify per-pixel values (PNG round-trip introduces small error)
    Image decoded;
    ASSERT_TRUE(decoded.read(outImages[0]));
    ASSERT_EQ(decoded.width, 2);
    ASSERT_EQ(decoded.height, 2);
    ASSERT_EQ(decoded.channels, 3);

    constexpr float kTol = 0.01f; // PNG is 8-bit, so ~0.004 quantization error
    for (int i = 0; i < 4; ++i) {
        EXPECT_NEAR(decoded.pixels[i * 3 + 0], 0.6f, kTol) << "pixel " << i << " R";
        EXPECT_NEAR(decoded.pixels[i * 3 + 1], 0.8f, kTol) << "pixel " << i << " G";
        EXPECT_NEAR(decoded.pixels[i * 3 + 2], 0.7f, kTol) << "pixel " << i << " B";
    }
}

// Verify that intermediate=true results are stored inside the translator and can be
// consumed by a subsequent operation without appearing in getImages().
//
// Pipeline under test:
//   src (0.5, 0.5, 0.5)  ─── translateProduct(×0.8) [intermediate] ──► (0.4, 0.4, 0.4)
//                                                                              │
//                                                            translateMax(0.5) ▼
//                                                                       (0.5, 0.5, 0.5)  [final]
TEST(InputTranslatorTests, TranslateIntermediateChaining)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");

    // Source image: 1×1 RGB, all channels = 0.5
    Image srcImg;
    srcImg.allocate(1, 1, 3);
    srcImg.pixels = { 0.5f, 0.5f, 0.5f };

    Input src;
    src.image = translator.addImage(
      std::move(srcImg), "src", "src.png", ImageFormatPng, /*intermediate=*/true);
    src.channel = AdobeTokens->rgb;

    // Step 1 (intermediate): multiply by 0.8 → (0.4, 0.4, 0.4), stored in mImagesSrc only
    Input factor;
    factor.value = VtValue(GfVec3f(0.8f, 0.8f, 0.8f));
    Input step1;
    ASSERT_TRUE(translator.translateProduct("step1", src, factor, step1, /*intermediate=*/true));
    EXPECT_GE(step1.image, 0);

    // Step 2 (final): max(step1, 0.5) → per-channel max(0.4, 0.5) = 0.5, stored in mImagesDst
    Input floor;
    floor.value = VtValue(GfVec3f(0.5f, 0.5f, 0.5f));
    Input finalOut;
    ASSERT_TRUE(translator.translateMax("step2", step1, floor, finalOut));
    EXPECT_GE(finalOut.image, 0);

    // Only the non-intermediate final image should be in getImages()
    const std::vector<ImageAsset>& outImages = translator.getImages();
    ASSERT_EQ(outImages.size(), 1u) << "Intermediate image must not appear in getImages()";

    // Verify pixel values: max(0.4, 0.5) = 0.5 per channel
    Image decoded;
    ASSERT_TRUE(decoded.read(outImages[0]));
    constexpr float kTol = 0.01f;
    EXPECT_NEAR(decoded.pixels[0], 0.5f, kTol) << "R";
    EXPECT_NEAR(decoded.pixels[1], 0.5f, kTol) << "G";
    EXPECT_NEAR(decoded.pixels[2], 0.5f, kTol) << "B";
}

TEST(InputTranslatorTests, IntermediateImageFormatSurvivesChainedOperations)
{
    for (ImageFormat format : { ImageFormatPng, ImageFormatExr }) {
        SCOPED_TRACE(TfStringPrintf("format=%d", static_cast<int>(format)));
        std::vector<ImageAsset> images;
        InputTranslator translator(/*exportImages=*/true, images, "test");
        Image image, factorImage;
        ASSERT_TRUE(image.allocate(1, 1, 3));
        ASSERT_TRUE(factorImage.allocate(1, 1, 1));
        image.pixels = { 0.2f, 0.4f, 0.8f };
        factorImage.pixels = { 0.5f };
        Input source, factor;
        source.image = translator.addImage(
          std::move(image), "source", "source." + getFormatExtension(format), format, true);
        source.channel = AdobeTokens->rgb;
        factor.image =
          translator.addImage(std::move(factorImage), "factor", "factor.png", ImageFormatPng, true);
        factor.channel = AdobeTokens->r;
        EXPECT_TRUE(translator.getImages().empty());

        Input outputs[3];
        ASSERT_TRUE(translator.translateFactor(source, factor, outputs[0]));
        ASSERT_TRUE(translator.extractChannel("green", source, 1, 0.25f, 0.1f, outputs[1]));
        Input affine;
        ASSERT_TRUE(translator.translateAffine("affine", source, 0.5f, 0.1f, affine, true));
        ASSERT_EQ(translator.getImages().size(), 2u);
        ASSERT_TRUE(translator.translateDirect(affine, outputs[2]));
        ASSERT_EQ(translator.getImages().size(), 3u);
        const std::vector<std::vector<float>> expected = { { 0.1f, 0.2f, 0.4f },
                                                           { 0.2f },
                                                           { 0.2f, 0.3f, 0.5f } };
        for (size_t i = 0; i < 3; ++i) {
            SCOPED_TRACE(TfStringPrintf("operation=%zu", i));
            ASSERT_GE(outputs[i].image, 0);
            const auto& asset = translator.getImages().at(outputs[i].image);
            EXPECT_EQ(asset.format, format);
            EXPECT_FALSE(asset.image.empty());
            Image decoded;
            ASSERT_TRUE(decoded.read(asset));
            ASSERT_EQ(decoded.pixels.size(), expected[i].size());
            for (size_t c = 0; c < expected[i].size(); ++c) {
                EXPECT_NEAR(decoded.pixels[c], expected[i][c], 0.005f);
            }
        }
    }
}

TEST(InputTranslatorTests, IntermediateImageInfersFormatBeforeChannelExtraction)
{
    for (bool exrUri : { false, true }) {
        SCOPED_TRACE(TfStringPrintf("exrUri=%d", exrUri));
        std::vector<ImageAsset> images;
        InputTranslator translator(/*exportImages=*/true, images, "test");
        Image image;
        ASSERT_TRUE(image.allocate(1, 1, 3));
        image.pixels = { 0.2f, 0.4f, 0.8f };
        Input source;
        source.image = translator.addImage(
          std::move(image), "source", exrUri ? "source.exr" : "source", ImageFormatUnknown, true);
        source.channel = AdobeTokens->rgb;
        EXPECT_TRUE(translator.getImages().empty());
        Input output;
        ASSERT_TRUE(translator.extractChannel("green", source, 1, 1.0f, 0.0f, output));
        ASSERT_EQ(translator.getImages().size(), 1u);
        const auto& asset = translator.getImages().at(output.image);
        EXPECT_EQ(asset.format, exrUri ? ImageFormatExr : ImageFormatPng);
        Image decoded;
        ASSERT_TRUE(decoded.read(asset));
        ASSERT_EQ(decoded.pixels.size(), 1u);
        EXPECT_NEAR(decoded.pixels[0], 0.4f, 0.005f);
    }
}

TEST(InputTranslatorTests, IntermediateImagesPreserveUrisOnDirectExport)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");
    Input inputs[2];
    for (int i = 0; i < 2; ++i) {
        Image image;
        ASSERT_TRUE(image.allocate(2, 1, 4));
        image.pixels = { 1.0f, 0.5f, 0.25f, i * 0.5f, 0.25f, 0.5f, 1.0f, 1.0f - i * 0.5f };
        inputs[i].image = translator.addImage(std::move(image),
                                              "computed",
                                              "computed-" + std::to_string(i) + ".png",
                                              ImageFormatPng,
                                              /*intermediate=*/true);
        inputs[i].channel = AdobeTokens->rgba;
    }
    EXPECT_TRUE(translator.getImages().empty());
    Input outputs[2];
    ASSERT_TRUE(translator.translateDirect(inputs[0], outputs[0]));
    ASSERT_TRUE(translator.translateDirect(inputs[1], outputs[1]));
    const auto& exported = translator.getImages();
    ASSERT_EQ(exported.size(), 2);
    EXPECT_NE(outputs[0].image, outputs[1].image);
    for (int i = 0; i < 2; ++i) {
        const auto& asset = exported[outputs[i].image];
        EXPECT_EQ(asset.uri, "direct-computed-" + std::to_string(i) + ".png");
        EXPECT_EQ(asset.format, ImageFormatPng);
        Image decoded;
        ASSERT_TRUE(decoded.read(asset));
        ASSERT_EQ(decoded.width, 2);
        ASSERT_EQ(decoded.height, 1);
        ASSERT_EQ(decoded.channels, 4);
        EXPECT_NEAR(decoded.pixels[3], i * 0.5f, 1.0f / 255.0f);
        EXPECT_NEAR(decoded.pixels[7], 1.0f - i * 0.5f, 1.0f / 255.0f);
        EXPECT_EQ(decoded.pixels[0], 1.0f);
        EXPECT_EQ(decoded.pixels[6], 1.0f);
    }
}

TEST(InputTranslatorTests, TranslateThinWalledScatterWeightsTexture)
{
    struct TestCase
    {
        bool transmissionTexture;
        bool scatterStrengthTexture;
    };
    const TestCase testCases[] = { { true, false }, { false, true }, { true, true } };

    for (const TestCase& testCase : testCases) {
        SCOPED_TRACE(TfStringPrintf("transmissionTexture=%d scatterStrengthTexture=%d",
                                    testCase.transmissionTexture,
                                    testCase.scatterStrengthTexture));
        std::vector<ImageAsset> images;
        InputTranslator translator(/*exportImages=*/true, images, "test");

        Input transmission;
        if (testCase.transmissionTexture) {
            Image transmissionImage;
            transmissionImage.allocate(1, 1, 1);
            transmissionImage.pixels = { 0.8f };
            transmission.image = translator.addImage(std::move(transmissionImage),
                                                     "transmission",
                                                     "transmission.png",
                                                     ImageFormatPng,
                                                     /*intermediate=*/true);
            transmission.channel = AdobeTokens->r;
        } else {
            transmission.value = 0.8f;
        }

        Input scatterStrength;
        if (testCase.scatterStrengthTexture) {
            Image scatterStrengthImage;
            scatterStrengthImage.allocate(1, 1, 4);
            scatterStrengthImage.pixels = { 0.9f, 0.8f, 0.7f, 0.25f };
            scatterStrength.image = translator.addImage(std::move(scatterStrengthImage),
                                                        "scatterStrength",
                                                        "scatterStrength.png",
                                                        ImageFormatPng,
                                                        /*intermediate=*/true);
            scatterStrength.channel = AdobeTokens->a;
        } else {
            scatterStrength.value = 0.25f;
        }

        Input transmissionOut;
        Input subsurfaceOut;
        ASSERT_TRUE(translator.translateThinWalledScatterWeights(
          "scatterWeights", transmission, scatterStrength, transmissionOut, subsurfaceOut));

        const std::vector<ImageAsset>& outImages = translator.getImages();
        ASSERT_EQ(outImages.size(), 2u);
        ASSERT_GE(transmissionOut.image, 0);
        ASSERT_GE(subsurfaceOut.image, 0);
        EXPECT_EQ(transmissionOut.channel, AdobeTokens->r);
        EXPECT_EQ(subsurfaceOut.channel, AdobeTokens->r);
        EXPECT_EQ(transmissionOut.scale, GfVec4f(1.0f));
        EXPECT_EQ(subsurfaceOut.scale, GfVec4f(1.0f));

        Image decodedTransmission;
        Image decodedSubsurface;
        ASSERT_TRUE(decodedTransmission.read(outImages[transmissionOut.image]));
        ASSERT_TRUE(decodedSubsurface.read(outImages[subsurfaceOut.image]));

        constexpr float kTol = 0.01f;
        EXPECT_NEAR(decodedTransmission.pixels[0], 0.6f, kTol);
        EXPECT_NEAR(decodedSubsurface.pixels[0], 0.5f, kTol);
    }
}

TEST(InputTranslatorTests, TranslateThinWalledScatterWeightsIncludeConstantsInTextureKeys)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Image transmissionImage;
    transmissionImage.allocate(1, 1, 1);
    transmissionImage.pixels = { 0.8f };
    Input transmission;
    transmission.image = translator.addImage(std::move(transmissionImage),
                                             "transmission",
                                             "transmission.png",
                                             ImageFormatPng,
                                             /*intermediate=*/true);
    transmission.channel = AdobeTokens->r;

    Input scatterStrengthLow;
    scatterStrengthLow.value = 0.25f;
    Input transmissionLow;
    Input subsurfaceLow;
    ASSERT_TRUE(translator.translateThinWalledScatterWeights(
      "scatterWeights", transmission, scatterStrengthLow, transmissionLow, subsurfaceLow));

    Input scatterStrengthHigh;
    scatterStrengthHigh.value = 0.5f;
    Input transmissionHigh;
    Input subsurfaceHigh;
    ASSERT_TRUE(translator.translateThinWalledScatterWeights(
      "scatterWeights", transmission, scatterStrengthHigh, transmissionHigh, subsurfaceHigh));

    const std::vector<ImageAsset>& outImages = translator.getImages();
    ASSERT_EQ(outImages.size(), 4u);
    EXPECT_NE(outImages[transmissionLow.image].uri, outImages[transmissionHigh.image].uri);
    EXPECT_NE(outImages[subsurfaceLow.image].uri, outImages[subsurfaceHigh.image].uri);

    Image decodedTransmissionLow;
    Image decodedTransmissionHigh;
    ASSERT_TRUE(decodedTransmissionLow.read(outImages[transmissionLow.image]));
    ASSERT_TRUE(decodedTransmissionHigh.read(outImages[transmissionHigh.image]));
    constexpr float kTol = 0.01f;
    EXPECT_NEAR(decodedTransmissionLow.pixels[0], 0.6f, kTol);
    EXPECT_NEAR(decodedTransmissionHigh.pixels[0], 0.4f, kTol);
}

TEST(InputTranslatorTests, TranslateThinWalledScatterWeightsIncludeTransmissionFactorInTextureKeys)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Image scatterStrengthImage;
    scatterStrengthImage.allocate(1, 1, 4);
    scatterStrengthImage.pixels = { 0.9f, 0.8f, 0.7f, 0.25f };
    Input scatterStrength;
    scatterStrength.image = translator.addImage(std::move(scatterStrengthImage),
                                                "scatterStrength",
                                                "scatterStrength.png",
                                                ImageFormatPng,
                                                /*intermediate=*/true);
    scatterStrength.channel = AdobeTokens->a;

    Input transmissionHigh;
    transmissionHigh.value = 0.8f;
    Input transmissionHighOut;
    Input subsurfaceHighOut;
    ASSERT_TRUE(translator.translateThinWalledScatterWeights(
      "scatterWeights", transmissionHigh, scatterStrength, transmissionHighOut, subsurfaceHighOut));

    Input transmissionLow;
    transmissionLow.value = 0.4f;
    Input transmissionLowOut;
    Input subsurfaceLowOut;
    ASSERT_TRUE(translator.translateThinWalledScatterWeights(
      "scatterWeights", transmissionLow, scatterStrength, transmissionLowOut, subsurfaceLowOut));

    const std::vector<ImageAsset>& outImages = translator.getImages();
    ASSERT_EQ(outImages.size(), 4u);
    EXPECT_NE(outImages[transmissionHighOut.image].uri, outImages[transmissionLowOut.image].uri);
    EXPECT_NE(outImages[subsurfaceHighOut.image].uri, outImages[subsurfaceLowOut.image].uri);

    Image decodedTransmissionHigh;
    Image decodedTransmissionLow;
    ASSERT_TRUE(decodedTransmissionHigh.read(outImages[transmissionHighOut.image]));
    ASSERT_TRUE(decodedTransmissionLow.read(outImages[transmissionLowOut.image]));
    constexpr float kTol = 0.01f;
    EXPECT_NEAR(decodedTransmissionHigh.pixels[0], 0.6f, kTol);
    EXPECT_NEAR(decodedTransmissionLow.pixels[0], 0.3f, kTol);
}

TEST(InputTranslatorTests, ImageOperationsRejectOversizedCombinedDimensions)
{
    constexpr int dimension = 32768;
    ASSERT_GT(static_cast<size_t>(dimension) * dimension * 3,
              static_cast<size_t>(std::numeric_limits<int>::max()));
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Image colorImage;
    ASSERT_TRUE(colorImage.allocate(dimension, 1, 3));
    colorImage.set(0.5f, 0.5f, 0.5f, 1.0f);
    Input color;
    color.image =
      translator.addImage(std::move(colorImage), "color", "color.png", ImageFormatPng, true);
    color.channel = AdobeTokens->rgb;
    color.colorspace = AdobeTokens->raw;
    Image maskImage;
    ASSERT_TRUE(maskImage.allocate(1, dimension, 4));
    maskImage.set(0.9f, 0.8f, 0.7f, 0.5f);
    Input mask;
    mask.image =
      translator.addImage(std::move(maskImage), "mask", "mask.png", ImageFormatPng, true);
    mask.channel = AdobeTokens->a;
    mask.colorspace = AdobeTokens->raw;
    const Input original{ VtValue(GfVec3f(0.25f)) };
    for (bool intermediate : { false, true }) {
        SCOPED_TRACE(TfStringPrintf("intermediate=%d", intermediate));
        Input lerp = original, product = original, maximum = original;
        EXPECT_FALSE(translator.translateLerp(
          "oversizedLerp", Input{ VtValue(GfVec3f(0.0f)) }, color, mask, lerp, intermediate, true));
        EXPECT_FALSE(translator.translateProduct(
          "oversizedProduct", color, mask, product, intermediate, true));
        EXPECT_FALSE(translator.translateMax("oversizedMax", color, mask, maximum, intermediate));
        for (const Input* out : { &lerp, &product, &maximum }) {
            EXPECT_EQ(out->image, original.image);
            EXPECT_EQ(out->value, original.value);
        }
        EXPECT_TRUE(translator.getImages().empty());
    }

    Input valid;
    ASSERT_TRUE(translator.translateLerp("validLerp",
                                         Input{ VtValue(GfVec3f(0.0f)) },
                                         color,
                                         Input{ VtValue(0.5f) },
                                         valid,
                                         true,
                                         true));
    const auto [ok, decoded] = translator.getDecodedImage(valid.image);
    ASSERT_TRUE(ok);
    EXPECT_EQ(decoded.width, dimension);
    EXPECT_EQ(decoded.height, 1);
    EXPECT_EQ(decoded.channels, 3);
}

TEST(InputTranslatorTests, TranslateScatterVolumeTexturePipeline)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Image multiscatterImage;
    multiscatterImage.allocate(1, 1, 3);
    multiscatterImage.pixels = { 0.5f, 0.5f, 0.5f };
    Input multiscatter;
    multiscatter.image = translator.addImage(std::move(multiscatterImage),
                                             "multiscatter",
                                             "multiscatter.png",
                                             ImageFormatPng,
                                             /*intermediate=*/true);
    multiscatter.channel = AdobeTokens->rgb;
    multiscatter.scale = GfVec4f(0.8f, 0.8f, 0.8f, 1.0f);

    Image strengthImage;
    ASSERT_TRUE(strengthImage.allocate(1, 1, 4));
    strengthImage.pixels = { 0.9f, 0.8f, 0.7f, 0.25f };
    Input scatterStrength;
    scatterStrength.image = translator.addImage(
      std::move(strengthImage), "strength", "strength.png", ImageFormatPng, true);
    scatterStrength.channel = AdobeTokens->a;
    scatterStrength.scale = GfVec4f(0.5f);
    Input weightedMultiscatter;
    ASSERT_TRUE(translator.translateLerp("weightedMultiscatter",
                                         Input{ VtValue(GfVec3f(0.0f)) },
                                         multiscatter,
                                         scatterStrength,
                                         weightedMultiscatter,
                                         /*intermediate=*/true,
                                         /*linearize=*/true));

    constexpr float kAnisotropy = 0.2f;
    Input singleScatter;
    ASSERT_TRUE(translator.translateMultiscatterToSingleScatter("singleScatter",
                                                                weightedMultiscatter,
                                                                kAnisotropy,
                                                                singleScatter,
                                                                /*intermediate=*/true));

    Input extinctionTimesDepth;
    extinctionTimesDepth.value = GfVec3f(0.25f, 0.5f, 0.75f);
    Input transmissionScatter;
    ASSERT_TRUE(translator.translateProduct("transmissionScatter",
                                            singleScatter,
                                            extinctionTimesDepth,
                                            transmissionScatter,
                                            false,
                                            true));

    const std::vector<ImageAsset>& outImages = translator.getImages();
    ASSERT_EQ(outImages.size(), 1u) << "Only the final texture should be exported";

    Image decoded;
    ASSERT_TRUE(decoded.read(outImages[transmissionScatter.image]));
    // multiscatterColorTexture is a color input, so the raw (sRGB-encoded) pixel value must be
    // linearized before the Van de Hulst conversion, and the result re-encoded to sRGB since it
    // is stored as a color texture as well.
    const float weightedValue = srgbToLinear(0.5f) * 0.8f * 0.5f * 0.25f;
    const float singleScatterValue = multiscatterToSingleScatter(weightedValue, kAnisotropy);
    constexpr float kTol = 0.01f;
    EXPECT_NEAR(decoded.pixels[0], linearToSRGB(singleScatterValue * 0.25f), kTol);
    EXPECT_NEAR(decoded.pixels[1], linearToSRGB(singleScatterValue * 0.5f), kTol);
    EXPECT_NEAR(decoded.pixels[2], linearToSRGB(singleScatterValue * 0.75f), kTol);
}

// Exercise the two-lobe color blend and alpha packing without exporting intermediate images.
TEST(InputTranslatorTests, ScatterExportTwoLobeSharedImage)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Image transmissionWeightImage;
    transmissionWeightImage.allocate(1, 1, 1);
    transmissionWeightImage.pixels = { 0.6f };
    Input transmissionWeight;
    transmissionWeight.image = translator.addImage(std::move(transmissionWeightImage),
                                                   "transmissionWeight",
                                                   "transmissionWeight.png",
                                                   ImageFormatPng,
                                                   /*intermediate=*/true);
    transmissionWeight.channel = AdobeTokens->r;

    Image subsurfaceWeightImage;
    subsurfaceWeightImage.allocate(1, 1, 1);
    subsurfaceWeightImage.pixels = { 0.3f };
    Input subsurfaceWeight;
    subsurfaceWeight.image = translator.addImage(std::move(subsurfaceWeightImage),
                                                 "subsurfaceWeight",
                                                 "subsurfaceWeight.png",
                                                 ImageFormatPng,
                                                 /*intermediate=*/true);
    subsurfaceWeight.channel = AdobeTokens->r;

    Image transmissionScatterImage;
    transmissionScatterImage.allocate(1, 1, 3);
    transmissionScatterImage.pixels = { 0.2f, 0.3f, 0.4f };
    Input transmissionScatter;
    transmissionScatter.image = translator.addImage(std::move(transmissionScatterImage),
                                                    "transmissionScatter",
                                                    "transmissionScatter.png",
                                                    ImageFormatPng,
                                                    /*intermediate=*/true);
    transmissionScatter.channel = AdobeTokens->rgb;

    Image subsurfaceColorImage;
    subsurfaceColorImage.allocate(1, 1, 3);
    subsurfaceColorImage.pixels = { 0.5f, 0.6f, 0.7f };
    Input subsurfaceColor;
    subsurfaceColor.image = translator.addImage(std::move(subsurfaceColorImage),
                                                "subsurfaceColor",
                                                "subsurfaceColor.png",
                                                ImageFormatPng,
                                                /*intermediate=*/true);
    subsurfaceColor.channel = AdobeTokens->rgb;

    // transmissionFraction = T / (T + S - T*S)
    Input transmissionFraction;
    ASSERT_TRUE(translator.translateTransmissionFraction(
      "scatterTransmissionFraction", transmissionWeight, subsurfaceWeight, transmissionFraction));

    // singleScatterAlbedo = transmission_scatter / extinctionTimesDepth (here just using a
    // constant color as a stand-in for -log(transmission_color)).
    Input singleScatterAlbedo = transmissionScatter;
    const GfVec3f extinctionTimesDepth(1.0f, 1.0f, 1.0f);
    for (int c = 0; c < 3; ++c) {
        singleScatterAlbedo.scale[c] /= extinctionTimesDepth[c];
        singleScatterAlbedo.bias[c] /= extinctionTimesDepth[c];
    }
    Input transmissionMultiscatter;
    ASSERT_TRUE(translator.translateSingleScatterToMultiscatter("scatterTransmissionMultiscatter",
                                                                singleScatterAlbedo,
                                                                /*anisotropy=*/0.0f,
                                                                transmissionMultiscatter,
                                                                /*intermediate=*/true));

    Input multiscatterColor;
    ASSERT_TRUE(translator.translateLerp("scatterMultiscatterColor",
                                         subsurfaceColor,
                                         transmissionMultiscatter,
                                         transmissionFraction,
                                         multiscatterColor,
                                         /*intermediate=*/true,
                                         /*linearize=*/true));
    Input scatterStrength;
    ASSERT_TRUE(translator.translateAffine(
      "scatterStrength", transmissionFraction, -1.0f, 1.0f, scatterStrength, true));
    Input packed, exported;
    ASSERT_TRUE(translator.translateColorAlpha(
      "scatterColorStrength", multiscatterColor, scatterStrength, packed, true));
    ASSERT_TRUE(translator.translateDirect(packed, exported));
    Image alpha;
    ASSERT_TRUE(alpha.read(translator.getImages()[exported.image]));
    ASSERT_EQ(alpha.channels, 4);
    EXPECT_NEAR(alpha.pixels[3], 1.0f - 0.6f / (0.6f + 0.3f - 0.6f * 0.3f), 0.005f);
    for (int c = 0; c < 3; ++c) {
        const float fraction = 0.6f / (0.6f + 0.3f - 0.6f * 0.3f);
        const float expected =
          (1.0f - fraction) * srgbToLinear(0.5f + c * 0.1f) +
          fraction * singleScatterToMultiscatter(srgbToLinear(0.2f + c * 0.1f), 0.0f);
        EXPECT_NEAR(srgbToLinear(alpha.pixels[c]), expected, 0.005f);
    }

    const std::vector<ImageAsset>& outImages = translator.getImages();
    for (size_t i = 0; i < outImages.size(); ++i) {
        SCOPED_TRACE(TfStringPrintf(
          "image[%zu]: uri=%s bytes=%zu", i, outImages[i].uri.c_str(), outImages[i].image.size()));
        EXPECT_GT(outImages[i].image.size(), 0u) << "image has 0 bytes";
    }
    EXPECT_EQ(outImages.size(), 1u)
      << "Expected exactly 1 shared multiscatter RGB / strength alpha image; any "
         "extra entries are unreferenced/orphaned";
}

TEST(InputTranslatorTests, TranslateColorAlphaPreservesColorAndRawAlpha)
{
    for (bool colorTexture : { false, true }) {
        for (bool alphaTexture : { false, true }) {
            for (bool bias : { false, true }) {
                SCOPED_TRACE(TfStringPrintf(
                  "colorTexture=%d alphaTexture=%d bias=%d", colorTexture, alphaTexture, bias));
                std::vector<ImageAsset> images;
                InputTranslator translator(true, images, "test");
                Input color{ VtValue(GfVec3f(0.2f, 0.3f, 0.4f)) };
                Input alpha{ VtValue(0.4f) };
                if (colorTexture) {
                    Image image;
                    ASSERT_TRUE(image.allocate(2, 1, 3));
                    image.pixels = { 0.2f, 0.4f, 0.6f, 0.8f, 0.6f, 0.4f };
                    color.image = translator.addImage(
                      std::move(image), "color", "color.png", ImageFormatPng, true);
                    color.channel = AdobeTokens->rgb;
                }
                if (alphaTexture) {
                    Image image;
                    ASSERT_TRUE(image.allocate(2, 2, 4));
                    image.pixels = { 0.9f, 0.8f, 0.7f, 0.0f,  0.9f, 0.8f, 0.7f, 0.25f,
                                     0.9f, 0.8f, 0.7f, 0.75f, 0.9f, 0.8f, 0.7f, 1.0f };
                    alpha.image = translator.addImage(
                      std::move(image), "alpha", "alpha.png", ImageFormatPng, true);
                    alpha.channel = AdobeTokens->a;
                }
                color.scale = GfVec4f(0.5f, 0.6f, 0.7f, 1.0f);
                alpha.scale = GfVec4f(0.8f);
                if (bias) {
                    color.bias = GfVec4f(0.02f, 0.03f, 0.04f, 0.0f);
                    alpha.bias = GfVec4f(0.1f);
                }
                for (Input* input : { &color, &alpha }) {
                    input->uvIndex = 1;
                    input->uvRotation = 17.0f;
                    input->uvScale = GfVec2f(0.5f, 0.75f);
                    input->uvTranslation = GfVec2f(0.1f, 0.2f);
                }
                Input packed;
                ASSERT_TRUE(translator.translateColorAlpha("packed", color, alpha, packed));
                Image image;
                if (colorTexture || alphaTexture) {
                    ASSERT_GE(packed.image, 0);
                    const auto& asset = translator.getImages()[packed.image];
                    ASSERT_GT(asset.image.size(), 25u);
                    EXPECT_EQ(asset.image[24], 8) << "Final PNG must use 8-bit channels";
                    EXPECT_EQ(asset.image[25], 6) << "Final PNG must contain RGBA";
                    ASSERT_TRUE(image.read(asset));
                    ASSERT_EQ(image.width, 2);
                    ASSERT_EQ(image.height, alphaTexture ? 2 : 1);
                    ASSERT_EQ(image.channels, 4);
                    EXPECT_EQ(packed.uvIndex, 1);
                    EXPECT_EQ(packed.uvRotation, 17.0f);
                    EXPECT_EQ(packed.uvScale, color.uvScale);
                    EXPECT_EQ(packed.uvTranslation, color.uvTranslation);
                    EXPECT_EQ(packed.colorspace, AdobeTokens->sRGB);
                } else {
                    EXPECT_LT(packed.image, 0);
                    EXPECT_TRUE(translator.getImages().empty());
                }
                const int pixels = image.isEmpty() ? 1 : image.width * image.height;
                for (int p = 0; p < pixels; ++p) {
                    GfVec4f actual;
                    if (image.isEmpty()) {
                        ASSERT_TRUE(getInputValue(packed, &actual));
                    } else {
                        for (int c = 0; c < 4; ++c) {
                            const float value = image.pixels[4 * p + c];
                            actual[c] = (c == 3 ? value : srgbToLinear(value)) * packed.scale[c] +
                                        packed.bias[c];
                        }
                    }
                    const GfVec3f raw =
                      p % 2 == 0 ? GfVec3f(0.2f, 0.4f, 0.6f) : GfVec3f(0.8f, 0.6f, 0.4f);
                    for (int c = 0; c < 3; ++c) {
                        const float value = colorTexture ? srgbToLinear(raw[c]) : 0.2f + c * 0.1f;
                        EXPECT_NEAR(actual[c], value * color.scale[c] + color.bias[c], 0.005f);
                    }
                    const float rawAlpha[] = { 0.0f, 0.25f, 0.75f, 1.0f };
                    const float value = alphaTexture ? rawAlpha[p] : 0.4f;
                    EXPECT_NEAR(actual[3], value * alpha.scale[0] + alpha.bias[0], 0.005f);
                }
            }
        }
    }
}

// Baking applies each input's UsdTransform2d in USD's lower-left texture space, while image rows
// run top to bottom.
TEST(InputTranslatorTests, BakedTransformsFollowUsdTransform2d)
{
    constexpr int size = 4;
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Image colorImage, alphaImage;
    ASSERT_TRUE(colorImage.allocate(size, size, 3));
    ASSERT_TRUE(alphaImage.allocate(size, size, 1));
    colorImage.set(0.5f, 0.5f, 0.5f, 1.0f);
    // One value per 2×2 quadrant, so sampling at a texel edge reads the right value.
    auto quadrantValue = [](int col, int row) {
        return 0.2f + 0.2f * (col / 2) + 0.4f * (row / 2);
    };
    for (int p = 0; p < size * size; ++p) {
        alphaImage.pixels[p] = quadrantValue(p % size, p / size);
    }
    Input color, alpha;
    color.image =
      translator.addImage(std::move(colorImage), "color", "color.exr", ImageFormatExr, true);
    color.channel = AdobeTokens->rgb;
    color.colorspace = AdobeTokens->raw;
    alpha.image =
      translator.addImage(std::move(alphaImage), "alpha", "alpha.exr", ImageFormatExr, true);
    alpha.channel = AdobeTokens->r;
    // Maps every pixel center onto a pixel center, so no texels blend.
    alpha.uvRotation = 90.0f;
    alpha.uvTranslation = GfVec2f(0.0f, 0.25f);
    Input packed;
    ASSERT_TRUE(translator.translateColorAlpha("packed", color, alpha, packed));
    EXPECT_TRUE(packed.hasDefaultTransform());
    Image image;
    ASSERT_TRUE(image.read(translator.getImages()[packed.image]));
    ASSERT_EQ(image.width, size);
    ASSERT_EQ(image.height, size);
    ASSERT_EQ(image.channels, 4);
    for (int row = 0; row < size; ++row) {
        for (int col = 0; col < size; ++col) {
            const GfVec2f st((col + 0.5f) / size, 1.0f - (row + 0.5f) / size);
            const GfVec2f tc =
              evalUsdTransform2d(st, alpha.uvRotation, alpha.uvScale, alpha.uvTranslation);
            const int srcCol = static_cast<int>(std::floor((tc[0] - std::floor(tc[0])) * size));
            const float tcV = 1.0f - (tc[1] - std::floor(tc[1]));
            const int srcRow = static_cast<int>(std::floor(tcV * size));
            EXPECT_NEAR(image.pixels[(row * size + col) * 4 + 3],
                        quadrantValue(srcCol, srcRow),
                        1.0f / 255.0f)
              << "pixel (" << col << ", " << row << ")";
        }
    }
}

// A finite transform whose baking coefficients overflow a float is ignored, rather than baking
// edge pixels from NaN coordinates.
TEST(InputTranslatorTests, BakingIgnoresOverflowingTransform)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Image colorImage, alphaImage;
    ASSERT_TRUE(colorImage.allocate(2, 2, 3));
    ASSERT_TRUE(alphaImage.allocate(2, 2, 1));
    colorImage.set(0.5f, 0.5f, 0.5f, 1.0f);
    alphaImage.pixels = { 0.2f, 0.4f, 0.6f, 0.8f };
    Input color, alpha;
    color.image =
      translator.addImage(std::move(colorImage), "color", "color.exr", ImageFormatExr, true);
    color.channel = AdobeTokens->rgb;
    color.colorspace = AdobeTokens->raw;
    alpha.image =
      translator.addImage(std::move(alphaImage), "alpha", "alpha.exr", ImageFormatExr, true);
    alpha.channel = AdobeTokens->r;
    alpha.uvScale = GfVec2f(1.0f, 2e38f);
    alpha.uvTranslation = GfVec2f(0.0f, 1.5e38f);
    Input packed;
    ASSERT_TRUE(translator.translateColorAlpha("packed", color, alpha, packed));
    Image image;
    ASSERT_TRUE(image.read(translator.getImages()[packed.image]));
    ASSERT_EQ(image.channels, 4);
    for (int p = 0; p < 4; ++p) {
        EXPECT_NEAR(image.pixels[4 * p + 3], 0.2f * (p + 1), 1.0f / 255.0f) << "pixel " << p;
    }
}

TEST(InputTranslatorTests, TranslateColorAlphaBakesDifferentTransforms)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Image colorImage, alphaImage;
    ASSERT_TRUE(colorImage.allocate(2, 1, 3));
    ASSERT_TRUE(alphaImage.allocate(2, 1, 1));
    colorImage.pixels = { 0.1f, 0.2f, 0.3f, 0.4f, 0.5f, 0.6f };
    alphaImage.pixels = { 0.25f, 0.75f };
    Input color, alpha;
    color.image =
      translator.addImage(std::move(colorImage), "color", "color.exr", ImageFormatExr, true);
    color.channel = AdobeTokens->rgb;
    color.colorspace = AdobeTokens->raw;
    alpha.image =
      translator.addImage(std::move(alphaImage), "alpha", "alpha.png", ImageFormatPng, true);
    alpha.channel = AdobeTokens->r;
    alpha.uvTranslation = GfVec2f(0.5f, 0.0f);
    Input packed;
    ASSERT_TRUE(translator.translateColorAlpha("packed", color, alpha, packed));
    EXPECT_EQ(packed.uvTranslation, GfVec2f(0.0f));
    Image image;
    ASSERT_TRUE(image.read(translator.getImages()[packed.image]));
    ASSERT_EQ(image.width, 2);
    ASSERT_EQ(image.height, 1);
    ASSERT_EQ(image.channels, 4);
    for (int p = 0; p < 2; ++p) {
        for (int c = 0; c < 3; ++c) {
            EXPECT_NEAR(srgbToLinear(image.pixels[4 * p + c]), 0.1f + p * 0.3f + c * 0.1f, 0.005f);
        }
        EXPECT_NEAR(image.pixels[4 * p + 3], p == 0 ? 0.75f : 0.25f, 0.005f);
    }
}

TEST(InputTranslatorTests, ScatterWeightsConstantRoundTrip)
{
    const float weights[] = { 0.0f, 0.25f, 0.9f, 1.0f };
    for (float transmission : weights) {
        for (float strength : weights) {
            SCOPED_TRACE(TfStringPrintf("transmission=%g strength=%g", transmission, strength));
            std::vector<ImageAsset> images;
            InputTranslator translator(true, images, "test");
            Input specular, subsurface;
            ASSERT_TRUE(translator.translateThinWalledScatterWeights("weights",
                                                                     Input{ VtValue(transmission) },
                                                                     Input{ VtValue(strength) },
                                                                     specular,
                                                                     subsurface));
            float t, s;
            ASSERT_TRUE(getInputValue(specular, &t));
            ASSERT_TRUE(getInputValue(subsurface, &s));
            EXPECT_NEAR(t, transmission * (1.0f - strength), 1e-6f);
            EXPECT_NEAR(t + (1.0f - t) * s, transmission, 1e-6f);
            Input fraction;
            ASSERT_TRUE(
              translator.translateTransmissionFraction("fraction", specular, subsurface, fraction));
            float f;
            ASSERT_TRUE(getInputValue(fraction, &f));
            EXPECT_NEAR(1.0f - f, transmission > 0.0f ? strength : 0.0f, 1e-6f);
        }
    }
}

TEST(InputTranslatorTests, TransmissionFractionWithNoSubsurfaceIsConstant)
{
    for (float fallback : { 0.0f, 0.5f, 1.0f }) {
        std::vector<ImageAsset> images;
        InputTranslator translator(true, images, "test");
        Image image;
        ASSERT_TRUE(image.allocate(4, 1, 1));
        image.pixels = { 0.0f, 0.25f, 0.75f, 1.0f };
        Input transmission{ VtValue(fallback) };
        transmission.image =
          translator.addImage(std::move(image), "weight", "weight.png", ImageFormatPng, true);
        transmission.channel = AdobeTokens->r;
        for (const Input& subsurface : { Input{}, Input{ VtValue(0.0f) } }) {
            Input fraction;
            ASSERT_TRUE(translator.translateTransmissionFraction(
              "fraction", transmission, subsurface, fraction));
            EXPECT_LT(fraction.image, 0);
            float value = 0.0f;
            ASSERT_TRUE(getInputValue(fraction, &value));
            EXPECT_EQ(value, 1.0f);
        }
    }
}

TEST(InputTranslatorTests, ScatterConversionHonorsTextureColorspace)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Image image;
    ASSERT_TRUE(image.allocate(2, 1, 3));
    image.pixels = { 0.2f, 0.4f, 0.6f, 0.8f, 0.6f, 0.4f };
    const auto pixels = image.pixels;
    Input input;
    input.image =
      translator.addImage(std::move(image), "single", "single.exr", ImageFormatExr, true);
    input.channel = AdobeTokens->rgb;
    input.scale = GfVec4f(0.8f);
    input.bias = GfVec4f(0.02f);
    for (const TfToken& colorspace : { AdobeTokens->raw, AdobeTokens->sRGB }) {
        input.colorspace = colorspace;
        Input output;
        ASSERT_TRUE(
          translator.translateSingleScatterToMultiscatter("multi", input, 0.2f, output, true));
        EXPECT_EQ(output.colorspace, AdobeTokens->sRGB);
        EXPECT_EQ(output.scale, kDefaultTexScale);
        EXPECT_EQ(output.bias, kDefaultTexBias);
        auto [valid, result] = translator.getDecodedImage(output.image);
        ASSERT_TRUE(valid);
        ASSERT_EQ(result.channels, 3);
        ASSERT_EQ(result.pixels.size(), pixels.size());
        for (size_t i = 0; i < pixels.size(); ++i) {
            const float linear =
              colorspace == AdobeTokens->raw ? pixels[i] : srgbToLinear(pixels[i]);
            const float expected = singleScatterToMultiscatter(linear * 0.8f + 0.02f, 0.2f);
            EXPECT_NEAR(srgbToLinear(result.pixels[i]), expected, 1e-6f);
        }
    }
}

TEST(InputTranslatorTests, LinearColorImageOperationsPreserveEncoding)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Image image;
    ASSERT_TRUE(image.allocate(4, 1, 1));
    image.pixels = { 0.0f, 0.25f, 0.75f, 1.0f };
    const auto pixels = image.pixels;
    Input input;
    input.image =
      translator.addImage(std::move(image), "weight", "weight.exr", ImageFormatExr, true);
    input.channel = AdobeTokens->r;
    const GfVec3f color(0.2f, 0.4f, 0.6f);
    for (const TfToken& colorspace : { AdobeTokens->raw, AdobeTokens->sRGB }) {
        input.colorspace = colorspace;
        for (bool product : { false, true }) {
            Input output;
            if (product) {
                ASSERT_TRUE(translator.translateProduct(
                  "color", input, Input{ VtValue(color) }, output, true, true));
            } else {
                ASSERT_TRUE(translator.translateLerp("color",
                                                     Input{ VtValue(GfVec3f(0.0f)) },
                                                     Input{ VtValue(color) },
                                                     input,
                                                     output,
                                                     true,
                                                     true));
            }
            EXPECT_EQ(output.colorspace, AdobeTokens->sRGB);
            auto [valid, result] = translator.getDecodedImage(output.image);
            ASSERT_TRUE(valid);
            ASSERT_EQ(result.channels, 3);
            ASSERT_EQ(result.width, 4);
            for (int p = 0; p < 4; ++p) {
                const float weight =
                  product && colorspace == AdobeTokens->sRGB ? srgbToLinear(pixels[p]) : pixels[p];
                for (int c = 0; c < 3; ++c) {
                    EXPECT_NEAR(srgbToLinear(result.pixels[3 * p + c]), color[c] * weight, 1e-6f);
                }
            }
        }
    }
}

TEST(InputTranslatorTests, ScatterConversionConsumesConstantScaleAndBias)
{
    std::vector<ImageAsset> images;
    InputTranslator translator(true, images, "test");
    Input single{ VtValue(GfVec3f(0.2f, 0.3f, 0.4f)) };
    single.scale = GfVec4f(2.0f);
    single.bias = GfVec4f(0.1f);
    Input multi;
    ASSERT_TRUE(
      translator.translateSingleScatterToMultiscatter("multi", single, 0.2f, multi, true));
    GfVec3f color;
    ASSERT_TRUE(getInputValue(multi, &color));
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(color[c], singleScatterToMultiscatter(0.5f + c * 0.2f, 0.2f), 1e-6f);
    }
    Input recovered;
    ASSERT_TRUE(translator.translateMultiscatterToSingleScatter("single", multi, 0.2f, recovered));
    ASSERT_TRUE(getInputValue(recovered, &color));
    for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(color[c], 0.5f + c * 0.2f, 1e-5f);
    }
}

TEST(InputTranslatorTests, ScatterAlbedoConversionRoundTrip)
{
    for (float anisotropy : { -0.8f, 0.0f, 0.2f, 0.8f }) {
        for (float multiscatter : { 0.0f, 0.1f, 0.4f, 0.8f, 1.0f }) {
            SCOPED_TRACE(TfStringPrintf("anisotropy=%g multiscatter=%g", anisotropy, multiscatter));
            const float single = multiscatterToSingleScatter(multiscatter, anisotropy);
            EXPECT_TRUE(std::isfinite(single));
            EXPECT_NEAR(singleScatterToMultiscatter(single, anisotropy), multiscatter, 1e-5f);
        }
    }
}

// Encode an Image into a source ImageAsset (with real encoded bytes) so that the phong-to-PBR
// bake path, which re-reads source textures from the encoded byte stream, can decode it.
static ImageAsset
makeSourceImage(const Image& image, const std::string& name)
{
    ImageAsset asset;
    asset.name = name;
    asset.uri = name;
    asset.format = ImageFormatPng;
    image.write(asset);
    return asset;
}

// A Phong material with a specular and/or glossiness texture but no diffuse texture must
// convert to PBR without aborting. The empty diffuse component is substituted with a default,
// and the generated diffuse/metallic/roughness textures inherit the specular/gloss dimensions.
TEST(InputTranslatorTests, Phong2PBRNoDiffuseTexture)
{
    // Specular: 2×2 RGB, glossiness: 2×2 single-channel. No diffuse texture.
    Image specularImg, glossImg;
    specularImg.allocate(2, 2, 3);
    glossImg.allocate(2, 2, 1);
    for (int i = 0; i < 4; ++i) {
        specularImg.pixels[i * 3 + 0] = 0.4f;
        specularImg.pixels[i * 3 + 1] = 0.4f;
        specularImg.pixels[i * 3 + 2] = 0.4f;
        glossImg.pixels[i] = 0.6f;
    }

    std::vector<ImageAsset> images;
    images.push_back(makeSourceImage(specularImg, "spec.png"));
    images.push_back(makeSourceImage(glossImg, "gloss.png"));
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Input diffuseIn; // absent: image == -1, value empty
    Input specularIn;
    specularIn.image = 0;
    specularIn.channel = AdobeTokens->rgb;
    Input glossIn;
    glossIn.image = 1;
    glossIn.channel = AdobeTokens->r;

    Input diffuseOut, metallicOut, roughnessOut;
    ASSERT_TRUE(translator.translatePhong2PBR(
      diffuseIn, specularIn, glossIn, diffuseOut, metallicOut, roughnessOut));

    // All three outputs are baked textures dimensioned from the specular/gloss inputs.
    ASSERT_GE(diffuseOut.image, 0);
    ASSERT_GE(metallicOut.image, 0);
    ASSERT_GE(roughnessOut.image, 0);

    const std::vector<ImageAsset>& outImages = translator.getImages();
    Image decodedDiffuse;
    ASSERT_TRUE(decodedDiffuse.read(outImages[diffuseOut.image]));
    EXPECT_EQ(decodedDiffuse.width, 2);
    EXPECT_EQ(decodedDiffuse.height, 2);
    EXPECT_FALSE(decodedDiffuse.pixels.empty());
}

// Same conversion must succeed when only a glossiness texture is present (both diffuse and
// specular source textures absent), exercising the absent-specular handling.
TEST(InputTranslatorTests, Phong2PBROnlyGlossTexture)
{
    Image glossImg;
    glossImg.allocate(2, 2, 1);
    for (int i = 0; i < 4; ++i)
        glossImg.pixels[i] = 0.7f;

    std::vector<ImageAsset> images;
    images.push_back(makeSourceImage(glossImg, "gloss.png"));
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Input diffuseIn;  // absent
    Input specularIn; // absent
    Input glossIn;
    glossIn.image = 0;
    glossIn.channel = AdobeTokens->r;

    Input diffuseOut, metallicOut, roughnessOut;
    ASSERT_TRUE(translator.translatePhong2PBR(
      diffuseIn, specularIn, glossIn, diffuseOut, metallicOut, roughnessOut));

    ASSERT_GE(roughnessOut.image, 0);
    const std::vector<ImageAsset>& outImages = translator.getImages();
    Image decodedRoughness;
    ASSERT_TRUE(decodedRoughness.read(outImages[roughnessOut.image]));
    EXPECT_EQ(decodedRoughness.width, 2);
    EXPECT_EQ(decodedRoughness.height, 2);
    EXPECT_FALSE(decodedRoughness.pixels.empty());
}

// Converts uniform specular and glossiness textures of the given sizes, without a diffuse texture,
// and decodes the resulting roughness texture.
static void
phong2PbrRoughness(int specWidth, int specHeight, int glossWidth, int glossHeight, Image& roughness)
{
    Image specularImg;
    ASSERT_TRUE(specularImg.allocate(specWidth, specHeight, 3));
    specularImg.set(0.4f, 0.4f, 0.4f, 1.0f);
    Image glossImg;
    ASSERT_TRUE(glossImg.allocate(glossWidth, glossHeight, 1));
    glossImg.set(0.6f, 0.6f, 0.6f, 1.0f);

    std::vector<ImageAsset> images;
    images.push_back(makeSourceImage(specularImg, "spec.png"));
    images.push_back(makeSourceImage(glossImg, "gloss.png"));
    InputTranslator translator(/*exportImages=*/true, images, "test");

    Input diffuseIn;
    Input specularIn;
    specularIn.image = 0;
    specularIn.channel = AdobeTokens->rgb;
    Input glossIn;
    glossIn.image = 1;
    glossIn.channel = AdobeTokens->r;
    Input diffuseOut, metallicOut, roughnessOut;
    ASSERT_TRUE(translator.translatePhong2PBR(
      diffuseIn, specularIn, glossIn, diffuseOut, metallicOut, roughnessOut));
    ASSERT_GE(roughnessOut.image, 0);
    ASSERT_TRUE(roughness.read(translator.getImages()[roughnessOut.image]));
}

// Specular and glossiness textures of different sizes are resampled to a common size instead of
// being replaced by a constant, so uniform textures convert like same-size ones. Without a diffuse
// texture, the common size is the largest width and height, which may match neither texture.
TEST(InputTranslatorTests, Phong2PBRResamplesMismatchedTextures)
{
    Image reference;
    phong2PbrRoughness(4, 4, 4, 4, reference);
    ASSERT_FALSE(::testing::Test::HasFatalFailure());
    ASSERT_FALSE(reference.pixels.empty());

    struct Sizes
    {
        int specWidth, specHeight, glossWidth, glossHeight;
    };
    for (const Sizes& s : { Sizes{ 4, 4, 2, 2 }, Sizes{ 2, 2, 4, 4 }, Sizes{ 4, 2, 2, 4 } }) {
        SCOPED_TRACE(std::to_string(s.specWidth) + "x" + std::to_string(s.specHeight) + " vs " +
                     std::to_string(s.glossWidth) + "x" + std::to_string(s.glossHeight));
        Image roughness;
        phong2PbrRoughness(s.specWidth, s.specHeight, s.glossWidth, s.glossHeight, roughness);
        ASSERT_FALSE(::testing::Test::HasFatalFailure());
        EXPECT_EQ(roughness.width, 4);
        EXPECT_EQ(roughness.height, 4);
        ASSERT_FALSE(roughness.pixels.empty());
        for (size_t i = 0; i < roughness.pixels.size(); ++i) {
            ASSERT_NEAR(roughness.pixels[i], reference.pixels[0], 1.5f / 255.0f) << "value " << i;
        }
    }
}

// Mixing single channel textures of different sizes packs them at the largest size, resampling
// the smaller ones, instead of leaving their channels at the constant value.
TEST(InputTranslatorTests, TranslateMixResamplesMismatchedTextures)
{
    for (bool largerFirst : { true, false }) {
        SCOPED_TRACE(largerFirst);
        std::vector<ImageAsset> images;
        InputTranslator translator(/*exportImages=*/true, images, "test");

        Image roughnessImg;
        Image metallicImg;
        ASSERT_TRUE(roughnessImg.allocate(largerFirst ? 4 : 2, largerFirst ? 4 : 2, 1));
        ASSERT_TRUE(metallicImg.allocate(largerFirst ? 2 : 4, largerFirst ? 2 : 4, 1));
        roughnessImg.set(0.25f, 0.25f, 0.25f, 1.0f);
        metallicImg.set(0.75f, 0.75f, 0.75f, 1.0f);

        Input occlusion;
        Input roughness;
        roughness.image = translator.addImage(
          std::move(roughnessImg), "rough", "rough.png", ImageFormatPng, /*intermediate=*/true);
        roughness.channel = AdobeTokens->r;
        Input metallic;
        metallic.image = translator.addImage(
          std::move(metallicImg), "metal", "metal.png", ImageFormatPng, /*intermediate=*/true);
        metallic.channel = AdobeTokens->r;
        Input alpha;
        alpha.value = 1.0f;

        Input out;
        ASSERT_TRUE(translator.translateMix(
          "orm", AdobeTokens->raw, occlusion, roughness, metallic, alpha, out));
        ASSERT_GE(out.image, 0);

        Image mixed;
        ASSERT_TRUE(mixed.read(translator.getImages()[out.image]));
        EXPECT_EQ(mixed.width, 4);
        EXPECT_EQ(mixed.height, 4);
        ASSERT_EQ(mixed.channels, 4);
        for (int i = 0; i < mixed.width * mixed.height; ++i) {
            ASSERT_NEAR(mixed.pixels[i * 4 + 1], 0.25f, 1.0f / 255.0f) << "roughness " << i;
            ASSERT_NEAR(mixed.pixels[i * 4 + 2], 0.75f, 1.0f / 255.0f) << "metallic " << i;
        }
    }
}

TEST(NamingTest, MakeValidUsdIdentifier)
{
    using adobe::usd::MakeValidUsdIdentifier;

    // Punctuation, mixed script, diacritics, leading digit, emoji, and empty input.
    EXPECT_EQ(MakeValidUsdIdentifier("Object_n3d#"), "Object_n3d_");
    EXPECT_EQ(MakeValidUsdIdentifier("京都 Building"), "京都_Building");
    EXPECT_EQ(MakeValidUsdIdentifier("Müller café"), "Müller_café");
    EXPECT_EQ(MakeValidUsdIdentifier("2024_render"), "_2024_render");
    EXPECT_EQ(MakeValidUsdIdentifier("🎨 art"), "__art");
    EXPECT_EQ(MakeValidUsdIdentifier(""), "_");

    // Source-name pattern catalog (foreign-format imports, locale-baked
    // _display_name defaults, rename-UI input) — single-script cases pass
    // through unchanged because every codepoint is XID_Start/Continue.
    EXPECT_EQ(MakeValidUsdIdentifier("カメラ"), "カメラ");                     // ja-JP
    EXPECT_EQ(MakeValidUsdIdentifier("카메라"), "카메라");                     // ko-KR
    EXPECT_EQ(MakeValidUsdIdentifier("相机"), "相机");                         // zh-CN
    EXPECT_EQ(MakeValidUsdIdentifier("Москва"), "Москва");                     // ru-RU Cyrillic
    EXPECT_EQ(MakeValidUsdIdentifier("Δέλτα"), "Δέλτα");                       // Greek
    EXPECT_EQ(MakeValidUsdIdentifier("Окружающая среда"), "Окружающая_среда"); // space -> _
    EXPECT_EQ(MakeValidUsdIdentifier("Standardkamera 1"), "Standardkamera_1"); // de-DE

    // ASCII edge cases: separators, punctuation, parentheses, leading digit.
    EXPECT_EQ(MakeValidUsdIdentifier("MyObject"), "MyObject");
    EXPECT_EQ(MakeValidUsdIdentifier("My Object"), "My_Object");
    EXPECT_EQ(MakeValidUsdIdentifier("Object-1"), "Object_1");
    EXPECT_EQ(MakeValidUsdIdentifier("Object.1"), "Object_1");
    EXPECT_EQ(MakeValidUsdIdentifier("Object (copy)"), "Object__copy_");
    EXPECT_EQ(MakeValidUsdIdentifier("2024_render-2"), "_2024_render_2");

    // Output of every call is itself a valid USD identifier.
    EXPECT_TRUE(pxr::SdfPath::IsValidIdentifier(MakeValidUsdIdentifier("🎨 art")));
    EXPECT_TRUE(pxr::SdfPath::IsValidIdentifier(MakeValidUsdIdentifier("Müller café")));
}

// Verify that uniquifyNames resolves prim-name collisions across all sibling groups that land
// under the same parent Xform in USD: camera, light, meshes (including instanceable), curves,
// and child nodes. Prior to the fix, each geometry group was uniquified in its own private
// namespace, and camera/light were not uniquified against geometry at all, so cross-group
// name collisions could trigger TypeName-overwrite corruption at write time.
TEST(NamingTest, UniquifyNodeSharedSiblingNamespace)
{
    using adobe::usd::uniquifyNames;

    UsdData data;

    // Root node that owns all the siblings under test.
    // addNode(-1) automatically pushes to rootNodes, so no manual push needed.
    auto [rootIdx, root] = data.addNode(-1);

    // Camera and light named "Shape" — written before geometry in _writeNode, so they are
    // seeded into the shared namespace first.
    auto [camIdx, cam] = data.addCamera();
    cam.name = "Shape";
    root.camera = camIdx;

    auto [lightIdx, light] = data.addLight();
    light.name = "Shape";
    root.light = lightIdx;

    // Mesh, curve, child node, and instanceable mesh all named "Shape" — must each resolve
    // to a distinct prim name that doesn't collide with camera or light either.
    auto [meshIdx, mesh] = data.addMesh();
    mesh.name = "Shape";
    root.staticMeshes.push_back(meshIdx);

    auto [curveIdx, curve] = data.addCurve();
    curve.name = "Shape";
    root.curves.push_back(curveIdx);

    // addNode may resize data.nodes, invalidating `root`. Use data.nodes[rootIdx] after this
    // point. addNode also automatically adds childIdx to nodes[rootIdx].children internally.
    auto [childIdx, child] = data.addNode(rootIdx);
    child.name = "Shape";
    child.displayName = "Shape";

    auto [instMeshIdx, instMesh] = data.addMesh();
    instMesh.name = "Shape";
    instMesh.instanceable = true;
    data.nodes[rootIdx].staticMeshes.push_back(instMeshIdx);

    uniquifyNames(data);

    const std::string& camName = data.cameras[camIdx].name;
    const std::string& lightName = data.lights[lightIdx].name;
    const std::string& meshName = data.meshes[meshIdx].name;
    const std::string& curveName = data.curves[curveIdx].name;
    const std::string& childName = data.nodes[childIdx].name;
    const std::string& instMeshName = data.meshes[instMeshIdx].name;

    // All six siblings must have distinct prim names.
    std::vector<std::string> names = { camName,   lightName, meshName,
                                       curveName, childName, instMeshName };
    for (size_t i = 0; i < names.size(); ++i) {
        for (size_t j = i + 1; j < names.size(); ++j) {
            EXPECT_NE(names[i], names[j]) << "collision between sibling " << i << " and " << j;
        }
    }

    // All names must be valid USD identifiers.
    for (const std::string& name : names) {
        EXPECT_TRUE(pxr::SdfPath::IsValidIdentifier(name)) << "invalid identifier: " << name;
    }

    // The child node originally had a displayName — verify it is updated consistently with
    // the renamed prim name (either cleared because names match, or preserved as original).
    const std::string& childDisplayName = data.nodes[childIdx].displayName;
    EXPECT_TRUE(childDisplayName.empty() || childDisplayName != childName);
}

// The shared writer keeps collapse opt-in and preserves the node's identity, metadata,
// transform, and visibility in either mode. Distinct node and mesh names catch accidental
// identity changes; geometry and USDC export checks guard against invalid collapsed output.
TEST(FileFormatUtilsTests, CollapseLeafTransformMesh)
{
    for (bool collapse : { false, true }) {
        SCOPED_TRACE(collapse);
        // Give the node distinct identity and authored state to detect losses during collapse.
        SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
        SdfAbstractDataRefPtr sdfData(new SdfData());
        UsdData data;
        auto& node = data.addNode(-1).second;
        EXPECT_FALSE(node.collapseLeafTransformMesh);
        node.name = "Foo_node";
        node.displayName = "Foo_node";
        node.collapseLeafTransformMesh = collapse;
        node.hasTransform = true;
        node.transform.SetTranslate(GfVec3d(1.0, 2.0, 3.0));
        node.markedInvisible = true;
        node.customProperties["sourceId"] = VtValue(std::string("node-id"));
        node.customAttributes["test:locked"] =
          CustomAttribute{ SdfValueTypeNames->Bool, VtValue(true), SdfVariabilityUniform };
        const GfMatrix4d expectedTransform = node.transform;
        auto [meshIndex, mesh] = data.addMesh();
        mesh.name = "Bar_mesh";
        mesh.displayName = "Bar_mesh";
        mesh.points = { GfVec3f(0.0f), GfVec3f(1.0f, 0.0f, 0.0f), GfVec3f(0.0f, 1.0f, 0.0f) };
        mesh.faces = { 3 };
        mesh.indices = { 0, 1, 2 };
        node.staticMeshes.push_back(meshIndex);

        WriteLayerOptions options;
        ASSERT_TRUE(writeLayer(
          options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData));
        const auto roots = layer->GetRootPrims();
        ASSERT_EQ(roots.size(), 1u);
        const SdfPath nodePath = roots[0]->GetPath().AppendChild(TfToken("Foo_node"));
        const SdfPrimSpecHandle nodePrim = layer->GetPrimAtPath(nodePath);
        ASSERT_TRUE(nodePrim);
        // Only the node's type changes; its identity and authored state stay at the same path.
        EXPECT_EQ(nodePrim->GetTypeName(), TfToken(collapse ? "Mesh" : "Xform"));
        EXPECT_EQ(nodePrim->GetInfo(SdfFieldKeys->DisplayName), VtValue(std::string("Foo_node")));
        const VtDictionary customData = nodePrim->GetCustomData();
        const auto sourceId = customData.find("sourceId");
        ASSERT_NE(sourceId, customData.end());
        EXPECT_EQ(sourceId->second, VtValue(std::string("node-id")));
        const SdfAttributeSpecHandle transform =
          layer->GetAttributeAtPath(nodePath.AppendProperty(TfToken("xformOp:transform")));
        ASSERT_TRUE(transform);
        EXPECT_EQ(transform->GetDefaultValue(), VtValue(expectedTransform));
        const SdfAttributeSpecHandle visibility =
          layer->GetAttributeAtPath(nodePath.AppendProperty(TfToken("visibility")));
        ASSERT_TRUE(visibility);
        EXPECT_EQ(visibility->GetDefaultValue(), VtValue(UsdGeomTokens->invisible));
        const SdfAttributeSpecHandle locked =
          layer->GetAttributeAtPath(nodePath.AppendProperty(TfToken("test:locked")));
        ASSERT_TRUE(locked);
        EXPECT_TRUE(locked->IsCustom());
        EXPECT_EQ(locked->GetDefaultValue(), VtValue(true));
        // Collapse removes the mesh child and places its geometry on the node instead.
        EXPECT_EQ(nodePrim->GetNameChildren().size(), collapse ? 0u : 1u);
        const SdfPath meshPath = collapse ? nodePath : nodePath.AppendChild(TfToken("Bar_mesh"));
        const SdfPrimSpecHandle meshPrim = layer->GetPrimAtPath(meshPath);
        ASSERT_TRUE(meshPrim);
        EXPECT_EQ(meshPrim->GetTypeName(), TfToken("Mesh"));
        EXPECT_EQ(meshPrim->GetInfo(SdfFieldKeys->DisplayName),
                  VtValue(std::string(collapse ? "Foo_node" : "Bar_mesh")));
        const SdfAttributeSpecHandle points =
          layer->GetAttributeAtPath(meshPath.AppendProperty(UsdGeomTokens->points));
        ASSERT_TRUE(points);
        EXPECT_EQ(points->GetDefaultValue(), VtValue(mesh.points));

        // Saving as binary USD also checks that the authored prim structure can be serialized.
        const std::string usdcPath = ArchMakeTmpFileName("leaf_collapse_test", ".usdc");
        EXPECT_TRUE(layer->Export(usdcPath));
        std::error_code error;
        std::filesystem::remove(usdcPath, error);
    }
}

// Requesting collapse must not flatten a node with children or multiple meshes.
// Both ineligible cases must retain the parent Xform and its separate child prims.
TEST(FileFormatUtilsTests, CollapseLeafTransformMeshRejectsNonLeaves)
{
    for (bool addChild : { false, true }) {
        SCOPED_TRACE(addChild);
        SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
        SdfAbstractDataRefPtr sdfData(new SdfData());
        UsdData data;
        auto [nodeIndex, node] = data.addNode(-1);
        node.name = "Parent";
        node.collapseLeafTransformMesh = true;
        auto [meshIndex, mesh] = data.addMesh();
        mesh.name = "Shape";
        node.staticMeshes.push_back(meshIndex);
        // Adding a child node or a second mesh makes the node ineligible for collapse.
        if (addChild) {
            data.addNode(nodeIndex).second.name = "Child";
        } else {
            auto [secondMeshIndex, secondMesh] = data.addMesh();
            secondMesh.name = "OtherShape";
            data.nodes[nodeIndex].staticMeshes.push_back(secondMeshIndex);
        }
        WriteLayerOptions options;
        ASSERT_TRUE(writeLayer(
          options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData));
        const auto roots = layer->GetRootPrims();
        ASSERT_EQ(roots.size(), 1u);
        const SdfPath nodePath = roots[0]->GetPath().AppendChild(TfToken("Parent"));
        const SdfPrimSpecHandle nodePrim = layer->GetPrimAtPath(nodePath);
        ASSERT_TRUE(nodePrim);
        // Even with collapse enabled, the parent must remain an Xform with two child prims.
        EXPECT_EQ(nodePrim->GetTypeName(), TfToken("Xform"));
        const SdfPrimSpecHandle meshPrim =
          layer->GetPrimAtPath(nodePath.AppendChild(TfToken("Shape")));
        ASSERT_TRUE(meshPrim);
        EXPECT_EQ(meshPrim->GetTypeName(), TfToken("Mesh"));
        EXPECT_EQ(nodePrim->GetNameChildren().size(), 2u);
    }
}

// A node named "Materials" must not collide with the "Materials" scope the writer synthesizes
// under the root when materials exist. A duplicate child name is not validated when writing USDA
// (the two defs merge), but USDC rejects it (crateData enforces unique primChildren). This can
// arise whenever an imported scene already contains a direct child of the root named "Materials".
TEST(NamingTest, MaterialsScopeNodeCollision)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("Scene.usda");
    SdfAbstractDataRefPtr sdfData(new SdfData());

    UsdData data;
    // Root node whose name collides with the synthesized "Materials" scope. addNode(-1) pushes
    // to rootNodes automatically.
    auto& root = data.addNode(-1).second;
    root.name = "Materials";
    root.displayName = "Materials";
    // Any material makes usdData.materials non-empty, so the writer creates the "Materials" scope.
    data.addMaterial().second.name = "SomeMaterial";

    WriteLayerOptions options;
    writeLayer(
      options, data, &*layer, sdfData, "Test Data", "Testing", TestFileFormat::SetLayerData);

    // Find the single root prim without hardcoding its name (derived from the layer stem).
    auto roots = layer->GetRootPrims();
    ASSERT_EQ(roots.size(), 1u);
    const SdfPath rootPath = roots[0]->GetPath();

    // The synthesized scope and the colliding node must be distinct prims.
    EXPECT_TRUE(layer->GetPrimAtPath(rootPath.AppendChild(TfToken("Materials"))))
      << "synthesized Materials scope missing";
    EXPECT_TRUE(layer->GetPrimAtPath(rootPath.AppendChild(TfToken("Materials1"))))
      << "colliding node was not uniquified to Materials1";

    // End-to-end: the layer must serialize to USDC, whose crate format enforces unique
    // primChildren. ArchMakeTmpFileName gives a pid-unique path so concurrent test runs don't
    // collide; cleanup is best-effort via the non-throwing std::error_code overload.
    const std::string usdcPath = ArchMakeTmpFileName("materials_collision_test", ".usdc");
    EXPECT_TRUE(layer->Export(usdcPath)) << "USDC export failed -- duplicate prim children";
    std::error_code ec;
    std::filesystem::remove(usdcPath, ec);
}

// A duplicate child name under one parent isn't caught when writing USDA, but USDC rejects it
// (duplicate primChildren). Authoring one must post a coding error.
TEST(SdfUtilsTest, DuplicateChildPrimPostsCodingError)
{
    SdfAbstractDataRefPtr data(new SdfData());
    createPseudoRootSpec(&*data);
    const SdfPath root = SdfPath::AbsoluteRootPath();

    // First child under the root is fine, no error.
    createPrimSpec(&*data, root, TfToken("Materials"));

    // Adding the same name via the batched node path must be flagged.
    {
        TfErrorMark mark;
        appendToChildList(&*data, root, { TfToken("Materials") });
        EXPECT_FALSE(mark.IsClean()) << "duplicate child via appendToChildList was not flagged";
        mark.Clear();
    }

    // Adding the same name via the single-append path (createPrimSpec, append=true) must be too.
    {
        TfErrorMark mark;
        createPrimSpec(&*data, root, TfToken("Materials"));
        EXPECT_FALSE(mark.IsClean()) << "duplicate child via createPrimSpec was not flagged";
        mark.Clear();
    }
}

// Maps each supported image MIME spelling (including format aliases) to its
// ImageFormat, and confirms unmapped/empty spellings fall back to Unknown.
TEST(FileFormatUtilsTests, getFormatFromMimeType)
{
    // Already-mapped MIME types stay correct.
    EXPECT_EQ(getFormatFromMimeType("image/png"), ImageFormatPng);
    EXPECT_EQ(getFormatFromMimeType("image/jpeg"), ImageFormatJpg);
    EXPECT_EQ(getFormatFromMimeType("image/jpg"), ImageFormatJpg);
    EXPECT_EQ(getFormatFromMimeType("image/x-exr"), ImageFormatExr);
    EXPECT_EQ(getFormatFromMimeType("image/exr"), ImageFormatExr);
    EXPECT_EQ(getFormatFromMimeType("image/vnd.radiance"), ImageFormatHdr);
    EXPECT_EQ(getFormatFromMimeType("image/vnd.adobe.photoshop"), ImageFormatPsd);
    EXPECT_EQ(getFormatFromMimeType("image/tiff"), ImageFormatTiff);

    // Newly-mapped primaries.
    EXPECT_EQ(getFormatFromMimeType("image/bmp"), ImageFormatBmp);
    EXPECT_EQ(getFormatFromMimeType("image/tga"), ImageFormatTga);
    EXPECT_EQ(getFormatFromMimeType("image/webp"), ImageFormatWebp);
    EXPECT_EQ(getFormatFromMimeType("image/tif"), ImageFormatTiff);
    EXPECT_EQ(getFormatFromMimeType("image/hdr"), ImageFormatHdr);

    // Alias MIME types, including application/* for representable formats.
    EXPECT_EQ(getFormatFromMimeType("image/x-windows-bmp"), ImageFormatBmp);
    EXPECT_EQ(getFormatFromMimeType("image/x-ms-bmp"), ImageFormatBmp);
    EXPECT_EQ(getFormatFromMimeType("image/x-targa"), ImageFormatTga);
    EXPECT_EQ(getFormatFromMimeType("application/x-targa"), ImageFormatTga);
    EXPECT_EQ(getFormatFromMimeType("application/x-tga"), ImageFormatTga);
    EXPECT_EQ(getFormatFromMimeType("image/x-photoshop"), ImageFormatPsd);
    EXPECT_EQ(getFormatFromMimeType("application/x-photoshop"), ImageFormatPsd);

    // Noted gaps and unknown input degrade to Unknown (no ImageFormat; the resolver
    // still preserves image/* bytes via its prefix gate).
    EXPECT_EQ(getFormatFromMimeType("application/postscript"), ImageFormatUnknown);
    EXPECT_EQ(getFormatFromMimeType("application/vnd.adobe.illustrator"), ImageFormatUnknown);
    EXPECT_EQ(getFormatFromMimeType("image/gif"), ImageFormatUnknown);
    EXPECT_EQ(getFormatFromMimeType("image/svg+xml"), ImageFormatUnknown);
    EXPECT_EQ(getFormatFromMimeType("application/octet-stream"), ImageFormatUnknown);
    EXPECT_EQ(getFormatFromMimeType("model/gltf-binary"), ImageFormatUnknown);
    EXPECT_EQ(getFormatFromMimeType(""), ImageFormatUnknown);

    // Radiance HDR is new to the enum; confirm the extension pair round-trips.
    EXPECT_EQ(getFormat("hdr"), ImageFormatHdr);
    EXPECT_EQ(getFormatExtension(ImageFormatHdr), "hdr");
}

/// Image tests ////////////////////////////////////////////////////////////////////////////////

// Image::allocate() must reject a width*height*channels product that overflows a
// signed 32-bit int instead of silently wrapping and under-allocating pixels.
TEST(ImageTests, AllocateRejectsOverflowingDimensions)
{
    Image image;
    EXPECT_FALSE(image.allocate(65536, 65536, 4));
    EXPECT_EQ(image.width, 0);
    EXPECT_EQ(image.height, 0);
    EXPECT_EQ(image.channels, 0);
    EXPECT_TRUE(image.pixels.empty());
}

TEST(ImageTests, AllocateRejectsInvalidDimensions)
{
    Image negativeWidth;
    EXPECT_FALSE(negativeWidth.allocate(-1, 4, 4));
    EXPECT_TRUE(negativeWidth.pixels.empty());

    Image zeroHeight;
    EXPECT_FALSE(zeroHeight.allocate(4, 0, 4));
    EXPECT_TRUE(zeroHeight.pixels.empty());

    Image zeroChannels;
    EXPECT_FALSE(zeroChannels.allocate(4, 4, 0));
    EXPECT_TRUE(zeroChannels.pixels.empty());
}

// Regression: a normal small image still allocates, transforms, and round-trips through
// write()/read() correctly. read() shares allocate()'s validation helper, so a valid decode here
// also exercises the same guard on the read() path.
TEST(ImageTests, AllocateAndTransformValidDimensions)
{
    Image src;
    ASSERT_TRUE(src.allocate(4, 4, 4));
    EXPECT_EQ(src.pixels.size(), 4u * 4u * 4u);
    src.set(0.1f, 0.2f, 0.3f, 0.4f);

    Image dst;
    ASSERT_TRUE(dst.allocate(4, 4, 4));
    EXPECT_TRUE(dst.copyChannel(src, 0, 0));
    EXPECT_FLOAT_EQ(dst.pixels[0], 0.1f);

    ImageAsset asset;
    asset.format = ImageFormatPng;
    ASSERT_TRUE(src.write(asset));
    Image decoded;
    ASSERT_TRUE(decoded.read(asset));
    EXPECT_EQ(decoded.width, 4);
    EXPECT_EQ(decoded.height, 4);
    EXPECT_EQ(decoded.channels, 4);
}

// A rejected allocate() must leave dimensions/pixels in a consistent empty state, so that
// downstream calls which don't check the bool return (transformChannel/set) stay no-ops instead
// of indexing into an empty buffer using stale, oversized dimensions.
TEST(ImageTests, RejectedAllocateStaysSafeForDownstreamOps)
{
    Image src;
    ASSERT_TRUE(src.allocate(4, 4, 4));
    src.set(1.0f, 1.0f, 1.0f, 1.0f);

    Image dst;
    EXPECT_FALSE(dst.allocate(65536, 65536, 4));

    EXPECT_FALSE(dst.transformChannel(src, 0, 1.0f, 0.0f, 0));
    dst.set(1.0f, 1.0f, 1.0f, 1.0f); // must not crash despite the earlier oversized request
}

TEST(ImageTests, ResampleUniformImageStaysUniform)
{
    Image src;
    ASSERT_TRUE(src.allocate(8, 6, 4));
    src.set(0.1f, 0.2f, 0.3f, 0.4f);

    // Enlarge, shrink, and enlarge one axis while shrinking the other
    for (const auto& [width, height] : { std::pair(16, 12), std::pair(3, 2), std::pair(4, 9) }) {
        SCOPED_TRACE(std::to_string(width) + "x" + std::to_string(height));
        Image dst;
        ASSERT_TRUE(imageResample(src, width, height, dst));
        EXPECT_EQ(dst.width, width);
        EXPECT_EQ(dst.height, height);
        EXPECT_EQ(dst.channels, 4);
        ASSERT_EQ(dst.pixels.size(), static_cast<size_t>(width * height * 4));
        for (size_t i = 0; i < dst.pixels.size(); ++i) {
            ASSERT_NEAR(dst.pixels[i], src.pixels[i % 4], 1e-5f) << "value " << i;
        }
    }
}

// Enlarging interpolates between neighboring source pixels, with pixel centers aligned
TEST(ImageTests, ResampleEnlargeInterpolates)
{
    Image src;
    ASSERT_TRUE(src.allocate(2, 1, 1));
    src.pixels = { 0.0f, 1.0f };

    Image dst;
    ASSERT_TRUE(imageResample(src, 4, 1, dst));
    ASSERT_EQ(dst.pixels.size(), 4u);
    EXPECT_NEAR(dst.pixels[0], 0.0f, 1e-5f);
    EXPECT_NEAR(dst.pixels[1], 0.25f, 1e-5f);
    EXPECT_NEAR(dst.pixels[2], 0.75f, 1e-5f);
    EXPECT_NEAR(dst.pixels[3], 1.0f, 1e-5f);
}

// Values must stay within the source value range, which filters with negative lobes (like the
// OIIO default resize filters) would violate on sharp edges
TEST(ImageTests, ResampleStaysWithinSourceRange)
{
    Image src;
    ASSERT_TRUE(src.allocate(16, 16, 1));
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            src.pixels[y * 16 + x] = (x / 2 + y / 2) % 2 ? 1.0f : 0.0f;
        }
    }
    for (const auto& [width, height] : { std::pair(40, 40), std::pair(5, 7), std::pair(3, 33) }) {
        SCOPED_TRACE(std::to_string(width) + "x" + std::to_string(height));
        Image dst;
        ASSERT_TRUE(imageResample(src, width, height, dst));
        for (float value : dst.pixels) {
            ASSERT_GE(value, 0.0f);
            ASSERT_LE(value, 1.0f);
        }
    }
}

// Pixels beyond the edges follow the wrap mode of their axis. Enlarging [0, 1] interpolates
// across the edge, so only repeat differs from clamp, as mirroring a single pixel repeats it.
TEST(ImageTests, ResampleEnlargeHonorsWrapModes)
{
    Image row;
    ASSERT_TRUE(row.allocate(2, 1, 1));
    row.pixels = { 0.0f, 1.0f };
    Image column;
    ASSERT_TRUE(column.allocate(1, 2, 1));
    column.pixels = { 0.0f, 1.0f };

    const std::vector<float> clamped = { 0.0f, 0.25f, 0.75f, 1.0f };
    const std::vector<float> repeated = { 0.25f, 0.25f, 0.75f, 0.75f };
    const std::pair<ImageWrap, const std::vector<float>*> cases[] = {
        { ImageWrap::Clamp, &clamped },
        { ImageWrap::Repeat, &repeated },
        { ImageWrap::Mirror, &clamped },
    };
    for (const auto& [wrap, expected] : cases) {
        SCOPED_TRACE(static_cast<int>(wrap));
        // Only the wrap mode of the resampled axis matters
        Image dst;
        ASSERT_TRUE(imageResample(row, 4, 1, dst, wrap, ImageWrap::Clamp));
        ASSERT_EQ(dst.pixels.size(), 4u);
        for (size_t i = 0; i < 4; ++i) {
            EXPECT_NEAR(dst.pixels[i], (*expected)[i], 1e-6f) << "row value " << i;
        }
        ASSERT_TRUE(imageResample(column, 1, 4, dst, ImageWrap::Clamp, wrap));
        ASSERT_EQ(dst.pixels.size(), 4u);
        for (size_t i = 0; i < 4; ++i) {
            EXPECT_NEAR(dst.pixels[i], (*expected)[i], 1e-6f) << "column value " << i;
        }
    }
}

// Shrinking by 4 averages 8 source pixels per output pixel with triangle weights, reaching 2 pixels
// beyond the edge, where the three wrap modes read different pixels. The weights of source pixels
// -2 to 5 for the first output pixel are 1, 3, 5, 7, 7, 5, 3, 1 (/32).
TEST(ImageTests, ResampleShrinkHonorsWrapModes)
{
    Image src;
    ASSERT_TRUE(src.allocate(8, 1, 1));
    src.pixels = { 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

    // Clamp reads pixel 0 three times, repeat reads pixels 6 and 7, mirror reads pixels 1 and 0
    const std::pair<ImageWrap, float> cases[] = {
        { ImageWrap::Clamp, 9.0f / 32.0f },
        { ImageWrap::Repeat, 5.0f / 32.0f },
        { ImageWrap::Mirror, 8.0f / 32.0f },
    };
    for (const auto& [wrap, expected] : cases) {
        SCOPED_TRACE(static_cast<int>(wrap));
        Image dst;
        ASSERT_TRUE(imageResample(src, 2, 1, dst, wrap, wrap));
        ASSERT_EQ(dst.pixels.size(), 2u);
        EXPECT_NEAR(dst.pixels[0], expected, 1e-6f);
    }
}

// Extreme aspect ratios, like a 1 x 65536 image resized to 65536 x 1, or a 1M:1 shrink along one
// axis. These are degenerate but valid inputs that crash OIIO's resize() (stack exhaustion) or make
// its warp() run for minutes, so this guards against regressions to crashes or hangs: each axis
// must be filtered by its own scale, with scratch memory and work proportional to the image sizes.
// These take milliseconds. The times are recorded in the test report rather than checked, so that
// a loaded machine can't make the test flaky, and the test runner's timeout catches a real hang.
TEST(ImageTests, ResampleExtremeAspectRatios)
{
    for (const int length : { 4096, 65536, 1048576 }) {
        SCOPED_TRACE(length);
        // A gradient along the shrunk axis averages to 0.5, by symmetry, which the enlarged axis
        // then repeats
        Image column;
        ASSERT_TRUE(column.allocate(1, length, 1));
        Image row;
        ASSERT_TRUE(row.allocate(length, 1, 1));
        for (int i = 0; i < length; ++i) {
            column.pixels[i] = row.pixels[i] = static_cast<float>(i) / (length - 1);
        }
        // Mixed axes only up to 65536, as the output of 1048576 x 1 would be large; the 1M:1
        // shrinks to 1 x 1 cover the largest filter footprint
        std::vector<std::tuple<const Image*, int, int>> cases = { { &column, 1, 1 },
                                                                  { &row, 1, 1 } };
        if (length <= 65536) {
            cases.push_back({ &column, length, 1 });
            cases.push_back({ &row, 1, length });
        }
        for (const auto& [src, width, height] : cases) {
            const std::string name = std::to_string(src->width) + "x" +
                                     std::to_string(src->height) + "_to_" + std::to_string(width) +
                                     "x" + std::to_string(height);
            SCOPED_TRACE(name);
            Image dst;
            const auto start = std::chrono::steady_clock::now();
            ASSERT_TRUE(imageResample(*src, width, height, dst));
            const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count();
            ::testing::Test::RecordProperty("resample_" + name + "_us", std::to_string(us));
            EXPECT_EQ(dst.width, width);
            EXPECT_EQ(dst.height, height);
            ASSERT_EQ(dst.pixels.size(), static_cast<size_t>(width) * height);
            for (size_t i = 0; i < dst.pixels.size(); ++i) {
                ASSERT_NEAR(dst.pixels[i], 0.5f, 1e-4f) << "value " << i;
            }
        }
    }
}

// Realistic texture sizes, enlarging and shrinking an RGBA image with a horizontal gradient in red
// and a vertical one in green. Tent filters reproduce linear gradients exactly wherever they don't
// reach past the edges, and stay within the source range everywhere. The resampling time of each
// case is recorded in the test report, to make performance regressions visible in CI.
TEST(ImageTests, ResampleRealisticTextureSizes)
{
    struct Case
    {
        const char* name;
        int srcSize;
        int dstSize;
    };
    for (const Case& c :
         { Case{ "enlarge_2k_to_4k_ms", 2048, 4096 }, Case{ "shrink_4k_to_1k_ms", 4096, 1024 } }) {
        SCOPED_TRACE(c.name);
        const int n = c.srcSize;
        Image src;
        ASSERT_TRUE(src.allocate(n, n, 4));
        for (int y = 0; y < n; ++y) {
            float* pixel = src.pixels.data() + static_cast<size_t>(y) * n * 4;
            for (int x = 0; x < n; ++x, pixel += 4) {
                pixel[0] = static_cast<float>(x) / (n - 1);
                pixel[1] = static_cast<float>(y) / (n - 1);
                pixel[2] = 0.25f;
                pixel[3] = 1.0f;
            }
        }

        Image dst;
        const auto start = std::chrono::steady_clock::now();
        ASSERT_TRUE(imageResample(src, c.dstSize, c.dstSize, dst));
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now() - start)
                          .count();
        ::testing::Test::RecordProperty(c.name, std::to_string(ms));
        ASSERT_EQ(dst.width, c.dstSize);
        ASSERT_EQ(dst.height, c.dstSize);
        ASSERT_EQ(dst.channels, 4);

        // Output pixel i is centered at source coordinate (i + 0.5) * scale - 0.5, and its filter
        // reaches max(1, scale) source pixels on either side
        const double scale = static_cast<double>(n) / c.dstSize;
        const double radius = std::max(1.0, scale);
        auto expected = [&](int i, bool& interior) {
            const double center = (i + 0.5) * scale - 0.5;
            interior = center - radius >= 0.0 && center + radius <= n - 1;
            return static_cast<float>(center / (n - 1));
        };
        for (int y = 0; y < c.dstSize; ++y) {
            bool interiorY = false;
            const float green = expected(y, interiorY);
            const float* pixel = dst.pixels.data() + static_cast<size_t>(y) * c.dstSize * 4;
            for (int x = 0; x < c.dstSize; ++x, pixel += 4) {
                bool interiorX = false;
                const float red = expected(x, interiorX);
                for (int ch = 0; ch < 4; ++ch) {
                    ASSERT_GE(pixel[ch], 0.0f) << x << ", " << y;
                    ASSERT_LE(pixel[ch], 1.0f) << x << ", " << y;
                }
                if (interiorX) {
                    ASSERT_NEAR(pixel[0], red, 1e-5f) << x << ", " << y;
                }
                if (interiorY) {
                    ASSERT_NEAR(pixel[1], green, 1e-5f) << x << ", " << y;
                }
                ASSERT_NEAR(pixel[2], 0.25f, 1e-6f) << x << ", " << y;
                ASSERT_NEAR(pixel[3], 1.0f, 1e-6f) << x << ", " << y;
            }
        }
    }
}

// Resampling runs in parallel, and must give exactly the same result with any number of threads
TEST(ImageTests, ResampleIsIndependentOfThreadCount)
{
    Image src;
    ASSERT_TRUE(src.allocate(517, 389, 4));
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    for (float& value : src.pixels) {
        value = uniform(rng);
    }

    const unsigned threadLimit = WorkGetConcurrencyLimit();
    for (const auto& [width, height] : { std::pair(1031, 211), std::pair(203, 777) }) {
        SCOPED_TRACE(std::to_string(width) + "x" + std::to_string(height));
        Image parallel;
        ASSERT_TRUE(
          imageResample(src, width, height, parallel, ImageWrap::Repeat, ImageWrap::Mirror));
        WorkSetConcurrencyLimit(1);
        Image serial;
        const bool ok =
          imageResample(src, width, height, serial, ImageWrap::Repeat, ImageWrap::Mirror);
        WorkSetConcurrencyLimit(threadLimit);
        ASSERT_TRUE(ok);
        EXPECT_EQ(serial.pixels, parallel.pixels);
    }
}

// Every rejection leaves the destination empty, even if it held a previous result, except for an
// aliased call, which must not clear the source
TEST(ImageTests, ResampleRejectsInvalidInput)
{
    Image src;
    ASSERT_TRUE(src.allocate(4, 4, 3));
    src.set(0.5f, 0.5f, 0.5f, 1.0f);

    // Each case starts from a destination holding a previous successful result
    auto expectRejected = [&](const Image& in, int width, int height) {
        Image dst;
        ASSERT_TRUE(imageResample(src, 2, 2, dst));
        EXPECT_FALSE(imageResample(in, width, height, dst));
        EXPECT_TRUE(dst.isEmpty());
        EXPECT_TRUE(dst.pixels.empty());
    };
    expectRejected(Image(), 4, 4);
    expectRejected(src, 0, 4);
    expectRejected(src, 4, -1);
    expectRejected(src, 65536, 65536);

    // The dimension fields are public, so negative ones must be rejected too, including pairs whose
    // product, computed as size_t, wraps around to the size of the pixel buffer
    for (const auto& [width, height, channels] : { std::tuple(-2, -2, 1), std::tuple(-1, -4, 1) }) {
        SCOPED_TRACE(std::to_string(width) + "x" + std::to_string(height) + "x" +
                     std::to_string(channels));
        Image negative = src;
        negative.width = width;
        negative.height = height;
        negative.channels = channels;
        negative.pixels.assign(4, 0.5f);
        expectRejected(negative, 2, 2);
    }

    // Dimensions that don't describe the pixel buffer are rejected instead of over-reading it
    {
        TfErrorMark mark;
        Image inconsistent = src;
        inconsistent.width = 8;
        expectRejected(inconsistent, 4, 4);
        EXPECT_FALSE(mark.IsClean());
        mark.Clear();
    }

    // Resampling an image into itself is rejected and leaves it unchanged
    {
        TfErrorMark mark;
        EXPECT_FALSE(imageResample(src, 2, 2, src));
        EXPECT_EQ(src.width, 4);
        EXPECT_EQ(src.height, 4);
        ASSERT_EQ(src.pixels.size(), 4u * 4u * 3u);
        EXPECT_FLOAT_EQ(src.pixels[0], 0.5f);
        EXPECT_FALSE(mark.IsClean());
        mark.Clear();
    }
}

// Reads a USDA source string into a UsdData cache using the shared layer reader. The topology
// validation and the geometry helpers it guards are exercised through this conversion path.
static void
readUsdaMeshes(const char* usda, bool triangulate, UsdData& data)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous("poc.usda");
    ASSERT_TRUE(layer->ImportFromString(usda));
    ReadLayerOptions options;
    options.triangulate = triangulate;
    readLayer(options, *layer, data, "meshTopologyTest");
}

// fanTriangulate must reject a mesh whose face vertex counts do not sum to the number of face
// vertex indices, instead of walking past the end of the indices array.
TEST(MeshTopologyValidationTests, triangulateMeshRejectsInconsistentTopology)
{
    Mesh mesh;
    mesh.name = "poc";
    mesh.faces = VtIntArray{ 4 };      // one quad ...
    mesh.indices = VtIntArray{ 0, 1 }; // ... but only two indices
    mesh.points =
      VtVec3fArray{ GfVec3f(0, 0, 0), GfVec3f(1, 0, 0), GfVec3f(1, 1, 0), GfVec3f(0, 1, 0) };
    // Pre-populate normals so triangulateMesh skips computeSmoothNormals (which would also walk
    // the inconsistent topology); we want the reject to come from fanTriangulate's own guard.
    mesh.normals.values = VtVec3fArray(4, GfVec3f(0, 0, 1));

    EXPECT_FALSE(triangulateMesh(mesh));

    // Regression: a consistent quad still triangulates into two triangles.
    Mesh good;
    good.name = "quad";
    good.faces = VtIntArray{ 4 };
    good.indices = VtIntArray{ 0, 1, 2, 3 };
    good.points =
      VtVec3fArray{ GfVec3f(0, 0, 0), GfVec3f(1, 0, 0), GfVec3f(1, 1, 0), GfVec3f(0, 1, 0) };
    good.normals.values = VtVec3fArray(4, GfVec3f(0, 0, 1));
    EXPECT_TRUE(triangulateMesh(good));
    EXPECT_EQ(good.faces.size(), size_t(2));
    for (int faceVertexCount : good.faces) {
        EXPECT_EQ(faceVertexCount, 3);
    }
    EXPECT_EQ(good.indices.size(), size_t(6));
}

// Every exporter expects right handed faces, so a left handed mesh must be read with its winding
// reversed, and with its face varying primvars still on the same corners.
TEST(MeshOrientationTests, readLayerConvertsLeftHandedFaces)
{
    // The same square with one extra triangle, facing +Z, written with each orientation. Each UV
    // equals the XY position of its corner. st is not indexed and st1 is.
    const char* rightHanded = R"USDA(#usda 1.0
def Mesh "mesh"
{
    int[] faceVertexCounts = [4, 3]
    int[] faceVertexIndices = [0, 1, 2, 3, 1, 4, 2]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0)]
    texCoord2f[] primvars:st = [(0, 0), (1, 0), (1, 1), (0, 1), (1, 0), (2, 0), (1, 1)] (
        interpolation = "faceVarying"
    )
    texCoord2f[] primvars:st1 = [(0, 0), (1, 0), (1, 1), (0, 1), (2, 0)] (
        interpolation = "faceVarying"
    )
    int[] primvars:st1:indices = [0, 1, 2, 3, 1, 4, 2]
}
)USDA";
    const char* leftHanded = R"USDA(#usda 1.0
def Mesh "mesh"
{
    uniform token orientation = "leftHanded"
    int[] faceVertexCounts = [4, 3]
    int[] faceVertexIndices = [0, 3, 2, 1, 1, 2, 4]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0), (2, 0, 0)]
    texCoord2f[] primvars:st = [(0, 0), (0, 1), (1, 1), (1, 0), (1, 0), (1, 1), (2, 0)] (
        interpolation = "faceVarying"
    )
    texCoord2f[] primvars:st1 = [(0, 0), (1, 0), (1, 1), (0, 1), (2, 0)] (
        interpolation = "faceVarying"
    )
    int[] primvars:st1:indices = [0, 3, 2, 1, 1, 2, 4]
}
)USDA";
    for (const char* usda : { rightHanded, leftHanded }) {
        for (bool triangulate : { false, true }) {
            UsdData data;
            readUsdaMeshes(usda, triangulate, data);
            ASSERT_EQ(data.meshes.size(), size_t(1));
            const Mesh& mesh = data.meshes[0];
            ASSERT_EQ(mesh.faces.size(), triangulate ? size_t(3) : size_t(2));

            size_t offset = 0;
            for (int count : mesh.faces) {
                const GfVec3f& p0 = mesh.points[mesh.indices[offset]];
                const GfVec3f& p1 = mesh.points[mesh.indices[offset + 1]];
                const GfVec3f& p2 = mesh.points[mesh.indices[offset + 2]];
                EXPECT_GT(GfCross(p1 - p0, p2 - p0)[2], 0.0f);
                offset += count;
            }
            ASSERT_EQ(offset, mesh.indices.size());

            ASSERT_EQ(mesh.extraUVSets.size(), size_t(1));
            for (const Primvar<GfVec2f>& uvs : { mesh.uvs, mesh.extraUVSets[0] }) {
                for (size_t i = 0; i < mesh.indices.size(); ++i) {
                    size_t uvIndex =
                      uvs.interpolation == UsdGeomTokens->faceVarying ? i : mesh.indices[i];
                    if (!uvs.indices.empty()) {
                        ASSERT_LT(uvIndex, uvs.indices.size());
                        uvIndex = uvs.indices[uvIndex];
                    }
                    ASSERT_LT(uvIndex, uvs.values.size());
                    const GfVec3f& point = mesh.points[mesh.indices[i]];
                    EXPECT_EQ(uvs.values[uvIndex], GfVec2f(point[0], point[1]));
                }
            }
        }
    }
}

// The 3-arg expandIndexedValues (joint expansion) must clamp an out-of-range mesh index instead
// of dereferencing the joint arrays past their end.
TEST(MeshTopologyValidationTests, forceVertexInterpolationClampsOutOfRangeJointIndex)
{
    const int influenceCount = 4;
    Mesh mesh;
    mesh.name = "skinned";
    mesh.influenceCount = influenceCount;
    mesh.faces = VtIntArray{ 3 };
    mesh.indices = VtIntArray{ 0, 1, 5 }; // index 5 is out of range for 3 points/joint elements
    mesh.points = VtVec3fArray{ GfVec3f(0, 0, 0), GfVec3f(1, 0, 0), GfVec3f(0, 1, 0) };
    // 3 vertices * 4 influences of flat joint data.
    mesh.joints = VtIntArray{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 };
    mesh.weights = VtFloatArray(3 * influenceCount, 1.0f);
    // A faceVarying primvar forces the mesh to be expanded, reaching the joint sink.
    mesh.normals.values = VtVec3fArray(3, GfVec3f(0, 0, 1));
    mesh.normals.interpolation = UsdGeomTokens->faceVarying;

    forceVertexInterpolation(mesh);

    // Joint data expands to one element per index; the out-of-range index is clamped to element 0.
    ASSERT_EQ(mesh.joints.size(), size_t(3) * influenceCount);
    const VtIntArray expectedJoints{ 0, 1, 2, 3, 4, 5, 6, 7, 0, 1, 2, 3 };
    for (size_t i = 0; i < expectedJoints.size(); ++i) {
        EXPECT_EQ(mesh.joints[i], expectedJoints[i]);
    }
}

// expandIndexedValuesIndirect must clamp an out-of-range indirect index. Before the fix the clamp
// used && (never true), so the index reached an unchecked deref.
TEST(MeshTopologyValidationTests, expandIndexedValuesIndirectClampsOutOfRange)
{
    VtIntArray vertexIndices{ 0 };
    VtIntArray valuesIndices{ 5 }; // maps vertex 0 onto value index 5, which is out of range
    VtArray<GfVec3f> values{ GfVec3f(1, 1, 1), GfVec3f(2, 2, 2), GfVec3f(3, 3, 3) };

    expandIndexedValuesIndirect(vertexIndices, valuesIndices, values);

    ASSERT_EQ(values.size(), size_t(1));
    EXPECT_EQ(values[0], GfVec3f(1, 1, 1)); // clamped to element 0
}

// End-to-end reproduction of the attachment: converting a crafted USD with triangulation enabled
// must not read out of bounds. A rejected mesh is left un-triangulated rather than processed.
TEST(MeshTopologyValidationTests, readLayerRejectsCraftedTopology)
{
    // Count mismatch: a quad face with only two indices (the attached poc_mesh_topology_oob.usda).
    const char* countMismatch = R"USDA(#usda 1.0
def Mesh "poc"
{
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
}
)USDA";
    {
        UsdData data;
        readUsdaMeshes(countMismatch, /*triangulate*/ true, data);
        ASSERT_EQ(data.meshes.size(), size_t(1));
        // Rejected and neutralized: the mesh stays in the cache (it is still referenced by its
        // node) but its topology is cleared so no downstream sink can consume the poisoned arrays.
        EXPECT_TRUE(data.meshes[0].faces.empty());
        EXPECT_TRUE(data.meshes[0].indices.empty());
        EXPECT_TRUE(data.meshes[0].points.empty());
    }

    // Consistent counts but an index outside the points array. fanTriangulate's sum check would
    // pass this; only the layerRead range check rejects it.
    const char* outOfRangeIndex = R"USDA(#usda 1.0
def Mesh "poc"
{
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 99]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
}
)USDA";
    {
        UsdData data;
        readUsdaMeshes(outOfRangeIndex, /*triangulate*/ true, data);
        ASSERT_EQ(data.meshes.size(), size_t(1));
        // Rejected and neutralized (a processed quad would become two triangles).
        EXPECT_TRUE(data.meshes[0].faces.empty());
        EXPECT_TRUE(data.meshes[0].indices.empty());
        EXPECT_TRUE(data.meshes[0].points.empty());
    }

    // Regression: a valid quad triangulates into two triangles.
    const char* validQuad = R"USDA(#usda 1.0
def Mesh "quad"
{
    int[] faceVertexCounts = [4]
    int[] faceVertexIndices = [0, 1, 2, 3]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (1, 1, 0), (0, 1, 0)]
}
)USDA";
    {
        UsdData data;
        readUsdaMeshes(validQuad, /*triangulate*/ true, data);
        ASSERT_EQ(data.meshes.size(), size_t(1));
        EXPECT_EQ(data.meshes[0].faces.size(), size_t(2));
        for (int faceVertexCount : data.meshes[0].faces) {
            EXPECT_EQ(faceVertexCount, 3);
        }
        EXPECT_EQ(data.meshes[0].indices.size(), size_t(6));
    }
}

// A crafted UsdGeomSubset can reference face indices that are out of range or negative.
// computeFaceVertexIndicesForSubset must skip those instead of indexing facesMask /
// faceVertexCounts out of bounds, and must dedupe repeated indices so the pre-counted total
// matches what the second pass actually writes. Without the guard the out-of-range index writes
// past the end of facesMask and reads faceVertexCounts out of bounds (a crash / heap corruption),
// and the duplicate over-counts the output array leaving it partially uninitialized.
TEST(MeshTopologyValidationTests, computeFaceVertexIndicesForSubsetSkipsOutOfRangeFaces)
{
    // Two triangle faces: six face vertex indices in total.
    VtIntArray faceVertexCounts{ 3, 3 };
    VtIntArray faceVertexIndices{ 0, 1, 2, 3, 4, 5 };
    // Subset references face 0 (valid), 999 (out of range), -1 (negative) and 0 again (duplicate).
    VtIntArray subsetFaceIndices{ 0, 999, -1, 0 };
    VtIntArray subsetFaceVertexIndices;

    computeFaceVertexIndicesForSubset(
      faceVertexCounts, faceVertexIndices, subsetFaceIndices, subsetFaceVertexIndices);

    // Only the three vertices of face 0 survive; the out-of-range, negative and duplicate entries
    // are dropped, so the output is exactly face 0's vertices.
    ASSERT_EQ(subsetFaceVertexIndices.size(), size_t(3));
    EXPECT_EQ(subsetFaceVertexIndices[0], 0);
    EXPECT_EQ(subsetFaceVertexIndices[1], 1);
    EXPECT_EQ(subsetFaceVertexIndices[2], 2);
}

// validateMeshTopology must reject a mesh whose faceVertexCounts contains a negative value, before
// any geometry helper walks it. Read with triangulation off so validateMeshTopology (not
// fanTriangulate's own >=3 check) is the gate; the rejected mesh is then neutralized. Without the
// negative-count check the poisoned faces array (a negative count) would be kept in the cache and
// reach later consumers.
TEST(MeshTopologyValidationTests, validateMeshTopologyRejectsNegativeFaceCount)
{
    const char* negativeCount = R"USDA(#usda 1.0
def Mesh "poc"
{
    int[] faceVertexCounts = [-1]
    int[] faceVertexIndices = [0, 1, 2]
    point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
}
)USDA";
    UsdData data;
    readUsdaMeshes(negativeCount, /*triangulate*/ false, data);
    ASSERT_EQ(data.meshes.size(), size_t(1));
    // Rejected and neutralized: the negative face count never lingers in the cache.
    EXPECT_TRUE(data.meshes[0].faces.empty());
    EXPECT_TRUE(data.meshes[0].indices.empty());
    EXPECT_TRUE(data.meshes[0].points.empty());
}

// A degenerate mesh with zero faces and zero indices must be handled gracefully: validation treats
// empty-but-consistent topology as valid, the read/triangulation path does not crash, and the
// subset helper on an empty mesh produces no output rather than indexing the empty
// faceVertexCounts array.
TEST(MeshTopologyValidationTests, zeroLengthTopologyIsHandledGracefully)
{
    const char* emptyMesh = R"USDA(#usda 1.0
def Mesh "empty"
{
    int[] faceVertexCounts = []
    int[] faceVertexIndices = []
    point3f[] points = []
}
)USDA";
    {
        UsdData data;
        readUsdaMeshes(emptyMesh, /*triangulate*/ true, data);
        ASSERT_EQ(data.meshes.size(), size_t(1));
        EXPECT_TRUE(data.meshes[0].faces.empty());
        EXPECT_TRUE(data.meshes[0].indices.empty());
    }

    // The subset helper on an empty mesh must not index the empty faceVertexCounts array even when
    // the subset references a face that does not exist.
    VtIntArray emptyCounts;
    VtIntArray emptyIndices;
    VtIntArray subsetFaceIndices{ 0 }; // references a face that does not exist on an empty mesh
    VtIntArray subsetFaceVertexIndices;
    computeFaceVertexIndicesForSubset(
      emptyCounts, emptyIndices, subsetFaceIndices, subsetFaceVertexIndices);
    EXPECT_TRUE(subsetFaceVertexIndices.empty());
}

// computeFaceVertexIndicesForSubset must also skip a referenced face whose face vertex count is
// negative, instead of wrapping the size_t accumulator (undersized/huge resize) or advancing the
// second-pass offset by a negative amount (OOB read). Face 0 has a negative count and is dropped;
// only face 1's three vertices survive.
TEST(MeshTopologyValidationTests, computeFaceVertexIndicesForSubsetSkipsNegativeFaceVertexCount)
{
    VtIntArray faceVertexCounts{ -3, 3 };
    VtIntArray faceVertexIndices{ 0, 1, 2 }; // only face 1's three vertices are addressable
    VtIntArray subsetFaceIndices{ 0, 1 };
    VtIntArray subsetFaceVertexIndices;

    computeFaceVertexIndicesForSubset(
      faceVertexCounts, faceVertexIndices, subsetFaceIndices, subsetFaceVertexIndices);

    ASSERT_EQ(subsetFaceVertexIndices.size(), size_t(3));
    EXPECT_EQ(subsetFaceVertexIndices[0], 0);
    EXPECT_EQ(subsetFaceVertexIndices[1], 1);
    EXPECT_EQ(subsetFaceVertexIndices[2], 2);
}

// The output is preallocated to the pre-counted total, but the bounds-checked copy stops once it
// runs off the end of faceVertexIndices. A face whose (positive) count exceeds the available face
// vertex indices must therefore shrink the result to what was actually written, not leave trailing
// default-initialized zeros (phantom references to vertex 0). Face 0 claims four vertices but only
// two indices exist, so the output must be exactly those two, length 2.
TEST(MeshTopologyValidationTests, computeFaceVertexIndicesForSubsetShrinksToWrittenCount)
{
    VtIntArray faceVertexCounts{ 4 };     // claims a quad
    VtIntArray faceVertexIndices{ 0, 1 }; // but only two face vertex indices are actually present
    VtIntArray subsetFaceIndices{ 0 };
    VtIntArray subsetFaceVertexIndices;

    computeFaceVertexIndicesForSubset(
      faceVertexCounts, faceVertexIndices, subsetFaceIndices, subsetFaceVertexIndices);

    // Only the two available indices were copied; the vector must be shrunk to that count with no
    // trailing zeros left over from the size-4 preallocation.
    ASSERT_EQ(subsetFaceVertexIndices.size(), size_t(2));
    EXPECT_EQ(subsetFaceVertexIndices[0], 0);
    EXPECT_EQ(subsetFaceVertexIndices[1], 1);
}

// SkelRoot path: readSkinData() populates joints / weights / influenceCount / geomBindTransform
// BEFORE readMeshOrPointsData() validates the mesh topology. A skinning target whose topology is
// invalid must be neutralized *including* its skinning arrays, so no stale joints/weights linger on
// now-empty topology. The valid twin proves the crafted USD actually produces skinning data, so the
// cleared case is a genuine reset rather than empty-by-construction.
TEST(MeshTopologyValidationTests, skelRejectionClearsStaleSkinningData)
{
    // Valid skinned triangle: readSkinData populates joints/weights and the mesh is kept.
    const char* validSkel = R"USDA(#usda 1.0
def SkelRoot "Root"
{
    def Skeleton "Skel"
    {
        uniform token[] joints = ["Joint0", "Joint1"]
        uniform matrix4d[] bindTransforms = [( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) ), ( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) )]
        uniform matrix4d[] restTransforms = [( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) ), ( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) )]
    }
    def Mesh "SkinnedMesh" (
        prepend apiSchemas = ["SkelBindingAPI"]
    )
    {
        rel skel:skeleton = </Root/Skel>
        int[] faceVertexCounts = [3]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
        int[] primvars:skel:jointIndices = [0, 1, 0, 1, 0, 1] (
            elementSize = 2
            interpolation = "vertex"
        )
        float[] primvars:skel:jointWeights = [0.5, 0.5, 0.5, 0.5, 0.5, 0.5] (
            elementSize = 2
            interpolation = "vertex"
        )
    }
}
)USDA";
    {
        UsdData data;
        readUsdaMeshes(validSkel, /*triangulate*/ false, data);
        ASSERT_EQ(data.meshes.size(), size_t(1));
        // Sanity: the skinning arrays are actually populated on the valid mesh.
        EXPECT_FALSE(data.meshes[0].joints.empty());
        EXPECT_FALSE(data.meshes[0].weights.empty());
        EXPECT_FALSE(data.meshes[0].indices.empty());
    }

    // Same rig, but the mesh declares a quad (count 4) with only three indices: the topology is
    // rejected after readSkinData already filled joints/weights.
    const char* invalidSkel = R"USDA(#usda 1.0
def SkelRoot "Root"
{
    def Skeleton "Skel"
    {
        uniform token[] joints = ["Joint0", "Joint1"]
        uniform matrix4d[] bindTransforms = [( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) ), ( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) )]
        uniform matrix4d[] restTransforms = [( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) ), ( (1,0,0,0),(0,1,0,0),(0,0,1,0),(0,0,0,1) )]
    }
    def Mesh "SkinnedMesh" (
        prepend apiSchemas = ["SkelBindingAPI"]
    )
    {
        rel skel:skeleton = </Root/Skel>
        int[] faceVertexCounts = [4]
        int[] faceVertexIndices = [0, 1, 2]
        point3f[] points = [(0, 0, 0), (1, 0, 0), (0, 1, 0)]
        int[] primvars:skel:jointIndices = [0, 1, 0, 1, 0, 1] (
            elementSize = 2
            interpolation = "vertex"
        )
        float[] primvars:skel:jointWeights = [0.5, 0.5, 0.5, 0.5, 0.5, 0.5] (
            elementSize = 2
            interpolation = "vertex"
        )
    }
}
)USDA";
    {
        UsdData data;
        readUsdaMeshes(invalidSkel, /*triangulate*/ false, data);
        ASSERT_EQ(data.meshes.size(), size_t(1));
        const Mesh& mesh = data.meshes[0];
        // Topology neutralized ...
        EXPECT_TRUE(mesh.faces.empty());
        EXPECT_TRUE(mesh.indices.empty());
        EXPECT_TRUE(mesh.points.empty());
        // ... and, crucially, the stale skinning arrays are cleared and the scalars reset to their
        // Mesh defaults, so no skinning data outlives the topology it described.
        EXPECT_TRUE(mesh.joints.empty());
        EXPECT_TRUE(mesh.weights.empty());
        EXPECT_EQ(mesh.influenceCount, 1);
        EXPECT_EQ(mesh.geomBindTransform, GfMatrix4d(1.0));
    }
}

/// MaterializeProceduralImage tests ///////////////////////////////////////////////////////////

// A byte-backed asset (GetSize() > 0) is passed through: materializeProceduralImage returns false.
TEST(MaterializeProceduralImage, ByteBackedAssetIsPassedThrough)
{
    namespace fs = std::filesystem;
    const fs::path tempFile =
      fs::temp_directory_path() / "fileformatutils-materialize-byte-backed.bin";
    {
        std::ofstream file(tempFile, std::ios::binary);
        ASSERT_TRUE(file);
        const uint8_t data[] = { 1, 2, 3, 4 };
        file.write(reinterpret_cast<const char*>(data), sizeof(data));
    }

    std::vector<uint8_t> bytes;
    std::string ext;
    EXPECT_FALSE(adobe::usd::materializeProceduralImage(tempFile.string(), bytes, ext));
    EXPECT_TRUE(bytes.empty());
    EXPECT_TRUE(ext.empty());

    fs::remove(tempFile);
}

// A path the resolver can't open (no bytes, and Resolve() falls back to it unchanged) can't be
// rendered either; it must fail without producing partial output.
TEST(MaterializeProceduralImage, UnresolvableAssetFailsLoudlyWithoutBytes)
{
    std::vector<uint8_t> bytes;
    std::string ext;
    EXPECT_FALSE(adobe::usd::materializeProceduralImage("does/not/exist.sbsarimage", bytes, ext));
    EXPECT_TRUE(bytes.empty());
}
