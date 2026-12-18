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

#include "testAssetHelpers.h"

#include <sandbox/platformConfig.h>
#include <sandbox/utilities/sandboxAssetCache.h>

#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/inMemoryAsset.h>

#include <gtest/gtest.h>

#include <cstring>
#include <memory>
#include <string>
#include <vector>

using adobe::usd::sandbox::canonicalKey;
using adobe::usd::sandbox::SandboxAssetCache;
using adobe::usd::sandbox::testutil::makeAsset;

// ---------------------------------------------------------------------------
// Direct canonicalKey() tests
//
// The central guarantee is that two spellings of the same path collapse to the same key. Backslash
// handling is Windows-only: on POSIX a backslash is an ordinary filename character (and `C:` is not
// a drive), so TfNormPath would not rewrite it and these inputs are not meaningful. The Windows-
// specific cases are therefore guarded; idempotence is a platform-independent property.
// ---------------------------------------------------------------------------

#if SANDBOX_IS_WINDOWS

// Cross-separator: a package-relative key spelled with backslashes must canonicalize to exactly the
// same key as the forward-slash spelling, so a producer storing one finds it under the other.
TEST(CanonicalKey, CrossSeparatorPackageRelative)
{
    EXPECT_EQ(canonicalKey("C:\\foo\\bar.gltf[image.png]"),
              canonicalKey("C:/foo/bar.gltf[image.png]"));
}

// Cross-separator for a plain (non-package) path.
TEST(CanonicalKey, CrossSeparatorPlainPath)
{
    EXPECT_EQ(canonicalKey("C:\\foo\\bar.gltf"), canonicalKey("C:/foo/bar.gltf"));
}

// The package-relative inner path must survive normalization untouched and still be present in the
// canonical key (only the outer filesystem portion is normalized).
TEST(CanonicalKey, PreservesPackageInnerPath)
{
    const std::string key = canonicalKey("C:\\foo\\bar.gltf[image.png]");
    EXPECT_NE(key.find("[image.png]"), std::string::npos) << "inner path lost: " << key;
    EXPECT_NE(key.find("bar.gltf"), std::string::npos) << "outer path lost: " << key;
}

// UNC path: both separator spellings collapse to the same key, and the server/share/file segments
// and the inner path round-trip without corruption.
TEST(CanonicalKey, UncCrossSeparatorAndSegments)
{
    const std::string back = canonicalKey("\\\\server\\share\\file.gltf[image.png]");
    const std::string fwd = canonicalKey("//server/share/file.gltf[image.png]");
    EXPECT_EQ(back, fwd);
    for (const char* segment : { "server", "share", "file.gltf", "[image.png]" }) {
        EXPECT_NE(back.find(segment), std::string::npos)
          << "segment '" << segment << "' lost: " << back;
    }
}

// Drive-relative path (`C:foo\bar.gltf`, relative to the drive's current directory): the drive
// letter and the relative segments must not be corrupted by normalization.
TEST(CanonicalKey, DriveRelativePreserved)
{
    const std::string key = canonicalKey("C:foo\\bar.gltf");
    EXPECT_EQ(key.rfind("C:", 0), 0u) << "drive letter corrupted: " << key;
    EXPECT_NE(key.find("foo"), std::string::npos) << "relative segment lost: " << key;
    EXPECT_NE(key.find("bar.gltf"), std::string::npos) << "filename lost: " << key;
}

#endif // SANDBOX_IS_WINDOWS

// Idempotence: canonicalizing an already-canonical key is a no-op, so applying it twice equals
// applying it once. Holds on every platform; Windows-specific spellings are added under guard.
TEST(CanonicalKey, Idempotent)
{
    std::vector<std::string> inputs = {
        "/a/b/c.gltf",
        "/a/b/c.gltf[d.png]",
        "/a/./b/../b/c.gltf[d.png]",
    };
#if SANDBOX_IS_WINDOWS
    inputs.push_back("C:\\foo\\bar.gltf");
    inputs.push_back("C:\\foo\\bar.gltf[image.png]");
    inputs.push_back("\\\\server\\share\\file.gltf[image.png]");
    inputs.push_back("C:foo\\bar.gltf");
#endif
    for (const std::string& input : inputs) {
        const std::string once = canonicalKey(input);
        const std::string twice = canonicalKey(once);
        EXPECT_EQ(once, twice) << "not idempotent for input: " << input;
    }
}

// ---------------------------------------------------------------------------
// End-to-end cache round-trip tests through the public singleton API.
//
// SandboxAssetCache is a process-wide singleton with no clear(), so each test uses a unique path to
// avoid colliding with others and removes its own entry at the end.
// ---------------------------------------------------------------------------

#if SANDBOX_IS_WINDOWS

// Store with backslashes, retrieve with forward slashes (the producer/consumer mismatch this helper
// exists to fix), then retrieve with the original spelling, then remove.
TEST(SandboxAssetCacheRoundTrip, BackslashStoredFoundByForwardSlash)
{
    auto& cache = SandboxAssetCache::GetInstance();
    const std::string back = "C:\\rt_back\\bar.gltf[image.png]";
    const std::string fwd = "C:/rt_back/bar.gltf[image.png]";

    auto asset = makeAsset("asset-A");
    cache.AddImageToCache(back, asset);

    auto byFwd = cache.FindCachedAsset(fwd);
    ASSERT_NE(byFwd, nullptr) << "forward-slash lookup missed a backslash-stored key";
    EXPECT_EQ(byFwd.get(), asset.get());

    auto byBack = cache.FindCachedAsset(back);
    ASSERT_NE(byBack, nullptr);
    EXPECT_EQ(byBack.get(), asset.get());

    // Removing under either spelling clears the single canonical entry.
    cache.RemoveImageFromCache(fwd);
    EXPECT_EQ(cache.FindCachedAsset(back), nullptr);
    EXPECT_EQ(cache.FindCachedAsset(fwd), nullptr);
}

// The reverse direction: store with forward slashes, retrieve with backslashes.
TEST(SandboxAssetCacheRoundTrip, ForwardSlashStoredFoundByBackslash)
{
    auto& cache = SandboxAssetCache::GetInstance();
    const std::string fwd = "C:/rt_fwd/bar.gltf[image.png]";
    const std::string back = "C:\\rt_fwd\\bar.gltf[image.png]";

    auto asset = makeAsset("asset-B");
    cache.AddImageToCache(fwd, asset);

    auto byBack = cache.FindCachedAsset(back);
    ASSERT_NE(byBack, nullptr) << "backslash lookup missed a forward-slash-stored key";
    EXPECT_EQ(byBack.get(), asset.get());

    cache.RemoveImageFromCache(back);
    EXPECT_EQ(cache.FindCachedAsset(fwd), nullptr);
}

// A UNC key stored with backslashes round-trips through the cache via its forward-slash spelling
// without corruption.
TEST(SandboxAssetCacheRoundTrip, UncRoundTrip)
{
    auto& cache = SandboxAssetCache::GetInstance();
    const std::string back = "\\\\server\\rt_share\\file.gltf[image.png]";
    const std::string fwd = "//server/rt_share/file.gltf[image.png]";

    auto asset = makeAsset("asset-C");
    cache.AddImageToCache(back, asset);

    auto byFwd = cache.FindCachedAsset(fwd);
    ASSERT_NE(byFwd, nullptr) << "forward-slash UNC lookup missed a backslash-stored UNC key";
    EXPECT_EQ(byFwd.get(), asset.get());
    EXPECT_EQ(byFwd->GetSize(), asset->GetSize());

    cache.RemoveImageFromCache(fwd);
    EXPECT_EQ(cache.FindCachedAsset(back), nullptr);
}

#endif // SANDBOX_IS_WINDOWS
