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

#include "testAssetHelpers.h"

#include <ipc/sharedMemory.h>
#include <sandbox/protocol/assetReader.h>
#include <sandbox/protocol/assetSerializerUtil.h> // AssetMap
#include <sandbox/protocol/assetWriter.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

using namespace adobe::usd::sandbox;
using adobe::usd::sandbox::testutil::makeAsset;
namespace ipc = adobe::usd::ipc;

namespace {

// Write a valid region with the real AssetWriter. Size is available via shm->GetSize().
std::unique_ptr<ipc::SharedMemory>
writeRegion(const AssetMap& assets)
{
    auto shm = ipc::CreateSharedMemory();
    AssetWriter writer(*shm, assets); // computes required size in its ctor
    EXPECT_TRUE(shm->Create(ipc::MakeSharedMemoryName("AssetSer_"), writer.GetSize()));
    EXPECT_TRUE(writer.WriteAssetsToSharedMemory());
    return shm;
}

// Return a smaller shm holding the first newSize bytes of `full` (raw prefix copy, no
// format knowledge). newSize must be < full.GetSize() to actually truncate.
std::unique_ptr<ipc::SharedMemory>
copyTruncated(ipc::SharedMemory& full, size_t newSize)
{
    EXPECT_LT(newSize, full.GetSize())
      << "copyTruncated newSize is >= the region size, so no truncation would occur";
    std::vector<char> buf(newSize);
    EXPECT_TRUE(full.Read(0, buf.data(), newSize));
    auto shm = ipc::CreateSharedMemory();
    EXPECT_TRUE(shm->Create(ipc::MakeSharedMemoryName("AssetSer_"), newSize));
    EXPECT_TRUE(shm->Write(buf.data(), newSize, 0));
    return shm;
}

} // namespace

// Happy path: a full valid region delivers every asset.
TEST(AssetSerialization, HappyRoundTrip)
{
    AssetMap assets = {
        { "a.usdc", makeAsset("AAAA") },
        { "b.png", makeAsset("BBBBBBBB") },
    };
    auto shm = writeRegion(assets);
    AssetReader reader(*shm);

    std::vector<std::string> delivered;
    const bool ok = reader.ProcessAssetsFromSharedMemory(
      [&](const std::string& path, const std::shared_ptr<PXR_NS::ArAsset>&) -> bool {
          delivered.push_back(path);
          return true;
      },
      "a.usdc");
    EXPECT_TRUE(ok);
    EXPECT_EQ(delivered.size(), 2u);
}

// Catastrophic: truncating below the table of contents breaks enumeration entirely.
TEST(AssetSerialization, CatastrophicTocReportsFailure)
{
    AssetMap assets = { { "a", makeAsset("AAAA") }, { "b", makeAsset("BBBB") } };
    auto full = writeRegion(assets);
    auto shm = copyTruncated(*full, 4); // < sizeof(numAssets)
    AssetReader reader(*shm);

    bool called = false;
    const bool ok = reader.ProcessAssetsFromSharedMemory(
      [&](const std::string&, const std::shared_ptr<PXR_NS::ArAsset>&) -> bool {
          called = true;
          return true;
      },
      "a");
    EXPECT_FALSE(ok);
    EXPECT_FALSE(called);
}

// The required asset is not present in the region at all: the transfer must fail
// before any dependency callback runs.
TEST(AssetSerialization, RequiredAssetAbsentFails)
{
    AssetMap assets = {
        { "a.png", makeAsset("AAAA") },
        { "b.png", makeAsset("BBBB") },
    };
    auto shm = writeRegion(assets);
    AssetReader reader(*shm);

    bool called = false;
    const bool ok = reader.ProcessAssetsFromSharedMemory(
      [&](const std::string&, const std::shared_ptr<PXR_NS::ArAsset>&) -> bool {
          called = true;
          return true;
      },
      "InMemory://absent.usdc");
    EXPECT_FALSE(ok);
    EXPECT_FALSE(called); // no partial processing -- required asset is checked first
}

// The required asset is present but the callback rejects it (e.g. a write failure): the
// transfer must fail and never fall through to the dependency loop.
TEST(AssetSerialization, RequiredCallbackFailureFails)
{
    AssetMap assets = {
        { "main.usdc", makeAsset("AAAA") },
        { "texture.png", makeAsset("BBBB") },
    };
    auto shm = writeRegion(assets);
    AssetReader reader(*shm);

    std::vector<std::string> delivered;
    const bool ok = reader.ProcessAssetsFromSharedMemory(
      [&](const std::string& path, const std::shared_ptr<PXR_NS::ArAsset>&) -> bool {
          delivered.push_back(path);
          return path != "main.usdc";
      },
      "main.usdc");
    EXPECT_FALSE(ok);
    EXPECT_EQ(delivered.size(), 1u); // only the required asset was attempted, no dependencies
}

// A dependency callback failure is best-effort: the required asset and the other
// dependencies still get delivered, and the overall transfer still succeeds.
TEST(AssetSerialization, DependencyCallbackFailureIsBestEffort)
{
    AssetMap assets = {
        { "main.usdc", makeAsset("AAAA") },
        { "good.png", makeAsset("BBBB") },
        { "bad.png", makeAsset("CCCC") },
    };
    auto shm = writeRegion(assets);
    AssetReader reader(*shm);

    std::vector<std::string> delivered;
    const bool ok = reader.ProcessAssetsFromSharedMemory(
      [&](const std::string& path, const std::shared_ptr<PXR_NS::ArAsset>&) -> bool {
          if (path == "bad.png") {
              return false;
          }
          delivered.push_back(path);
          return true;
      },
      "main.usdc");
    EXPECT_TRUE(ok);
    EXPECT_EQ(delivered.size(), 2u); // main.usdc + good.png; bad.png skipped
    EXPECT_NE(std::find(delivered.begin(), delivered.end(), "main.usdc"), delivered.end());
    EXPECT_NE(std::find(delivered.begin(), delivered.end(), "good.png"), delivered.end());
}
