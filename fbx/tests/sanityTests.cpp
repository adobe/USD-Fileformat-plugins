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
#include <common_gtest_args.h>
#include <common_gtest_fs.h>
#include <fileformatutils/layerRead.h>
#include <fileformatutils/test.h>
#include <gtest/gtest.h>
#include <pxr/base/gf/math.h>
#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/resolver.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usd/usd/stage.h>

#include <cmath>
#include <fstream>

#include "util.h"

TEST(Sanity, LoadCube)
{
    PXR_NAMESPACE_USING_DIRECTIVE

    // Load an FBX
    UsdStageRefPtr stage = openAssetStage(assetDir + "SanityCube.fbx");
    ASSERT_TRUE(stage);
    UsdPrim mesh = stage->GetPrimAtPath(SdfPath("/SanityCube/Cube"));
    ASSERT_TRUE(mesh);
}

TEST(Sanity, ExportCube)
{
    PXR_NAMESPACE_USING_DIRECTIVE

    FbxScene* scene = getFbxSceneFromUsd(assetDir + "cube.usd");
    ASSERT_TRUE(scene);

    // Start the recursive traversal from the root node
    std::vector<std::string> paths = getFbxNodePaths(scene);

    // Check if the expected path exist in the FBX scene
    ASSERT_TRUE(std::find(paths.begin(), paths.end(), "/RootNode/Cube") != paths.end());

    // Cleanup
    scene->Destroy();
}

PXR_NAMESPACE_USING_DIRECTIVE

namespace {

struct FbxUvTransform
{
    GfVec2d translation{ 0.0 };
    double rotation = 0.0;
    GfVec2d scale{ 1.0 };
};

// The texture mapping the importer assumes, following Maya's interpretation of FBX textures:
// tc = T + S(s)·R(a)·uv, rotating counter-clockwise in degrees.
UvMapping
fbxUvMapping(const FbxUvTransform& t)
{
    return [t](const GfVec2f& uv) {
        const double a = GfDegreesToRadians(t.rotation);
        const double x = std::cos(a) * uv[0] - std::sin(a) * uv[1];
        const double y = std::sin(a) * uv[0] + std::cos(a) * uv[1];
        return GfVec2f(static_cast<float>(t.translation[0] + t.scale[0] * x),
                       static_cast<float>(t.translation[1] + t.scale[1] * y));
    };
}

// Writes an FBX with a textured quad whose diffuse texture has the given transform, and returns
// its path.
std::filesystem::path
writeTexturedQuadFbx(const std::filesystem::path& dir, const FbxUvTransform& t)
{
    writeSolidPng(dir / "texture.png", 2, 2, GfVec4f(0.5f, 0.5f, 0.5f, 1.0f));

    FbxManager* manager = FbxManager::Create();
    FbxIOSettings* ios = FbxIOSettings::Create(manager, IOSROOT);
    manager->SetIOSettings(ios);
    FbxScene* scene = FbxScene::Create(manager, "scene");

    FbxMesh* mesh = FbxMesh::Create(scene, "quad");
    mesh->InitControlPoints(4);
    const double corners[4][2] = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
    FbxGeometryElementUV* uvs = mesh->CreateElementUV("map1");
    uvs->SetMappingMode(FbxGeometryElement::eByControlPoint);
    uvs->SetReferenceMode(FbxGeometryElement::eDirect);
    mesh->BeginPolygon();
    for (int i = 0; i < 4; ++i) {
        mesh->SetControlPointAt(FbxVector4(corners[i][0], corners[i][1], 0.0), i);
        uvs->GetDirectArray().Add(FbxVector2(corners[i][0], corners[i][1]));
        mesh->AddPolygon(i);
    }
    mesh->EndPolygon();
    FbxGeometryElementMaterial* materialElement = mesh->CreateElementMaterial();
    materialElement->SetMappingMode(FbxGeometryElement::eAllSame);
    materialElement->SetReferenceMode(FbxGeometryElement::eIndexToDirect);
    materialElement->GetIndexArray().Add(0);

    FbxNode* node = FbxNode::Create(scene, "quad");
    node->SetNodeAttribute(mesh);
    scene->GetRootNode()->AddChild(node);
    FbxSurfaceLambert* material = FbxSurfaceLambert::Create(scene, "material");
    node->AddMaterial(material);

    FbxFileTexture* texture = FbxFileTexture::Create(scene, "texture");
    texture->SetFileName((dir / "texture.png").string().c_str());
    texture->SetTextureUse(FbxTexture::eStandard);
    texture->SetMappingType(FbxTexture::eUV);
    texture->SetMaterialUse(FbxFileTexture::eModelMaterial);
    texture->UVSet.Set("map1");
    texture->SetTranslation(t.translation[0], t.translation[1]);
    texture->SetRotation(0.0, 0.0, t.rotation);
    texture->SetScale(t.scale[0], t.scale[1]);
    material->Diffuse.ConnectSrcObject(texture);

    const std::filesystem::path path = dir / "texture_transform.fbx";
    FbxExporter* exporter = FbxExporter::Create(manager, "");
    EXPECT_TRUE(exporter->Initialize(path.string().c_str(), -1, ios));
    EXPECT_TRUE(exporter->Export(scene));
    exporter->Destroy();
    manager->Destroy();
    return path;
}

} // namespace

// Uniform scales and plain rotations convert exactly to UsdTransform2d and survive an export; a
// non-uniform scale with a rotation gets the nearest UsdTransform2d, which drops the shear.
TEST(Sanity, TextureTransformsMatchFbxConvention)
{
    using namespace adobe::usd;

    struct Case
    {
        std::string name;
        FbxUvTransform fbx;
        bool exact;
    };
    const std::vector<Case> cases = {
        { "Identity", {}, true },
        { "Offset", { GfVec2d(0.2, 0.1), 0.0, GfVec2d(1.0) }, true },
        { "Rotation", { GfVec2d(0.316987, -0.183013), 30.0, GfVec2d(1.0) }, true },
        { "Scale", { GfVec2d(0.0), 0.0, GfVec2d(2.0, 1.0) }, true },
        { "All", { GfVec2d(0.833975, -0.083013), 30.0, GfVec2d(2.0, 1.0) }, false },
    };
    for (const Case& c : cases) {
        SCOPED_TRACE(c.name);
        ScopedTempDir tmp;
        ASSERT_FALSE(tmp.path.empty());
        UsdStageRefPtr stage = openAssetStage(writeTexturedQuadFbx(tmp.path, c.fbx).string());
        ASSERT_TRUE(stage);
        UsdData imported;
        ASSERT_TRUE(readLayer(ReadLayerOptions{}, *stage->GetRootLayer(), imported, "import"));
        const Input* input = findTexturedBaseColor(imported);
        ASSERT_TRUE(input);

        if (!c.exact) {
            EXPECT_NEAR(input->uvRotation, 16.1021f, 1e-3f);
            EXPECT_TRUE(GfIsClose(input->uvScale, GfVec2f(1.80278f, 1.10940f), 1e-4));
            EXPECT_TRUE(GfIsClose(input->uvTranslation, GfVec2f(c.fbx.translation), 1e-6));
            continue;
        }
        const UvMapping expected = fbxUvMapping(c.fbx);
        EXPECT_TRUE(assertSameUvMapping(expected, [input](const GfVec2f& uv) {
            return evalUsdTransform2d(uv, input->uvRotation, input->uvScale, input->uvTranslation);
        }));
        if (!input->hasDefaultTransform()) {
            EXPECT_TRUE(assertUvTransformNodesMatch(stage->GetPseudoRoot(), expected));
        }

        const auto exportPath = tmp.path / "exported.fbx";
        ASSERT_TRUE(stage->Export(exportPath.string()));
        FbxScene* exported = FbxLoaderSingleton::getInstance().loadScene(exportPath.string());
        ASSERT_TRUE(exported);
        FbxFileTexture* texture = nullptr;
        for (int i = 0; i < exported->GetTextureCount() && !texture; ++i) {
            texture = FbxCast<FbxFileTexture>(exported->GetTexture(i));
        }
        ASSERT_TRUE(texture);
        EXPECT_NEAR(texture->GetTranslationU(), c.fbx.translation[0], 1e-5);
        EXPECT_NEAR(texture->GetTranslationV(), c.fbx.translation[1], 1e-5);
        EXPECT_NEAR(texture->GetRotationW(), c.fbx.rotation, 1e-4);
        EXPECT_NEAR(texture->GetScaleU(), c.fbx.scale[0], 1e-5);
        EXPECT_NEAR(texture->GetScaleV(), c.fbx.scale[1], 1e-5);
        exported->Destroy();
    }
}
