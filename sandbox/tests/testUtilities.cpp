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

#include <sandbox/utilities/utilities.h>

#include <gtest/gtest.h>

#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/inMemoryAsset.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

PXR_NAMESPACE_USING_DIRECTIVE
using adobe::usd::sandbox::FindAndModifyAssetPaths;
using adobe::usd::sandbox::GetArAssets;
using adobe::usd::sandbox::NormalizePath;

namespace {

// Rewrite every visited asset value to "InMemory://<authored>" and record what was visited.
// If resolvedOut is given, also records the resolved path passed to the callback.
auto
makeRecordingRewriter(std::unordered_map<std::string, std::string>& visited,
                      std::unordered_map<std::string, std::string>* resolvedOut = nullptr)
{
    return [&visited, resolvedOut](
             const std::string& authored, const std::string& resolved, std::string& newName) {
        visited[authored] = authored;
        if (resolvedOut) {
            (*resolvedOut)[authored] = resolved;
        }
        newName = "InMemory://" + authored;
        return true;
    };
}

}

// A subverted worker can hide a reference in a time-sampled (animated) asset attribute that has no
// default value. The traversal must still visit that value and be able to rewrite it in place.
TEST(FindAndModifyAssetPaths, VisitsAndRewritesTimeSampledAssetValueWithNoDefault)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");
    SdfPrimSpecHandle prim = SdfPrimSpec::New(layer, "Prim", SdfSpecifierDef);
    SdfAttributeSpecHandle attr = SdfAttributeSpec::New(prim, "tex", SdfValueTypeNames->Asset);
    const SdfPath attrPath = attr->GetPath();

    // The reference lives ONLY in a time sample, never the default value.
    layer->SetTimeSample(attrPath, 0.0, VtValue(SdfAssetPath("hidden.png")));

    std::unordered_map<std::string, std::string> visited;
    FindAndModifyAssetPaths(layer, makeRecordingRewriter(visited));

    // Visited...
    ASSERT_EQ(visited.count("hidden.png"), 1u);

    // ...and rewritten in the time sample.
    VtValue sample;
    ASSERT_TRUE(layer->QueryTimeSample(attrPath, 0.0, &sample));
    ASSERT_TRUE(sample.IsHolding<SdfAssetPath>());
    EXPECT_EQ(sample.UncheckedGet<SdfAssetPath>().GetAssetPath(), "InMemory://hidden.png");
}

// Regression lock: the pre-existing default-value path keeps working unchanged.
TEST(FindAndModifyAssetPaths, StillVisitsAndRewritesDefaultAssetValue)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");
    SdfPrimSpecHandle prim = SdfPrimSpec::New(layer, "Prim", SdfSpecifierDef);
    SdfAttributeSpecHandle attr = SdfAttributeSpec::New(prim, "tex", SdfValueTypeNames->Asset);
    attr->SetDefaultValue(VtValue(SdfAssetPath("model.png")));

    std::unordered_map<std::string, std::string> visited;
    FindAndModifyAssetPaths(layer, makeRecordingRewriter(visited));

    ASSERT_EQ(visited.count("model.png"), 1u);
    EXPECT_EQ(attr->GetDefaultValue().UncheckedGet<SdfAssetPath>().GetAssetPath(),
              "InMemory://model.png");
}

// The callback receives the resolved (not just authored) asset path, so callers can locate the
// actual asset (e.g. to render a procedural texture) without re-resolving it themselves.
TEST(FindAndModifyAssetPaths, CallbackReceivesResolvedPath)
{
    SdfLayerRefPtr layer = SdfLayer::CreateAnonymous(".usda");
    SdfPrimSpecHandle prim = SdfPrimSpec::New(layer, "Prim", SdfSpecifierDef);
    SdfAttributeSpecHandle attr = SdfAttributeSpec::New(prim, "tex", SdfValueTypeNames->Asset);
    attr->SetDefaultValue(VtValue(SdfAssetPath("tex.png")));

    std::unordered_map<std::string, std::string> visited, resolved;
    FindAndModifyAssetPaths(layer, makeRecordingRewriter(visited, &resolved), *layer);

    ASSERT_EQ(resolved.count("tex.png"), 1u);
    EXPECT_NE(resolved["tex.png"].find("tex.png"), std::string::npos); // resolved against the layer
}

// A precomputed entry keyed by the InMemory name is returned as-is, without going through the
// resolver's OpenAsset.
TEST(GetArAssets, UsesPrecomputedAssetWhenPresent)
{
    std::unordered_map<std::string, std::string> assets = { { "InMemory://grx_baseColor.png",
                                                              "/does/not/matter" } };
    std::vector<uint8_t> data = { 1, 2, 3, 4 };
    std::shared_ptr<char> buf(new char[data.size()], std::default_delete<char[]>());
    std::memcpy(buf.get(), data.data(), data.size());
    std::unordered_map<std::string, std::shared_ptr<PXR_NS::ArAsset>> precomputedAssets = {
        { "InMemory://grx_baseColor.png",
          PXR_NS::ArInMemoryAsset::FromBuffer(std::shared_ptr<const char>(buf), data.size()) }
    };
    auto out = GetArAssets(assets, precomputedAssets);
    ASSERT_EQ(out.count("InMemory://grx_baseColor.png"), 1u);
    EXPECT_EQ(out["InMemory://grx_baseColor.png"]->GetSize(), 4u);
}

TEST(NormalizePath, ConvertsBackslashesInPlainPath)
{
    EXPECT_EQ(NormalizePath("C:\\Users\\foo\\bar.png"), "C:/Users/foo/bar.png");
}

TEST(NormalizePath, NormalizesOuterHalfButPreservesPackagedInner)
{
    // ArJoinPackageRelativePath backslash-escapes literal '[' and ']' inside the packaged
    // (bracketed) portion, e.g. a procedural texture's query parameters containing a JSON array.
    // A global backslash-to-slash replace would turn "\[" into "/[", breaking the packaged path's
    // own parser, so the packaged (inner) half is left untouched while the outer (filesystem) half
    // is still normalized.
    const std::string escapedInner =
      "/abs/CardBoard.sbsar[graphs/CardBoard/images?usage=baseColor#params={\"$outputsize\":"
      "\\[4,4\\]}]";
    EXPECT_EQ(NormalizePath(escapedInner), escapedInner);

    const std::string windowsOuter =
      "C:\\Users\\foo\\CardBoard.sbsar[graphs/CardBoard/images?usage=normal]";
    EXPECT_EQ(NormalizePath(windowsOuter),
              "C:/Users/foo/CardBoard.sbsar[graphs/CardBoard/images?usage=normal]");
}

TEST(NormalizePath, LeavesMalformedPackagePathUnchanged)
{
    // ArSplitPackageRelativePathOuter yields an empty half for "[foo]" (empty outer) or "pkg[]"
    // (empty inner). Rejoining an empty half returns the other half unwrapped, which would drop
    // the brackets entirely, so a malformed package path is left as-is.
    EXPECT_EQ(NormalizePath("[foo]"), "[foo]");
    EXPECT_EQ(NormalizePath("pkg[]"), "pkg[]");
}
