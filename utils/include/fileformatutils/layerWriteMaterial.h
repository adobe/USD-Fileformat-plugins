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
#include "api.h"
#include "layerWriteShared.h"
#include "sdfMaterialUtils.h"
#include <set>

namespace adobe::usd {

USDFFUTILS_API void
writeUsdPreviewSurface(WriteSdfContext& ctx,
                       const PXR_NS::SdfPath& materialPath,
                       const OpenPbrMaterial& material,
                       MaterialInputs& materialInputs);

USDFFUTILS_API void
writeAsmMaterial(WriteSdfContext& ctx,
                 const PXR_NS::SdfPath& materialPath,
                 const OpenPbrMaterial& material,
                 MaterialInputs& materialInputs);

/// Writes an AdobeStandardMaterial 4.0 network straight from a Material, value for value,
/// including the ASM-only inputs that have no OpenPBR counterpart.
USDFFUTILS_API void
writeAsmMaterial(WriteSdfContext& ctx,
                 const PXR_NS::SdfPath& materialPath,
                 const Material& material,
                 MaterialInputs& materialInputs);

}
