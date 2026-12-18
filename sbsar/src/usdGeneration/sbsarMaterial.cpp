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
#include "sbsarMaterial.h"
#include "sbsarAsm.h"
#include "sbsarOpenPBR.h"
#include "sbsarUsdPreviewSurface.h"
#include "usdGenerationHelpers.h"
#include <iostream>
#include <sbsarDebug.h>
#include <sbsarEngine/sbsarRenderThread.h>

#include <pxr/base/gf/colorSpace.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usdGeom/tokens.h>

// File format utils
#include <fileformatutils/sdfMaterialUtils.h>
#include <fileformatutils/sdfUtils.h>

PXR_NAMESPACE_USING_DIRECTIVE
using namespace SubstanceAir;

namespace {

using namespace adobe::usd;
using namespace adobe::usd::sbsar;

void
setupPysicalSize(SdfAbstractData* sdfData,
                 const SdfPath& materialPath,
                 const SubstanceAir::GraphDesc& graphDesc,
                 SymbolMapper& symbolMapper)
{
    const MappedSymbol paramName = symbolMapper.GetSymbol("physicalsize");
    SdfPath paramPath =
      createShaderOutput(sdfData, materialPath, paramName.usdName, SdfValueTypeNames->Float3);
    // Note, we set the default value of the physical size output attribute to the static value
    // from the metadata of the graph description. But this value can be computed by the graph as
    // an additional output from its computation.
    // TODO the dynamically computed evaluation of the physical size is not yet implemented.
    GfVec3f physicalSize(
      graphDesc.mPhysicalSize.x, graphDesc.mPhysicalSize.y, graphDesc.mPhysicalSize.z);
    setAttributeDefaultValue(sdfData, paramPath, physicalSize, SdfValueTypeNames->Float3);
    TF_DEBUG(FILE_FORMAT_SBSAR)
      .Msg("setupPysicalSize: %f %f %f\n",
           graphDesc.mPhysicalSize.x,
           graphDesc.mPhysicalSize.y,
           graphDesc.mPhysicalSize.z);
}

//! \brief Initialize all texture inputs of the given material including texture asset paths
//! This is not considering the current sbsarParameters and leaves the asset paths empty
//! \param sdfData          Sdf layer data.
//! \param materialPath     Material to initialize.
//! \param graphDesc        Description of the current sbsar graph.
//! @param graphName        Graph name
//! @param sbsarHash        Hash of the sbsar.
void
initDefaultMaterialInputs(SdfAbstractData* sdfData,
                          const SdfPath& materialPath,
                          const SubstanceAir::GraphDesc& graphDesc,
                          const MappedSymbol& graphName,
                          size_t sbsarHash)
{
    TF_DEBUG(FILE_FORMAT_SBSAR).Msg("initDefaultMaterialInputs: Creating material inputs\n");

    NormalFormat normalFormat = getDefaultNormalFormat(graphDesc);

    const auto& usages = isOpenPbrNativeGraph(graphDesc) ? mapped_usages_openpbr : mapped_usages;
    for (const auto& usage : usages) {
        if (hasImageUsage(usage, graphDesc)) {
            std::string textureAssetName = getTextureAssetName(usage);
            SdfPath textureAssetPath =
              createShaderInput(sdfData, materialPath, textureAssetName, SdfValueTypeNames->Asset);
            setAttributeMetadata(sdfData, textureAssetPath, SdfFieldKeys->Hidden, VtValue(true));
            // We set the color space on the attribute that will carry the texture asset path
            // This is an important clue for the OpenPBR/MaterialX shading network, as the texture
            // reading nodes there do not have a field for the color space. That space is specified
            // on the attribute that holds the asset path.
            // XXX: In the future we should switch these tokens to GfColorSpaceNames, which
            // specifies a larger set of color spaces. For now we stick to "srgb_texture" and "raw",
            // which are MaterialX supported and recognized color space names.
            const TfToken colorSpace = getImageColorSpace(usage, graphDesc) == AdobeTokens->sRGB
                                         ? MtlXTokens->srgb_texture
                                         : AdobeTokens->raw;
            setAttributeMetadata(
              sdfData, textureAssetPath, SdfFieldKeys->ColorSpace, VtValue(colorSpace));
            // Not setting a default value here, so that it has to be overwritten in the payload
            // reference
        }

        if (isNormal(usage)) {
            const auto [scaleName, biasName] = getNormalMapScaleAndBiasNames(usage);
            SdfPath scaleAttrPath =
              createShaderInput(sdfData, materialPath, scaleName, SdfValueTypeNames->Float4);
            SdfPath biasAttrPath =
              createShaderInput(sdfData, materialPath, biasName, SdfValueTypeNames->Float4);
            setAttributeMetadata(sdfData, scaleAttrPath, SdfFieldKeys->Hidden, VtValue(true));
            setAttributeMetadata(sdfData, biasAttrPath, SdfFieldKeys->Hidden, VtValue(true));

            const auto [scale, bias] = getNormalMapScaleAndBias(normalFormat);
            setAttributeDefaultValue(sdfData, scaleAttrPath, scale, SdfValueTypeNames->Float4);
            setAttributeDefaultValue(sdfData, biasAttrPath, bias, SdfValueTypeNames->Float4);
        }
    }
}

//! \brief Set the texture inputs to the procedural texture paths based on the sbsarParameters
//! \param sdfData          Sdf layer data.
//! \param materialPath     Material to initialize.
//! \param graphDesc        Description of the current sbsar graph.
//! @param graphName        Graph name
//! @param sbsarHash        Hash of the sbsar.
//! @param sbsarParameters  Sbsar parameters used to generate texture asset path.
void
setMaterialTexturePaths(SdfAbstractData* sdfData,
                        const SdfPath& materialPath,
                        const SubstanceAir::GraphDesc& graphDesc,
                        const MappedSymbol& graphName,
                        size_t sbsarHash,
                        const JsValue& jsParams)
{
    TF_DEBUG(FILE_FORMAT_SBSAR).Msg("setMaterialTexturePaths\n");
    const auto& usages = isOpenPbrNativeGraph(graphDesc) ? mapped_usages_openpbr : mapped_usages;
    for (const auto& usage : usages) {
        if (hasImageUsage(usage, graphDesc)) {
            std::string textureAssetName = getTextureAssetName(usage);
            SdfPath textureAssetPath =
              createShaderInput(sdfData, materialPath, textureAssetName, SdfValueTypeNames->Asset);
            std::string sbsarPath = generateSbsarInfoPath(usage, graphName, sbsarHash, jsParams);

            // The "./" makes the path anchored on this layer and it is resolved relative to it
            // inside of the same SBSAR package.
            SdfAssetPath path = SdfAssetPath("./" + sbsarPath);
            setAttributeDefaultValue(sdfData, textureAssetPath, path, SdfValueTypeNames->Asset);
        }
    }
}

void
setMaterialValues(SdfAbstractData* sdfData,
                  const SdfPath& materialPath,
                  const SubstanceAir::GraphDesc& graphDesc,
                  const MappedSymbol& graphName,
                  size_t sbsarHash,
                  const JsValue& jsParams,
                  const std::string& packagePath)
{
    TF_DEBUG(FILE_FORMAT_SBSAR).Msg("setMaterialOutputValues\n");
    const auto& usages = isOpenPbrNativeGraph(graphDesc) ? mapped_usages_openpbr : uniform_usages;
    for (const auto& usage : usages) {
        auto [hasUsage, iotype] = getUsageAndSubstanceType(usage, graphDesc);
        if (!hasUsage)
            continue;

        if (iotype == SubstanceIOType::Substance_IOType_Image ||
            iotype == SubstanceIOType::Substance_IOType_String ||
            iotype == SubstanceIOType::Substance_IOType_Font) {
            continue;
        }

        auto defaultIt = default_channels.find(usage);
        if (defaultIt != default_channels.end()) {
            std::string infoPath = generateSbsarInfoPath(usage, graphName, sbsarHash, jsParams);
            VtValue value = renderSbsarValue(packagePath, infoPath);
            if (value.IsEmpty()) {
                TF_WARN("Failed to render constant SBSAR value for usage %s", usage.c_str());
                continue;
            }

            // We derive the SdfValueTypeName from the actual VtValue that the SBSAR engine
            // rendered. We currently do not coerce it to a known type for the usage.
            SdfValueTypeName typeName = SdfSchema::GetInstance().FindType(value);
            SdfPath inputPath = createShaderInput(sdfData, materialPath, usage, typeName);
            setAttributeDefaultValue(sdfData, inputPath, value, typeName);
            TF_DEBUG(FILE_FORMAT_SBSAR)
              .Msg("  [%s] %s: '%s' (%s)\n",
                   usage.c_str(),
                   inputPath.GetText(),
                   TfStringify(value).c_str(),
                   typeName.GetAsToken().GetText());
        }
    }
}

void
setMaterialNormalScaleAndBias(SdfAbstractData* sdfData,
                              const SdfPath& materialPath,
                              const SubstanceAir::GraphDesc& graphDesc,
                              const JsValue& jsParams,
                              const SBSAROptions& sbsarData)
{
    // If we don't have concrete information on the normal format, we don't author an explict scale
    // and bias to adjust for that and instead rely on the default that was authored with the
    // default material inputs.
    NormalFormat normalFormat = determineNormalFormat(jsParams);
    if (normalFormat == NormalFormat::Unknown) {
        return;
    }

    // If the current format matches the default, there is nothing to be done
    NormalFormat defaultNormalFormat = getDefaultNormalFormat(graphDesc);
    if (normalFormat == defaultNormalFormat) {
        return;
    }

    // The scale and bias needs to be authored for each normal map usage
    for (const auto& usage : normal_usages) {
        if (hasUsage(usage, graphDesc)) {
            const auto [scaleName, biasName] = getNormalMapScaleAndBiasNames(usage);
            SdfPath scaleAttrPath =
              createShaderInput(sdfData, materialPath, scaleName, SdfValueTypeNames->Float4);
            SdfPath biasAttrPath =
              createShaderInput(sdfData, materialPath, biasName, SdfValueTypeNames->Float4);
            const auto [scale, bias] = getNormalMapScaleAndBias(normalFormat);
            std::string materialPathStr = materialPath.GetString();
            TF_DEBUG(FILE_FORMAT_SBSAR)
              .Msg("Adjusting normal map scale and bias for material %s\n",
                   materialPathStr.c_str());
            setAttributeDefaultValue(sdfData, scaleAttrPath, scale, SdfValueTypeNames->Float4);
            setAttributeDefaultValue(sdfData, biasAttrPath, bias, SdfValueTypeNames->Float4);
            // XXX There's a gap here with OpenPBR which doesn't use these input
            // connections as it sets the scale and bias directly in the Shader node.  This means
            // that if the normal format is changed via the sbsar parameters, the change won't be
            // impact the scale / bias.  It's a little abmbigous what the user goal of toggling the
            // normal format via the sbsar parameters even is here, so for now we're going to accept
            // this gap.  There's also an argument that we shouldn't even be adjusting the scale and
            // bias if the user changes the normal format via the sbsar parameters, since the user
            // may be trying to "correct" the render, which setting these fields will counteract
        }
    }
}

//! \brief Add transform inputs to the given material.
//! \param sdfData       Sdf layer data.
//! \param materialPath  Path to the material
void
addMaterialTransform(SdfAbstractData* sdfData, const SdfPath& materialPath)
{
    SdfPath uvScalePath =
      createShaderInput(sdfData, materialPath, uv_scale_input, SdfValueTypeNames->Float2);
    setAttributeDefaultValue(sdfData, uvScalePath, GfVec2f(1.0f, 1.0f), SdfValueTypeNames->Float2);

    SdfPath uvScaleInversePath =
      createShaderInput(sdfData, materialPath, uv_scale_inverse_input, SdfValueTypeNames->Float2);
    setAttributeDefaultValue(
      sdfData, uvScaleInversePath, GfVec2f(1.0f, 1.0f), SdfValueTypeNames->Float2);

    SdfPath uvRotationPath =
      createShaderInput(sdfData, materialPath, uv_rotation_input, SdfValueTypeNames->Float);
    setAttributeDefaultValue(sdfData, uvRotationPath, 0.0f, SdfValueTypeNames->Float);

    SdfPath uvTranslationPath =
      createShaderInput(sdfData, materialPath, uv_translation_input, SdfValueTypeNames->Float2);
    setAttributeDefaultValue(
      sdfData, uvTranslationPath, GfVec2f(0.0f, 0.0f), SdfValueTypeNames->Float2);
}

//! \brief Add standard material networks according to the compilation options.
//!  The standard material networks create only connections with the main material.
//! \param sdfData       Sdf layer data.
//! \param materialPath  Path to the parent material
//! \param graphDesc     Description of the current sbsar graph.
void
addStandardMaterial(SdfAbstractData* sdfData,
                    const SdfPath& materialPath,
                    const SubstanceAir::GraphDesc& graphDesc,
                    const SBSAROptions& options,
                    bool hasScatter)
{
#ifdef USDSBSAR_ENABLE_TEXTURE_TRANSFORM
    addMaterialTransform(sdfData, materialPath);
#endif // USDSBSAR_ENABLE_TEXTURE_TRANSFORM

    // Set the default UV channel name
    SdfPath uvChannelNamePath =
      createShaderInput(sdfData, materialPath, uv_channel_name, SdfValueTypeNames->String);
    setAttributeDefaultValue(
      sdfData, uvChannelNamePath, std::string("st"), SdfValueTypeNames->String);
    setAttributeMetadata(sdfData, uvChannelNamePath, SdfFieldKeys->Hidden, VtValue(true));

    // Expose the texture wrap modes for texture reading nodes. This is shared by ASM and
    // UsdPreviewSurface
    if (options.writeASM || options.writeUsdPreviewSurface) {
        SdfPath uvWrapSPath =
          createShaderInput(sdfData, materialPath, uv_wrap_s_name, SdfValueTypeNames->Token);
        SdfPath uvWrapTPath =
          createShaderInput(sdfData, materialPath, uv_wrap_t_name, SdfValueTypeNames->Token);
        setAttributeDefaultValue(
          sdfData, uvWrapSPath, AdobeTokens->repeat, SdfValueTypeNames->Token);
        setAttributeDefaultValue(
          sdfData, uvWrapTPath, AdobeTokens->repeat, SdfValueTypeNames->Token);
        VtTokenArray wrapModes = {
            AdobeTokens->repeat, AdobeTokens->mirror, AdobeTokens->clamp, AdobeTokens->black
        };
        setAttributeMetadata(sdfData, uvWrapSPath, SdfFieldKeys->AllowedTokens, VtValue(wrapModes));
        setAttributeMetadata(sdfData, uvWrapTPath, SdfFieldKeys->AllowedTokens, VtValue(wrapModes));
    }

    // Add ASM Implementation
    if (options.writeASM) {
        addAsmShader(sdfData, materialPath, graphDesc);
    }

    // Add UsdPreviewSurface Implementation
    if (options.writeUsdPreviewSurface) {
        addUsdPreviewSurface(sdfData, materialPath, graphDesc);
    }

    // Add Refractive MaterialX Implementation
    if (options.writeOpenPBR) {
        NormalFormat initialNormalFormat = getDefaultNormalFormat(graphDesc);
        addOpenPbrShader(sdfData, materialPath, graphDesc, initialNormalFormat, hasScatter);
    }
}

} // namespace

namespace adobe::usd::sbsar {

SdfPath
addMaterialPrim(SdfAbstractData* sdfData,
                const MappedSymbol& graphName,
                const SubstanceAir::GraphDesc& graphDesc,
                const std::string& packagePath,
                const SdfPath& classPath,
                size_t sbsarHash,
                SymbolMapper& symbolMapper,
                const SBSAROptions& sbsarData)
{
    TF_DEBUG(FILE_FORMAT_SBSAR).Msg("addMaterialPrim: Depth: %i\n", sbsarData.depth);

    // Determine scatter state using default params so the shader graph can be wired correctly.
    // This uses the sbsar default value since the graph structure (depth==0) must be fixed before
    // any per-instance sbsarParameters are available.
    bool hasScatter = false;
    if (hasUsage("scatter", graphDesc)) {
        JsValue defaultParams = convertSbsarParameters({});
        std::string infoPath =
          generateSbsarInfoPath("scatter", graphName, sbsarHash, defaultParams);
        VtValue scatterVal = renderSbsarValue(packagePath, infoPath);
        if (scatterVal.IsHolding<bool>()) {
            hasScatter = scatterVal.UncheckedGet<bool>();
        }
    }

    const SdfPath rootPath = SdfPath::AbsoluteRootPath();
    SdfPath materialPath;
    if (sbsarData.depth == 0) {
        // Create a prototype material as an "over", which does not instantiate an actual prim in
        // the scene. On this prototype create everything except the variants with their sbsar
        // parameter overrides and the final procedural texture paths.
        SdfPath refMaterialPath = createPrimSpec(sdfData,
                                                 rootPath,
                                                 TfToken(graphName.usdName + "_prototype"),
                                                 TfToken(),
                                                 SdfSpecifier::SdfSpecifierOver);
        // Mark prototype prim as active=false, so that it is discarded when the stage is flattened
        setPrimMetadata(sdfData, refMaterialPath, SdfFieldKeys->Active, VtValue(false));

        setGraphMetadataOnPrim(sdfData, refMaterialPath, graphDesc);

        // Create the definition of all of the procedural parameters with default values
        setupProceduralParameters(sdfData, refMaterialPath, graphDesc.mInputs, symbolMapper);
        // Create the physical size output attribute
        setupPysicalSize(sdfData, refMaterialPath, graphDesc, symbolMapper);
        // Create all material inputs shared by the different material network implementations
        // Note, that texture asset paths are empty, since we can't use the procedural parameters
        // yet.
        initDefaultMaterialInputs(sdfData, refMaterialPath, graphDesc, graphName, sbsarHash);
        // Create all the different material networks
        addStandardMaterial(sdfData, refMaterialPath, graphDesc, sbsarData, hasScatter);

        // Now create the actual material prim that references the prototype
        // This makes sure the opinions in the protoype are weaker than in the variants and the
        // variants can override any of the procedural parameters with their preset values.
        materialPath = createMaterialPrimSpec(sdfData, rootPath, TfToken(graphName.usdName));
        addPrimInherit(sdfData, materialPath, classPath);
        addPrimReference(sdfData, materialPath, SdfReference("", refMaterialPath));
        setPrimMetadata(sdfData, materialPath, SdfFieldKeys->Active, VtValue(true));

        if (hasInput("$outputsize", graphDesc)) {
            // Add the default resolution variant choice
            // we're authoring the variant choice on the referenced material path,
            // which is the prototype of the material and not the actual material prim
            addResolutionVariantSelection(sdfData, refMaterialPath);
            // Due to a bug in USD (in 23.08), the attributes in a variant are not found by the
            // PcpDynamicFileFormatContext::ComposeAttributeDefaultValue method. So to allow the use
            // of variants, we store the payload in the variant metadata instead of the material
            // prim metadata. So the variant must be nested instead of side by side. It works but it
            // generates more asset paths than necessary. See
            // https://groups.google.com/g/usd-interest/c/mUJ64KpU9cU/m/Hf3n7OQFAwAJ
            addResolutionVariantSet(
              sdfData, symbolMapper, graphDesc, packagePath, materialPath, materialPath);
        } else {
            TF_DEBUG(FILE_FORMAT_SBSAR)
              .Msg("addMaterialPrim: '$outputsize' input is not exposed : skip resolution variant "
                   "creation");
            addPresetVariant(
              sdfData, symbolMapper, graphDesc, packagePath, materialPath, materialPath);
        }

    } else if (sbsarData.depth == 1) {
        SdfPath materialPath =
          createMaterialPrimSpec(sdfData, rootPath, TfToken(graphName.usdName));
        // process usd sbsarParameters into a js dict
        JsValue jsParams = convertSbsarParameters(sbsarData.sbsarParameters);
        // We assume opengl in the initial state, but the substance engine assumes directx, this
        // will tell the engine to use opengl formatting
        jsParams = applyDefaultNormalFormatInput(graphDesc, jsParams);

        // Set procedural values for uniform usage. We do this before setting the texture paths, as
        // some of the procedural values might be used in the generation of the procedural texture
        // asset paths.
        setMaterialValues(
          sdfData, materialPath, graphDesc, graphName, sbsarHash, jsParams, packagePath);

        // Set the procedural texture paths based on the sbsarParameters
        setMaterialTexturePaths(sdfData, materialPath, graphDesc, graphName, sbsarHash, jsParams);
        // Set normal scale and bias depending on the normal format
        setMaterialNormalScaleAndBias(sdfData, materialPath, graphDesc, jsParams, sbsarData);
    }

    return materialPath;
}

SdfPath
addClassPrim(SdfAbstractData* sdfData, const TfToken& className, const TfToken& classType)
{
    const SdfPath rootPath = SdfPath::AbsoluteRootPath();
    SdfPath classPath =
      createPrimSpec(sdfData, rootPath, className, classType, SdfSpecifier::SdfSpecifierClass);
    return classPath;
}

} // namespace UsdSbsar
