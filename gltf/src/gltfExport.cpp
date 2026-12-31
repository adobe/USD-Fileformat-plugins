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
#include "gltfExport.h"
#include "debugCodes.h"
#include "gltfAnisotropyASM.h"
#include "gltfAnisotropyOpenPBR.h"
#include <cmath>
#include <fileformatutils/common.h>
#include <fileformatutils/featureFlags.h>
#include <fileformatutils/geometry.h>
#include <fileformatutils/images.h>
#include <fileformatutils/neuralAssetsHelper.h>
#include <pxr/usd/usdGeom/tokens.h>

// TODO refine this description
/**
 * Export usd to gltf.
 *
 * Scene settings:
 * glTF always has upAxis = +y and units are in meters, and there is no specific property to change
 * that, in contrast to USD's upAxis and metersPerUnit tokens. So we instead add a correction node
 * at the root of the glTF node hierarchy to adjust for that.
 *
 * Materials:
 * Cameras:
 * Meshes:
 *
 *
 *
 *
 *
 *
 */

using namespace PXR_NS;

namespace adobe::usd {

constexpr float kClampEpsilon = 1.0e-6f;

void
addExtension(ExportGltfContext& ctx,
             tinygltf::ExtensionMap& extensionMap,
             const std::string& extensionName,
             const ExtMap& ext,
             bool addToRequired = false)
{
    extensionMap[extensionName] = tinygltf::Value(ext);
    ctx.extensionsUsed.insert(extensionName);
    if (addToRequired) {
        ctx.extensionsRequired.insert(extensionName);
    }
}

void
exportAnimationTracks(ExportGltfContext& ctx)
{
    if (ctx.usd->hasAnimations) {
        ctx.gltf->animations.resize(ctx.usd->animationTracks.size());
        for (size_t animationTrackIndex = 0; animationTrackIndex < ctx.usd->animationTracks.size();
             animationTrackIndex++) {
            const AnimationTrack& track = ctx.usd->animationTracks[animationTrackIndex];
            ctx.gltf->animations[animationTrackIndex].name = getNodeName(track);
        }
    }
}

void
exportMetadata(ExportGltfContext& ctx)
{
    std::set<std::string> ignoredProperties = { "filenames", "hasAdobeProperties" };
    TF_DEBUG_MSG(FILE_FORMAT_GLTF, "glTF::write metadata: {\n");
    std::map<std::string, tinygltf::Value> extras;
    for (auto it = ctx.usd->metadata.begin(); it != ctx.usd->metadata.end(); it++) {
        if (ignoredProperties.find(it->first) != ignoredProperties.end()) {
            continue;
        }
        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "   %s: ", it->first.c_str());
        if (it->second.IsHolding<bool>()) {
            bool x = it->second.UncheckedGet<bool>();
            extras[it->first] = tinygltf::Value(x);
            TF_DEBUG_MSG(FILE_FORMAT_GLTF, "%s\n", x ? "true" : "false");
        } else if (it->second.IsHolding<int>()) {
            int x = it->second.UncheckedGet<int>();
            extras[it->first] = tinygltf::Value(x);
            TF_DEBUG_MSG(FILE_FORMAT_GLTF, "%s\n", std::to_string(x).c_str());
        } else if (it->second.IsHolding<float>()) {
            float x = it->second.UncheckedGet<float>();
            extras[it->first] = tinygltf::Value(x);
            TF_DEBUG_MSG(FILE_FORMAT_GLTF, "%s\n", std::to_string(x).c_str());
        } else if (it->second.IsHolding<std::string>()) {
            const std::string& x = it->second.UncheckedGet<std::string>();
            extras[it->first] = tinygltf::Value(x);
            TF_DEBUG_MSG(FILE_FORMAT_GLTF, "%s\n", x.c_str());
        } else {
            TF_DEBUG_MSG(FILE_FORMAT_GLTF, "unsupported type not exported");
        }
    }
    TF_DEBUG_MSG(FILE_FORMAT_GLTF, "}\n");
    ctx.gltf->asset.extras = tinygltf::Value(extras);
}

// Returns the index of the offset node, otherwise -1
int
exportOffsetNode(tinygltf::Model& model, TfToken upAxis, float metersPerUnit)
{

    if (upAxis == UsdGeomTokens->z || (metersPerUnit != 1 && metersPerUnit > 0)) {
        int nodeIndex = model.nodes.size();
        model.nodes.push_back(tinygltf::Node());
        tinygltf::Node& node = model.nodes[nodeIndex];
        node.name = "correctionNode";
        if (upAxis == UsdGeomTokens->z) {
            node.rotation = { -0.7071068, 0, 0, 0.7071068 }; // rotate -90 deg in x
        }
        // If metersPerUnit is not initialized (ie. equals 0), we don't want to apply
        // a scale factor
        if (metersPerUnit != 1 && metersPerUnit > 0) {
            float scale = metersPerUnit;
            node.scale = std::vector<double>{ scale, scale, scale };
        }
        TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                     "gltf::write node { %s, rotX: %s, metersPerUnit: %f }\n",
                     node.name.c_str(),
                     upAxis == UsdGeomTokens->z ? "-90deg" : "0deg",
                     metersPerUnit);
        return nodeIndex;
    }

    return -1;
}

bool
nodeContainsNgp(ExportGltfContext& ctx, std::int32_t index)
{
    const Node& n = ctx.usd->nodes[index];
    if (n.ngp >= 0)
        return true;

    for (std::int32_t childIndex : n.children) {
        if (nodeContainsNgp(ctx, childIndex))
            return true;
    }

    return false;
}

int
exportCamera(ExportGltfContext& ctx, int camera)
{
    const Camera& usdCamera = ctx.usd->cameras[camera];
    int cameraIndex = ctx.gltf->cameras.size();
    ctx.gltf->cameras.push_back(tinygltf::Camera());
    tinygltf::Camera& gCamera = ctx.gltf->cameras[cameraIndex];
    gCamera.name = getNodeName(usdCamera);
    const GfCamera& uCamera = usdCamera.camera;
    float znear = usdCamera.nearZ;
    float zfar = usdCamera.farZ;
    if (usdCamera.projection == GfCamera::Projection::Perspective) {
        gCamera.type = "perspective";
        gCamera.perspective.znear = znear;
        gCamera.perspective.zfar = zfar;
        gCamera.perspective.aspectRatio = usdCamera.horizontalAperture / usdCamera.verticalAperture;
        gCamera.perspective.yfov = uCamera.GetFieldOfView(GfCamera::FOVVertical) * deg2rad;
    } else {
        gCamera.type = "orthographic";
        gCamera.orthographic.xmag = usdCamera.horizontalAperture * GfCamera::APERTURE_UNIT;
        gCamera.orthographic.ymag = usdCamera.verticalAperture * GfCamera::APERTURE_UNIT;
        gCamera.orthographic.znear = znear;
        gCamera.orthographic.zfar = zfar;
    }
    return cameraIndex;
}

bool
exportLightExtension(ExportGltfContext& ctx, int lightIndex, ExtMap& extensions)
{
    extensions["light"] = tinygltf::Value(lightIndex);
    return true;
}

bool
exportLights(ExportGltfContext& ctx)
{
    ctx.gltf->lights.reserve(ctx.usd->lights.size());
    for (size_t i = 0; i < ctx.usd->lights.size(); ++i) {
        const Light& light = ctx.usd->lights[i];

        if (light.type == LightType::Environment) {
            // TODO: Export environment lights using the EXT_lights_image_based extension
            // https://github.com/KhronosGroup/glTF/tree/main/extensions/2.0/Vendor/EXT_lights_image_based
            TF_WARN("Skipping environment light '%s': not supported by glTF", light.name.c_str());
            continue;
        }

        ctx.usdLightIndexToGltfLightIndexMap[i] = ctx.gltf->lights.size();
        ctx.gltf->lights.emplace_back();
        tinygltf::Light& gltfLight = ctx.gltf->lights.back();

        float radius = light.radius;
        GfVec2f length = light.length;

        // Modify light values if the incoming USD values are in different units
        if (ctx.usd->metersPerUnit > 0) {
            if (radius > 0) {
                radius *= ctx.usd->metersPerUnit;
            }
            if (length[0] > 0) {
                length[0] *= ctx.usd->metersPerUnit;
            }
            if (length[1] > 0) {
                length[1] *= ctx.usd->metersPerUnit;
            }
        }

        // glTF doesn't use lights that emit based on their surface area, so will multiply the
        // intensity below based on the light type
        float intensity = light.intensity;

        switch (light.type) {
            case LightType::Disk: {
                gltfLight.type = "spot";

                // glTF inner cone angle is from the center to where falloff begins, and outer cone
                // angle is from the center to where falloff ends. Meanwhile, in USD, angle is from
                // the center to the edge of the cone, and softness is a number from 0 to 1
                // indicating how close to the center the falloff begins.

                // glTF outer cone angle is equivalent to USD cone angle
                gltfLight.spot.outerConeAngle = GfDegreesToRadians(light.coneAngle);

                // Use the fraction of the cone containing the falloff to calculate the inner cone
                gltfLight.spot.innerConeAngle =
                  (1 - light.coneFalloff) * gltfLight.spot.outerConeAngle;

                // inner cone angle must always be less than outer cone angle, according to the
                // glTF spec. If it isn't, set it to be just less than the outer cone angle
                const float epsilon = 1e-6;
                if (gltfLight.spot.innerConeAngle >= gltfLight.spot.outerConeAngle &&
                    gltfLight.spot.outerConeAngle >= epsilon) {
                    gltfLight.spot.innerConeAngle = gltfLight.spot.outerConeAngle - epsilon;
                }

                if (radius > 0) { // Disk light, area = pi r^2
                    intensity *= (M_PI * radius * radius);
                }

                intensity *= GLTF_SPOT_LIGHT_INTENSITY_MULT;

                break;
            }
            case LightType::Sun:
                gltfLight.type = "directional";

                intensity *= GLTF_DIRECTIONAL_LIGHT_INTENSITY_MULT;

                break;
            default:
                // All other light types are encoded as point lights, since gltf supports fewer
                // light types
                gltfLight.type = "point";

                if (radius > 0) { // Sphere light, area = 4 pi r^2
                    intensity *= (4.0 * M_PI * radius * radius);
                } else if (length[0] > 0 && length[1] > 0) { // Rectangle light, area = l * w
                    intensity *= (length[0] * length[1]);
                }

                intensity *= GLTF_POINT_LIGHT_INTENSITY_MULT;

                break;
        }

        gltfLight.name = getNodeName(light);

        gltfLight.intensity = intensity;

        gltfLight.color.resize(3);
        gltfLight.color[0] = light.color[0];
        gltfLight.color[1] = light.color[1];
        gltfLight.color[2] = light.color[2];
    }
    return true;
}

void
exportNgpExtension(ExportGltfContext& ctx,
                   int ngpIndex,
                   tinygltf::Value::Object& gngpObj,
                   std::vector<double>& restTransform)
{
    // Refer to README_NGP.md for documentation.

    auto exportUncompressedFloatArray = [&gngpObj](const char* name,
                                                   const PXR_NS::VtFloatArray& src,
                                                   std::size_t d1 = 0,
                                                   std::size_t d2 = 0) {
        std::string b64Str;
        if (d1 == 0 || d2 == 0) {
            packBase64String(reinterpret_cast<const uint8_t*>(src.data()),
                             src.size() * sizeof(float),
                             false,
                             b64Str);
        } else {
            std::vector<uint8_t> data(src.size() * sizeof(float));
            packMLPWeight(src.data(), reinterpret_cast<float*>(data.data()), d1, d2);
            packBase64String(data.data(), data.size(), false, b64Str);
        }
        gngpObj[name] = tinygltf::Value(b64Str);
        tinygltf::Value::Array shapeArray = { tinygltf::Value(static_cast<int>(src.size())) };
        gngpObj[std::string(name) + "_shape"] = tinygltf::Value(shapeArray);
    };

    const NgpData& ngpData = ctx.usd->ngps[ngpIndex];
    // The numbers below indicate the shapes of the multilayer perceptron (MLP).
    exportUncompressedFloatArray("spatial_mlp_l0_weight", ngpData.densityMlpLayer0Weight, 24, 32);
    exportUncompressedFloatArray("spatial_mlp_l0_bias", ngpData.densityMlpLayer0Bias);
    exportUncompressedFloatArray("spatial_mlp_l1_weight", ngpData.densityMlpLayer1Weight, 16, 24);
    exportUncompressedFloatArray("spatial_mlp_l1_bias", ngpData.densityMlpLayer1Bias);
    exportUncompressedFloatArray("vdep_mlp_l0_weight", ngpData.colorMlpLayer0Weight, 24, 36);
    exportUncompressedFloatArray("vdep_mlp_l0_bias", ngpData.colorMlpLayer0Bias);
    exportUncompressedFloatArray("vdep_mlp_l1_weight", ngpData.colorMlpLayer1Weight, 24, 24);
    exportUncompressedFloatArray("vdep_mlp_l1_bias", ngpData.colorMlpLayer1Bias);
    exportUncompressedFloatArray("vdep_mlp_l2_weight", ngpData.colorMlpLayer2Weight, 4, 24);
    exportUncompressedFloatArray("vdep_mlp_l2_bias", ngpData.colorMlpLayer2Bias);

    std::vector<uint8_t> bufHashGrid(ngpData.hashGrid.size() * sizeof(std::uint16_t));
    float32ToFloat16(ngpData.hashGrid.data(),
                     reinterpret_cast<std::uint16_t*>(bufHashGrid.data()),
                     ngpData.hashGrid.size());
    std::string b64StrHashGrid;
    packBase64String(bufHashGrid.data(), bufHashGrid.size(), true, b64StrHashGrid);
    gngpObj["hash_grid"] = tinygltf::Value(b64StrHashGrid);

    tinygltf::Value::Array hashGridResArray(ngpData.hashGridResolution.size());
    for (size_t i = 0; i < hashGridResArray.size(); ++i) {
        hashGridResArray[i] = tinygltf::Value(static_cast<int>(ngpData.hashGridResolution[i]));
    }
    gngpObj["hash_grid_res"] = tinygltf::Value(hashGridResArray);

    // The numbers indicate the shape of the hash grid, meaning there are 8 levels, 524288 entrys
    // per level, and 4 channels per value.
    tinygltf::Value::Array hashGridShapeArray = { tinygltf::Value(8),
                                                  tinygltf::Value(524288),
                                                  tinygltf::Value(4) };
    gngpObj["hash_grid_shape"] = tinygltf::Value(hashGridShapeArray);

    std::vector<std::uint8_t> bufDistanceGrid(ngpData.distanceGrid.size());
    float maxDistance = maxOfFloatArray(ngpData.distanceGrid.data(), ngpData.distanceGrid.size());
    for (size_t i = 0; i < bufDistanceGrid.size(); ++i) {
        bufDistanceGrid[i] = static_cast<std::uint8_t>(
          std::clamp(std::sqrt(ngpData.distanceGrid[i] / maxDistance) * 255.0f, 0.0f, 255.0f));
    }
    std::string b64StrDistanceGrid;
    packBase64String(bufDistanceGrid.data(), bufDistanceGrid.size(), true, b64StrDistanceGrid);
    gngpObj["distance_grid"] = tinygltf::Value(b64StrDistanceGrid);
    gngpObj["distance_max"] = tinygltf::Value(maxDistance);

    // The shape of distance grid is hard-coded as 128^3. Refer to README_NGP.md for more details.
    tinygltf::Value::Array distanceShapeArray = { tinygltf::Value(128),
                                                  tinygltf::Value(128),
                                                  tinygltf::Value(128) };
    gngpObj["distance_grid_shape"] = tinygltf::Value(distanceShapeArray);

    std::vector<std::uint8_t> bufDensityGrid(ngpData.densityGrid.size());
    float maxDensity = maxOfFloatArray(ngpData.densityGrid.data(), ngpData.densityGrid.size());
    for (size_t i = 0; i < bufDensityGrid.size(); ++i) {
        bufDensityGrid[i] = static_cast<std::uint8_t>(
          std::clamp(ngpData.densityGrid[i] / maxDensity * 255.0f, 0.0f, 255.0f));
    }
    std::string b64StrDensityGrid;
    packBase64String(bufDensityGrid.data(), bufDensityGrid.size(), true, b64StrDensityGrid);
    gngpObj["density"] = tinygltf::Value(b64StrDensityGrid);
    gngpObj["density_max"] = tinygltf::Value(maxDensity);
    gngpObj["sigma_threshold"] = tinygltf::Value(ngpData.densityThreshold);

    // The shape of density grid is hard-coded as 512^3. Refer to README_NGP.md for more details.
    tinygltf::Value::Array densityShapeArray = { tinygltf::Value(512),
                                                 tinygltf::Value(512),
                                                 tinygltf::Value(512) };
    gngpObj["density_shape"] = tinygltf::Value(densityShapeArray);

    auto transMatrix = GfMatrix4d(GfRotation(GfVec3d(1.0, 0.0, 0.0), 90.0), GfVec3d(0.0, 0.0, 0.0));
    if (ngpData.hasTransform) {
        transMatrix *= ngpData.transform;
    }

    auto diffMatrix = transMatrix - GfMatrix4d(1.0);
    if (infNormOfFloatArray(diffMatrix.data(), 16) > std::numeric_limits<double>::epsilon()) {
        if (restTransform.size()) {
            GfMatrix4d totalTransform;
            copyMatrix(restTransform, totalTransform);
            totalTransform *= transMatrix;
            copyMatrix(totalTransform, restTransform);
        } else {
            copyMatrix(transMatrix, restTransform);
        }
    }
}

size_t
createGltfMesh(ExportGltfContext& ctx, const Node& node)
{
    // If there are multiple usd meshes, we create one gltf mesh but add all the primitives
    // of all the usd meshes to the single gltf mesh
    size_t meshIndex = ctx.gltf->meshes.size();
    ctx.gltf->meshes.push_back(tinygltf::Mesh());
    tinygltf::Mesh& gmesh = ctx.gltf->meshes[meshIndex];
    for (int usdMeshIndex : node.staticMeshes) {
        // Primitives previously written to ctx.primitiveMap
        std::vector<tinygltf::Primitive>& primitives = ctx.primitiveMap[usdMeshIndex];
        for (size_t j = 0; j < primitives.size(); j++) {
            gmesh.primitives.push_back(primitives[j]);
        }
    }
    return meshIndex;
}

void
exportNode(ExportGltfContext& ctx, int usdNodeIndex, int offset)
{
    const Node& node = ctx.usd->nodes[usdNodeIndex];
    int gltfNodeIndex = ctx.gltf->nodes.size();
    ctx.gltf->nodes.push_back(tinygltf::Node());
    tinygltf::Node& gnode = ctx.gltf->nodes[gltfNodeIndex];

    ctx.usdNodesToGltfNodes[usdNodeIndex] = gltfNodeIndex;

    gnode.name = getNodeName(node);
    TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                 "glTF::write node: { %s } path=%s\n",
                 gnode.name.c_str(),
                 node.path.c_str());

    bool hasAnimation = false;
    for (const NodeAnimation& nodeAnimation : node.animations) {
        if (!nodeAnimation.translations.times.empty() || !nodeAnimation.rotations.times.empty() ||
            !nodeAnimation.scales.times.empty()) {
            hasAnimation = true;
            break;
        }
    }

    // from the glTF spec: "When a node is targeted for animation (referenced by an
    // animation.channel.target), only TRS properties MAY be present; matrix MUST NOT be present."
    if (node.hasTransform) {
        if (!hasAnimation) {
            copyMatrix(node.transform, gnode.matrix);
        } else {
            // Extract the translation, rotation, and scale values from the USD node and apply them
            // to a given glTF node. If the USD node has a transformation matrix, that matrix is
            // usually copied directly. But if the node is animated (and not allowed to have a
            // transformation matrix per the glTF spec), we must set static transformation values,
            // so that when animations aren't playing, nodes are still in the correct orientation.
            GfVec3d translation;
            GfQuatd rotation;
            GfVec3d scale;

            // Factor the matrix into components. The matrix u holds rotation information, so that
            // must be extracted further below into a normalized quaternion
            GfMatrix4d r, u, p;
            node.transform.Factor(&r, &scale, &u, &translation, &p);

            // TODO: Investigate the "u" matrix further, and stress test to ensure it works with
            // non-uniform scaling (which could cause shearing).
            rotation = u.ExtractRotationQuat().GetNormalized();

            gnode.translation = { translation[0], translation[1], translation[2] };
            gnode.rotation = { rotation.GetImaginary()[0],
                               rotation.GetImaginary()[1],
                               rotation.GetImaginary()[2],
                               rotation.GetReal() };
            gnode.scale = { scale[0], scale[1], scale[2] };
        }
    } else {
        GfQuatf rotation = node.rotation.GetNormalized();

        gnode.translation = { node.translation[0], node.translation[1], node.translation[2] };
        gnode.rotation = { rotation.GetImaginary()[0],
                           rotation.GetImaginary()[1],
                           rotation.GetImaginary()[2],
                           rotation.GetReal() };
        gnode.scale = { node.scale[0], node.scale[1], node.scale[2] };
    }
    if (node.camera != -1) {
        gnode.camera = exportCamera(ctx, node.camera);
    }
    if (node.ngp != -1) {
        tinygltf::Value::Object nerfExt;
        exportNgpExtension(ctx, node.ngp, nerfExt, gnode.matrix);
        addExtension(ctx, gnode.extensions, getNerfExtString(), nerfExt, true);
    }
    if (node.light != -1) {
        auto it = ctx.usdLightIndexToGltfLightIndexMap.find(static_cast<size_t>(node.light));

        // USD lights that aren't supported in glTF will not be in this list
        if (it != ctx.usdLightIndexToGltfLightIndexMap.end()) {
            int gltfLightIndex = static_cast<int>(it->second);
            gnode.light = gltfLightIndex;

            // Add the extension info to the node indicating that it has a light. This ensures that
            // the lights extension is properly added as a required extension
            tinygltf::Value::Object lightExt;
            exportLightExtension(ctx, gltfLightIndex, lightExt);
            addExtension(ctx, gnode.extensions, "KHR_lights_punctual", lightExt, true);
        }
    }
    if (node.staticMeshes.size()) {
        // Skinned meshes are written in exportSkeletons, process only staticMeshes here.
        if (node.staticMeshes.size() == 1) {
            // If there is only one usd mesh, we can use the same gltf mesh index as an instanced
            // mesh. We check if there is an entry in the map of usd mesh index to gltf mesh index.
            // If there isn't an entry, we need to create the gltf mesh from the usd mesh.
            int usdMeshIndex = node.staticMeshes[0];
            auto it = ctx.usdMeshIndexToGltfMeshIndexMap.find(usdMeshIndex);
            if (it == ctx.usdMeshIndexToGltfMeshIndexMap.end()) {
                size_t meshIndex = createGltfMesh(ctx, node);
                gnode.mesh = meshIndex;
                // Add a mapping of usd mesh index to gltf mesh index of possible re-use
                ctx.usdMeshIndexToGltfMeshIndexMap[usdMeshIndex] = meshIndex;
            } else {
                // We've already created the gltf mesh for the usd mesh so we can instance the gltf
                // mesh
                gnode.mesh = it->second;
            }
        } else {
            // When there are multiple static meshes, we combine them into one mesh but this
            // is not common so we don't support instancing
            gnode.mesh = createGltfMesh(ctx, node);
        }
    }
    if (offset) {
        gnode.children.resize(node.children.size());
        for (size_t i = 0; i < node.children.size(); i++) {
            gnode.children[i] = node.children[i] + offset;
        }
    } else {
        gnode.children = node.children;
    }

    if (hasAnimation) {
        // USD stores time codes and glTF stores seconds, so convert, as exportSkeletons does.
        float secondsPerTimeCode =
          ctx.usd->timeCodesPerSecond != 0.0 ? 1.0f / ctx.usd->timeCodesPerSecond : 1.0f;
        auto toSeconds = [secondsPerTimeCode](PXR_NS::VtArray<float> times) {
            for (float& time : times) {
                time *= secondsPerTimeCode;
            }
            return times;
        };

        int animationTrackIndex = 0;
        for (const NodeAnimation& nodeAnimation : node.animations) {
            tinygltf::Animation& animationRef = ctx.gltf->animations[animationTrackIndex];

            if (nodeAnimation.translations.times.size()) {
                int timeAccessor = addAccessor(ctx.gltf,
                                               "times",
                                               0,
                                               TINYGLTF_TYPE_SCALAR,
                                               TINYGLTF_COMPONENT_TYPE_FLOAT,
                                               nodeAnimation.translations.times.size(),
                                               toSeconds(nodeAnimation.translations.times).data(),
                                               true);
                int translationAccessor = addAccessor(ctx.gltf,
                                                      "translations",
                                                      0,
                                                      TINYGLTF_TYPE_VEC3,
                                                      TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                      nodeAnimation.translations.values.size(),
                                                      nodeAnimation.translations.values.data(),
                                                      false);
                tinygltf::AnimationSampler sampler;
                sampler.input = timeAccessor;
                sampler.output = translationAccessor;
                sampler.interpolation = "LINEAR";
                int samplerIndex = animationRef.samplers.size();
                animationRef.samplers.push_back(sampler);
                tinygltf::AnimationChannel channel;
                channel.sampler = samplerIndex;
                channel.target_node = gltfNodeIndex;
                channel.target_path = "translation";
                animationRef.channels.push_back(channel);
            }
            if (nodeAnimation.rotations.times.size()) {
                int timeAccessor = addAccessor(ctx.gltf,
                                               "times",
                                               0,
                                               TINYGLTF_TYPE_SCALAR,
                                               TINYGLTF_COMPONENT_TYPE_FLOAT,
                                               nodeAnimation.rotations.times.size(),
                                               toSeconds(nodeAnimation.rotations.times).data(),
                                               true);
                int rotationAccessor = addAccessor(ctx.gltf,
                                                   "rotations",
                                                   0,
                                                   TINYGLTF_TYPE_VEC4,
                                                   TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                   nodeAnimation.rotations.values.size(),
                                                   nodeAnimation.rotations.values.data(),
                                                   false);
                tinygltf::AnimationSampler sampler;
                sampler.input = timeAccessor;
                sampler.output = rotationAccessor;
                sampler.interpolation = "LINEAR";
                int samplerIndex = animationRef.samplers.size();
                animationRef.samplers.push_back(sampler);
                tinygltf::AnimationChannel channel;
                channel.sampler = samplerIndex;
                channel.target_node = gltfNodeIndex;
                channel.target_path = "rotation";
                animationRef.channels.push_back(channel);
            }
            if (nodeAnimation.scales.times.size()) {
                int timeAccessor = addAccessor(ctx.gltf,
                                               "times",
                                               0,
                                               TINYGLTF_TYPE_SCALAR,
                                               TINYGLTF_COMPONENT_TYPE_FLOAT,
                                               nodeAnimation.scales.times.size(),
                                               toSeconds(nodeAnimation.scales.times).data(),
                                               true);
                int scaleAccessor = addAccessor(ctx.gltf,
                                                "scales",
                                                0,
                                                TINYGLTF_TYPE_VEC3,
                                                TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                nodeAnimation.scales.values.size(),
                                                nodeAnimation.scales.values.data(),
                                                false);
                tinygltf::AnimationSampler sampler;
                sampler.input = timeAccessor;
                sampler.output = scaleAccessor;
                sampler.interpolation = "LINEAR";
                int samplerIndex = animationRef.samplers.size();
                animationRef.samplers.push_back(sampler);
                tinygltf::AnimationChannel channel;
                channel.sampler = samplerIndex;
                channel.target_node = gltfNodeIndex;
                channel.target_path = "scale";
                animationRef.channels.push_back(channel);
            }

            animationTrackIndex++;
        }
        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "Animation exported\n");
    }
}

// exportNode should be called before exportSkeleton, since exportSkeleton needs the gltf node
// index map that is created in exportNode
void
exportSkeletons(ExportGltfContext& ctx, int gltfRootNodeIndex)
{
    const UsdData* usd = ctx.usd;
    for (size_t i = 0; i < usd->skeletons.size(); i++) {
        const Skeleton& skeleton = usd->skeletons[i];
        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "gltf::export skeleton {%s}\n", skeleton.name.c_str());

        // Create a root node to hold the skeleton root nodes as there can be more than one
        int skelNodeIndex = ctx.gltf->nodes.size();
        ctx.gltf->nodes.push_back(tinygltf::Node());
        tinygltf::Node& skelNode = ctx.gltf->nodes[skelNodeIndex];
        skelNode.name = "Skel" + std::to_string(i);

        // If the skeleton had a parent, use that
        int usdSkeletonParent = skeleton.parent;
        // If not, use the rootNodeIndex as the parent
        int gltfSkeletonParent = gltfRootNodeIndex;

        if (usdSkeletonParent >= 0) {
            // Valid usd skeleton parent, convert to gltf node index
            gltfSkeletonParent = ctx.usdNodesToGltfNodes[usdSkeletonParent];
        }

        if (gltfSkeletonParent < 0) {
            // No skeleton parent or root node
            ctx.gltf->scenes.back().nodes.push_back(skelNodeIndex);
        } else {
            ctx.gltf->nodes[gltfSkeletonParent].children.push_back(skelNodeIndex);
        }

        // Export skeleton transforms
        std::vector<float> values;
        copyMatrices(skeleton.inverseBindTransforms, values);
        int inverseBindMatricessAccessorIndex = addAccessor(ctx.gltf,
                                                            "inverseBindMatrices",
                                                            0,
                                                            TINYGLTF_TYPE_MAT4,
                                                            TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                            values.size() / 16,
                                                            values.data(),
                                                            false);

        // Export skeleton nodes
        std::unordered_map<SdfPath, int, SdfPath::Hash> skeletonNodesMap;
        std::vector<int> indices(skeleton.joints.size());
        int skelRoot = -1;
        int rootCount = 0;
        for (size_t j = 0; j < skeleton.joints.size(); j++) {
            SdfPath jointPath(skeleton.joints[j]);
            int nodeIndex = ctx.gltf->nodes.size();
            ctx.gltf->nodes.push_back(tinygltf::Node());
            tinygltf::Node& node = ctx.gltf->nodes[nodeIndex];
            node.name = jointPath.GetName();
            decomposeMatrix(skeleton.restTransforms[j], node);

            indices[j] = nodeIndex;
            skeletonNodesMap[jointPath] = nodeIndex;
            int parent = skeleton.jointParents[j];

            if (parent < 0) {
                skelRoot = nodeIndex;
                ++rootCount;

                ctx.gltf->nodes[skelNodeIndex].children.push_back(nodeIndex);
            }
            TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                         "Adding node path %s (%s) at %d\n",
                         jointPath.GetText(),
                         node.name.c_str(),
                         nodeIndex);

            if (parent >= 0) {
                SdfPath parentJointPath(skeleton.joints[parent]);
                int parentNodeIndex = skeletonNodesMap[parentJointPath];
                tinygltf::Node& parentNode = ctx.gltf->nodes[parentNodeIndex];
                parentNode.children.push_back(nodeIndex);
                TF_DEBUG_MSG(
                  FILE_FORMAT_GLTF, "Adding node to parent %s\n", parentJointPath.GetText());
            }
        }

        // Export skeleton into a skin object
        int skinIndex = ctx.gltf->skins.size();
        ctx.gltf->skins.push_back(tinygltf::Skin());
        tinygltf::Skin& skin = ctx.gltf->skins[skinIndex];
        skin.joints = indices;
        skin.inverseBindMatrices = inverseBindMatricessAccessorIndex;
        // Only set the skeleton root on the skin if there is one root.
        // Otherwise, this is generates a gltf validation warning.
        if (rootCount == 1) {
            skin.skeleton = skelRoot;
        }

        // Export target skinned meshes into root nodes (previously cached in ctx.primitiveMap)
        // XXX should these form a hierarchy as well?
        for (size_t j = 0; j < skeleton.meshSkinningTargets.size(); j++) {
            int usdMeshIndex = skeleton.meshSkinningTargets[j];
            const std::string& meshName = getNodeName(usd->meshes[usdMeshIndex]);

            int nodeIndex = ctx.gltf->nodes.size();
            ctx.gltf->nodes.push_back(tinygltf::Node());
            tinygltf::Node& node = ctx.gltf->nodes[nodeIndex];
            node.name = "skeleton_" + std::to_string(i) + "_" + std::to_string(j) + "_" + meshName;
            node.skin = skinIndex;

            if (gltfSkeletonParent == -1) {
                ctx.gltf->scenes.back().nodes.push_back(nodeIndex);
            } else {
                ctx.gltf->nodes[gltfSkeletonParent].children.push_back(nodeIndex);
            }

            std::vector<tinygltf::Primitive>& primitives = ctx.primitiveMap[usdMeshIndex];
            if (primitives.size()) {
                size_t meshIndex = ctx.gltf->meshes.size();
                ctx.gltf->meshes.push_back(tinygltf::Mesh());
                tinygltf::Mesh& gmesh = ctx.gltf->meshes[meshIndex];
                gmesh.name = meshName;
                for (size_t j = 0; j < primitives.size(); j++) {
                    gmesh.primitives.push_back(primitives[j]);
                }
                node.mesh = meshIndex;
            }
        }

        // Export skeleton animations

        int animationTrackIndex = 0;
        for (const SkeletonAnimation& skeletonAnimation : skeleton.skeletonAnimations) {
            // We need to convert from timeCodesPerSecond to seconds so be compute the multiplier.
            float secondsPerTimeCode =
              ctx.usd->timeCodesPerSecond != 0.0 ? 1.0f / ctx.usd->timeCodesPerSecond : 1.0f;
            size_t boneCount = skeleton.animatedJoints.size();
            size_t animationTimesCount = skeletonAnimation.times.size();

            std::vector<float> times(animationTimesCount);
            std::vector<std::vector<float>> translations(
              boneCount, std::vector<float>(animationTimesCount * 3));
            std::vector<std::vector<float>> rotations(boneCount,
                                                      std::vector<float>(animationTimesCount * 4));
            std::vector<std::vector<float>> scales(boneCount,
                                                   std::vector<float>(animationTimesCount * 3));
            for (size_t i = 0; i < animationTimesCount; i++) {
                times[i] = skeletonAnimation.times[i] * secondsPerTimeCode;
                for (size_t j = 0; j < boneCount; j++) {
                    GfVec3f imaginary = skeletonAnimation.rotations[i][j].GetImaginary();
                    translations[j][i * 3] = skeletonAnimation.translations[i][j][0];
                    translations[j][i * 3 + 1] = skeletonAnimation.translations[i][j][1];
                    translations[j][i * 3 + 2] = skeletonAnimation.translations[i][j][2];
                    rotations[j][i * 4] = imaginary[0];
                    rotations[j][i * 4 + 1] = imaginary[1];
                    rotations[j][i * 4 + 2] = imaginary[2];
                    rotations[j][i * 4 + 3] = skeletonAnimation.rotations[i][j].GetReal();
                    scales[j][i * 3] = skeletonAnimation.scales[i][j][0];
                    scales[j][i * 3 + 1] = skeletonAnimation.scales[i][j][1];
                    scales[j][i * 3 + 2] = skeletonAnimation.scales[i][j][2];
                }
            }

            int timeAccessor = addAccessor(ctx.gltf,
                                           "times",
                                           0,
                                           TINYGLTF_TYPE_SCALAR,
                                           TINYGLTF_COMPONENT_TYPE_FLOAT,
                                           animationTimesCount,
                                           times.data(),
                                           true);

            tinygltf::AnimationSampler translationSampler;
            translationSampler.input = timeAccessor;
            translationSampler.interpolation = "LINEAR";
            tinygltf::AnimationSampler rotationSampler;
            rotationSampler.input = timeAccessor;
            rotationSampler.interpolation = "LINEAR";
            tinygltf::AnimationSampler scaleSampler;
            scaleSampler.input = timeAccessor;
            scaleSampler.interpolation = "LINEAR";

            tinygltf::AnimationChannel translationChannel;
            translationChannel.target_path = "translation";
            tinygltf::AnimationChannel rotationChannel;
            rotationChannel.target_path = "rotation";
            tinygltf::AnimationChannel scaleChannel;
            scaleChannel.target_path = "scale";

            tinygltf::Animation& anim = ctx.gltf->animations[animationTrackIndex];

            for (size_t i = 0; i < boneCount; i++) {
                int translationAccessor = addAccessor(ctx.gltf,
                                                      "translations",
                                                      0,
                                                      TINYGLTF_TYPE_VEC3,
                                                      TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                      translations[i].size() / 3,
                                                      translations[i].data(),
                                                      false);
                int rotationAccessor = addAccessor(ctx.gltf,
                                                   "rotations",
                                                   0,
                                                   TINYGLTF_TYPE_VEC4,
                                                   TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                   rotations[i].size() / 4,
                                                   rotations[i].data(),
                                                   false);
                int scaleAccessor = addAccessor(ctx.gltf,
                                                "scales",
                                                0,
                                                TINYGLTF_TYPE_VEC3,
                                                TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                scales[i].size() / 3,
                                                scales[i].data(),
                                                false);
                SdfPath jointPath(skeleton.animatedJoints[i]);
                int nodeIndex = skeletonNodesMap[jointPath];

                translationSampler.output = translationAccessor;
                rotationSampler.output = rotationAccessor;
                scaleSampler.output = scaleAccessor;

                int translationSamplerIndex = anim.samplers.size();
                anim.samplers.push_back(translationSampler);
                int rotationSamplerIndex = anim.samplers.size();
                anim.samplers.push_back(rotationSampler);
                int scaleSamplerIndex = anim.samplers.size();
                anim.samplers.push_back(scaleSampler);

                translationChannel.sampler = translationSamplerIndex;
                translationChannel.target_node = nodeIndex;
                rotationChannel.sampler = rotationSamplerIndex;
                rotationChannel.target_node = nodeIndex;
                scaleChannel.sampler = scaleSamplerIndex;
                scaleChannel.target_node = nodeIndex;

                anim.channels.push_back(translationChannel);
                anim.channels.push_back(rotationChannel);
                anim.channels.push_back(scaleChannel);
            }

            animationTrackIndex++;
        }
    }
}

int
getWrapCode(const TfToken& wrap)
{
    if (wrap == AdobeTokens->repeat)
        return TINYGLTF_TEXTURE_WRAP_REPEAT;
    if (wrap == AdobeTokens->clamp)
        return TINYGLTF_TEXTURE_WRAP_CLAMP_TO_EDGE;
    if (wrap == AdobeTokens->mirror)
        return TINYGLTF_TEXTURE_WRAP_MIRRORED_REPEAT;
    if (wrap == AdobeTokens->black || wrap == AdobeTokens->useMetadata) {
        TF_WARN("Wrap mode %s is not supported in GLTF", wrap.GetText());
    }
    // Note, the default wrap mode in USD is "useMetadata", which is not supported in GLTF. So we
    // default to the most common mode which is repeat.
    return TINYGLTF_TEXTURE_WRAP_REPEAT;
}

int
getMipMapCode(const TfToken& mipMapMode)
{
    if (mipMapMode == AdobeTokens->nearest)
        return TINYGLTF_TEXTURE_FILTER_NEAREST;
    if (mipMapMode == AdobeTokens->linear)
        return TINYGLTF_TEXTURE_FILTER_LINEAR;
    if (mipMapMode == AdobeTokens->nearestMipmapNearest)
        return TINYGLTF_TEXTURE_FILTER_NEAREST_MIPMAP_NEAREST;
    if (mipMapMode == AdobeTokens->linearMipmapNearest)
        return TINYGLTF_TEXTURE_FILTER_LINEAR_MIPMAP_NEAREST;
    if (mipMapMode == AdobeTokens->nearestMipmapLinear)
        return TINYGLTF_TEXTURE_FILTER_NEAREST_MIPMAP_LINEAR;
    if (mipMapMode == AdobeTokens->linearMipmapLinear)
        return TINYGLTF_TEXTURE_FILTER_LINEAR_MIPMAP_LINEAR;
    return TINYGLTF_TEXTURE_FILTER_LINEAR;
}

void
exportTexture(ExportGltfContext& ctx, const Input& input, int& textureIndex, int& texCoord)
{
    if (input.image < 0)
        return;
    tinygltf::Sampler sampler;
    sampler.magFilter = getMipMapCode(input.magFilter);
    sampler.minFilter = getMipMapCode(input.minFilter);
    sampler.wrapS = getWrapCode(input.wrapS);
    sampler.wrapT = getWrapCode(input.wrapT);
    int samplerIndex = ctx.gltf->samplers.size();
    ctx.gltf->samplers.push_back(sampler);
    tinygltf::Texture texture;
    texture.sampler = samplerIndex;
    texture.source = input.image;
    textureIndex = ctx.gltf->textures.size();
    ctx.gltf->textures.push_back(texture);
    texCoord = input.uvIndex;
    TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                 "glTF::write texture[%d] { source: %d, coord: %d }\n",
                 textureIndex,
                 input.image,
                 texCoord);
}

void
addMaterialExt(ExportGltfContext& ctx,
               tinygltf::Material& gltfMaterial,
               const std::string& extensionName,
               const ExtMap& ext)
{
    if (!ext.empty()) {
        addExtension(ctx, gltfMaterial.extensions, extensionName, ext);
    }
}

void
addFloatValueToExt(ExtMap& ext, const std::string& name, float value)
{
    ext[name] = tinygltf::Value((double)value);
}

bool
addFloatValueToExt(ExtMap& ext,
                   const std::string& name,
                   const VtValue& vtValue,
                   float defaultValue = 0.0f)
{
    if (vtValue.IsHolding<float>()) {
        float value = vtValue.UncheckedGet<float>();
        if (value != defaultValue) {
            addFloatValueToExt(ext, name, value);

            return true;
        }
    }
    return false;
}

void
addXYValueToExt(ExtMap& ext, const std::string& name, const GfVec2f& value)
{
    tinygltf::Value::Array array(2);
    array[0] = tinygltf::Value((double)value[0]);
    array[1] = tinygltf::Value((double)value[1]);
    ext[name] = tinygltf::Value(array);
}

void
addColorValueToExt(ExtMap& ext, const std::string& name, const GfVec3f& value)
{
    tinygltf::Value::Array array(3);
    array[0] = tinygltf::Value((double)value[0]);
    array[1] = tinygltf::Value((double)value[1]);
    array[2] = tinygltf::Value((double)value[2]);
    ext[name] = tinygltf::Value(array);
}

bool
addColorValueToExt(ExtMap& ext,
                   const std::string& name,
                   const VtValue& vtValue,
                   const GfVec3f& defaultValue = GfVec3f(0.0f))
{
    if (vtValue.IsHolding<GfVec3f>()) {
        const GfVec3f& value = vtValue.UncheckedGet<GfVec3f>();
        if (value != defaultValue) {
            addColorValueToExt(ext, name, value);

            return true;
        }
    }
    return false;
}

bool
exportTextureTransform(ExportGltfContext& ctx, const Input& input, ExtMap& extensions)
{
    if (input.image < 0 || input.hasDefaultTransform()) {
        return false;
    }

    // Inverse of importTextureTransform: the glTF transform keeps the UsdTransform2d rotation
    // and scale, and the V flip of the exported mesh moves the translation T to
    // offset = (Tx - sy·sin a, 1 - Ty - sy·cos a).
    const double theta = input.uvRotation * deg2rad;
    const double sx = input.uvScale[0];
    const double sy = input.uvScale[1];
    const double ox = input.uvTranslation[0] - sy * std::sin(theta);
    const double oy = 1.0 - input.uvTranslation[1] - sy * std::cos(theta);
    if (!fitsInFloat(theta) || !fitsInFloat(sx) || !fitsInFloat(sy) || !fitsInFloat(ox) ||
        !fitsInFloat(oy)) {
        TF_WARN("Not exporting a UV transform that can't be represented as a "
                "KHR_texture_transform");
        return false;
    }
    const float rot = static_cast<float>(theta);
    const GfVec2f scale(input.uvScale);
    const GfVec2f trans(static_cast<float>(ox), static_cast<float>(oy));
    const bool hasRot = rot != 0.0f;
    const bool hasScale = sx != 1.0 || sy != 1.0;
    const bool hasTrans = trans[0] != 0.0f || trans[1] != 0.0f;

    if (hasRot || hasScale || hasTrans) {
        ExtMap extMap;
        if (hasRot) {
            addFloatValueToExt(extMap, "rotation", rot);
        }
        if (hasScale) {
            addXYValueToExt(extMap, "scale", scale);
        }
        if (hasTrans) {
            addXYValueToExt(extMap, "offset", trans);
        }
        addExtension(ctx, extensions, "KHR_texture_transform", extMap, true /*= addToRequired*/);
        return true;
    }
    return false;
}

bool
addTextureToExt(ExportGltfContext& ctx,
                InputTranslator& inputTranslator,
                ExtMap& ext,
                const Input& input,
                const std::string& textureName,
                const std::string& factorName,
                float factorDefaultValue)
{
    if (input.image >= 0) {
        Input translatedInput;
        inputTranslator.translateDirect(input, translatedInput);
        int textureIndex = -1;
        int texCoord = -1;
        exportTexture(ctx, translatedInput, textureIndex, texCoord);

        if (textureIndex != -1) {
            std::map<std::string, tinygltf::Value> textureInfo;
            textureInfo["index"] = tinygltf::Value(textureIndex);
            if (texCoord != 0) {
                textureInfo["texCoord"] = tinygltf::Value(texCoord);
            }
            ExtMap textureExtensions;
            if (exportTextureTransform(ctx, input, textureExtensions)) {
                textureInfo["extensions"] = tinygltf::Value(textureExtensions);
            }
            ext[textureName] = tinygltf::Value(textureInfo);
        }

        if (!factorName.empty()) {
            if (input.channel == AdobeTokens->rgb) {
                GfVec3f scale(
                  translatedInput.scale[0], translatedInput.scale[1], translatedInput.scale[2]);
                if (scale != GfVec3f(factorDefaultValue)) {
                    addColorValueToExt(ext, factorName, scale);
                }
            } else {
                int channel = token2Channel(input.channel);
                if (channel != -1) {
                    float scale = translatedInput.scale[channel];
                    if (scale != factorDefaultValue) {
                        addFloatValueToExt(ext, factorName, scale);
                    }
                }
            }
        }

        return true;
    } else if (!input.value.IsEmpty() && !factorName.empty()) {
        if (input.value.IsHolding<float>()) {
            return addFloatValueToExt(ext, factorName, input.value, factorDefaultValue);
        }
        if (input.value.IsHolding<GfVec3f>()) {
            return addColorValueToExt(ext, factorName, input.value, GfVec3f(factorDefaultValue));
        }
        TF_WARN("Input for %s did not contain float or GfVec3f", factorName.c_str());
    }

    return false;
}

static bool
repackScalarTextureToRed(InputTranslator& inputTranslator, Input& input)
{
    if (input.image < 0 || input.channel == AdobeTokens->r) {
        return true;
    }
    const int channel = token2Channel(input.channel);
    auto [valid, image] = inputTranslator.getDecodedImage(input.image);
    Image red;
    if (!valid || !imageExtractChannel(image, channel, 1.0f, 0.0f, red)) {
        TF_WARN("Failed to extract image %d channel %d for glTF export", input.image, channel);
        return false;
    }
    const std::string name =
      "scalarRed-" + std::to_string(input.image) + "-" + std::to_string(channel);
    input.image =
      inputTranslator.addImage(std::move(red), name, name + ".png", ImageFormatPng, true);
    input.scale = GfVec4f(input.scale[channel]);
    input.bias = GfVec4f(input.bias[channel]);
    input.channel = AdobeTokens->r;
    input.colorspace = AdobeTokens->raw;
    return true;
}

bool
getBoolInputValue(const Input& input, bool defaultValue = false)
{
    if (input.value.IsHolding<bool>()) {
        return input.value.UncheckedGet<bool>();
    }
    if (input.value.IsHolding<int>()) {
        return input.value.UncheckedGet<int>() != 0;
    }
    if (input.value.IsHolding<float>()) {
        return input.value.UncheckedGet<float>() != 0.0f;
    }
    return defaultValue;
}

float
getFloatInputValue(const Input& input, float defaultValue = 0.0f)
{
    if (input.value.IsHolding<float>()) {
        const float value = input.value.UncheckedGet<float>();
        return input.scale[0] * value + input.bias[0];
    }
    if (input.value.IsHolding<int>()) {
        const float value = static_cast<float>(input.value.UncheckedGet<int>());
        return input.scale[0] * value + input.bias[0];
    }
    return defaultValue;
}

bool
isEnabledInput(const Input& input)
{
    return !input.isEmpty() && !input.isZeroInput();
}

Input
scaleFloatInput(const Input& input, float factor)
{
    Input scaled = input;
    scaled.scale *= factor;
    scaled.bias *= factor;
    return scaled;
}

struct VolumeMedium
{
    GfVec3f extinctionCoefficient = GfVec3f(0.0f);
    GfVec3f multiscatterAlbedo = GfVec3f(0.0f);
    float anisotropy = 0.0f;
    float attenuationDistance = 0.0f;
};

float
getBlendWeight(const Input& input)
{
    if (input.image >= 0) {
        return 1.0f;
    }

    float value = 0.0f;
    return getInputValue(input, &value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
}

GfVec3f
clampColor01(const GfVec3f& value)
{
    return GfVec3f(std::clamp(value[0], 0.0f, 1.0f),
                   std::clamp(value[1], 0.0f, 1.0f),
                   std::clamp(value[2], 0.0f, 1.0f));
}

bool
resolveTransmissionVolumeMedium(const OpenPbrMaterial& m, VolumeMedium* medium)
{
    float transmissionDepth = 0.0f;
    if (!getInputValue(m.transmission_depth, &transmissionDepth) || transmissionDepth <= 0.0f) {
        return false;
    }

    GfVec3f transmissionColor(1.0f);
    if (!m.transmission_color.isEmpty() &&
        !getInputValue(m.transmission_color, &transmissionColor)) {
        return false;
    }

    GfVec3f singleScatterAlbedo(0.0f);
    if (!m.transmission_scatter.isEmpty() && m.transmission_scatter.image < 0 &&
        !getInputValue(m.transmission_scatter, &singleScatterAlbedo)) {
        return false;
    }

    float anisotropy = 0.0f;
    if (!m.transmission_scatter_anisotropy.isEmpty() &&
        !getInputValue(m.transmission_scatter_anisotropy, &anisotropy)) {
        return false;
    }
    anisotropy = std::clamp(anisotropy, -1.0f, 1.0f);

    transmissionColor = GfVec3f(std::clamp(transmissionColor[0], kClampEpsilon, 1.0f),
                                std::clamp(transmissionColor[1], kClampEpsilon, 1.0f),
                                std::clamp(transmissionColor[2], kClampEpsilon, 1.0f));
    singleScatterAlbedo = clampColor01(singleScatterAlbedo);

    medium->extinctionCoefficient = GfVec3f(-std::log(transmissionColor[0]) / transmissionDepth,
                                            -std::log(transmissionColor[1]) / transmissionDepth,
                                            -std::log(transmissionColor[2]) / transmissionDepth);
    medium->multiscatterAlbedo = singleScatterToMultiscatter(singleScatterAlbedo, anisotropy);
    medium->anisotropy = anisotropy;
    medium->attenuationDistance = transmissionDepth;
    return true;
}

bool
resolveSubsurfaceVolumeMedium(const OpenPbrMaterial& m, VolumeMedium* medium)
{
    float subsurfaceRadius = 0.0f;
    if (!getInputValue(m.subsurface_radius, &subsurfaceRadius) || subsurfaceRadius <= 0.0f) {
        return false;
    }

    GfVec3f subsurfaceRadiusScale(1.0f);
    if (!m.subsurface_radius_scale.isEmpty() &&
        !getInputValue(m.subsurface_radius_scale, &subsurfaceRadiusScale)) {
        return false;
    }

    GfVec3f multiscatterAlbedo(0.0f);
    if (!m.subsurface_color.isEmpty() && m.subsurface_color.image < 0 &&
        !getInputValue(m.subsurface_color, &multiscatterAlbedo)) {
        return false;
    }

    float anisotropy = 0.0f;
    if (!m.subsurface_scatter_anisotropy.isEmpty() &&
        !getInputValue(m.subsurface_scatter_anisotropy, &anisotropy)) {
        return false;
    }

    const GfVec3f mfp = GfCompMult(GfVec3f(subsurfaceRadius),
                                   GfVec3f(std::max(subsurfaceRadiusScale[0], kClampEpsilon),
                                           std::max(subsurfaceRadiusScale[1], kClampEpsilon),
                                           std::max(subsurfaceRadiusScale[2], kClampEpsilon)));

    medium->extinctionCoefficient = GfVec3f(1.0f / std::max(mfp[0], kClampEpsilon),
                                            1.0f / std::max(mfp[1], kClampEpsilon),
                                            1.0f / std::max(mfp[2], kClampEpsilon));
    medium->multiscatterAlbedo = clampColor01(multiscatterAlbedo);
    medium->anisotropy = std::clamp(anisotropy, -1.0f, 1.0f);
    return true;
}

bool
resolveVolumeMedium(const OpenPbrMaterial& m, VolumeMedium* medium)
{
    // TODO this calculation should be done at a per-texel level if textures exist
    const float transmissionWeight = getBlendWeight(m.transmission_weight);
    const float subsurfaceWeight = getBlendWeight(m.subsurface_weight);

    VolumeMedium transmissionMedium;
    const bool hasTransmissionMedium =
      transmissionWeight > 0.0f && resolveTransmissionVolumeMedium(m, &transmissionMedium);

    VolumeMedium subsurfaceMedium;
    const bool hasSubsurfaceMedium =
      subsurfaceWeight > 0.0f && resolveSubsurfaceVolumeMedium(m, &subsurfaceMedium);

    float transmissionContribution = hasTransmissionMedium ? transmissionWeight : 0.0f;
    float subsurfaceContribution =
      hasSubsurfaceMedium ? subsurfaceWeight * (1.0f - transmissionContribution) : 0.0f;

    if (transmissionContribution <= 0.0f && subsurfaceContribution <= 0.0f) {
        return false;
    }

    if (subsurfaceContribution <= 0.0f) {
        *medium = transmissionMedium;
        return true;
    }

    if (transmissionContribution <= 0.0f) {
        *medium = subsurfaceMedium;
        return true;
    }

    const float total = transmissionContribution + subsurfaceContribution;
    const float transmissionMix = transmissionContribution / total;
    const float subsurfaceMix = subsurfaceContribution / total;
    medium->extinctionCoefficient = transmissionMix * transmissionMedium.extinctionCoefficient +
                                    subsurfaceMix * subsurfaceMedium.extinctionCoefficient;
    medium->multiscatterAlbedo =
      clampColor01(transmissionMix * transmissionMedium.multiscatterAlbedo +
                   subsurfaceMix * subsurfaceMedium.multiscatterAlbedo);
    medium->anisotropy = std::clamp(transmissionMix * transmissionMedium.anisotropy +
                                      subsurfaceMix * subsurfaceMedium.anisotropy,
                                    -0.9999f,
                                    0.9999f);
    return true;
}

bool
resolveAttenuationFromMedium(const VolumeMedium& medium,
                             float* attenuationDistance,
                             GfVec3f* attenuationColor)
{
    const GfVec3f& extinction = medium.extinctionCoefficient;
    if (medium.attenuationDistance > 0.0f) {
        // Preserve the transmission slab's color/depth parametrization: OpenPBR 1.1 scatter
        // is scaled by -log(color), so normalizing the depth also changes the scatter input.
        *attenuationDistance = medium.attenuationDistance;
    } else {
        if (extinction[0] <= 0.0f && extinction[1] <= 0.0f && extinction[2] <= 0.0f) {
            return false;
        }
        const GfVec3f mfp(1.0f / std::max(extinction[0], kClampEpsilon),
                          1.0f / std::max(extinction[1], kClampEpsilon),
                          1.0f / std::max(extinction[2], kClampEpsilon));
        *attenuationDistance = std::max(mfp[0], std::max(mfp[1], mfp[2]));
    }
    *attenuationColor = clampColor01(GfVec3f(std::exp(-extinction[0] * (*attenuationDistance)),
                                             std::exp(-extinction[1] * (*attenuationDistance)),
                                             std::exp(-extinction[2] * (*attenuationDistance))));
    return true;
}

bool
exportUnlitExtension(ExportGltfContext& ctx,
                     InputTranslator& inputTranslator,
                     const Material& m,
                     tinygltf::Material& gm)
{
    ExtMap ext;
    if (m.isUnlit) {
        addMaterialExt(ctx, gm, "KHR_materials_unlit", ext);
        return true;
    }
    return false;
}

bool
exportUnlitExtension(ExportGltfContext& ctx,
                     InputTranslator& inputTranslator,
                     const OpenPbrMaterial& m,
                     tinygltf::Material& gm)
{
    ExtMap ext;
    if (m.isUnlit) {
        addMaterialExt(ctx, gm, "KHR_materials_unlit", ext);
        return true;
    }
    return false;
}

bool
exportClearcoatExtension(ExportGltfContext& ctx,
                         InputTranslator& inputTranslator,
                         const Material& m,
                         tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.clearcoat, "clearcoatTexture", "clearcoatFactor") |
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.clearcoatRoughness,
                        "clearcoatRoughnessTexture",
                        "clearcoatRoughnessFactor") |
        addTextureToExt(ctx, inputTranslator, ext, m.clearcoatNormal, "clearcoatNormalTexture")) {
        addMaterialExt(ctx, gm, "KHR_materials_clearcoat", ext);
        return true;
    }

    return false;
}

bool
exportClearcoatExtension(ExportGltfContext& ctx,
                         InputTranslator& inputTranslator,
                         const OpenPbrMaterial& m,
                         tinygltf::Material& gm)
{
    Input coatWeight = m.coat_weight;
    if (!repackScalarTextureToRed(inputTranslator, coatWeight)) {
        return false;
    }
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, coatWeight, "clearcoatTexture", "clearcoatFactor") |
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.coat_roughness,
                        "clearcoatRoughnessTexture",
                        "clearcoatRoughnessFactor") |
        addTextureToExt(
          ctx, inputTranslator, ext, m.geometry_coat_normal, "clearcoatNormalTexture")) {
        addMaterialExt(ctx, gm, "KHR_materials_clearcoat", ext);
        return true;
    }

    return false;
}

bool
exportCoatExtension(ExportGltfContext& ctx,
                    InputTranslator& inputTranslator,
                    const Material& m,
                    tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(ctx, inputTranslator, ext, m.clearcoat, "coatTexture", "coatFactor")) {
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.clearcoatRoughness,
                        "coatRoughnessTexture",
                        "coatRoughnessFactor");
        addTextureToExt(ctx, inputTranslator, ext, m.clearcoatNormal, "coatNormalTexture");
        addTextureToExt(
          ctx, inputTranslator, ext, m.clearcoatColor, "coatColorTexture", "coatColorFactor");
        addFloatValueToExt(ext, "coatIor", m.clearcoatIor.value, 1.5f);
        addMaterialExt(ctx, gm, "KHR_materials_coat", ext);
        return true;
    }

    return false;
}

bool
exportCoatExtension(ExportGltfContext& ctx,
                    InputTranslator& inputTranslator,
                    const OpenPbrMaterial& m,
                    tinygltf::Material& gm)
{
    Input coatWeight = m.coat_weight;
    if (!repackScalarTextureToRed(inputTranslator, coatWeight)) {
        return false;
    }
    ExtMap ext;
    if (!addTextureToExt(ctx, inputTranslator, ext, coatWeight, "coatTexture", "coatFactor")) {
        return false;
    }
    bool hasAdvancedCoatData = false;

    hasAdvancedCoatData |= addTextureToExt(
      ctx, inputTranslator, ext, m.coat_color, "coatColorTexture", "coatColorFactor", 1.0f);
    hasAdvancedCoatData |= addTextureToExt(ctx,
                                           inputTranslator,
                                           ext,
                                           m.coat_roughness_anisotropy,
                                           "coatAnisotropyTexture",
                                           "coatAnisotropyStrength",
                                           0.0f);

    // The coat IOR and darkening default values in OpenPBR are different than the defaults in the
    // simple glTF clearcoat extension, so we need to check if the values are different than the
    // defaults before deciding whether to add the advanced coat extension or not.
    if (m.coat_ior.value.IsHolding<float>()) {
        float value = m.coat_ior.value.UncheckedGet<float>();
        hasAdvancedCoatData |= value != 1.5f; // clearcoat default is 1.5 but coat default is 1.6
        addFloatValueToExt(ext, "coatIor", m.coat_ior.value, 1.6f);
    } else {
        hasAdvancedCoatData = true;
    }

    if (m.coat_darkening.value.IsHolding<float>()) {
        float value = m.coat_darkening.value.UncheckedGet<float>();
        hasAdvancedCoatData |= value != 0.0f; // clearcoat default is 0.0 but coat default is 1.0
        addFloatValueToExt(ext, "coatDarkeningFactor", m.coat_darkening.value, 1.0f);
    } else {
        hasAdvancedCoatData = true;
    }

    // If we don't actually have any data that requires the advanced coat extension,
    // then we can just export the simple clearcoat extension which has better compatibility
    // with existing glTF viewers.
    if (hasAdvancedCoatData) {
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.coat_roughness,
                        "coatRoughnessTexture",
                        "coatRoughnessFactor");
        addTextureToExt(ctx, inputTranslator, ext, m.geometry_coat_normal, "coatNormalTexture");
        addMaterialExt(ctx, gm, "KHR_materials_coat", ext);
        return true;
    }

    return false;
}

bool
exportEmissiveStrengthExtension(ExportGltfContext& ctx,
                                InputTranslator& inputTranslator,
                                float emissiveStrength,
                                tinygltf::Material& gm)
{
    if (emissiveStrength == 1.0f) {
        return false;
    }
    ExtMap ext;
    addFloatValueToExt(ext, "emissiveStrength", emissiveStrength);
    addMaterialExt(ctx, gm, "KHR_materials_emissive_strength", ext);
    return true;
}

bool
exportIorExtension(ExportGltfContext& ctx,
                   InputTranslator& inputTranslator,
                   const Material& m,
                   tinygltf::Material& gm)
{
    ExtMap ext;
    if (addFloatValueToExt(ext, "ior", m.ior.value, 1.5f)) {
        addMaterialExt(ctx, gm, "KHR_materials_ior", ext);
        return true;
    }
    return false;
}

bool
exportIorExtension(ExportGltfContext& ctx,
                   InputTranslator& inputTranslator,
                   const OpenPbrMaterial& m,
                   tinygltf::Material& gm)
{
    ExtMap ext;
    if (addFloatValueToExt(ext, "ior", m.specular_ior.value, 1.5f)) {
        addMaterialExt(ctx, gm, "KHR_materials_ior", ext);
        return true;
    }
    return false;
}

bool
exportSheenExtension(ExportGltfContext& ctx,
                     InputTranslator& inputTranslator,
                     const Material& m,
                     tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.sheenColor, "sheenColorTexture", "sheenColorFactor") |
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.sheenRoughness,
                        "sheenRoughnessTexture",
                        "sheenRoughnessFactor")) {
        addMaterialExt(ctx, gm, "KHR_materials_sheen", ext);
        return true;
    }

    return false;
}

bool
exportSheenExtension(ExportGltfContext& ctx,
                     InputTranslator& inputTranslator,
                     const OpenPbrMaterial& m,
                     tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.fuzz_color, "sheenColorTexture", "sheenColorFactor") |
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.fuzz_roughness,
                        "sheenRoughnessTexture",
                        "sheenRoughnessFactor")) {
        addMaterialExt(ctx, gm, "KHR_materials_sheen", ext);
        return true;
    }

    return false;
}

bool
exportDiffuseRoughnessExtension(ExportGltfContext& ctx,
                                InputTranslator& inputTranslator,
                                const OpenPbrMaterial& m,
                                tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.base_diffuse_roughness,
                        "diffuseRoughnessTexture",
                        "diffuseRoughnessFactor",
                        0.0f)) {
        addMaterialExt(ctx, gm, "KHR_materials_diffuse_roughness", ext);
        return true;
    }

    return false;
}

bool
exportFuzzExtension(ExportGltfContext& ctx,
                    InputTranslator& inputTranslator,
                    const OpenPbrMaterial& m,
                    tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.fuzz_weight, "fuzzTexture", "fuzzFactor", 0.0f)) {
        addTextureToExt(
          ctx, inputTranslator, ext, m.fuzz_color, "fuzzColorTexture", "fuzzColorFactor", 1.0f);
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.fuzz_roughness,
                        "fuzzRoughnessTexture",
                        "fuzzRoughnessFactor",
                        0.5f);
        addMaterialExt(ctx, gm, "KHR_materials_fuzz", ext);
        return true;
    }

    return false;
}

bool
exportIridescenceExtension(ExportGltfContext& ctx,
                           InputTranslator& inputTranslator,
                           const OpenPbrMaterial& m,
                           tinygltf::Material& gm)
{
    ExtMap ext;
    const Input thicknessInNanometers = scaleFloatInput(m.thin_film_thickness, 1000.0f);
    if (addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.thin_film_weight,
                        "iridescenceTexture",
                        "iridescenceFactor",
                        0.0f)) {
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        thicknessInNanometers,
                        "iridescenceThicknessTexture",
                        "iridescenceThicknessMaximum",
                        400.0f);
        addFloatValueToExt(ext, "iridescenceIor", m.thin_film_ior.value, 1.3f);
        addMaterialExt(ctx, gm, "KHR_materials_iridescence", ext);
        return true;
    }

    return false;
}

bool
exportScatterColorStrength(ExportGltfContext& ctx,
                           InputTranslator& inputTranslator,
                           const Input& color,
                           const Input& strength,
                           ExtMap& ext)
{
    const Input colorInput = color.isEmpty() ? Input{ VtValue(GfVec3f(1.0f)) } : color;
    if (colorInput.image < 0 && strength.image < 0) {
        return addTextureToExt(ctx,
                               inputTranslator,
                               ext,
                               colorInput,
                               "multiscatterColorTexture",
                               "multiscatterColorFactor",
                               1.0f) |
               addTextureToExt(ctx,
                               inputTranslator,
                               ext,
                               strength,
                               "scatterStrengthTexture",
                               "scatterStrengthFactor",
                               0.0f);
    }
    Input packed;
    if (!inputTranslator.translateColorAlpha(
          "scatterColorStrength", colorInput, strength, packed, true)) {
        TF_WARN("Failed to pack multiscatter color and strength");
        return false;
    }
    packed.channel = AdobeTokens->rgb;
    addTextureToExt(ctx,
                    inputTranslator,
                    ext,
                    packed,
                    "multiscatterColorTexture",
                    "multiscatterColorFactor",
                    1.0f);
    const auto texture = ext.find("multiscatterColorTexture");
    if (texture == ext.end()) {
        TF_WARN("Failed to export packed multiscatter texture");
        return false;
    }
    ext["scatterStrengthTexture"] = texture->second;
    addFloatValueToExt(ext, "scatterStrengthFactor", packed.scale[3]);
    return true;
}

// Thin-walled KHR_materials_scatter export.
//
// glTF has a single diffuse-scatter lobe (scatterStrengthFactor/Texture, blended against the
// combined transmission from KHR_materials_transmission), but OpenPBR keeps specular transmission
// (transmission_weight) and diffuse subsurface scattering (subsurface_weight) as separate lobes.
// scatterStrength is authored as 1 - transmissionFraction, i.e. the fraction of the combined
// transmission that is NOT attributable to the specular lobe. multiscatterColor and
// scatterAnisotropy come directly from the subsurface slab, since the specular transmission lobe
// itself carries no scattering color/anisotropy in the thin-walled case.
bool
exportThinWalledScatter(ExportGltfContext& ctx,
                        InputTranslator& inputTranslator,
                        const OpenPbrMaterial& m,
                        ExtMap& ext)
{
    Input transmissionFraction;
    if (!inputTranslator.translateTransmissionFraction("scatterTransmissionFraction",
                                                       m.transmission_weight,
                                                       m.subsurface_weight,
                                                       transmissionFraction)) {
        return false;
    }

    Input scatterStrength;
    if (!inputTranslator.translateAffine(
          "scatterStrength", transmissionFraction, -1.0f, 1.0f, scatterStrength, true)) {
        TF_WARN("Failed to compute scatter strength for material '%s'", m.displayName.c_str());
        return false;
    }

    bool hasData =
      exportScatterColorStrength(ctx, inputTranslator, m.subsurface_color, scatterStrength, ext);

    float anisotropy = 0.0f;
    if (getInputValue(m.subsurface_scatter_anisotropy, &anisotropy) && anisotropy != 0.0f) {
        addFloatValueToExt(ext, "scatterAnisotropy", anisotropy);
        hasData = true;
    }

    return hasData;
}

// Volumetric KHR_materials_scatter export.
//
// transmission_scatter stores the single-scatter albedo pre-multiplied by extinctionTimesDepth
// (= -log(transmission_color); see the OpenPBR-1.1-compat note in gltfImport.cpp), so the albedo
// must be recovered before converting it to a multiscatter color. The transmission and subsurface
// slabs are then blended into a single multiscatterColor using the same transmission fraction as
// the thin-walled case, since glTF has no separate slab concept.
bool
computeTransmissionMultiscatterColor(InputTranslator& inputTranslator,
                                     const OpenPbrMaterial& m,
                                     Input& out)
{
    GfVec3f transmissionColor(1.0f);
    if (!m.transmission_color.isEmpty() &&
        !getInputValue(m.transmission_color, &transmissionColor)) {
        return false;
    }
    transmissionColor = GfVec3f(std::clamp(transmissionColor[0], kClampEpsilon, 1.0f),
                                std::clamp(transmissionColor[1], kClampEpsilon, 1.0f),
                                std::clamp(transmissionColor[2], kClampEpsilon, 1.0f));
    const GfVec3f extinctionTimesDepth(-std::log(transmissionColor[0]),
                                       -std::log(transmissionColor[1]),
                                       -std::log(transmissionColor[2]));

    // Only the .scale/.bias metadata is rescaled here, so this works for both constant and
    // textured transmission_scatter inputs without decoding any pixels.
    Input singleScatterAlbedo = m.transmission_scatter;
    for (int c = 0; c < 3; ++c) {
        const float denom = std::max(extinctionTimesDepth[c], kClampEpsilon);
        singleScatterAlbedo.scale[c] /= denom;
        singleScatterAlbedo.bias[c] /= denom;
    }

    float anisotropy = 0.0f;
    getInputValue(m.transmission_scatter_anisotropy, &anisotropy);
    return inputTranslator.translateSingleScatterToMultiscatter("scatterTransmissionMultiscatter",
                                                                singleScatterAlbedo,
                                                                anisotropy,
                                                                out,
                                                                /*intermediate=*/true);
}

bool
exportVolumetricScatter(ExportGltfContext& ctx,
                        InputTranslator& inputTranslator,
                        const OpenPbrMaterial& m,
                        ExtMap& ext)
{
    Input transmissionFraction;
    if (!inputTranslator.translateTransmissionFraction("scatterTransmissionFraction",
                                                       m.transmission_weight,
                                                       m.subsurface_weight,
                                                       transmissionFraction)) {
        return false;
    }

    const bool hasTransmissionScatter =
      isEnabledInput(m.transmission_weight) && isEnabledInput(m.transmission_scatter);
    const bool hasSubsurfaceScatter =
      isEnabledInput(m.subsurface_weight) && !m.subsurface_color.isEmpty();

    if (!hasTransmissionScatter && !hasSubsurfaceScatter) {
        return false;
    }
    Input transmissionMultiscatter{ VtValue(GfVec3f(0.0f)) };
    if (hasTransmissionScatter &&
        !computeTransmissionMultiscatterColor(inputTranslator, m, transmissionMultiscatter)) {
        TF_WARN("Failed to convert scatter color for material '%s'", m.displayName.c_str());
        return false;
    }
    const Input subsurfaceColor =
      hasSubsurfaceScatter ? m.subsurface_color : Input{ VtValue(GfVec3f(0.0f)) };
    Input multiscatterColor;
    float fraction = 0.0f;
    const bool constantFraction =
      transmissionFraction.image < 0 && getInputValue(transmissionFraction, &fraction);
    if (constantFraction && fraction == 0.0f) {
        multiscatterColor = subsurfaceColor;
    } else if (constantFraction && fraction == 1.0f) {
        multiscatterColor = transmissionMultiscatter;
    } else if (!inputTranslator.translateLerp("scatterMultiscatterColor",
                                              subsurfaceColor,
                                              transmissionMultiscatter,
                                              transmissionFraction,
                                              multiscatterColor,
                                              true,
                                              true)) {
        TF_WARN("Failed to blend scatter colors for material '%s'", m.displayName.c_str());
        return false;
    }
    // Strength is baked into the multiscatter color on import. Export the equivalent
    // representation with unit strength; omitting it would disable scattering.
    if (!exportScatterColorStrength(
          ctx, inputTranslator, multiscatterColor, Input{ VtValue(1.0f) }, ext)) {
        return false;
    }

    VolumeMedium medium;
    if (resolveVolumeMedium(m, &medium) && medium.anisotropy != 0.0f) {
        addFloatValueToExt(ext, "scatterAnisotropy", medium.anisotropy);
    }

    return true;
}

bool
exportScatterExtension(ExportGltfContext& ctx,
                       InputTranslator& inputTranslator,
                       const OpenPbrMaterial& m,
                       tinygltf::Material& gm,
                       bool thinWalled)
{
    ExtMap ext;
    const bool hasData = thinWalled ? exportThinWalledScatter(ctx, inputTranslator, m, ext)
                                    : exportVolumetricScatter(ctx, inputTranslator, m, ext);
    if (hasData) {
        addMaterialExt(ctx, gm, "KHR_materials_scatter", ext);
        return true;
    }

    return false;
}

bool
exportDispersionExtension(ExportGltfContext& ctx,
                          InputTranslator& inputTranslator,
                          const OpenPbrMaterial& m,
                          tinygltf::Material& gm)
{
    if (!isEnabledInput(m.transmission_weight)) {
        return false;
    }

    ExtMap ext;
    constexpr float kDefaultAbbeNumber = 20.0f;
    const float dispersionScale = getFloatInputValue(m.transmission_dispersion_scale);
    const float abbeNumber =
      getFloatInputValue(m.transmission_dispersion_abbe_number, kDefaultAbbeNumber);
    if (dispersionScale != 0.0f && abbeNumber > 0.0f) {
        addFloatValueToExt(ext, "dispersion", dispersionScale * (kDefaultAbbeNumber / abbeNumber));
        addMaterialExt(ctx, gm, "KHR_materials_dispersion", ext);
        return true;
    }

    return false;
}

bool
exportSpecularExtension(ExportGltfContext& ctx,
                        InputTranslator& inputTranslator,
                        const Material& m,
                        tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.specularLevel, "specularTexture", "specularFactor", 1.0f) |
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.specularColor,
                        "specularColorTexture",
                        "specularColorFactor",
                        1.0f)) {
        // We will always add the EXT_materials_specular_edge_color sub-extension to tell
        // glTF loaders that this material can be interpreted using the ASM/OpenPBR specular model.
        std::map<std::string, tinygltf::Value> extensions;
        std::map<std::string, tinygltf::Value> extObj;
        // Empty objects seem to be serialized as null in glTF, so we need to add a dummy value for
        // now.
        extObj["specularEdgeColorEnabled"] = tinygltf::Value(true);
        addExtension(ctx, extensions, "EXT_materials_specular_edge_color", extObj, false);
        ext["extensions"] = tinygltf::Value(extensions);
        addMaterialExt(ctx, gm, "KHR_materials_specular", ext);
        return true;
    }

    return false;
}

bool
exportSpecularExtension(ExportGltfContext& ctx,
                        InputTranslator& inputTranslator,
                        const OpenPbrMaterial& m,
                        tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.specular_weight, "specularTexture", "specularFactor", 1.0f) |
        addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.specular_color,
                        "specularColorTexture",
                        "specularColorFactor",
                        1.0f)) {
        // We will always add the EXT_materials_specular_edge_color sub-extension to tell
        // glTF loaders that this material can be interpreted using the ASM/OpenPBR specular model.
        std::map<std::string, tinygltf::Value> extensions;
        std::map<std::string, tinygltf::Value> extObj;
        // Empty objects seem to be serialized as null in glTF, so we need to add a dummy value for
        // now.
        extObj["specularEdgeColorEnabled"] = tinygltf::Value(true);
        addExtension(ctx, extensions, "EXT_materials_specular_edge_color", extObj, false);
        ext["extensions"] = tinygltf::Value(extensions);
        addMaterialExt(ctx, gm, "KHR_materials_specular", ext);
        return true;
    }

    return false;
}

bool
exportTransmissionExtension(ExportGltfContext& ctx,
                            InputTranslator& inputTranslator,
                            const Material& m,
                            tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.transmission, "transmissionTexture", "transmissionFactor")) {
        // If no transmission factor was associated with the input, we author a factor of 1.0 to
        // enable the extension
        if (!ext.count("transmissionFactor")) {
            addFloatValueToExt(ext, "transmissionFactor", 1.0f);
        }
        addMaterialExt(ctx, gm, "KHR_materials_transmission", ext);
        return true;
    }

    return false;
}

// glTF has a single transmission lobe, but OpenPBR models specular transmission
// (transmission_weight) and diffuse transmission through subsurface scattering (subsurface_weight)
// separately. Combine them via a probabilistic OR (a photon gets through if either the specular
// or the diffuse-scattered path lets it through):
//   combined = lerp(subsurface_weight, 1, transmission_weight)
//            = subsurface_weight + transmission_weight * (1 - subsurface_weight)
bool
computeCombinedTransmissionWeight(InputTranslator& inputTranslator,
                                  const OpenPbrMaterial& m,
                                  Input& out)
{
    if (m.subsurface_weight.isEmpty()) {
        out = m.transmission_weight;
        return !out.isEmpty();
    }
    if (m.transmission_weight.isEmpty()) {
        out = m.subsurface_weight;
        return !out.isEmpty();
    }

    Input one;
    one.value = 1.0f;
    if (!inputTranslator.translateLerp("transmissionCombined",
                                       m.subsurface_weight,
                                       one,
                                       m.transmission_weight,
                                       out,
                                       /*intermediate=*/true,
                                       /*linearize=*/false)) {
        out = m.transmission_weight;
    }
    return !out.isEmpty();
}

bool
exportTransmissionExtension(ExportGltfContext& ctx,
                            InputTranslator& inputTranslator,
                            const OpenPbrMaterial& m,
                            tinygltf::Material& gm)
{
    Input combinedTransmission;
    if (!computeCombinedTransmissionWeight(inputTranslator, m, combinedTransmission)) {
        return false;
    }

    if (!repackScalarTextureToRed(inputTranslator, combinedTransmission)) {
        return false;
    }

    ExtMap ext;
    if (addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        combinedTransmission,
                        "transmissionTexture",
                        "transmissionFactor")) {
        // If no transmission factor was associated with the input, we author a factor of 1.0 to
        // enable the extension
        if (!ext.count("transmissionFactor")) {
            addFloatValueToExt(ext, "transmissionFactor", 1.0f);
        }
        addMaterialExt(ctx, gm, "KHR_materials_transmission", ext);

        return true;
    }

    return false;
}

bool
exportVolumeExtension(ExportGltfContext& ctx,
                      InputTranslator& inputTranslator,
                      const Material& m,
                      tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.volumeThickness, "thicknessTexture", "thicknessFactor") |
        addFloatValueToExt(ext, "attenuationDistance", m.absorptionDistance.value) |
        addColorValueToExt(ext, "attenuationColor", m.absorptionColor.value, GfVec3f(1.0f))) {
        addMaterialExt(ctx, gm, "KHR_materials_volume", ext);
        return true;
    }

    return false;
}

bool
exportVolumeExtension(ExportGltfContext& ctx,
                      InputTranslator& inputTranslator,
                      const OpenPbrMaterial& m,
                      tinygltf::Material& gm)
{
    ExtMap ext;
    bool hasData = false;
    hasData |= addTextureToExt(
      ctx, inputTranslator, ext, m.volumeThickness, "thicknessTexture", "thicknessFactor");

    VolumeMedium medium;
    float attenuationDistance = 0.0f;
    GfVec3f attenuationColor(1.0f);
    if (resolveVolumeMedium(m, &medium) &&
        resolveAttenuationFromMedium(medium, &attenuationDistance, &attenuationColor)) {
        addFloatValueToExt(ext, "attenuationDistance", attenuationDistance);
        addColorValueToExt(ext, "attenuationColor", attenuationColor);
        hasData = true;
    }

    if (hasData) {
        addMaterialExt(ctx, gm, "KHR_materials_volume", ext);
        return true;
    }

    return false;
}

bool
exportAdobeClearcoatSpecularExtension(ExportGltfContext& ctx,
                                      InputTranslator& inputTranslator,
                                      const Material& m,
                                      tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.clearcoatSpecular,
                        "clearcoatSpecularTexture",
                        "clearcoatSpecularFactor",
                        1.0f) |
        addFloatValueToExt(ext, "clearcoatIor", m.clearcoatIor.value, 1.5f)) {
        addMaterialExt(ctx, gm, "ADOBE_materials_clearcoat_specular", ext);
        return true;
    }

    return false;
}

bool
exportAdobeClearcoatSpecularExtension(ExportGltfContext& ctx,
                                      InputTranslator& inputTranslator,
                                      const OpenPbrMaterial& m,
                                      tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.coatSpecularLevel,
                        "clearcoatSpecularTexture",
                        "clearcoatSpecularFactor",
                        1.0f) |
        addFloatValueToExt(ext, "clearcoatIor", m.coat_ior.value, 1.5f)) {
        addMaterialExt(ctx, gm, "ADOBE_materials_clearcoat_specular", ext);
        return true;
    }

    return false;
}

bool
exportAdobeClearcoatColorExtension(ExportGltfContext& ctx,
                                   InputTranslator& inputTranslator,
                                   const Material& m,
                                   tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(ctx,
                        inputTranslator,
                        ext,
                        m.clearcoatColor,
                        "clearcoatTintTexture",
                        "clearcoatTintFactor")) {
        addMaterialExt(ctx, gm, "ADOBE_materials_clearcoat_tint", ext);
        return true;
    }

    return false;
}

bool
exportAdobeClearcoatColorExtension(ExportGltfContext& ctx,
                                   InputTranslator& inputTranslator,
                                   const OpenPbrMaterial& m,
                                   tinygltf::Material& gm)
{
    ExtMap ext;
    if (addTextureToExt(
          ctx, inputTranslator, ext, m.coat_color, "clearcoatTintTexture", "clearcoatTintFactor")) {
        addMaterialExt(ctx, gm, "ADOBE_materials_clearcoat_tint", ext);
        return true;
    }

    return false;
}

bool
isSupportedGLTFImageFormat(const adobe::usd::ImageFormat format)
{
    switch (format) {
        case ImageFormatPng:
        case ImageFormatJpg:
        case ImageFormatBmp:
        case ImageFormatWebp:
            return true;
        default:
            return false;
    }
}

static bool
matchesTintInput(const Input& a, const Input& b)
{
    return a.value == b.value && a.image == b.image && a.uvIndex == b.uvIndex &&
           a.channel == b.channel && a.wrapS == b.wrapS && a.wrapT == b.wrapT &&
           a.minFilter == b.minFilter && a.magFilter == b.magFilter &&
           a.colorspace == b.colorspace && a.scale == b.scale && a.bias == b.bias &&
           a.uvRotation == b.uvRotation && a.uvScale == b.uvScale &&
           a.uvTranslation == b.uvTranslation;
}

static bool
canRestoreTransmissionTint(const OpenPbrMaterial& m)
{
    // The marker alone is not enough: edits to any generated coat property must survive export.
    return m.clearcoatModelsTransmissionTint && !getBoolInputValue(m.geometry_thin_walled, false) &&
           getFloatInputValue(m.transmission_depth, 0.0f) > 0.0f && m.base_weight.image < 0 &&
           getFloatInputValue(m.base_weight, 1.0f) == 1.0f && m.subsurface_weight.image < 0 &&
           getFloatInputValue(m.subsurface_weight, 0.0f) == 0.0f &&
           matchesTintInput(m.coat_color, m.base_color) &&
           matchesTintInput(m.coat_weight, m.transmission_weight) &&
           matchesTintInput(m.coat_roughness, m.specular_roughness) &&
           matchesTintInput(m.coat_roughness_anisotropy, m.specular_roughness_anisotropy) &&
           matchesTintInput(m.coat_ior, m.specular_ior) &&
           matchesTintInput(m.geometry_coat_normal, m.geometry_normal) &&
           matchesTintInput(m.geometry_coat_tangent, m.geometry_tangent) &&
           m.coat_darkening.image < 0 && getFloatInputValue(m.coat_darkening, 1.0f) == 0.0f &&
           m.coatSpecularLevel.isEmpty();
}

void
exportMaterials(ExportGltfContext& ctx)
{
    InputTranslator inputTranslator(true, ctx.usd->images, DEBUG_TAG);
    const bool useOpenPbr = isNativeOpenPbrProcessingEnabled();
    size_t matCount = useOpenPbr ? ctx.usd->openPbrMaterials.size() : ctx.usd->materials.size();
    ctx.gltf->materials.resize(matCount);

    // map used to track created textures converted from anisotropy to avoid duplication
    std::unordered_map<std::string, ExportTextureCacheItem> constructedAnisotropyTextureCache;
    for (size_t i = 0; i < matCount; i++) {
        tinygltf::Material& gm = ctx.gltf->materials[i];
        const Material* material = useOpenPbr ? nullptr : &ctx.usd->materials[i];
        const OpenPbrMaterial* openPbrMaterial =
          useOpenPbr ? &ctx.usd->openPbrMaterials[i] : nullptr;
        const bool restoreTransmissionTint = useOpenPbr && ctx.options.useMaterialExtensions &&
                                             canRestoreTransmissionTint(*openPbrMaterial);
        if (useOpenPbr) {
            gm.name = getNodeName(*openPbrMaterial);
        } else {
            gm.name = getNodeName(*material);
        }
        // In OpenPBR the diffuse albedo is base_color * base_weight, but glTF has no separate
        // base weight, so multiply a constant base_weight into the base color to reach
        // baseColorFactor. Skip when unauthored or a constant 1.0 so default materials export
        // unchanged. A textured base_weight is skipped for now: translateProduct would
        // sRGB-decode the weight along with base_color, but base_weight is a raw scalar.
        Input weightedBaseColor;
        bool useWeightedBaseColor = false;
        if (useOpenPbr && !openPbrMaterial->base_weight.isEmpty()) {
            if (openPbrMaterial->base_weight.image >= 0) {
                TF_WARN("glTF export: textured OpenPBR base_weight is not applied to baseColor; "
                        "the exported base color ignores the weight map");
            } else if (getFloatInputValue(openPbrMaterial->base_weight, 1.0f) != 1.0f) {
                useWeightedBaseColor =
                  inputTranslator.translateProduct("baseColorWeighted",
                                                   openPbrMaterial->base_color,
                                                   openPbrMaterial->base_weight,
                                                   weightedBaseColor,
                                                   /*intermediate=*/true,
                                                   /*linearize=*/true);
            }
        }
        const Input& diffuseColor =
          useOpenPbr ? (useWeightedBaseColor ? weightedBaseColor : openPbrMaterial->base_color)
                     : material->diffuseColor;
        const Input& emissiveColor =
          useOpenPbr ? openPbrMaterial->emission_color : material->emissiveColor;
        Input opacity = useOpenPbr ? openPbrMaterial->geometry_opacity : material->opacity;
        const Input& normalInput = useOpenPbr ? openPbrMaterial->geometry_normal : material->normal;
        const Input& occlusionInput = useOpenPbr ? openPbrMaterial->occlusion : material->occlusion;

        const Input& metallicInput =
          useOpenPbr ? openPbrMaterial->base_metalness : material->metallic;
        // The combined transmission weight (specular transmission_weight plus diffuse
        // subsurface_weight) is what actually ends up as glTF's transmissionFactor/Texture, so it
        // is also what should drive the baseColor tint blend below and the opacity fallback.
        Input combinedTransmissionWeight;
        if (useOpenPbr) {
            computeCombinedTransmissionWeight(
              inputTranslator, *openPbrMaterial, combinedTransmissionWeight);
        }
        const Input& transmissionInput =
          useOpenPbr ? combinedTransmissionWeight : material->transmission;
        const bool isUnlit = useOpenPbr ? openPbrMaterial->isUnlit : material->isUnlit;

        bool thinWalled = false;
        if (useOpenPbr) {
            thinWalled = getBoolInputValue(openPbrMaterial->geometry_thin_walled, false);
        }
        const bool hasSubsurfaceVolume =
          useOpenPbr && !thinWalled && isEnabledInput(openPbrMaterial->subsurface_weight) &&
          getFloatInputValue(openPbrMaterial->subsurface_radius, 0.0f) > 0.0f;
        const bool exportDiffuseOnlyVolume = ctx.options.useMaterialExtensions &&
                                             hasSubsurfaceVolume &&
                                             !isEnabledInput(openPbrMaterial->transmission_weight);
        VolumeMedium diffuseVolumeMedium;
        float diffuseAttenuationDistance = 0.0f;
        GfVec3f diffuseAttenuationColor(1.0f);
        const bool blendDiffuseVolumeTint =
          exportDiffuseOnlyVolume &&
          resolveSubsurfaceVolumeMedium(*openPbrMaterial, &diffuseVolumeMedium) &&
          resolveAttenuationFromMedium(
            diffuseVolumeMedium, &diffuseAttenuationDistance, &diffuseAttenuationColor) &&
          diffuseAttenuationColor == GfVec3f(1.0f);
        // In glTF, baseColor tints transmission, but in OpenPBR, base_color is the surface albedo
        // and does not directly tint transmission. To avoid the glTF renderer incorrectly tinting
        // transmitted light with the surface color, we blend base_color toward the appropriate
        // target weighted by transmission_weight:
        //   - Thin-walled or zero transmission_depth: blend toward transmission_color, which IS
        //     the intended tint (OpenPBR equivalent of glTF's baseColor-as-tint).
        //   - Volumetric: blend toward white, because the attenuation medium handles the tinting
        //     and base_color should not contribute.
        // The result is used in place of diffuseColor when writing the glTF baseColor.
        Input transmissionAdjustedBaseColor;
        if (useOpenPbr && !isUnlit && !restoreTransmissionTint &&
            isEnabledInput(transmissionInput)) {
            // isEnabledInput() only checks a connection exists, not that the weight matters, and
            // this blend permanently bakes the texture and scale together, so check the value.
            static const float kNegligibleTransmissionWeight = 0.001f;
            float maxEffectiveWeight = 1.0f;
            int weightChannel = token2Channel(transmissionInput.channel);
            if (weightChannel >= 0) {
                auto [minWeight, maxWeight] = inputTranslator.computeRange(transmissionInput);
                const float rawMinWeight = minWeight[weightChannel];
                const float rawMaxWeight = maxWeight[weightChannel];
                if (rawMinWeight <= rawMaxWeight) {
                    // A negative scale reverses which end of the range maps to the maximum.
                    const float scale = transmissionInput.scale[weightChannel];
                    const float bias = transmissionInput.bias[weightChannel];
                    const float rawWeightAtMax = scale >= 0.0f ? rawMaxWeight : rawMinWeight;
                    maxEffectiveWeight = scale * rawWeightAtMax + bias;
                }
            } else {
                maxEffectiveWeight = getFloatInputValue(transmissionInput, 0.0f);
            }

            const float transmissionDepth =
              getFloatInputValue(openPbrMaterial->transmission_depth, 0.0f);
            const bool isThinWalledOrZeroDepth =
              thinWalled || (transmissionDepth == 0.0f && !hasSubsurfaceVolume);
            const Input& transmissionColorInput = openPbrMaterial->transmission_color;
            GfVec3f transmissionColor(1.0f);
            const bool nonAbsorbingTransmissionVolume =
              !hasSubsurfaceVolume && transmissionColorInput.image < 0 &&
              (transmissionColorInput.isEmpty() ||
               (getInputValue(transmissionColorInput, &transmissionColor) &&
                transmissionColor == GfVec3f(1.0f)));
            if (ctx.options.useMaterialExtensions && !blendDiffuseVolumeTint &&
                !nonAbsorbingTransmissionVolume && !isThinWalledOrZeroDepth &&
                (openPbrMaterial->clearcoatModelsTransmissionTint ||
                 !openPbrMaterial->coat_weight.isEmpty())) {
                // A retained coat on an absorbing volume already carries the surface tint.
                // Leaving residual tint in baseColor would apply it again on import. This
                // also applies when an edit has disabled the generated coat.
                transmissionAdjustedBaseColor.value = GfVec3f(1.0f);
            } else if (maxEffectiveWeight > kNegligibleTransmissionWeight) {

                Input target;
                if (isThinWalledOrZeroDepth && !openPbrMaterial->transmission_color.isEmpty()) {
                    // Use transmission_color as the tint target for thin-walled materials.
                    target = openPbrMaterial->transmission_color;
                } else {
                    // Use white so base_color has no effect on the transmission tint.
                    target.value = GfVec3f(1.0f, 1.0f, 1.0f);
                }

                if (thinWalled || !matchesTintInput(diffuseColor, target)) {
                    if (!inputTranslator.translateLerp("baseColorTransmissionAdjusted",
                                                       diffuseColor,
                                                       target,
                                                       transmissionInput,
                                                       transmissionAdjustedBaseColor,
                                                       true,
                                                       true)) {
                        transmissionAdjustedBaseColor = diffuseColor;
                    }
                }
            }
        }

        const Input& exportBaseColor =
          transmissionAdjustedBaseColor.isEmpty() ? diffuseColor : transmissionAdjustedBaseColor;

        const float normalScale = useOpenPbr
                                    ? openPbrMaterial->normalScale
                                    : (material->normalScale.value.IsHolding<float>()
                                         ? material->normalScale.value.UncheckedGet<float>()
                                         : 1.0f);
        const float opacityThreshold =
          useOpenPbr ? openPbrMaterial->opacityThreshold
                     : (material->opacityThreshold.value.IsHolding<float>()
                          ? material->opacityThreshold.value.UncheckedGet<float>()
                          : 0.0f);
        // If we're not exporting material extensions which can express transmission directly,
        // we map it to opacity since transmission is an important effect we want to capture,
        // even if approximated as opacity
        if (!ctx.options.useMaterialExtensions && !transmissionInput.isEmpty()) {
            opacity = transmissionInput;
            GfVec4f scale = opacity.scale;
            GfVec4f bias = opacity.bias;

            // When converting from transmission to opacity, we should not convert full
            // transmission into zero opacity, since that completely removes the material. It
            // also prevents any of the original surface color from coming through. So we limit
            // the transmission to 75%, which will lead to a minimum opacity of 25%, which makes
            // sure transparent objects do not completely disappear or lose their tint.
            static const float maxTransmissionFactor = 0.75f;
            scale *= maxTransmissionFactor;

            // Transmission is inverted relative to opacity. So we invert using scale and bias,
            // considering that there could be a previous scale and bias.
            opacity.scale = -scale;
            opacity.bias = GfVec4f(1.0f) - bias;
            TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                         "glTF::write material %s, using transmission for opacity\n",
                         gm.name.c_str());
        }
        if (opacity.image >= 0) {
            // Unwarranted opacity is expensive and leads to rendering errors, so we check the
            // pixel values, which is expensive
            // XXX since we only need the range for a single channel it is probably cheaper to
            // compute the range just for that. But we can't avoid reading the texture as a
            // whole since channels are packed.

            float texOpacity = -1.0f;
            int ch = token2Channel(opacity.channel);
            if (ch >= 0) {
                auto [minRgba, maxRgba] = inputTranslator.computeRange(opacity);
                float minValue = minRgba[ch];
                float maxValue = maxRgba[ch];

                if (minValue > maxValue) {
                    // No texture data for opacity. We assume opacity from the texture is 1.0
                    TF_DEBUG_MSG(
                      FILE_FORMAT_GLTF, "Invalid opacity texture on material %s", gm.name.c_str());
                    texOpacity = 1.0f;
                } else {
                    static const float eps = 0.001f;
                    if ((maxValue - minValue) < eps) {
                        // No variance. We have a single fixed value
                        texOpacity = maxValue;
                    }
                }
            }

            // We have a constant value and don't need a texture (or we need to ignore it
            // because the channel is invalid)
            if (texOpacity >= 0 || ch < 0) {
                float opacityValue = 1.0f;
                if (ch >= 0) {
                    opacityValue = opacity.scale[ch] * texOpacity + opacity.bias[ch];
                } else {
                    // the channel token is invalid (eg rgb) so we default to an opacity value
                    // of 1.0
                    TF_WARN("An invalid channel identifier was provided resulting in the opacity "
                            "texture being ignored. A default opacity of 1.0 is used.");
                }
                opacity.image = -1;
                opacity.value = opacityValue;
                // Clear the scale and bias since it was applied to the constant value
                opacity.scale = kDefaultTexScale;
                opacity.bias = kDefaultTexBias;
                TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                             "glTF::write opacity for %s is a constant %f (texture omitted)\n",
                             gm.name.c_str(),
                             opacityValue);
            }
        }
        float constOpacity = -1.0f;
        if (opacity.image >= 0 || (getInputValue(opacity, &constOpacity) && constOpacity != 1.0f)) {
            TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                         "glTF::write material %s, opacity in use (image %d, const %f)\n",
                         gm.name.c_str(),
                         opacity.image,
                         constOpacity);
            gm.alphaMode = "BLEND";
        }
        Input baseColor;
        Input emissive;
        Input normal;
        Input occlusion;
        Input emptyInput;
        emptyInput.value = 0.0f;

        // If we have the unlit flag, that means the material comes originally comes from a glTF
        // that used the unlit extension, and we imported the base color as emissive. In this
        // case, we should use the emissive color as the base color instead to be consistent
        // with the original file
        const Input& color = isUnlit ? emissiveColor : exportBaseColor;

        if (opacity.image >= 0 || !opacity.value.IsEmpty()) {
            // Create a texture that combines diffuse color and opacity in the alpha channel
            TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                         "glTF::write material %s, generating baseColor and opacity texture\n",
                         gm.name.c_str());
            // GLTF can't express the bias on a texture, so if a texture uses bias we need to
            // process the pixels and incorporate it into the texel data. Note, this always
            // happens when we turn transmission into opacity in the code above.
            if (opacity.bias != kDefaultTexBias) {
                Input affineOpacity = opacity;
                int chIdx = opacity.image >= 0 ? token2Channel(opacity.channel) : 0;
                float opacityScale = opacity.scale[chIdx];
                float opacityBias = opacity.bias[chIdx];
                TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                             "glTF::write material %s, opacity uses bias -> affine transform "
                             "image: %d %f %f\n",
                             gm.name.c_str(),
                             chIdx,
                             opacityScale,
                             opacityBias);
                inputTranslator.translateAffine("opacity",
                                                opacity,
                                                opacityScale,
                                                opacityBias,
                                                affineOpacity,
                                                /*intermediate=*/true);

                // Replace the old opacity
                opacity = affineOpacity;
            }
            // translateMix reverts to a translateDirect call (albeit with transformation
            // copying) if all of the input channels are from the same image in the same order,
            // and the name will be based on the input image's name, as opposed to "baseColor"
            // created here. This ensures that if the same texture has opacity only in some
            // instances, this call and the translateDirect call below won't cause the texture
            // to be duplicated.
            inputTranslator.translateMix("baseColor",
                                         AdobeTokens->sRGB,
                                         inputTranslator.split3f(color, 0),
                                         inputTranslator.split3f(color, 1),
                                         inputTranslator.split3f(color, 2),
                                         opacity,
                                         baseColor);
        } else {
            // No opacity! Just use diffuseColor as baseColor
            inputTranslator.translateDirect(color, baseColor);
        }
        if (isUnlit) {
            // If the material is unlit (see above), the emissive stores the underlying color,
            // not actually an emissive material
            emissive.value = GfVec4f(0.0f);
        } else {
            inputTranslator.translateDirect(emissiveColor, emissive);
        }
        inputTranslator.translateDirect(normalInput, normal);

        exportTexture(ctx,
                      baseColor,
                      gm.pbrMetallicRoughness.baseColorTexture.index,
                      gm.pbrMetallicRoughness.baseColorTexture.texCoord);
        exportTextureTransform(ctx, baseColor, gm.pbrMetallicRoughness.baseColorTexture.extensions);

        exportTexture(ctx, emissive, gm.emissiveTexture.index, gm.emissiveTexture.texCoord);
        exportTextureTransform(ctx, emissive, gm.emissiveTexture.extensions);

        exportTexture(ctx, normal, gm.normalTexture.index, gm.normalTexture.texCoord);
        // Get the normal scale from the normal scale input if it is holding a single value
        if (normalScale != 1.0f) {
            gm.normalTexture.scale = normalScale;
        }
        exportTextureTransform(ctx, normal, gm.normalTexture.extensions);

        // We need to export anisotropy before roughness and metallic since the conversion from
        // OpenPBR specular roughness to glTF roughness due to anisotropy may generate a new
        // Input image that needs to be exported as the roughness texture
        Input newRoughnessInput;
        if (useOpenPbr) {
            newRoughnessInput = openPbrMaterial->specular_roughness;
        }
        if (ctx.options.useMaterialExtensions) {
            if (useOpenPbr) {
                newRoughnessInput = openPbrMaterial->specular_roughness;
                exportAnisotropyExtensionOpenPBR(ctx,
                                                 inputTranslator,
                                                 *openPbrMaterial,
                                                 gm,
                                                 constructedAnisotropyTextureCache,
                                                 newRoughnessInput);
            } else {
                exportAnisotropyExtension(
                  ctx, inputTranslator, *material, gm, constructedAnisotropyTextureCache);
            }
        }

        const Input& roughnessInput = useOpenPbr ? newRoughnessInput : material->roughness;

        // Occlusion texture needs to be in the r channel
        bool needToPackOcclusion =
          occlusionInput.image >= 0 && occlusionInput.channel != AdobeTokens->r;
        // Roughness texture needs to be in the g channel
        bool needToPackRoughness =
          roughnessInput.image >= 0 && roughnessInput.channel != AdobeTokens->g;
        // Metallic texture needs to be in the b channel
        bool needToPackMetallic =
          metallicInput.image >= 0 && metallicInput.channel != AdobeTokens->b;
        // Roughness and metallic need to be in the same texture
        bool needToPackRoughnessWithMetallic = roughnessInput.image >= 0 &&
                                               metallicInput.image >= 0 &&
                                               roughnessInput.image != metallicInput.image;

        if (needToPackOcclusion || needToPackRoughness || needToPackMetallic ||
            needToPackRoughnessWithMetallic) {
            TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                         "glTF::write material %s, generating occlusionRoughnessMetallic texture: "
                         "%d %d %d %d\n",
                         gm.name.c_str(),
                         needToPackOcclusion,
                         needToPackRoughness,
                         needToPackMetallic,
                         needToPackRoughnessWithMetallic);
            // XXX This is currently generating a 4 channel texture, where a 3 channel texture
            // would do
            Input occlusionRoughnessMetallic;
            Input solidAlphaInput;
            solidAlphaInput.value = 1.0f;

            inputTranslator.translateMix("occlusionRoughnessMetallic",
                                         AdobeTokens->raw,
                                         occlusionInput,
                                         roughnessInput,
                                         metallicInput,
                                         solidAlphaInput,
                                         occlusionRoughnessMetallic);
            if (roughnessInput.image >= 0 || metallicInput.image >= 0) {
                exportTexture(ctx,
                              occlusionRoughnessMetallic,
                              gm.pbrMetallicRoughness.metallicRoughnessTexture.index,
                              gm.pbrMetallicRoughness.metallicRoughnessTexture.texCoord);
                exportTextureTransform(ctx,
                                       occlusionRoughnessMetallic,
                                       gm.pbrMetallicRoughness.metallicRoughnessTexture.extensions);
            }
            if (occlusionInput.image >= 0) {
                exportTexture(ctx,
                              occlusionRoughnessMetallic,
                              gm.occlusionTexture.index,
                              gm.occlusionTexture.texCoord);
                exportTextureTransform(
                  ctx, occlusionRoughnessMetallic, gm.occlusionTexture.extensions);
            }
        } else {
            // Either roughness and metallic are already in the same texture, or we have at most
            // one of them

            inputTranslator.translateDirect(occlusionInput, occlusion);

            // The roughness texture (if valid) also contains the metallic data, so one transfer
            // is enough. If it's invalid, use the metallic texture instead. If both are
            // invalid, exportTexture and exportTextureTransform will do nothing.
            Input roughnessMetallic;
            inputTranslator.translateDirect(
              roughnessInput.image >= 0 ? roughnessInput : metallicInput, roughnessMetallic);

            // Emit a warning if there are both roughness and metallic textures and their
            // transforms differ
            if ((roughnessInput.image >= 0 && metallicInput.image >= 0) &&
                (roughnessInput.uvRotation != metallicInput.uvRotation ||
                 roughnessInput.uvScale != metallicInput.uvScale ||
                 roughnessInput.uvTranslation != metallicInput.uvTranslation)) {

                TF_WARN("glTF::write material %s, roughness and metallic textures have different "
                        "transforms but will be combined into a single texture\n",
                        gm.name.c_str());
            }

            exportTexture(ctx, occlusion, gm.occlusionTexture.index, gm.occlusionTexture.texCoord);
            exportTextureTransform(ctx, occlusion, gm.occlusionTexture.extensions);

            exportTexture(ctx,
                          roughnessMetallic,
                          gm.pbrMetallicRoughness.metallicRoughnessTexture.index,
                          gm.pbrMetallicRoughness.metallicRoughnessTexture.texCoord);
            exportTextureTransform(
              ctx, roughnessMetallic, gm.pbrMetallicRoughness.metallicRoughnessTexture.extensions);
        }

        // A textured input's value is the texture reader's fallback, not a factor.
        GfVec3f baseColorFactor(1.0f);
        if (baseColor.image >= 0) {
            baseColorFactor = GfVec3f(baseColor.scale[0], baseColor.scale[1], baseColor.scale[2]);
        } else if (!getInputValue(baseColor, &baseColorFactor)) {
            GfVec4f rgba;
            if (getInputValue(baseColor, &rgba)) {
                baseColorFactor = GfVec3f(rgba[0], rgba[1], rgba[2]);
            }
        }
        if (baseColorFactor != GfVec3f(1.0f)) {
            gm.pbrMetallicRoughness.baseColorFactor.resize(4, 1);
            gm.pbrMetallicRoughness.baseColorFactor[0] = baseColorFactor[0];
            gm.pbrMetallicRoughness.baseColorFactor[1] = baseColorFactor[1];
            gm.pbrMetallicRoughness.baseColorFactor[2] = baseColorFactor[2];
        }
        if (opacity.image >= 0) {
            if (opacity.scale != kDefaultTexScale) {
                gm.pbrMetallicRoughness.baseColorFactor.resize(4, 1);
                gm.pbrMetallicRoughness.baseColorFactor[3] = opacity.scale[3];
            }
        } else if (opacity.value.IsHolding<float>()) {
            float value = opacity.value.UncheckedGet<float>();
            gm.pbrMetallicRoughness.baseColorFactor.resize(4, 1);
            gm.pbrMetallicRoughness.baseColorFactor[3] = value;
        }
        float emissiveStrength = 1.0f;
        if (emissiveColor.image >= 0) {
            if (emissiveColor.scale != kDefaultTexScale) {
                GfVec4f scale = emissiveColor.scale;
                // The emissiveFactor can only go up to 1.0 per component. Anything beyond that
                // needs to be handled by the emissiveStrength extension.
                float maxFactor = std::max(scale[0], std::max(scale[1], scale[2]));
                if (maxFactor > 1.0f) {
                    emissiveStrength = maxFactor;
                    scale[0] /= maxFactor;
                    scale[1] /= maxFactor;
                    scale[2] /= maxFactor;
                }
                gm.emissiveFactor.resize(3);
                gm.emissiveFactor[0] = scale[0];
                gm.emissiveFactor[1] = scale[1];
                gm.emissiveFactor[2] = scale[2];
            } else {
                gm.emissiveFactor.resize(3);

                gm.emissiveFactor[0] = 1.0;
                gm.emissiveFactor[1] = 1.0;
                gm.emissiveFactor[2] = 1.0;
            }
        } else if (emissiveColor.value.IsHolding<GfVec3f>()) {
            GfVec3f value = emissiveColor.value.UncheckedGet<GfVec3f>();
            // The emissiveFactor can only go up to 1.0 per component. Anything beyond that
            // needs to be handled by the emissiveStrength extension.
            float maxFactor = std::max(value[0], std::max(value[1], value[2]));
            if (maxFactor > 1.0f) {
                emissiveStrength = maxFactor;
                value[0] /= maxFactor;
                value[1] /= maxFactor;
                value[2] /= maxFactor;
            }
            gm.emissiveFactor.resize(3);
            gm.emissiveFactor[0] = value[0];
            gm.emissiveFactor[1] = value[1];
            gm.emissiveFactor[2] = value[2];
        }
        if (occlusionInput.image >= 0) {
            if (occlusionInput.scale != kDefaultTexScale) {
                gm.occlusionTexture.strength = occlusionInput.scale[0];
            }
        } else if (occlusionInput.value.IsHolding<float>()) {
            float value = occlusionInput.value.UncheckedGet<float>();
            gm.occlusionTexture.strength = value;
        }
        if (metallicInput.image >= 0) {
            if (metallicInput.scale != kDefaultTexScale) {
                gm.pbrMetallicRoughness.metallicFactor = metallicInput.scale[0];
            }
        } else if (metallicInput.value.IsHolding<float>()) {
            float value = metallicInput.value.UncheckedGet<float>();
            gm.pbrMetallicRoughness.metallicFactor = value;
        } else {
            // UsdPreviewSurface uses a default of 0.0, but GLTF has a default of 1.0. So if we
            // don't author a value we would make every surface metallic
            gm.pbrMetallicRoughness.metallicFactor = 0.0f;
        }

        if (roughnessInput.image >= 0) {
            if (roughnessInput.scale != kDefaultTexScale) {
                gm.pbrMetallicRoughness.roughnessFactor = roughnessInput.scale[0];
            }
        } else if (roughnessInput.value.IsHolding<float>()) {
            float value = roughnessInput.value.UncheckedGet<float>();
            gm.pbrMetallicRoughness.roughnessFactor = value;
        } else {
            // UsdPreviewSurface uses a default of 0.5, but GLTF has a default of 1.0. So if we
            // don't author a value we would make every surface very rough
            gm.pbrMetallicRoughness.roughnessFactor = 0.5f;
        }

        if (!useOpenPbr && material->opacityThreshold.image >= 0) {
            // TODO: can opacityThreshold really be sourced?
            gm.alphaMode = "MASK";
            gm.alphaCutoff = 0.5f;
        } else if (opacityThreshold > 0.0f) {
            gm.alphaMode = "MASK";
            gm.alphaCutoff = opacityThreshold;
        }

        if (ctx.options.useMaterialExtensions) {
            exportEmissiveStrengthExtension(ctx, inputTranslator, emissiveStrength, gm);
            if (useOpenPbr) {
                exportIorExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                exportDiffuseRoughnessExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                exportFuzzExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                exportIridescenceExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                exportSpecularExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                exportTransmissionExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                exportScatterExtension(ctx, inputTranslator, *openPbrMaterial, gm, thinWalled);
                if (!thinWalled) {
                    exportVolumeExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                    exportDispersionExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                }
            } else {
                exportIorExtension(ctx, inputTranslator, *material, gm);
                exportSheenExtension(ctx, inputTranslator, *material, gm);
                exportSpecularExtension(ctx, inputTranslator, *material, gm);
                exportTransmissionExtension(ctx, inputTranslator, *material, gm);
                if (!thinWalled) {
                    exportVolumeExtension(ctx, inputTranslator, *material, gm);
                }
            }

            if (isUnlit) {
                if (useOpenPbr) {
                    exportUnlitExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                } else {
                    exportUnlitExtension(ctx, inputTranslator, *material, gm);
                }
            }

            // If the material was imported from GLTF and the clearcoat lobe was used to model
            // tinting of transmission (something ASM natively doesn't support), then we should
            // not export the clearcoat to GLTF here, since the shading model there will do the
            // tint by default and the clearcoat is redundant at best, if not wrong.
            bool exportClearcoat =
              useOpenPbr ? !restoreTransmissionTint : !material->clearcoatModelsTransmissionTint;
            if (exportClearcoat) {
                if (useOpenPbr) {
                    exportClearcoatExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                } else {
                    exportClearcoatExtension(ctx, inputTranslator, *material, gm);
                }
                if (useOpenPbr) {
                    exportCoatExtension(ctx, inputTranslator, *openPbrMaterial, gm);
                } else {
                    exportCoatExtension(ctx, inputTranslator, *material, gm);
                }
            }
        }

        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "glTF::write material { %s }\n", gm.name.c_str());
    }

    // cleanup any images we don't need to export
    std::vector<ImageAsset>& images = inputTranslator.getImages();
    ctx.gltf->images.resize(images.size());
    for (size_t i = 0; i < images.size(); i++) {
        ImageAsset* ui = &images[i];
        tinygltf::Image& gi = ctx.gltf->images[i];
        // Images do not have display names, so we don't need to use getNodeName()
        gi.name = ui->name;
        if (ui->format == ImageFormatWebp) {
            ctx.extensionsUsed.insert("EXT_texture_webp");
            ctx.extensionsRequired.insert("EXT_texture_webp");
        }

        ImageAsset convertedImage;
        if (!isSupportedGLTFImageFormat(ui->format)) {
            if (Image::convertImageToPng(*ui, convertedImage)) {
                ui = &convertedImage;
            }
        }

        // We store embedded images in the binary buffer even when exporting to GLTF
        if (ctx.options.embedImages) {
            switch (ui->format) {
                case ImageFormatPng:
                    gi.mimeType = "image/png";
                    break;
                case ImageFormatJpg:
                    gi.mimeType = "image/jpeg";
                    break;
                case ImageFormatBmp:
                    gi.mimeType = "image/bmp";
                    break;
                case ImageFormatWebp:
                    gi.mimeType = "image/webp";
                    break;
                default:
                    gi.mimeType = "image/png";
                    break;
            }

            gi.bufferView =
              addImageBufferView(ctx.gltf, ui->name, ui->image.size(), ui->image.data());
            TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                         "glTF::write image buffer view { %s, %s, %d }\n",
                         ui->name.c_str(),
                         ui->uri.c_str(),
                         gi.bufferView);
        } else {
            gi.uri = TfGetBaseName(ui->uri);
            // Store the image in the tinygltf image struct, so that it will be written to the
            // location of the URI
            gi.image.resize(ui->image.size());
            memcpy(gi.image.data(), ui->image.data(), ui->image.size());
        }

        TF_DEBUG_MSG(FILE_FORMAT_GLTF,
                     "glTF::write image[%lu] { %s %s %d }\n",
                     i,
                     gi.name.c_str(),
                     gi.uri.c_str(),
                     gi.bufferView);
    }
    TF_DEBUG_MSG(FILE_FORMAT_GLTF, "glTF::write all images written\n");
}

bool
exportPrimitive(ExportGltfContext& ctx,
                tinygltf::Primitive& primitive,
                int usdMeshIndex,
                Mesh& mesh,
                VtIntArray& indices,
                int positionsAccessor,
                int normalsAccessor,
                int tangentsAccessor,
                const std::vector<int>& uvsAccessors,
                int colorsAccessor,
                const std::vector<int>& jointsAccessors,
                const std::vector<int>& weightsAccessors,
                int material,
                bool doubleSided,
                bool isSubset)
{
    int indicesAccessor = addAccessor(ctx.gltf,
                                      "indices",
                                      TINYGLTF_TARGET_ELEMENT_ARRAY_BUFFER,
                                      TINYGLTF_TYPE_SCALAR,
                                      TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT,
                                      indices.size(),
                                      indices.data(),
                                      true);
    primitive.mode = TINYGLTF_MODE_TRIANGLES;
    if (material != -1)
        primitive.material = material;
    if (indicesAccessor != -1)
        primitive.indices = indicesAccessor;
    if (positionsAccessor != -1)
        primitive.attributes["POSITION"] = positionsAccessor;
    if (normalsAccessor != -1)
        primitive.attributes["NORMAL"] = normalsAccessor;
    if (tangentsAccessor != -1)
        primitive.attributes["TANGENT"] = tangentsAccessor;
    for (size_t i = 0; i < uvsAccessors.size(); ++i) {
        std::string key = "TEXCOORD_" + std::to_string(i);
        primitive.attributes[key] = uvsAccessors[i];
    }
    if (colorsAccessor != -1)
        primitive.attributes["COLOR_0"] = colorsAccessor;
    for (size_t i = 0; i < jointsAccessors.size(); ++i) {
        std::string key = "JOINTS_" + std::to_string(i);
        primitive.attributes[key] = jointsAccessors[i];
    }
    for (size_t i = 0; i < weightsAccessors.size(); ++i) {
        std::string key = "WEIGHTS_" + std::to_string(i);
        primitive.attributes[key] = weightsAccessors[i];
    }

    // If multiple meshes have a different double sided property but the same material we will
    // be overwriting this setting in the gltf material. But we have no choice. Making a
    // material variant could be too costly. So in that case the last mesh to write this value
    // wins.
    if (doubleSided && material >= 0) {
        ctx.gltf->materials[material].doubleSided = true;
    }
    TF_DEBUG_MSG(
      FILE_FORMAT_GLTF,
      "glTF::cache primitive[%d]: {\"%s\", TRIANGLES, indices: %lu, pos: %lu, norms: %lu, "
      "uvs: %lu, joints: %lu, weights: %lu, subset: %s}\n",
      usdMeshIndex,
      getNodeName(mesh).c_str(),
      indices.size(),
      mesh.points.size(),
      mesh.normals.values.size(),
      mesh.uvs.values.size(),
      mesh.joints.size() / mesh.influenceCount,
      mesh.weights.size() / mesh.influenceCount,
      isSubset ? "true" : "false");
    return true;
}

bool
exportMeshes(ExportGltfContext& ctx)
{
    ctx.primitiveMap.resize(ctx.usd->meshes.size());
    for (size_t i = 0; i < ctx.usd->meshes.size(); i++) {
        std::vector<tinygltf::Primitive>& primitives = ctx.primitiveMap[i];
        Mesh& mesh = ctx.usd->meshes[i];
        if (mesh.points.size() == 0) {
            continue;
        }

        // bake the geomBindTransform into the mesh
        transformMesh(mesh, mesh.geomBindTransform);

        int positionsAccessor = addAccessor(ctx.gltf,
                                            "positions",
                                            TINYGLTF_TARGET_ARRAY_BUFFER,
                                            TINYGLTF_TYPE_VEC3,
                                            TINYGLTF_COMPONENT_TYPE_FLOAT,
                                            mesh.points.size(),
                                            mesh.points.data(),
                                            true);

        int normalsAccessor = addAccessor(ctx.gltf,
                                          "normals",
                                          TINYGLTF_TARGET_ARRAY_BUFFER,
                                          TINYGLTF_TYPE_VEC3,
                                          TINYGLTF_COMPONENT_TYPE_FLOAT,
                                          mesh.normals.values.size(),
                                          mesh.normals.values.data(),
                                          true);

        int tangentsAccessor = -1;
        std::vector<PXR_NS::GfVec4f> gltfTangents;

        if (mesh.tangents.values.size() > 0) {
            // If we have both tangents and bitangents, we need to reconstruct the proper
            // tangent format with handedness in w
            if (mesh.bitangents.values.size() == mesh.tangents.values.size() &&
                mesh.normals.values.size() == mesh.tangents.values.size()) {

                gltfTangents.resize(mesh.tangents.values.size());
                for (size_t k = 0; k < mesh.tangents.values.size(); k++) {
                    const PXR_NS::GfVec4f& usdTangent = mesh.tangents.values[k];
                    const PXR_NS::GfVec3f& normal = mesh.normals.values[k];
                    const PXR_NS::GfVec3f& bitangent = mesh.bitangents.values[k];

                    PXR_NS::GfVec3f tangentXYZ(usdTangent[0], usdTangent[1], usdTangent[2]);

                    // bitangent - cross product: normal × tangentXYZ
                    PXR_NS::GfVec3f expectedBitangent(
                      normal[1] * tangentXYZ[2] - normal[2] * tangentXYZ[1],
                      normal[2] * tangentXYZ[0] - normal[0] * tangentXYZ[2],
                      normal[0] * tangentXYZ[1] - normal[1] * tangentXYZ[0]);

                    float dot = bitangent[0] * expectedBitangent[0] +
                                bitangent[1] * expectedBitangent[1] +
                                bitangent[2] * expectedBitangent[2];
                    float handedness = dot >= 0.0f ? 1.0f : -1.0f;

                    // Validate the vectors are normalized
                    float tangentLength =
                      std::sqrt(tangentXYZ[0] * tangentXYZ[0] + tangentXYZ[1] * tangentXYZ[1] +
                                tangentXYZ[2] * tangentXYZ[2]);
                    float normalLength = std::sqrt(normal[0] * normal[0] + normal[1] * normal[1] +
                                                   normal[2] * normal[2]);
                    float bitangentLength =
                      std::sqrt(bitangent[0] * bitangent[0] + bitangent[1] * bitangent[1] +
                                bitangent[2] * bitangent[2]);

                    if (tangentLength < 0.001f || normalLength < 0.001f ||
                        bitangentLength < 0.001f) {
                        TF_WARN("Degenerate tangent space vectors detected at vertex %zu "
                                "(tangent: %f, normal: %f, bitangent: %f). "
                                "Using default handedness +1.",
                                k,
                                tangentLength,
                                normalLength,
                                bitangentLength);
                        handedness = 1.0f;
                    }

                    gltfTangents[k] =
                      PXR_NS::GfVec4f(tangentXYZ[0], tangentXYZ[1], tangentXYZ[2], handedness);
                }

                tangentsAccessor = addAccessor(ctx.gltf,
                                               "tangents",
                                               TINYGLTF_TARGET_ARRAY_BUFFER,
                                               TINYGLTF_TYPE_VEC4,
                                               TINYGLTF_COMPONENT_TYPE_FLOAT,
                                               gltfTangents.size(),
                                               gltfTangents.data(),
                                               true);
            } else {
                // Only tangents available, use them directly
                tangentsAccessor = addAccessor(ctx.gltf,
                                               "tangents",
                                               TINYGLTF_TARGET_ARRAY_BUFFER,
                                               TINYGLTF_TYPE_VEC4,
                                               TINYGLTF_COMPONENT_TYPE_FLOAT,
                                               mesh.tangents.values.size(),
                                               mesh.tangents.values.data(),
                                               true);
            }
        }

        std::vector<int> uvsAccessors;
        // Create a copy of UV coordinates with flipped V values for glTF export
        PXR_NS::VtVec2fArray flippedUvs = mesh.uvs.values;
        for (auto& uv : flippedUvs) {
            uv[1] = 1.0f - uv[1];
        }
        int uvsAccessor = addAccessor(ctx.gltf,
                                      "texCoords",
                                      TINYGLTF_TARGET_ARRAY_BUFFER,
                                      TINYGLTF_TYPE_VEC2,
                                      TINYGLTF_COMPONENT_TYPE_FLOAT,
                                      flippedUvs.size(),
                                      flippedUvs.data(),
                                      true);
        if (uvsAccessor >= 0)
            uvsAccessors.push_back(uvsAccessor);

        int extraUVsCount = 0;
        for (auto const& uvs : mesh.extraUVSets) {
            // Create a copy of extra UV coordinates with flipped V values for glTF export
            PXR_NS::VtVec2fArray flippedExtraUvs = uvs.values;
            for (auto& uv : flippedExtraUvs) {
                uv[1] = 1.0f - uv[1];
            }
            uvsAccessor = addAccessor(ctx.gltf,
                                      "texCoords" + std::to_string(extraUVsCount + 1),
                                      TINYGLTF_TARGET_ARRAY_BUFFER,
                                      TINYGLTF_TYPE_VEC2,
                                      TINYGLTF_COMPONENT_TYPE_FLOAT,
                                      flippedExtraUvs.size(),
                                      flippedExtraUvs.data(),
                                      true);
            if (uvsAccessor >= 0) {
                uvsAccessors.push_back(uvsAccessor);
                extraUVsCount++;
            }
        }

        // Note, we only support the first color and/or opacity, which is mapped to COLOR_0
        int colorsAccessor = -1;
        const size_t numColorValues = mesh.colors.size() > 0 ? mesh.colors[0].values.size() : 0;
        const size_t numOpacityValues =
          mesh.opacities.size() > 0 ? mesh.opacities[0].values.size() : 0;
        if (numColorValues > 0 || numOpacityValues > 0) {
            const size_t numPoints = mesh.points.size();

            size_t numElements = 0;
            std::vector<float> colors;
            if (numColorValues == numPoints && numOpacityValues == numPoints) {
                const GfVec3f* srcColors = mesh.colors[0].values.data();
                const float* srcOpacities = mesh.opacities[0].values.data();

                numElements = 4;
                colors.resize(numColorValues * numElements);
                for (size_t i = 0; i < numColorValues; i++) {
                    const GfVec3f& srcColor = srcColors[i];
                    colors[4 * i + 0] = srcColor[0];
                    colors[4 * i + 1] = srcColor[1];
                    colors[4 * i + 2] = srcColor[2];
                    colors[4 * i + 3] = srcOpacities[i];
                }
            } else if (numColorValues == numPoints) {
                const GfVec3f* srcColors = mesh.colors[0].values.data();

                numElements = 3;
                colors.resize(numColorValues * numElements);
                for (size_t i = 0; i < numColorValues; i++) {
                    const GfVec3f& srcColor = srcColors[i];
                    colors[3 * i + 0] = srcColor[0];
                    colors[3 * i + 1] = srcColor[1];
                    colors[3 * i + 2] = srcColor[2];
                }
            } else if (numOpacityValues == numPoints) {
                const float* srcOpacities = mesh.opacities[0].values.data();

                numElements = 4;
                colors.resize(numOpacityValues * numElements);
                for (size_t i = 0; i < numOpacityValues; i++) {
                    colors[4 * i + 0] = 1.0f;
                    colors[4 * i + 1] = 1.0f;
                    colors[4 * i + 2] = 1.0f;
                    colors[4 * i + 3] = srcOpacities[i];
                }
            } else {
                // Note: const and uniform primvars can be converted relatively easily.
                // Face varying primvars might require splitting vertices to get a correct
                // representation for GLTF. It can be done.
                TF_WARN("displayColor (%zu values) or displayOpacity (%zu values) are not vertex "
                        "interpolated (%zu points) and can't be emitted as GLTF vertex colors",
                        numColorValues,
                        numOpacityValues,
                        numPoints);
            }

            if (!colors.empty()) {
                // Make sure we don't exceed the valid range for colors
                for (float& f : colors) {
                    f = std::clamp(f, 0.0f, 1.0f);
                }
                colorsAccessor =
                  addAccessor(ctx.gltf,
                              "color_0",
                              TINYGLTF_TARGET_ARRAY_BUFFER,
                              numElements == 3 ? TINYGLTF_TYPE_VEC3 : TINYGLTF_TYPE_VEC4,
                              TINYGLTF_COMPONENT_TYPE_FLOAT,
                              colors.size() / numElements,
                              colors.data(),
                              true);
            }
        }

        std::vector<int> jointsAccessors;
        std::vector<int> weightsAccessors;
        if (mesh.joints.size() && mesh.influenceCount > 0) {

            int pointCount = mesh.joints.size() / mesh.influenceCount;

            int numValuesPerVertex = mesh.influenceCount;
            int paddedValuesPerVertex = ((numValuesPerVertex + 3) / 4) * 4;

            std::vector<unsigned short> jointIndicesValues(pointCount * paddedValuesPerVertex);
            std::vector<float> jointWeightsValues(pointCount * paddedValuesPerVertex);

            // de-dup the joint weights where a joint index appears more than once in the set of
            // values for a vertex
            for (int i = 0; i < pointCount; i++) {
                int srcOffset = numValuesPerVertex * i;
                int dstOffset = paddedValuesPerVertex * i;
                for (int j = 0; j < numValuesPerVertex; j++) {
                    int jointIndex = mesh.joints[srcOffset + j];
                    float jointWeight = mesh.weights[srcOffset + j];
                    jointIndicesValues[dstOffset + j] = jointIndex;
                    jointWeightsValues[dstOffset + j] = jointWeight;
                    // if jointWeight > 0, we need to possible merge duplicate joint indices. In
                    // many cases, both jointIndex and jointWeight will be zero so we can avoid
                    // this inner loop to check for duplicates
                    if (jointWeight > 0.0f) {
                        for (int jj = 0; jj < j; jj++) {
                            // this avoids joint index repetition
                            if (jointIndex == jointIndicesValues[dstOffset + jj]) {
                                jointIndicesValues[dstOffset + j] = 0;
                                jointWeightsValues[dstOffset + j] = 0;
                                jointWeightsValues[dstOffset + jj] += jointWeight;
                                break;
                            }
                        }
                    }
                }
            }

            if (paddedValuesPerVertex == 4) {

                int jointsAccessor = addAccessor(ctx.gltf,
                                                 "jointIndices",
                                                 TINYGLTF_TARGET_ARRAY_BUFFER,
                                                 TINYGLTF_TYPE_VEC4,
                                                 TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT,
                                                 pointCount,
                                                 jointIndicesValues.data(),
                                                 false);
                jointsAccessors.push_back(jointsAccessor);

                int weightsAccessor = addAccessor(ctx.gltf,
                                                  "jointWeights",
                                                  TINYGLTF_TARGET_ARRAY_BUFFER,
                                                  TINYGLTF_TYPE_VEC4,
                                                  TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                  pointCount,
                                                  jointWeightsValues.data(),
                                                  false);
                weightsAccessors.push_back(weightsAccessor);
            } else {
                std::vector<unsigned short> jointIndices(pointCount * 4);
                std::vector<float> jointWeights(pointCount * 4);

                int setCount = (mesh.influenceCount + 3) / 4;
                for (int setId = 0; setId < setCount; ++setId) {

                    // copy sets of 4 values into contiguous blocks
                    int offset = setId * 4;
                    for (int i = 0; i < pointCount; i++) {
                        const int k = paddedValuesPerVertex * i + offset;
                        jointIndices[4 * i + 0] = jointIndicesValues[k + 0];
                        jointIndices[4 * i + 1] = jointIndicesValues[k + 1];
                        jointIndices[4 * i + 2] = jointIndicesValues[k + 2];
                        jointIndices[4 * i + 3] = jointIndicesValues[k + 3];
                        jointWeights[4 * i + 0] = jointWeightsValues[k + 0];
                        jointWeights[4 * i + 1] = jointWeightsValues[k + 1];
                        jointWeights[4 * i + 2] = jointWeightsValues[k + 2];
                        jointWeights[4 * i + 3] = jointWeightsValues[k + 3];
                    }

                    int jointsAccessor = addAccessor(ctx.gltf,
                                                     "jointIndices_" + std::to_string(setId),
                                                     TINYGLTF_TARGET_ARRAY_BUFFER,
                                                     TINYGLTF_TYPE_VEC4,
                                                     TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT,
                                                     pointCount,
                                                     jointIndices.data(),
                                                     false);
                    jointsAccessors.push_back(jointsAccessor);

                    int weightsAccessor = addAccessor(ctx.gltf,
                                                      "jointWeights_" + std::to_string(setId),
                                                      TINYGLTF_TARGET_ARRAY_BUFFER,
                                                      TINYGLTF_TYPE_VEC4,
                                                      TINYGLTF_COMPONENT_TYPE_FLOAT,
                                                      pointCount,
                                                      jointWeights.data(),
                                                      false);
                    weightsAccessors.push_back(weightsAccessor);
                }
            }
        }

        // A subset with no faces (e.g. all its face indices were out of range) would become a
        // primitive without an index accessor, which glTF draws as an unindexed triangle list of
        // the raw positions. Skip such subsets, and export the whole mesh if none have faces.
        std::vector<size_t> nonEmptySubsets;
        for (size_t j = 0; j < mesh.subsets.size(); j++) {
            if (!mesh.subsets[j].indices.empty()) {
                nonEmptySubsets.push_back(j);
            }
        }
        if (!nonEmptySubsets.empty()) {
            primitives.resize(nonEmptySubsets.size());
            for (size_t p = 0; p < nonEmptySubsets.size(); p++) {
                Subset& subset = mesh.subsets[nonEmptySubsets[p]];
                exportPrimitive(ctx,
                                primitives[p],
                                i,
                                mesh,
                                subset.indices,
                                positionsAccessor,
                                normalsAccessor,
                                tangentsAccessor,
                                uvsAccessors,
                                colorsAccessor,
                                jointsAccessors,
                                weightsAccessors,
                                subset.material,
                                mesh.doubleSided,
                                true);
            }
        } else {
            primitives.resize(1);
            exportPrimitive(ctx,
                            primitives[0],
                            i,
                            mesh,
                            mesh.indices,
                            positionsAccessor,
                            normalsAccessor,
                            tangentsAccessor,
                            uvsAccessors,
                            colorsAccessor,
                            jointsAccessors,
                            weightsAccessors,
                            mesh.material,
                            mesh.doubleSided,
                            false);
        }
    }
    return true;
}

bool
exportGltf(const ExportGltfOptions& options, UsdData& usd, tinygltf::Model& gltf)
{
    ExportGltfContext ctx;
    ctx.options = options;
    ctx.usd = &usd;
    ctx.gltf = &gltf;

    exportAnimationTracks(ctx);
    exportMetadata(ctx);
    exportMaterials(ctx);
    exportMeshes(ctx);
    exportLights(ctx);

    int offsetNode = -1;
    if (usd.nodes.size()) {
        gltf.scenes.push_back(tinygltf::Scene());
        tinygltf::Scene& scene = gltf.scenes[0];
        // Mark the one scene we create as the default scene. Some GLTF importers really want to
        // have a default scene.
        gltf.defaultScene = 0;

        // Gltf doesn't have a global orientation or scaling, so we fix with a correction node
        // Note that in that case, the correction node now acts as the holder of all root nodes.
        // Note also when creating nodes, we pass an offset to correct children indices.
        offsetNode = exportOffsetNode(gltf, usd.upAxis, usd.metersPerUnit);

        int offset = 0;
        if (offsetNode != -1) {
            // XXX we assume the offset node is the first node and all the indices shift by one,
            // relative to the indices in the UsdData
            offset = 1;
            scene.nodes.push_back(offsetNode);
            for (size_t i = 0; i < usd.rootNodes.size(); i++) {
                gltf.nodes[offsetNode].children.push_back(usd.rootNodes[i] + offset);
            }
        } else {
            scene.nodes = usd.rootNodes;
        }

        for (size_t i = 0; i < usd.nodes.size(); i++) {
            exportNode(ctx, i, offset);
        }
    }

    // exportNode should be called before exportSkeleton, since exportSkeleton needs the gltf
    // node index map that is created in exportNode
    exportSkeletons(ctx, offsetNode);

    // Convert extension sets into vectors
    gltf.extensionsUsed =
      std::vector<std::string>(ctx.extensionsUsed.begin(), ctx.extensionsUsed.end());
    gltf.extensionsRequired =
      std::vector<std::string>(ctx.extensionsRequired.begin(), ctx.extensionsRequired.end());

    return true;
}
}
