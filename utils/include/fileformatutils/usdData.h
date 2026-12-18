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
#pragma once

/// \file usdData.h
///
/// These structs are used to avoid redefining read/write operations on the USD layer in each
/// plugin. Instead, each plugin just passes data to/from these stucts, and then reuses the
/// \link readLayer \endlink and \link writeLayer \endlink functions.
/// Intended as data-structs, however some might define handy methods make edits easier.
/// Where possible std::vector is used, since it's more easily debuggable than PXR_NS::VtArray.
/// PXR_NS::VtArray is used for more direct data transfer to/from USD.

#include "api.h"
#include "common.h"
#include <map>
#include <optional>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/matrix4f.h>
#include <pxr/base/gf/quath.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/pxr.h>
#include <pxr/usd/sdf/types.h>
#include <pxr/usd/sdf/valueTypeName.h>
#include <pxr/usd/usd/common.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdShade/material.h>
#include <string>
#include <string_view>
#include <vector>

namespace adobe::usd {

/// \ingroup utils_animations
template<typename T>
struct USDFFUTILS_API TimeValues
{
    PXR_NS::VtArray<float> times;
    PXR_NS::VtArray<T> values;
};

/// \ingroup utils_nodes
/// \brief A set of transforms representing how the node moves over time
struct USDFFUTILS_API NodeAnimation
{
    // XXX the single translation is GfVec3d, but the translations is GfVec3f. That should be
    // GfVec3d as well
    TimeValues<PXR_NS::GfVec3f> translations;
    TimeValues<PXR_NS::GfQuatf> rotations;
    TimeValues<PXR_NS::GfVec3f> scales;
};

/// \ingroup utils_nodes
/// \brief A custom (non-schema) attribute authored on a node or material prim.
///
/// Written as a `custom` attribute with the given type, variability and `value` as its default
/// value. `value` must hold the C++ type that `typeName` represents.
struct USDFFUTILS_API CustomAttribute
{
    PXR_NS::SdfValueTypeName typeName;
    PXR_NS::VtValue value;
    PXR_NS::SdfVariability variability = PXR_NS::SdfVariabilityVarying;
};

/// \ingroup utils_nodes
/// \brief A cache for Xform data, including TRS properties, transform matrix, and associated child
/// caches like other nodes, meshes, cameras, etc. A collection of these will drive how layerWrite
/// will author Xform prims and its children prims.
///
/// `staticMeshes` references a group of non-skinned meshes indices.
/// `skinnedMeshes` associates a skeleton index, with a group of mesh indices.
struct USDFFUTILS_API Node
{
    std::string name;
    std::string displayName;
    bool markedInvisible = false;
    bool collapseLeafTransformMesh = false;

    bool hasTransform = false;
    PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1);
    PXR_NS::GfMatrix4d worldTransform = PXR_NS::GfMatrix4d(1);
    PXR_NS::GfVec3d translation = PXR_NS::GfVec3d(0.0, 0.0, 0.0);
    PXR_NS::GfQuatf rotation = PXR_NS::GfQuatf(0.0f, 0.0f, 0.0f, 0.0f);
    PXR_NS::GfVec3f scale = PXR_NS::GfVec3f(1.0f, 1.0f, 1.0f);
    // Optional ops for a pivot-based xform stack, each authored whenever it is set. The full
    // authored order, from closest to world to closest to the node's local space, is
    //   translate, translate:pivot, orient | rotateXYZ, transform:shear, scale, transform,
    //   !invert!translate:pivot
    // so the pivot pair encloses every op except translate. `rotationXYZ` (degrees) replaces the
    // orient op and must not be combined with a set `rotation` or with rotation animation. `shear`
    // holds the (xy, xz, yz) factors of a pure shear; the authored matrix has them at [1][0],
    // [2][0] and [2][1] (row-vector convention) and is identity otherwise.
    std::optional<PXR_NS::GfVec3f> pivot;
    std::optional<PXR_NS::GfVec3f> rotationXYZ;
    std::optional<PXR_NS::GfVec3d> shear;
    // One NodeAnimation imported per animation track.
    // During the import/export process, tracks are separated.
    // Before converting UsdData to USD, tracks will be joined
    std::vector<NodeAnimation> animations;
    int parent = -1;
    int camera = -1;
    int ngp = -1;
    int light = -1;
    std::vector<int> nurbs = {};
    std::vector<int> staticMeshes = {};
    std::vector<std::pair<int, std::vector<int>>> skinnedMeshes = {}; // Only used during export
    std::vector<int> curves = {};
    std::vector<int> children = {};

    std::string path;
    bool isJoint = false;

    // Pass-through properties, authored verbatim into the node prim's customData metadata.
    PXR_NS::VtDictionary customProperties;
    // Pass-through attributes, keyed by namespaced attribute name. Entries with an invalid name,
    // a type mismatch, or a name the writer already authored on the prim are skipped.
    std::map<std::string, CustomAttribute> customAttributes;
};

/// \ingroup utils_geometry
/// \brief Camera data
struct USDFFUTILS_API Camera
{
    std::string name;
    std::string displayName;
    bool markedInvisible = false;

    PXR_NS::GfCamera::Projection projection;
    float f;
    float horizontalAperture;
    float verticalAperture;
    float nearZ;
    float farZ;
    float fStop;
    float focusDistance;
    // Members below are used for importing/exporting cameras from fbx and gltf files.
    PXR_NS::GfCamera camera;
    float fov;
    float aspectRatio;
};

/// \ingroup utils_geometry
/// \brief Mesh subsets data
struct USDFFUTILS_API Subset
{
    PXR_NS::VtIntArray faces;   // indices to a subset of geom faces
    PXR_NS::VtIntArray indices; // subset of geom indices
    int material = -1;
};

/// \ingroup utils_geometry
/// \brief Primvar data
template<typename T>
struct USDFFUTILS_API Primvar
{
    PXR_NS::TfToken interpolation = PXR_NS::UsdGeomTokens->constant;
    PXR_NS::VtArray<T> values;
    PXR_NS::VtIntArray indices;
};

/// \ingroup utils_geometry
/// \brief Mesh data
struct USDFFUTILS_API Mesh
{
    std::string name;
    std::string displayName;
    bool markedInvisible = false;

    PXR_NS::VtIntArray faces;
    PXR_NS::VtIntArray indices;
    PXR_NS::VtVec3fArray points;
    PXR_NS::VtFloatArray pointWidths;
    Primvar<PXR_NS::GfVec3f> normals;
    // XXX tangents in USD are usually GfVec3f and are only supported by Hermite curves. Something
    // is not quite right
    Primvar<PXR_NS::GfVec4f> tangents;
    Primvar<PXR_NS::GfVec3f> bitangents;
    Primvar<PXR_NS::GfVec2f> uvs;
    std::vector<Primvar<PXR_NS::GfVec2f>> extraUVSets;
    std::vector<Primvar<PXR_NS::GfVec3f>> colors;
    std::vector<Primvar<float>> opacities;
    std::vector<Primvar<float>> pointExtraWidths;
    std::vector<Primvar<float>> pointSHCoeffs;
    Primvar<PXR_NS::GfQuatf> pointRotations;
    PXR_NS::VtIntArray joints;
    PXR_NS::VtFloatArray weights;
    int material = -1;
    std::vector<Subset> subsets;
    PXR_NS::VtIntArray patchIds;
    bool doubleSided = false;
    bool instanceable = false;
    bool asPoints = false;
    bool asGsplats = false;
    bool isRigid = false;
    int influenceCount = 1;
    PXR_NS::GfMatrix4d geomBindTransform = PXR_NS::GfMatrix4d(1.0);
    PXR_NS::TfToken subdivisionScheme = PXR_NS::UsdGeomTokens->none;
    Primvar<PXR_NS::GfVec3f> clippingBox;
};

/// \ingroup utils_geometry
/// \brief Nurb data
struct USDFFUTILS_API NurbData
{
    std::string name;
    std::string displayName;

    int knotType;
    int surfaceForm;
    int uOrder;
    int vOrder;
    int uControlPointCount;
    int vControlPointCount;
    PXR_NS::VtArray<PXR_NS::GfVec3f> controlPoints;
    PXR_NS::VtArray<double> uKnots;
    PXR_NS::VtArray<double> vKnots;
    PXR_NS::VtArray<double> weights;
    PXR_NS::VtArray<int> trimCurveCounts;
    PXR_NS::VtArray<double> trimCurveKnots;
    PXR_NS::VtArray<int> trimCurveOrders;
    PXR_NS::VtArray<PXR_NS::GfVec3d> trimCurvePoints;
    PXR_NS::VtArray<PXR_NS::GfVec2d> trimCurveRanges;
    PXR_NS::VtArray<int> trimCurveVertexCounts;
};

/// \ingroup utils_geometry
/// \brief Cubic Bezier curve data
struct USDFFUTILS_API Curve
{
    std::string name;
    bool periodic;  // closed?
    bool piecewise; // consists of multiple 1-segment curves?
    PXR_NS::VtVec3fArray points;
};

/// \ingroup utils_geometry
/// \brief Ngp data
struct USDFFUTILS_API NgpData
{
    float densityThreshold;
    bool hasTransform = false;
    PXR_NS::VtFloatArray densityMlpLayer0Bias;
    PXR_NS::VtFloatArray densityMlpLayer0Weight;
    PXR_NS::VtFloatArray densityMlpLayer1Bias;
    PXR_NS::VtFloatArray densityMlpLayer1Weight;
    PXR_NS::VtFloatArray colorMlpLayer0Bias;
    PXR_NS::VtFloatArray colorMlpLayer0Weight;
    PXR_NS::VtFloatArray colorMlpLayer1Bias;
    PXR_NS::VtFloatArray colorMlpLayer1Weight;
    PXR_NS::VtFloatArray colorMlpLayer2Bias;
    PXR_NS::VtFloatArray colorMlpLayer2Weight;
    PXR_NS::VtFloatArray densityGrid;
    PXR_NS::VtFloatArray distanceGrid;
    PXR_NS::VtFloatArray hashGrid;
    PXR_NS::VtUIntArray hashGridResolution;
    PXR_NS::GfMatrix4d transform = PXR_NS::GfMatrix4d(1);
};

/// \ingroup utils_skeletons
struct USDFFUTILS_API SkeletonAnimation
{
    std::vector<float> times;
    // These transforms are orgnized as a vector of size times.size()
    // Each element of the vector is a set of transforms at that timepoint.
    // The array representing this is an array of size Skeleton::animatedJoints.size()
    std::vector<PXR_NS::VtArray<PXR_NS::GfQuatf>> rotations;
    std::vector<PXR_NS::VtArray<PXR_NS::GfVec3f>> translations;
    std::vector<PXR_NS::VtArray<PXR_NS::GfVec3h>> scales;
};

/// \ingroup utils_skeletons
/// \brief Skeleton data
struct USDFFUTILS_API Skeleton
{
    std::string name;
    std::string displayName;

    int parent = -1;
    std::vector<int> jointParents;
    std::vector<int> meshSkinningTargets;
    PXR_NS::VtTokenArray joints;
    PXR_NS::VtTokenArray jointNames;
    PXR_NS::VtMatrix4dArray restTransforms;
    PXR_NS::VtArray<PXR_NS::GfMatrix4f> inverseBindMatricesFloat; // used for import
    PXR_NS::VtMatrix4dArray inverseBindTransforms;                // used for export
    PXR_NS::VtMatrix4dArray bindTransforms;
    // One SkeletonAnimation imported per animation track.
    // During the import/export process, tracks are separated.
    // Before converting UsdData to USD, tracks will be joined
    std::vector<SkeletonAnimation> skeletonAnimations;
    // We share one set of animatedJoints across all tracks so that it is easy to join & split
    // tracks
    PXR_NS::VtTokenArray animatedJoints; // could be a subset of joints
};

/// \ingroup utils_layer
struct USDFFUTILS_API AnimationTrack
{
    std::string name;
    std::string displayName;

    float minTime = static_cast<float>(std::numeric_limits<int>::max());
    float maxTime = 0;
    float offsetToJoinedTimeline = 0;
    bool hasTimepoints = false;
};

enum USDFFUTILS_API ImageFormat
{
    ImageFormatUnknown,
    ImageFormatBmp,
    ImageFormatExr,
    ImageFormatJpg,
    ImageFormatPng,
    ImageFormatPsd,
    ImageFormatTga,
    ImageFormatTiff,
    ImageFormatWebp,
    ImageFormatHdr,
};

struct USDFFUTILS_API ImageAsset
{
    // name acts like a display name, whereas uri is the string used in brackets in unresolved USD
    // packages. (example: if USD has @asset.fbx[image.png]@, uri would be image.png)
    std::string name;
    std::string uri;
    ImageFormat format = ImageFormatUnknown;
    std::vector<uint8_t> image;
};
USDFFUTILS_API ImageFormat
getFormat(const std::string& extension);
USDFFUTILS_API std::string
getFormatExtension(ImageFormat format);

// Map an image MIME type (e.g. "image/png") to an ImageFormat. Returns
// ImageFormatUnknown for an unmapped or empty spelling.
USDFFUTILS_API ImageFormat
getFormatFromMimeType(std::string_view mime);

enum USDFFUTILS_API LightType
{
    Disk,
    Rectangle,
    Sphere,
    Environment,
    Sun,
};

struct USDFFUTILS_API Light
{
    std::string name;
    std::string displayName;
    bool markedInvisible = false;

    LightType type;
    PXR_NS::GfVec3f color;
    PXR_NS::GfVec2f length; // Rect light dimensions.
    float intensity;
    float radius;
    float coneAngle;    // Control the light spread for disk light.
    float coneFalloff;  // Control the cutoff for disk light.
    float angle;        // Angular size of distant/sun light.
    ImageAsset texture; // IBL texture.
};

constexpr PXR_NS::GfVec4f kDefaultTexScale = PXR_NS::GfVec4f(1.0f);
constexpr PXR_NS::GfVec4f kDefaultTexBias = PXR_NS::GfVec4f(0.0f);
constexpr float kDefaultUvRotation = 0.0f;
constexpr PXR_NS::GfVec2f kDefaultUvScale = PXR_NS::GfVec2f(1.0f);
constexpr PXR_NS::GfVec2f kDefaultUvTranslation = PXR_NS::GfVec2f(0.0f);

// In order to decode tangent space normals from a normal map that is stored as [0,1] colors, the
// `n = 2*c - 1` formula is applied. As scale and bias on the texture node, this manifests as these
// constants.
//
// Note that there are two common encoding convention. The one used by USD and MaterialX is the
// OpenGL convention. The DirectX convention has the green/y coordinate flipped.
constexpr PXR_NS::GfVec4f kOpenGLNormalTexScale = PXR_NS::GfVec4f(2.0f, 2.0f, 2.0f, 1.0f);
constexpr PXR_NS::GfVec4f kOpenGLNormalTexBias = PXR_NS::GfVec4f(-1.0f, -1.0f, -1.0f, 0.0f);
constexpr PXR_NS::GfVec4f kDirectXNormalTexScale = PXR_NS::GfVec4f(2.0f, -2.0f, 2.0f, 1.0f);
constexpr PXR_NS::GfVec4f kDirectXNormalTexBias = PXR_NS::GfVec4f(-1.0f, 1.0f, -1.0f, 0.0f);

/// \ingroup utils_materials
/// \brief Material Input data
struct USDFFUTILS_API Input
{
    PXR_NS::VtValue value;
    int image = -1;
    int uvIndex = 0;
    PXR_NS::TfToken channel;
    PXR_NS::TfToken wrapS;
    PXR_NS::TfToken wrapT;
    PXR_NS::TfToken minFilter;
    PXR_NS::TfToken magFilter;
    PXR_NS::TfToken colorspace;
    PXR_NS::GfVec4f scale = kDefaultTexScale;
    PXR_NS::GfVec4f bias = kDefaultTexBias;
    float uvRotation = kDefaultUvRotation;
    PXR_NS::GfVec2f uvScale = kDefaultUvScale;
    PXR_NS::GfVec2f uvTranslation = kDefaultUvTranslation;

    bool isEmpty() const;
    int numChannels() const;
    bool isZeroInput() const;
    bool isZeroTexture() const;
    bool isZeroValue() const;
    bool hasDefaultScaleAndBias() const
    {
        return scale == kDefaultTexScale && bias == kDefaultTexBias;
    }
    bool hasDefaultTransform() const
    {
        return uvRotation == kDefaultUvRotation && uvScale == kDefaultUvScale &&
               uvTranslation == kDefaultUvTranslation;
    }
};

/// \ingroup utils_materials
/// \brief Material data
struct USDFFUTILS_API Material
{
    std::string name;
    std::string displayName;

    // Import of transmission from GLTF can activate the clearcoat lobe to model tinting of
    // transmission, which ASM doesn't do automatically. If this was activated on import, we do
    // not want to export clearcoat to GLTF again.
    bool clearcoatModelsTransmissionTint = false;

    // Since USD doesn't support glTF unlit materials, we convert them on import to emissive. We
    // keep this information, and store it as metadata in the file, so we can convert it back on
    // export
    bool isUnlit = false;

    Input useSpecularWorkflow;
    Input diffuseColor;
    Input emissiveColor;
    Input specularLevel;
    Input specularColor;
    Input normal;
    Input normalScale;
    Input metallic;
    Input roughness;
    Input clearcoat;
    Input clearcoatColor;
    Input clearcoatRoughness;
    Input clearcoatIor;
    Input clearcoatSpecular;
    Input clearcoatNormal;
    Input sheenColor;
    Input sheenRoughness;
    Input anisotropyLevel;
    Input anisotropyAngle;
    Input opacity;
    Input opacityThreshold;
    Input displacement;
    Input occlusion;
    Input ior;
    Input transmission;
    Input volumeThickness;
    Input absorptionDistance;
    Input absorptionColor;
    Input scatteringDistance;
    Input scatteringColor;
    Input scatteringDistanceScale;

    // AdobeStandardMaterial 4.0 inputs with no UsdPreviewSurface or OpenPBR counterpart. They are
    // written only to the ASM network, value for value, and the ASM reader doesn't populate them.
    // combineNormalAndHeight and scatter are bool flags and only accept a constant.
    Input combineNormalAndHeight;
    Input displacementScale; // ASM heightScale
    Input displacementLevel; // ASM heightLevel
    Input emissiveIntensity;
    Input sheenOpacity;
    Input dispersion;
    Input scatter;
    Input scatteringRedShift;
    Input scatteringRayleigh;
    Input clearcoatNormalScale; // ASM coatNormalScale
    Input volumeThicknessScale;

    // Pass-through attributes, keyed by namespaced attribute name. Entries with an invalid name,
    // a type mismatch, or a name the writer already authored on the prim are skipped.
    std::map<std::string, CustomAttribute> customAttributes;
};

/// @brief OpenPBR material struct
/// This is based on OpenPBR 1.0
/// https://github.com/AcademySoftwareFoundation/OpenPBR/blob/44fe76650880914980402221672446ad44df15bd/reference/open_pbr_surface.mtlx
///
/// The latest version can be found here (currently at 1.1)
/// https://github.com/AcademySoftwareFoundation/OpenPBR/blob/main/reference/open_pbr_surface.mtlx
///
/// Note that there are additions at the bottom that are not from the OpenPBR spec, but that are
/// useful extensions to carry additional information that is important for the transcoding of
/// materials, especially for the backwards compatibility with ASM.
struct USDFFUTILS_API OpenPbrMaterial
{
    std::string name;
    std::string displayName;

    // Note, the naming convention here follows the OpenPBR input names
    Input base_weight;
    Input base_color;
    Input base_diffuse_roughness;
    Input base_metalness;
    Input specular_weight;
    Input specular_color;
    Input specular_roughness;
    Input specular_ior;
    Input specular_roughness_anisotropy;
    Input transmission_weight;
    Input transmission_color;
    Input transmission_depth;
    Input transmission_scatter;
    Input transmission_scatter_anisotropy;
    Input transmission_dispersion_scale;
    Input transmission_dispersion_abbe_number;
    Input subsurface_weight;
    Input subsurface_color;
    Input subsurface_radius;
    Input subsurface_radius_scale;
    Input subsurface_scatter_anisotropy;
    Input fuzz_weight;
    Input fuzz_color;
    Input fuzz_roughness;
    Input coat_weight;
    Input coat_color;
    Input coat_roughness;
    Input coat_roughness_anisotropy;
    Input coat_ior;
    Input coat_darkening;
    Input thin_film_weight;
    Input thin_film_thickness;
    Input thin_film_ior;
    Input emission_luminance;
    Input emission_color;
    Input geometry_opacity;
    Input geometry_thin_walled;
    Input geometry_normal;
    Input geometry_coat_normal;
    Input geometry_tangent;
    Input geometry_coat_tangent;

    /// The OpenPBR spec is only concerned with BXDF properties and hence does not have a
    /// displacement input. But this can be expressed in MaterialX via displacement shader and
    /// directly in other material models.
    Input displacement;

    /// An occlusion signal is sometimes available for renderers that do implement their own global
    /// illumination
    Input occlusion;

    /// This is an ASM concept, which is hard to express in OpenPBR as the anisotropy direction is
    /// derived from the tangent and not a texturable input of the angle.
    /// We're keeping this for now until we have an actual transfer mechanism.
    Input anisotropyAngle;

    /// This is an ASM concept, to control the strength of the specular reflection of the coat.
    /// In OpenPBR some of this control is available via the coat_ior, but the equation is not
    /// trivial and coat_ior or coatSpecularLevel could be a constant or textured
    Input coatSpecularLevel;

    /// This is an ASM concept, with no correspondence in OpenPBR. It is designed for real-time
    /// rasterizers to have an approximate notion of the depth of a absorbing/scattering object.
    Input volumeThickness;

    /// This is an ASM concept, which can also be expressed via the scale of the normal Input.
    /// We have it here for backwards compatibility, but should consider removing it.
    float normalScale = 1.0f;

    /// This is a flag used by UsdPreviewSurface to switch between a metallic workflow, where the
    /// specular color is derived from the base_color and a workflow that has an explicit
    /// specular_color.
    bool useSpecularWorkflow = false;

    /// This float value is used by UsdPreviewSurface to express alpha masking based on an opacity
    /// texture that is thresholded by this value. If this is zero, normal opacity is used. If this
    /// larger than 0.0 the masking will be used. This maps to the alphaCutoff value in GLTF.
    float opacityThreshold = 0.0f;

    // Marks a coat generated from glTF volume surface tint. Export can restore the original
    // base tint instead of a coat when the generated properties still match the base surface.
    bool clearcoatModelsTransmissionTint = false;

    // Since USD doesn't support glTF unlit materials, we convert them on import to emissive. We
    // keep this information, and store it as metadata in the file, so we can convert it back on
    // export
    bool isUnlit = false;

    // Pass-through attributes, keyed by namespaced attribute name. Entries with an invalid name,
    // a type mismatch, or a name the writer already authored on the prim are skipped.
    std::map<std::string, CustomAttribute> customAttributes;
};

/// \ingroup utils_layer
/// \brief An aggregation of different caches of USD data.
/// * During export, layerRead dumps data from the USD stage into this struct, for exporters to take
///   and author data in their file formats of origin.
/// * During import, importers dump data from their file formats of origin into this struct, for
///   layerWrite to take and author data in the USD stage.
struct USDFFUTILS_API UsdData
{
    // Layer metadata
    // Note, upAxis and metersPerUnit are left intentially empty, so that they only get authored
    // if that information is actually available to the plugin.
    PXR_NS::TfToken upAxis;
    double metersPerUnit = 0.0;
    std::string doc;
    PXR_NS::VtDictionary metadata;
    bool hasAnimations = false;
    std::vector<AnimationTrack> animationTracks;
    double timeCodesPerSecond = 24;
    std::set<std::string> importedFileNames; // import only- to be added to metadata

    std::vector<int> rootNodes;
    std::vector<Node> nodes;
    std::vector<Mesh> meshes;
    std::vector<Curve> curves;
    std::vector<Camera> cameras;
    std::vector<NurbData> nurbs;
    std::vector<ImageAsset> images;
    std::vector<Light> lights;
    std::vector<Material> materials;
    std::vector<OpenPbrMaterial> openPbrMaterials;
    std::vector<Skeleton> skeletons;
    std::vector<NgpData> ngps;

    std::pair<int, Node&> addNode(int parent);
    std::pair<int, Node&> getParent(int parent);
    std::pair<int, Mesh&> addMesh();
    std::pair<int, Subset&> addSubset(int meshIndex);
    std::pair<int, Primvar<PXR_NS::GfVec3f>&> addColorSet(int meshIndex);
    std::pair<int, Primvar<float>&> addOpacitySet(int meshIndex);
    std::pair<int, Primvar<float>&> addExtraPointWidthSet(int meshIndex);
    std::pair<int, Primvar<float>&> addPointSHCoeffSet(int meshIndex);
    std::pair<int, Curve&> addCurve();
    std::pair<int, Material&> addMaterial();
    std::pair<int, OpenPbrMaterial&> addOpenPbrMaterial();
    void reserveImages(size_t count);
    std::pair<int, ImageAsset&> addImage();
    std::pair<int, Light&> addLight();
    std::pair<int, Camera&> addCamera();
    std::pair<int, Skeleton&> addSkeleton();
    std::pair<int, NgpData&> addNgp();
};

// Returns true if the Input has a constant value of supported type
// The final constant value is computed by applying the scale and bias to that value before it is
// returned.
template<typename T>
bool
getInputValue(const Input& input, T* value)
{
    if (!input.value.IsHolding<T>()) {
        return false;
    }

    T v = input.value.UncheckedGet<T>();

    if constexpr (std::is_same_v<T, float>) {
        *value = input.scale[0] * v + input.bias[0];
    } else if constexpr (std::is_same_v<T, PXR_NS::GfVec2f>) {
        *value = PXR_NS::GfVec2f(v[0] * input.scale[0] + input.bias[0],
                                 v[1] * input.scale[1] + input.bias[1]);
    } else if constexpr (std::is_same_v<T, PXR_NS::GfVec3f>) {
        *value = PXR_NS::GfVec3f(v[0] * input.scale[0] + input.bias[0],
                                 v[1] * input.scale[1] + input.bias[1],
                                 v[2] * input.scale[2] + input.bias[2]);
    } else if constexpr (std::is_same_v<T, PXR_NS::GfVec4f>) {
        *value = PXR_NS::GfVec4f(v[0] * input.scale[0] + input.bias[0],
                                 v[1] * input.scale[1] + input.bias[1],
                                 v[2] * input.scale[2] + input.bias[2],
                                 v[3] * input.scale[3] + input.bias[3]);
    } else {
        return false;
    }

    return true;
}

// Returns an inverted version of the input as if a scale=-1 and bias=1 were applied
USDFFUTILS_API Input
invertInput(const Input& in);

USDFFUTILS_API void
printMaterial(const std::string& header,
              const PXR_NS::SdfPath& path,
              const Material& material,
              const std::string& debugTag);

USDFFUTILS_API void
printOpenPbrMaterial(const std::string& header,
                     const PXR_NS::SdfPath& path,
                     const OpenPbrMaterial& material,
                     const std::string& debugTag);

USDFFUTILS_API void
printMesh(const std::string& header, const Mesh& mesh, const std::string& debugTag);

USDFFUTILS_API void
printCurve(const std::string& header, const Curve& curve, const std::string& debugTag);
// void printImage(const std::string& header, const SdfPath& path, const ImageAsset& image);
USDFFUTILS_API void
printSkeleton(const std::string& header,
              const PXR_NS::SdfPath& path,
              const Skeleton& skeleton,
              const std::string& debugTag);

/**
 * Given a USD object that has both a name and a display name parameter, get the name that most
 * closely matches the object's original name before being imported. If the original name had to
 * be sanitized to be a valid USD identifier, the original name is stored in the displayName field
 * and will be returned. If both are available, the display name is returned.
 *
 * @tparam T A USD object that must have properties named "name" and "displayName"
 * @param usdObj The object whose name is queried
 *
 * @return The display name if one is present, otherwise the object's name
 */
template<typename T>
const std::string&
getNodeName(const T& usdObj)
{
    return usdObj.displayName.empty() ? usdObj.name : usdObj.displayName;
}

// Makes sure that siblings in the hierarchy have unique names and that the names are valid USD prim
// names
USDFFUTILS_API void
uniquifyNames(UsdData& data);

class USDFFUTILS_API UniqueNameEnforcer
{
    std::unordered_map<std::string, int> namesMap;

public:
    void enforceUniqueness(std::string& name, std::string* displayName = nullptr);
};

// Remove any brackets from the file name as they are used as sentinels in the asset resolver
// Currently only used by the GLTF plugin to adjust the file name of the image asset.
USDFFUTILS_API void
removeBrackets(std::string& name);

// Currently used by the FBX and OBJ plugins whose color space data may either be linear
// or sRGB.  This checks if the outputColorSpace if specifically set, if not, it will
// check the USD metatadata for the original color space.
USDFFUTILS_API bool
shouldConvertToSRGB(const UsdData& usd, const std::string& outputColorSpace);

/**
 * Remove normals of length 0 from the mesh if those normals are part of vertices of degenerate
 * triangles.
 *
 * A warning is issued if 0 length normals are encountered which are part of non-degenerate
 * triangles or non-triangle faces, but those normals are not removed.
 *
 * @param mesh The mesh to be modified. Note that this mesh is directly modified in place.
 */
USDFFUTILS_API void
trimDegenerateNormals(Mesh& mesh);
}
