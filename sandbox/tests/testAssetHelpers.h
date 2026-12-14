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

#pragma once

#include <pxr/usd/ar/asset.h>
#include <pxr/usd/ar/inMemoryAsset.h>

#include <cstring>
#include <memory>
#include <string>

namespace adobe::usd::sandbox::testutil {
// Build a distinct, non-null in-memory ArAsset whose buffer outlives the asset.
inline std::shared_ptr<PXR_NS::ArAsset>
makeAsset(const std::string& content)
{
    std::shared_ptr<char> owned(new char[content.size()], std::default_delete<char[]>());
    std::memcpy(owned.get(), content.data(), content.size());
    // shared_ptr<char> converts implicitly to the shared_ptr<const char> FromBuffer expects.
    return std::static_pointer_cast<PXR_NS::ArAsset>(
      PXR_NS::ArInMemoryAsset::FromBuffer(owned, content.size()));
}
} // namespace adobe::usd::sandbox::testutil
