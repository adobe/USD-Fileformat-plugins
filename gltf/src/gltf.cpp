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
#include "gltf.h"
#include "debugCodes.h"
#include <algorithm>
#include <cctype>
#include <exception>
#include <fileformatutils/common.h>
#include <fileformatutils/neuralAssetsHelper.h>
#include <fileformatutils/pathUtils.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <pxr/base/tf/fileUtils.h>
#include <pxr/base/tf/pathUtils.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/usdSkel/utils.h>
#include <tiny_gltf.h>

// Defined in IMPLEMENTATION sector in tinygltf.h but needed here
namespace tinygltf {
std::string
base64_encode(unsigned char const*, unsigned int len);
std::string
base64_decode(std::string const& encoded_string);
}
using namespace PXR_NS;

namespace adobe::usd {
namespace {
const std::string base64Prefix = "data:application/octet-stream;base64,";
}

tinygltf::Buffer&
getBuffer(tinygltf::Model* gltf)
{
    if (gltf->buffers.empty()) {
        gltf->buffers.push_back(tinygltf::Buffer());
    }
    return gltf->buffers.back();
}

const tinygltf::Image*
getImage(const tinygltf::Model* model, size_t textureIndex)
{
    if (model == nullptr) {
        TF_WARN("Model is null.");
        return nullptr;
    }
    if (textureIndex >= model->textures.size()) {
        TF_WARN("Invalid texture index: %zu", textureIndex);
        return nullptr;
    }
    const tinygltf::Texture& texture = model->textures[textureIndex];
    if (texture.source < 0 || texture.source >= static_cast<int>(model->images.size())) {
        TF_WARN("Invalid texture source index: %d", texture.source);
        return nullptr;
    }
    const tinygltf::Image* image = &model->images[texture.source];
    return image;
}

// Load image data as-is to improve load times
bool
CustomLoadImageData(tinygltf::Image* image,
                    const int imageIndex,
                    std::string* error,
                    std::string* warning,
                    int requiredWidth,
                    int requiredHeight,
                    const unsigned char* bytes,
                    int size,
                    void* userData)
{
    // For a bufferView-backed image, tinygltf passes bytes = &buffer.data[bufferView.byteOffset]
    // and size = bufferView.byteLength. It validates the bufferView and buffer indices but does
    // NOT check that [byteOffset, byteOffset + byteLength) stays within the buffer, so a crafted
    // bufferView (offset/length past the buffer) makes the memcpy below read out of bounds.
    // Validate the range against the actual buffer size (reached via the model passed as userData)
    // and reject the image cleanly if it is out of range. Images loaded from a URI / data-URI have
    // bufferView == -1 and their bytes come from a tinygltf-managed buffer, so they skip this.
    if (size < 0) {
        if (error) {
            *error = "Image data size is negative";
        }
        return false;
    }
    const tinygltf::Model* model = static_cast<const tinygltf::Model*>(userData);
    if (model != nullptr && image->bufferView >= 0 &&
        static_cast<size_t>(image->bufferView) < model->bufferViews.size()) {
        const tinygltf::BufferView& bufferView = model->bufferViews[image->bufferView];
        if (bufferView.buffer < 0 ||
            static_cast<size_t>(bufferView.buffer) >= model->buffers.size()) {
            if (error) {
                *error = "Image bufferView references an invalid buffer";
            }
            return false;
        }
        const size_t bufferSize = model->buffers[bufferView.buffer].data.size();
        if (bufferView.byteOffset > bufferSize ||
            static_cast<size_t>(size) > bufferSize - bufferView.byteOffset) {
            if (error) {
                *error = "Image bufferView range is out of bounds for its buffer";
            }
            return false;
        }
    }
    image->as_is = true;
    image->image.resize(static_cast<size_t>(size));
    memcpy(image->image.data(), bytes, size);
    return true;
}

bool
CustomWriteImageData(const std::string* basepathString,
                     const std::string* filenameString,
                     const tinygltf::Image* image,
                     bool embedImages,
                     const tinygltf::URICallbacks* uriCallbacks,
                     std::string* outUri,
                     void* userData)
{
    const std::string& basepath = *basepathString;
    const std::string& filename = *filenameString;
    // Only applies to gltf. Glb embedded images should have been previously saved in a buffer.
    if (embedImages) {
        if (image->image.size()) {
            const std::string extension = TfGetExtension(filename);
            std::string header;
            if (extension == "png") {
                header = "data:image/png;base64,";
            } else if (extension == "jpg" || extension == "jpeg") {
                header = "data:image/jpeg;base64,";
            } else if (extension == "bmp") {
                header = "data:image/bmp;base64,";
            } else {
                TF_DEBUG_MSG(FILE_FORMAT_GLTF, "Unrecognized image format %s\n", extension.c_str());
                return false;
            }
            *outUri = header + tinygltf::base64_encode(image->image.data(), image->image.size());
        }
        // Both gltf and glb can save to a file
    } else {
        const std::string& outputFilename = basepath + "/" + filename;
        TfMakeDirs(basepath, -1, true); // maybe not needed
        std::ofstream file(outputFilename, std::ios::out | std::ios::binary);
        if (file.is_open()) {
            file.write(reinterpret_cast<const char*>(image->image.data()), image->image.size());
            *outUri = filename;
            return true;
        }
    }
    return true;
}

bool
preValidateGLB(const unsigned char* buffer, size_t bufferSize)
{
    // A valid GLB begins with a 12-byte header (magic, version, total length) followed by
    // an 8-byte JSON chunk header (length, type). Reject anything smaller before touching
    // the header, otherwise reading header[0] (bytes 0-3) and header[3] (bytes 12-15) on a
    // tiny or truncated buffer over-reads past the end of the allocation.
    constexpr size_t minGlbHeaderSize = 20;
    if (bufferSize < minGlbHeaderSize) {
        TF_WARN("Binary file too small to be a valid GLB (%zu bytes, need at least %zu)",
                bufferSize,
                minGlbHeaderSize);
        return false;
    }

    // GLB validation: check buffer size mismatch
    const uint32_t* header = reinterpret_cast<const uint32_t*>(buffer);

    // Check if GLB file (magic number 'glTF')
    if (header[0] != 0x46546C67) {
        TF_WARN("Binary file missing GLB magic number (got 0x%08x, expected 0x46546C67)",
                header[0]);
        return false; // Reject invalid binary files
    }

    // Get JSON chunk length and position
    uint32_t jsonChunkLength = header[3];
    size_t jsonStart = 20;

    // The JSON chunk must lie entirely within the buffer. Bound jsonChunkLength explicitly
    // before it is used as a length (the std::string construction below) or added to
    // jsonStart. Relying on the later "binChunkStart + 8 <= bufferSize" test alone is
    // silently 64-bit-only: on a 32-bit size_t, jsonStart + jsonChunkLength wraps, so a huge
    // jsonChunkLength can pass that guard and over-read buffer+20 for jsonChunkLength bytes.
    // bufferSize >= minGlbHeaderSize (20 == jsonStart) is guaranteed above, so the
    // subtraction cannot underflow.
    if (jsonChunkLength > bufferSize - jsonStart) {
        TF_WARN("GLB JSON chunk length (%u) exceeds buffer (%zu bytes available after the "
                "20-byte header) - file may be truncated or malicious",
                jsonChunkLength,
                bufferSize - jsonStart);
        return false;
    }

    size_t binChunkStart = jsonStart + jsonChunkLength;

    // If there's a binary chunk, check buffer size match
    if (binChunkStart + 8 <= bufferSize) {
        const uint32_t* binChunkHeader = reinterpret_cast<const uint32_t*>(buffer + binChunkStart);
        uint32_t actualBinSize = binChunkHeader[0];

        // Parse JSON for declared buffer.byteLength
        std::string jsonStr(reinterpret_cast<const char*>(buffer + jsonStart), jsonChunkLength);
        size_t buffersPos = jsonStr.find("\"buffers\"");
        if (buffersPos != std::string::npos) {
            size_t pos = jsonStr.find("\"byteLength\"", buffersPos);
            if (pos != std::string::npos) {
                pos = jsonStr.find(":", pos);
                if (pos != std::string::npos) {
                    // byteLength comes from attacker-controlled JSON text; std::stoul throws
                    // std::invalid_argument / std::out_of_range on non-numeric or oversized
                    // input, and this validation runs before any exception handler, so guard
                    // it and fail cleanly rather than letting it escape and call terminate.
                    // std::stoul returns unsigned long (64-bit on LP64), so a value in
                    // (UINT32_MAX, ULONG_MAX] does NOT throw out_of_range - it would silently
                    // truncate under static_cast<uint32_t> and could be forged to match
                    // actualBinSize, slipping a bogus buffer past the sizeDiff check below.
                    // Reject anything beyond uint32_t range explicitly before the cast.
                    uint32_t declaredBufSize = 0;
                    try {
                        // std::stoul silently accepts a leading sign: strtoul parses a
                        // negative like "-18446744073709551612" as an unsigned wraparound
                        // rather than throwing, so a bogus byteLength could slip past the
                        // range/size checks below. Reject anything whose first non-space
                        // character is not an ASCII digit before parsing.
                        std::string byteLengthStr = jsonStr.substr(pos + 1);
                        size_t firstNonSpace = byteLengthStr.find_first_not_of(" \t\r\n");
                        if (firstNonSpace == std::string::npos ||
                            !std::isdigit(
                              static_cast<unsigned char>(byteLengthStr[firstNonSpace]))) {
                            TF_WARN("GLB buffer byteLength must be a non-negative integer");
                            return false;
                        }
                        unsigned long parsedBufSize = std::stoul(byteLengthStr);
                        if (parsedBufSize > std::numeric_limits<uint32_t>::max()) {
                            TF_WARN("GLB buffer byteLength (%lu) exceeds the uint32_t GLB chunk "
                                    "size limit - file may be malicious",
                                    parsedBufSize);
                            return false;
                        }
                        declaredBufSize = static_cast<uint32_t>(parsedBufSize);
                    } catch (const std::exception& e) {
                        TF_WARN("Failed to parse buffer byteLength from GLB JSON: %s", e.what());
                        return false;
                    }

                    // GLB chunks are padded to 4-byte boundaries
                    // https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#glb-stored-buffer
                    // Reject if mismatch exceeds alignment padding (potential size attack)
                    int sizeDiff =
                      static_cast<int>(actualBinSize) - static_cast<int>(declaredBufSize);
                    if (sizeDiff < 0 || sizeDiff >= 4) {
                        TF_WARN("Buffer size mismatch beyond alignment padding: JSON declares %u "
                                "bytes, binary chunk is %u bytes (diff: %d)",
                                declaredBufSize,
                                actualBinSize,
                                sizeDiff);
                        return false;
                    }
                }
            }
        }
    }

    return true;
}

namespace {

// Upper bound on the size of any single external buffer/image file tinygltf will read.
// Replaces the upstream default of 2 GB.
constexpr size_t MAX_EXTERNAL_FILE_SIZE = static_cast<size_t>(512) * 1024 * 1024;

// Reject external-resource URIs that could reach files outside the asset's base directory.
//
// Known limitations (threat-model boundaries, accepted by design):
//   (a) This is a purely lexical string check on the declared URI. It does NOT resolve
//       symlinks: a file that lives inside baseDir but is itself a symlink pointing outside it
//       will still be read. Containing symlinks within baseDir is left to the surrounding
//       sandbox / asset resolver, not to this check.
//   (b) When baseDir is empty (glTF embedded in a usdz package, or ReadFromString) there is no
//       trusted directory to resolve a relative external file against, so EVERY external
//       resource is rejected — not just the unsafe ones. This is an intentional narrowing: only
//       self-contained (data:-embedded) assets are supported on those paths.
bool
isUnsafeExternalUri(const std::string& uri, const std::string& baseDir)
{
    if (uri.empty()) {
        return true;
    }
    // See limitation (b) above: with no base directory there is no safe location to resolve an
    // external file against, so reject every external resource.
    if (baseDir.empty()) {
        return true;
    }
    return hasControlCharacters(uri) || hasRemoteScheme(uri) || isAbsolutePathFromAnyOS(uri) ||
           hasParentTraversal(uri);
}

struct GltfUriValidationData
{
    std::string baseDir;
};

// tinygltf URICallbacks::decode override. Invoked for every external (non-data:) buffer and
// image URI before tinygltf resolves it from disk. Percent-decodes first so encoded traversal
// (e.g. %2e%2e) cannot bypass the checks, then rejects unsafe URIs. Returning false makes
// tinygltf skip the image (non-fatal) or fail the buffer load, rather than reading the file.
bool
validatingUriDecode(const std::string& in_uri, std::string* out_uri, void* userData)
{
    const auto* validation = static_cast<const GltfUriValidationData*>(userData);

    std::string decoded;
    if (!tinygltf::URIDecode(in_uri, &decoded, nullptr)) {
        decoded = in_uri;
    }

    if (isUnsafeExternalUri(decoded, validation->baseDir)) {
        TF_WARN("Rejected unsafe external resource URI in glTF import");
        return false;
    }

    *out_uri = decoded;
    return true;
}

} // anonymous namespace

bool
readGltfFromMemory(tinygltf::Model& gltf,
                   const std::string& baseDir,
                   bool isAscii,
                   const char* buffer,
                   size_t bufferSize)
{
    // Pre-validate GLB structure before tinygltf processes it
    if (!isAscii && !preValidateGLB(reinterpret_cast<const unsigned char*>(buffer), bufferSize)) {
        TF_WARN("GLB pre-validation failed - file may be malicious");
        return false;
    }

    tinygltf::TinyGLTF loader;
    // Pass the model as user data so CustomLoadImageData can bounds-check a bufferView-backed
    // image's byte range against the actual buffer size before copying.
    loader.SetImageLoader(CustomLoadImageData, &gltf);

    // Validate every external-resource URI before tinygltf reads it from disk, guarding against
    // path traversal, absolute/UNC paths and remote schemes (arbitrary file read + exfiltration).
    GltfUriValidationData uriValidationData{ baseDir };
    tinygltf::URICallbacks uriCallbacks;
    uriCallbacks.encode = nullptr;
    uriCallbacks.decode = validatingUriDecode;
    uriCallbacks.user_data = &uriValidationData;
    loader.SetURICallbacks(uriCallbacks);

    // Bound the size of any external file tinygltf will read (upstream default is 2 GB).
    loader.SetMaxExternalFileSize(MAX_EXTERNAL_FILE_SIZE);

    std::string err, warn;
    bool result = false;
    if (isAscii) {
        result =
          loader.LoadASCIIFromString(&gltf, &err, &warn, buffer, (unsigned int)bufferSize, baseDir);
    } else {
        result = loader.LoadBinaryFromMemory(
          &gltf, &err, &warn, (unsigned char*)buffer, (unsigned int)bufferSize, baseDir);
    }

    if (!warn.empty()) {
        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "Warning: %s\n", warn.c_str());
    }
    if (!err.empty()) {
        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "Error: %s\n", err.c_str());
    }
    if (!result) {
        TF_DEBUG_MSG(FILE_FORMAT_GLTF, "Failed to read glTF\n");
        return false;
    }

    return true;
}

bool
writeGltf(const WriteGltfOptions& options, tinygltf::Model& gltf, const std::string& filename)
{
    const std::string parentPath = TfGetPathName(filename);
    const std::string extension = TfGetExtension(filename);
    TfMakeDirs(parentPath, -1, true);
    bool binary = extension == "glb";
    tinygltf::TinyGLTF writer;
    writer.SetImageWriter(CustomWriteImageData, nullptr);
    return writer.WriteGltfSceneToFile(&gltf,
                                       filename,
                                       options.embedImages, // embedImages
                                       binary,              // embedBuffers
                                       true,                // prettyPrint
                                       binary               // writeBinary
    );
}

void
computeMinMax(const PXR_NS::VtArray<PXR_NS::GfVec3f>& values,
              PXR_NS::GfVec3f& minValues,
              PXR_NS::GfVec3f& maxValues)
{
    minValues = PXR_NS::GfVec3f(std::numeric_limits<float>::max());
    maxValues = PXR_NS::GfVec3f(std::numeric_limits<float>::lowest());
    for (size_t i = 0; i < values.size(); i++) {
        const PXR_NS::GfVec3f& value = values[i];
        minValues[0] = std::min(minValues[0], value[0]);
        minValues[1] = std::min(minValues[1], value[1]);
        minValues[2] = std::min(minValues[2], value[2]);
        maxValues[0] = std::max(maxValues[0], value[0]);
        maxValues[1] = std::max(maxValues[1], value[1]);
        maxValues[2] = std::max(maxValues[2], value[2]);
    }
}

void
printMatrix(const std::string& name, const PXR_NS::GfMatrix4d& m)
{
    std::cout << name << std::endl;
    std::cout << m[0][0] << ", " << m[1][0] << ", " << m[2][0] << ", " << m[3][0] << std::endl;
    std::cout << m[0][1] << ", " << m[1][1] << ", " << m[2][1] << ", " << m[3][1] << std::endl;
    std::cout << m[0][2] << ", " << m[1][2] << ", " << m[2][2] << ", " << m[3][2] << std::endl;
    std::cout << m[0][3] << ", " << m[1][3] << ", " << m[2][3] << ", " << m[3][3] << std::endl;
}

// USD stores in columns
void
copyMatrices(const PXR_NS::VtMatrix4dArray& matrices, std::vector<float>& values)
{
    values.resize(matrices.size() * 16);
    for (size_t i = 0; i < matrices.size(); i++) {
        const GfMatrix4d& m = matrices[i];
        values[16 * i] = m[0][0];
        values[16 * i + 1] = m[0][1];
        values[16 * i + 2] = m[0][2];
        values[16 * i + 3] = m[0][3];
        values[16 * i + 4] = m[1][0];
        values[16 * i + 5] = m[1][1];
        values[16 * i + 6] = m[1][2];
        values[16 * i + 7] = m[1][3];
        values[16 * i + 8] = m[2][0];
        values[16 * i + 9] = m[2][1];
        values[16 * i + 10] = m[2][2];
        values[16 * i + 11] = m[2][3];
        values[16 * i + 12] = m[3][0];
        values[16 * i + 13] = m[3][1];
        values[16 * i + 14] = m[3][2];
        values[16 * i + 15] = m[3][3];
    }
}

void
copyMatrix(const PXR_NS::GfMatrix4d& m, std::vector<double>& values)
{
    // std::cout << m[0][0] << ", " << m[0][1] << ", " << m[0][2] << ", " << m[0][3] << std::endl;
    // std::cout << m[1][0] << ", " << m[1][1] << ", " << m[1][2] << ", " << m[1][3] << std::endl;
    // std::cout << m[2][0] << ", " << m[2][1] << ", " << m[2][2] << ", " << m[2][3] << std::endl;
    // std::cout << m[3][0] << ", " << m[3][1] << ", " << m[3][2] << ", " << m[3][3] << std::endl;
    values.resize(16);
    values[0] = m[0][0];
    values[1] = m[0][1];
    values[2] = m[0][2];
    values[3] = m[0][3];
    values[4] = m[1][0];
    values[5] = m[1][1];
    values[6] = m[1][2];
    values[7] = m[1][3];
    values[8] = m[2][0];
    values[9] = m[2][1];
    values[10] = m[2][2];
    values[11] = m[2][3];
    values[12] = m[3][0];
    values[13] = m[3][1];
    values[14] = m[3][2];
    values[15] = m[3][3];
}

void
copyMatrix(const std::vector<double>& values, PXR_NS::GfMatrix4d& m)
{
    m[0][0] = values[0];
    m[0][1] = values[1];
    m[0][2] = values[2];
    m[0][3] = values[3];
    m[1][0] = values[4];
    m[1][1] = values[5];
    m[1][2] = values[6];
    m[1][3] = values[7];
    m[2][0] = values[8];
    m[2][1] = values[9];
    m[2][2] = values[10];
    m[2][3] = values[11];
    m[3][0] = values[12];
    m[3][1] = values[13];
    m[3][2] = values[14];
    m[3][3] = values[15];
}

void
decomposeMatrix(const PXR_NS::GfMatrix4d& m, tinygltf::Node& node)
{
    PXR_NS::GfVec3f translation;
    PXR_NS::GfQuatf rotation;
    PXR_NS::GfVec3h scale;
    PXR_NS::UsdSkelDecomposeTransform(m, &translation, &rotation, &scale);
    GfVec3f imaginary = rotation.GetImaginary();
    node.translation = std::vector<double>{ translation[0], translation[1], translation[2] };
    node.rotation =
      std::vector<double>{ imaginary[0], imaginary[1], imaginary[2], rotation.GetReal() };
    node.scale = std::vector<double>{ scale[0], scale[1], scale[2] };
}

template<typename T>
void
computeRange(tinygltf::Accessor& accessor, const void* data, int elementCount, int componentCount)
{
    std::vector<double> minValues(componentCount, std::numeric_limits<double>::max());
    std::vector<double> maxValues(componentCount, std::numeric_limits<double>::lowest());
    size_t entryCount = componentCount * elementCount;

    const T* values = reinterpret_cast<const T*>(data);
    for (size_t i = 0; i < entryCount; ++i) {
        double value = static_cast<double>(values[i]);
        size_t j = i % componentCount;
        minValues[j] = std::min(value, minValues[j]);
        maxValues[j] = std::max(value, maxValues[j]);
    }

    accessor.minValues = std::move(minValues);
    accessor.maxValues = std::move(maxValues);
}

template<typename T>
bool
suppressInvalidFloats(void* data, size_t numBytes)
{
    size_t numFloats = numBytes / sizeof(T);
    T* values = reinterpret_cast<T*>(data);
    bool foundInfiniteValue = false;
    for (size_t i = 0; i < numFloats; ++i) {
        if (!std::isfinite(values[i])) {
            values[i] = T(0);
            foundInfiniteValue = true;
        }
    }
    return foundInfiniteValue;
}

int
addAccessor(tinygltf::Model* gltf,
            const std::string& name,
            int target,
            int type,
            int componentType,
            int elementCount,
            const void* srcData,
            bool withRange)
{
    if (elementCount <= 0) {
        return -1;
    }

    int componentCount = tinygltf::GetNumComponentsInType(type);
    int componentSize = tinygltf::GetComponentSizeInBytes(componentType);
    tinygltf::Buffer& buffer = getBuffer(gltf);
    int currentSize = buffer.data.size();
    int extraBytes = currentSize % 4;
    int padding = extraBytes ? 4 - extraBytes : 0;
    int addedSize = componentCount * componentSize * elementCount;
    buffer.data.resize(currentSize + padding + addedSize);
    void* dstData = &buffer.data[currentSize + padding];
    memcpy(dstData, srcData, addedSize);

    // For float values we do a pass on the just copied data to suppress any non-finite values
    if (componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) {
        if (suppressInvalidFloats<float>(dstData, addedSize)) {
            TF_WARN("Float data for %s had invalid values", name.c_str());
        }
    } else if (componentType == TINYGLTF_COMPONENT_TYPE_DOUBLE) {
        if (suppressInvalidFloats<double>(dstData, addedSize)) {
            TF_WARN("Double data for %s had invalid values", name.c_str());
        }
    }

    tinygltf::BufferView bufferView;
    bufferView.name = name;
    bufferView.buffer = 0;
    bufferView.byteOffset = currentSize + padding;
    bufferView.byteLength = addedSize;
    bufferView.byteStride = 0; // tightly packed
    bufferView.target = target;
    int bufferViewIndex = gltf->bufferViews.size();
    gltf->bufferViews.push_back(bufferView);

    tinygltf::Accessor accessor;
    accessor.bufferView = bufferViewIndex;
    accessor.name = name;
    accessor.byteOffset = 0;
    accessor.normalized = false;
    accessor.componentType = componentType;
    accessor.count = elementCount;
    accessor.type = type;
    if (withRange) {
        // Note, we compute the range on the freshly copied data, since it might have been processed
        // relative to the source data
        switch (componentType) {
            case TINYGLTF_COMPONENT_TYPE_BYTE:
                computeRange<int8_t>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE:
                computeRange<uint8_t>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_SHORT:
                computeRange<int16_t>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT:
                computeRange<uint16_t>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_INT:
                computeRange<int32_t>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT:
                computeRange<uint32_t>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_FLOAT:
                computeRange<float>(accessor, dstData, elementCount, componentCount);
                break;
            case TINYGLTF_COMPONENT_TYPE_DOUBLE:
                computeRange<double>(accessor, dstData, elementCount, componentCount);
                break;
            default:
                TF_RUNTIME_ERROR("Unexpected component type %d for range computation",
                                 componentType);
        }
    }
    int accessorIndex = gltf->accessors.size();
    gltf->accessors.push_back(accessor);
    return accessorIndex;
}

int
addImageBufferView(tinygltf::Model* gltf, const std::string& name, int dataSize, const void* data)
{
    tinygltf::Buffer& buffer = getBuffer(gltf);
    int currentSize = buffer.data.size();
    int extraBytes = currentSize % 4;
    int padding = extraBytes ? 4 - extraBytes : 0;
    buffer.data.resize(currentSize + padding + dataSize);
    if (dataSize > 0) {
        memcpy(&buffer.data[currentSize + padding], data, dataSize);
    }

    tinygltf::BufferView bufferView;
    bufferView.name = name;
    bufferView.buffer = 0;
    bufferView.byteOffset = currentSize + padding;
    bufferView.byteLength = dataSize;
    bufferView.byteStride = 0;
    bufferView.target = 0;
    int bufferViewIndex = gltf->bufferViews.size();
    gltf->bufferViews.push_back(bufferView);
    return bufferViewIndex;
}

int
getPrimitiveAttribute(const tinygltf::Primitive& primitive, const std::string& name)
{
    auto it = primitive.attributes.find(name);
    return it != primitive.attributes.end() ? it->second : -1;
}

size_t
getAccessorElementCount(const tinygltf::Model& model, int accessorIndex)
{
    if (accessorIndex < 0 || static_cast<size_t>(accessorIndex) >= model.accessors.size()) {
        return 0;
    }
    const tinygltf::Accessor& accessor = model.accessors[accessorIndex];

    // accessor.count is attacker-controlled and callers use it to size arrays before any data is
    // read, so it must be bounded. There are two distinct cases:
    if (accessor.bufferView >= 0) {
        // Buffer-view-backed data: if the accessor does not fit its buffer view, treat it as empty
        // so no caller allocates from a bogus multi-billion count (a memory-exhaustion DoS) for
        // data that cannot be read. Valid accessors fit and return their true count.
        if (!accessorDataFitsBufferView(model, accessorIndex)) {
            return 0;
        }
        return accessor.count;
    }

    // No buffer view: the data would come from a decoder (KHR_draco_mesh_compression) or a sparse
    // substitution, neither materialized in a readable buffer view here. When Draco decoding is
    // enabled and succeeds, tinygltf writes the decoded data into a real buffer view and reassigns
    // accessor.bufferView, so decoded geometry takes the branch above. Reaching this point means
    // the data cannot be read in this build: Draco decoding is disabled or failed, or the accessor
    // uses sparse substitution (unsupported here). The readAccessor* helpers write nothing for an
    // accessor with no buffer view, so honoring a non-zero count here would only allocate a
    // zero-filled placeholder (fabricated geometry, not real data) from an attacker-controlled
    // count that nothing bounds. Contribute no elements: this bounds the allocation at its root
    // and drops geometry we cannot decode rather than inventing it.
    return 0;
}

bool
accessorDataFitsBufferView(const tinygltf::Model& model, int accessorIndex)
{
    if (accessorIndex < 0 || static_cast<size_t>(accessorIndex) >= model.accessors.size()) {
        return false;
    }
    const tinygltf::Accessor& accessor = model.accessors[accessorIndex];
    if (accessor.bufferView < 0 ||
        static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
        return false;
    }
    const tinygltf::BufferView& bufferView = model.bufferViews[accessor.bufferView];
    if (bufferView.buffer < 0 || static_cast<size_t>(bufferView.buffer) >= model.buffers.size()) {
        return false;
    }
    const tinygltf::Buffer& buffer = model.buffers[bufferView.buffer];

    // Overflow-safe: byteOffset < buffer size is verified first, so (buffer size - byteOffset)
    // cannot underflow, and we avoid the wrapping (byteOffset + byteLength) addition of two
    // attacker-controlled size values.
    if (bufferView.byteOffset >= buffer.data.size() ||
        bufferView.byteLength > buffer.data.size() - bufferView.byteOffset) {
        return false;
    }

    const size_t componentSize = tinygltf::GetComponentSizeInBytes(accessor.componentType);
    const size_t componentCount = tinygltf::GetNumComponentsInType(accessor.type);
    const size_t elementSize = componentSize * componentCount;
    if (elementSize == 0) {
        return false;
    }
    // ByteStride returns <= 0 for a degenerate/invalid stride; reject rather than leave the
    // count check below (which divides by the stride) unable to bound an attacker-inflated count.
    const int byteStride = accessor.ByteStride(bufferView);
    if (byteStride <= 0) {
        return false;
    }
    const size_t elementStride = static_cast<size_t>(byteStride);
    // accessor.count is attacker-controlled; compare in division form so count * stride cannot
    // wrap size_t and falsely pass.
    if (accessor.count > bufferView.byteLength / elementStride) {
        return false;
    }
    const size_t accessorTotalSize =
      (elementStride == elementSize)
        ? accessor.count * elementSize
        : (accessor.count > 0 ? (accessor.count - 1) * elementStride + elementSize : 0);
    // Overflow-safe: check the accessor's start offset against the view first, then compare its
    // size against the remaining space instead of adding two attacker-controlled size values.
    return accessor.byteOffset <= bufferView.byteLength &&
           accessorTotalSize <= bufferView.byteLength - accessor.byteOffset;
}

void
readAccessorData(const tinygltf::Model& model, int accessorIndex, uint8_t* dst, size_t dstByteCount)
{
    if (accessorIndex < 0) {
        TF_CODING_ERROR("Accessor index %d is invalid (< 0). File should be rejected.",
                        accessorIndex);
        return;
    }
    if (static_cast<size_t>(accessorIndex) >= model.accessors.size()) {
        TF_CODING_ERROR("Accessor %d out of bounds (length %zu). File should be rejected.",
                        accessorIndex,
                        model.accessors.size());
        return;
    }
    const tinygltf::Accessor& accessor = model.accessors[accessorIndex];

    // Overflow-safe bounds validation for buffer-view-backed accessors: reject any accessor whose
    // declared range does not fit its buffer view before computing pointers or copying.
    // accessorDataFitsBufferView performs the checks in subtraction form, so attacker-supplied
    // sizes cannot wrap size_t and admit a range that actually over-reads the buffer. Accessors
    // with no buffer view (decoder-supplied, e.g. Draco, or sparse) are handled by the
    // bufferView < 0 check below, which reads nothing.
    if (accessor.bufferView >= 0 && !accessorDataFitsBufferView(model, accessorIndex)) {
        TF_WARN("Accessor %d does not fit its buffer view; skipping to prevent buffer over-read.",
                accessorIndex);
        return;
    }

    if (accessor.bufferView < 0 ||
        static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
        TF_WARN("Accessor %d has invalid buffer view index %d", accessorIndex, accessor.bufferView);
        return;
    }
    const tinygltf::BufferView& bufferView = model.bufferViews[accessor.bufferView];

    if (bufferView.buffer < 0 || static_cast<size_t>(bufferView.buffer) >= model.buffers.size()) {
        TF_WARN(
          "Buffer view %d has invalid buffer index %d", accessor.bufferView, bufferView.buffer);
        return;
    }
    const tinygltf::Buffer& buffer = model.buffers[bufferView.buffer];

    size_t componentSize = tinygltf::GetComponentSizeInBytes(accessor.componentType);
    size_t componentCount = tinygltf::GetNumComponentsInType(accessor.type);
    size_t elementSize = componentSize * componentCount;
    size_t elementStride = accessor.ByteStride(bufferView);

    // Validate destination capacity to prevent buffer overflow attacks. The destination is sized
    // by the caller from the GLTF semantic, but the number of bytes written is driven by the
    // file-declared accessor.type/componentType; reject any mismatch that would overflow dst.
    // accessor.count is an attacker-controlled size_t, so compare in division form: a direct
    // accessor.count * elementSize could wrap size_t, land small, pass this check, and still let
    // the write loop (which iterates the real accessor.count) overflow dst.
    if (elementSize != 0 && accessor.count > dstByteCount / elementSize) {
        TF_WARN("Accessor %d (%zu elements x %zu bytes) exceeds destination capacity %zu bytes. "
                "Skipping to prevent buffer overflow.",
                accessorIndex,
                accessor.count,
                elementSize,
                dstByteCount);
        return;
    }

    const uint8_t* src = buffer.data.data() + bufferView.byteOffset + accessor.byteOffset;
    if (elementStride == elementSize) {
        memcpy(dst, src, accessor.count * elementSize);
    } else {
        for (size_t i = 0; i < accessor.count; i++) {
            memcpy(dst, src, elementSize);
            dst += elementSize;
            src += elementStride;
        }
    }
}

// Converts integer typed values into normalized float values
// If the integer type is signed, the output range is [-1.0f, 1.0f], otherwise its [0.0f, 1.0f]
template<typename T>
float
normalizedFloat(T value)
{
    return value < 0 ? -static_cast<float>(value) / std::numeric_limits<T>::lowest()
                     : static_cast<float>(value) / std::numeric_limits<T>::max();
}

// Specialization for floating point source values. In this case we assume the floating point values
// are already normalized and we pass them through.
// Note, if we want to enforce the expected range we could clamp the values.
template<>
float
normalizedFloat<float>(float value)
{
    return value;
}

// This function copies/converts a buffer of an accessor component type to a buffer of floats.
// dstFloatCount is the number of floats the destination buffer can hold; it is validated against
// the element count and component count declared by the file before any write, so a caller that
// sized its destination from the GLTF semantic cannot be overflowed by a mismatched accessor.type.
void
readAccessorDataToFloat(const tinygltf::Model& model,
                        int accessorIndex,
                        float* dst,
                        size_t dstFloatCount)
{
    if (accessorIndex < 0) {
        TF_CODING_ERROR("Accessor index %d is invalid (< 0). File should be rejected.",
                        accessorIndex);
        return;
    }
    if (static_cast<size_t>(accessorIndex) >= model.accessors.size()) {
        TF_CODING_ERROR("Accessor %d out of bounds (length %zu). File should be rejected.",
                        accessorIndex,
                        model.accessors.size());
        return;
    }
    const tinygltf::Accessor& accessor = model.accessors[accessorIndex];

    // Overflow-safe bounds validation for buffer-view-backed accessors: reject any accessor whose
    // declared range does not fit its buffer view before computing pointers or copying.
    // accessorDataFitsBufferView performs the checks in subtraction form, so attacker-supplied
    // sizes cannot wrap size_t and admit a range that actually over-reads the buffer. Accessors
    // with no buffer view (decoder-supplied, e.g. Draco, or sparse) are handled by the
    // bufferView < 0 check below, which reads nothing.
    if (accessor.bufferView >= 0 && !accessorDataFitsBufferView(model, accessorIndex)) {
        TF_WARN("Accessor %d does not fit its buffer view; skipping to prevent buffer over-read.",
                accessorIndex);
        return;
    }

    if (accessor.bufferView < 0 ||
        static_cast<size_t>(accessor.bufferView) >= model.bufferViews.size()) {
        TF_WARN("Accessor %d has invalid buffer view index %d", accessorIndex, accessor.bufferView);
        return;
    }
    const tinygltf::BufferView& bufferView = model.bufferViews[accessor.bufferView];

    if (bufferView.buffer < 0 || static_cast<size_t>(bufferView.buffer) >= model.buffers.size()) {
        TF_WARN(
          "Buffer view %d has invalid buffer index %d", accessor.bufferView, bufferView.buffer);
        return;
    }
    const tinygltf::Buffer& buffer = model.buffers[bufferView.buffer];

    size_t componentSize = tinygltf::GetComponentSizeInBytes(accessor.componentType);
    size_t componentCount = tinygltf::GetNumComponentsInType(accessor.type);
    size_t elementSize = componentSize * componentCount;
    size_t elementStride = accessor.ByteStride(bufferView);
    bool normalized = accessor.normalized;

    // Validate destination capacity to prevent buffer overflow attacks. The destination is sized
    // by the caller from the GLTF semantic, but the number of floats written is driven by the
    // file-declared accessor.type (componentCount); reject any mismatch that would overflow dst.
    // accessor.count is an attacker-controlled size_t, so compare in division form: a direct
    // accessor.count * componentCount could wrap size_t, land small, pass this check, and still let
    // the conversion loop (which iterates the real accessor.count) overflow dst.
    if (componentCount != 0 && accessor.count > dstFloatCount / componentCount) {
        TF_WARN("Accessor %d (%zu elements x %zu components) exceeds destination capacity %zu "
                "floats. Skipping to prevent buffer overflow.",
                accessorIndex,
                accessor.count,
                componentCount,
                dstFloatCount);
        return;
    }

    const uint8_t* src = buffer.data.data() + bufferView.byteOffset + accessor.byteOffset;
    const size_t elementCount = accessor.count;
    if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) {
        if (elementStride == elementSize) {
            memcpy(dst, src, elementCount * elementSize);
        } else {
            for (size_t i = 0; i < elementCount; i++) {
                memcpy(dst, src, elementSize);
                src += elementStride;
                dst += componentCount;
            }
        }
    } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_BYTE) {
        if (normalized) {
            for (size_t i = 0; i < elementCount; i++) {
                int8_t* p = (int8_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = normalizedFloat(p[j]);
                }
                src += elementStride;
                dst += componentCount;
            }
        } else {
            for (size_t i = 0; i < elementCount; i++) {
                int8_t* p = (int8_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = p[j];
                }
                src += elementStride;
                dst += componentCount;
            }
        }
    } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) {
        if (normalized) {
            for (size_t i = 0; i < elementCount; i++) {
                uint8_t* p = (uint8_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = normalizedFloat(p[j]);
                }
                src += elementStride;
                dst += componentCount;
            }
        } else {
            for (size_t i = 0; i < elementCount; i++) {
                uint8_t* p = (uint8_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = p[j];
                }
                src += elementStride;
                dst += componentCount;
            }
        }
    } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_SHORT) {
        if (normalized) {
            for (size_t i = 0; i < elementCount; i++) {
                int16_t* p = (int16_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = normalizedFloat(p[j]);
                }
                src += elementStride;
                dst += componentCount;
            }
        } else {
            for (size_t i = 0; i < elementCount; i++) {
                int16_t* p = (int16_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = p[j];
                }
                src += elementStride;
                dst += componentCount;
            }
        }
    } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
        if (normalized) {
            for (size_t i = 0; i < elementCount; i++) {
                uint16_t* p = (uint16_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = normalizedFloat(p[j]);
                }
                src += elementStride;
                dst += componentCount;
            }
        } else {
            for (size_t i = 0; i < elementCount; i++) {
                uint16_t* p = (uint16_t*)src;
                for (size_t j = 0; j < componentCount; j++) {
                    dst[j] = p[j];
                }
                src += elementStride;
                dst += componentCount;
            }
        }
    } else {
        TF_WARN("Unsigned Int and Double component types are not supported when converting to "
                "float arrays");
    }
}

template<typename T>
void
_readVec4Color(const tinygltf::Model& model,
               int colorsIndex,
               int colorCount,
               VtArray<GfVec3f>& color,
               VtArray<float>& opacity)
{
    std::vector<T> temp(colorCount * 4);
    readAccessorData(
      model, colorsIndex, reinterpret_cast<uint8_t*>(temp.data()), temp.size() * sizeof(T));
    color.resize(colorCount);
    opacity.resize(colorCount);
    for (int i = 0; i < colorCount; i++) {
        color[i] = GfVec3f(normalizedFloat(temp[4 * i]),
                           normalizedFloat(temp[4 * i + 1]),
                           normalizedFloat(temp[4 * i + 2]));
        opacity[i] = normalizedFloat(temp[4 * i + 3]);
    }
}

template<typename T>
void
_readVec3Color(const tinygltf::Model& model,
               int colorsIndex,
               int colorCount,
               VtArray<GfVec3f>& color)
{
    std::vector<T> temp(colorCount * 3);
    readAccessorData(
      model, colorsIndex, reinterpret_cast<uint8_t*>(temp.data()), temp.size() * sizeof(T));
    color.resize(colorCount);
    for (int i = 0; i < colorCount; i++) {
        color[i] = GfVec3f(normalizedFloat(temp[3 * i]),
                           normalizedFloat(temp[3 * i + 1]),
                           normalizedFloat(temp[3 * i + 2]));
    }
}

void
readColor(const tinygltf::Model& model,
          const tinygltf::Primitive& primitive,
          PXR_NS::VtArray<PXR_NS::GfVec3f>& color,
          PXR_NS::VtArray<float>& opacity)
{
    int colorsIndex = getPrimitiveAttribute(primitive, "COLOR_0");
    if (colorsIndex < 0 || static_cast<size_t>(colorsIndex) >= model.accessors.size()) {
        return;
    }
    int colorCount = getAccessorElementCount(model, colorsIndex);
    if (colorCount <= 0) {
        return;
    }
    const tinygltf::Accessor& accessor = model.accessors[colorsIndex];
    if (!accessor.normalized && accessor.componentType != TINYGLTF_COMPONENT_TYPE_FLOAT) {
        TF_WARN(
          "COLOR_0 data has integer components, but is not normalized. This is not supported");
    }
    if (accessor.type == TINYGLTF_TYPE_VEC4) {
        if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) {
            _readVec4Color<float>(model, colorsIndex, colorCount, color, opacity);
        } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
            _readVec4Color<uint16_t>(model, colorsIndex, colorCount, color, opacity);
        } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) {
            _readVec4Color<uint8_t>(model, colorsIndex, colorCount, color, opacity);
        } else {
            TF_WARN("Unexpected component type %d for VEC4 COLOR_0 accessor. Signed color?",
                    accessor.componentType);
        }
    } else if (accessor.type == TINYGLTF_TYPE_VEC3) {
        if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_FLOAT) {
            // No conversion necessary. We can just read the data
            color.resize(colorCount);
            readAccessorData(model,
                             colorsIndex,
                             reinterpret_cast<uint8_t*>(color.data()),
                             color.size() * sizeof(PXR_NS::GfVec3f));
        } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) {
            _readVec3Color<uint16_t>(model, colorsIndex, colorCount, color);
        } else if (accessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) {
            _readVec3Color<uint8_t>(model, colorsIndex, colorCount, color);
        } else {
            TF_WARN("Unexpected component type %d for VEC3 COLOR_0 accessor. Signed color?",
                    accessor.componentType);
        }
    } else {
        TF_WARN("Unhandled accessor type when reading color data");
    }
}

// Incurs a double copy but handles reading accessors holding integer data with unknown size
void
readAccessorInts(const tinygltf::Model& model,
                 int accessorIndex,
                 PXR_NS::VtArray<int>& dst,
                 bool isScalar)
{
    if (accessorIndex < 0) {
        TF_CODING_ERROR("Accessor index %d is invalid (< 0). File should be rejected.",
                        accessorIndex);
        return;
    }
    if (static_cast<size_t>(accessorIndex) >= model.accessors.size()) {
        TF_CODING_ERROR("Accessor %d out of bounds (length %zu). File should be rejected.",
                        accessorIndex,
                        model.accessors.size());
        return;
    }
    const tinygltf::Accessor& accessor = model.accessors[accessorIndex];

    // Accessor type can only be either SCALAR or VEC4, depending on
    // whether mesh face indices or joint indices are being accessed.
    if (isScalar && accessor.type != TINYGLTF_TYPE_SCALAR) {
        TF_WARN("Accessor %d used as mesh index has invalid type %d (expected SCALAR type %d).",
                accessorIndex,
                accessor.type,
                TINYGLTF_TYPE_SCALAR);
        return;
    } else if (!isScalar && accessor.type != TINYGLTF_TYPE_VEC4) {
        TF_WARN("Accessor %d used as joint index has invalid type %d (expected VECTOR type %d).",
                accessorIndex,
                accessor.type,
                TINYGLTF_TYPE_VEC4);
        return;
    }

    // Validate component type is one of the allowed unsigned integer types
    // glTF 2.0 spec: indices MUST be UNSIGNED_BYTE, UNSIGNED_SHORT, or UNSIGNED_INT
    // Using whitelist approach for security - reject anything not explicitly allowed
    if (accessor.componentType != TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE &&
        accessor.componentType != TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT &&
        accessor.componentType != TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) {
        TF_WARN("Accessor %d used as indices has invalid component type %d. Only UNSIGNED_BYTE "
                "(5121), UNSIGNED_SHORT (5123), or UNSIGNED_INT (5125) are allowed for indices.",
                accessorIndex,
                accessor.componentType);
        return;
    }

    int componentSize = tinygltf::GetComponentSizeInBytes(accessor.componentType);
    if (componentSize == 1) {
        PXR_NS::VtArray<uint8_t> temp(dst.size());
        readAccessorData(model,
                         accessorIndex,
                         reinterpret_cast<uint8_t*>(temp.data()),
                         temp.size() * sizeof(uint8_t));
        dst.assign(temp.begin(), temp.end());
    } else if (componentSize == 2) {
        PXR_NS::VtArray<uint16_t> temp(dst.size());
        readAccessorData(model,
                         accessorIndex,
                         reinterpret_cast<uint8_t*>(temp.data()),
                         temp.size() * sizeof(uint16_t));
        dst.assign(temp.begin(), temp.end());
    } else { // must be == 4
        readAccessorData(
          model, accessorIndex, reinterpret_cast<uint8_t*>(dst.data()), dst.size() * sizeof(int));
    }
}

bool
readAccessorMinMax(const tinygltf::Model& model,
                   int accessorIndex,
                   PXR_NS::GfVec3f& minValues,
                   PXR_NS::GfVec3f& maxValues)
{
    if (accessorIndex < 0 || static_cast<size_t>(accessorIndex) >= model.accessors.size()) {
        return false;
    }
    const tinygltf::Accessor& accessor = model.accessors[accessorIndex];
    if (accessor.minValues.size() && accessor.maxValues.size()) {
        minValues =
          PXR_NS::GfVec3f(accessor.minValues[0], accessor.minValues[1], accessor.minValues[2]);
        maxValues =
          PXR_NS::GfVec3f(accessor.maxValues[0], accessor.maxValues[1], accessor.maxValues[2]);
        return true;
    }
    return false;
}

void
addToTimeMap(std::vector<float>& globalTime, const PXR_NS::VtArray<float>& time)
{
    float epsilon = .00001;
    size_t i = 0;
    for (size_t j = 0; j < globalTime.size() && i < time.size(); j++) {
        float delta = time[i] - globalTime[j];
        if (abs(delta) <= epsilon) {
            i++;
        } else if (delta < 0) {
            globalTime.insert(globalTime.begin() + j, time[i]);
            i++;
        }
    }
    globalTime.insert(globalTime.end(), time.begin() + i, time.end());
}

// Defined in tinygltf but brought here for debug use
std::string
printValue(const std::string& name, const tinygltf::Value& value, const int indent, const bool tag)
{
    std::string tagText = tag ? name + " : " : "";
    std::stringstream ss;
    if (value.IsObject()) {
        const tinygltf::Value::Object& o = value.Get<tinygltf::Value::Object>();
        for (auto it = o.begin(); it != o.end(); it++) {
            ss << printValue(it->first, it->second, indent + 1) << "\n";
        }
    } else if (value.IsString()) {
        ss << std::string(indent, ' ') << tagText << value.Get<std::string>();
    } else if (value.IsBool()) {
        ss << std::string(indent, ' ') << tagText << value.Get<bool>();
    } else if (value.IsNumber()) {
        ss << std::string(indent, ' ') << tagText << value.Get<double>();
    } else if (value.IsInt()) {
        ss << std::string(indent, ' ') << tagText << value.Get<int>();
    } else if (value.IsArray()) {
        ss << std::string(indent, ' ') << name << " [ ";
        for (size_t i = 0; i < value.ArrayLen(); i++) {
            ss << printValue("", value.Get(int(i)), 0, false);
            if (i != (value.ArrayLen() - 1)) {
                ss << ", ";
            }
        }
        ss << " ]";
    }
    return ss.str();
}

bool
unpackBase64String(const std::string& b64Str,
                   bool compressed,
                   std::vector<std::uint8_t>& decodedData)
{
    std::string b64NoPrefix = b64Str.substr(b64Str.find(',') + 1);
    std::string decodedStr = tinygltf::base64_decode(b64NoPrefix);

    if (compressed) {
        if (!decompress(reinterpret_cast<const uint8_t*>(decodedStr.data()),
                        decodedStr.length(),
                        decodedData)) {
            decodedData.clear();
            return false;
        }
    } else {
        decodedData.resize(decodedStr.length());
        decodedStr.copy(reinterpret_cast<char*>(decodedData.data()), decodedStr.length());
    }
    return true;
}

bool
packBase64String(const std::uint8_t* inputData,
                 std::size_t inLen,
                 bool compressed,
                 std::string& b64Str)
{
    const uint8_t* rawData = inputData;
    std::vector<uint8_t> compressedData;
    if (compressed) {
        if (!compress(inputData, inLen, compressedData)) {
            b64Str.clear();
            return false;
        }
        rawData = compressedData.data();
        inLen = compressedData.size();
    }

    b64Str = base64Prefix + tinygltf::base64_encode(rawData, inLen);
    return true;
}

// Performs bilinear sampling on the given const tinygltf::Image&.
float
sampleBilinear(const tinygltf::Image& image, float ncx, float ncy, int channel)
{
    float ret = 0.0f;
    if (channel < image.component) {
        size_t width = image.width;
        size_t height = image.height;

        float u = ncx * (width - 1);
        float v = ncy * (height - 1);

        size_t x0 = static_cast<size_t>(std::floor(u));
        size_t x1 = std::min(x0 + 1, width - 1);
        size_t y0 = static_cast<size_t>(std::floor(v));
        size_t y1 = std::min(y0 + 1, height - 1);

        float fx = u - x0;
        float fy = v - y0;

        size_t idx00 = (y0 * width + x0) * image.component + channel;
        size_t idx10 = (y0 * width + x1) * image.component + channel;
        size_t idx01 = (y1 * width + x0) * image.component + channel;
        size_t idx11 = (y1 * width + x1) * image.component + channel;

        float c00 = static_cast<float>(image.image[idx00]) / MAX_COLOR_VALUE;
        float c10 = static_cast<float>(image.image[idx10]) / MAX_COLOR_VALUE;
        float c01 = static_cast<float>(image.image[idx01]) / MAX_COLOR_VALUE;
        float c11 = static_cast<float>(image.image[idx11]) / MAX_COLOR_VALUE;

        float c0 = c00 * (1 - fx) + c10 * fx;
        float c1 = c01 * (1 - fx) + c11 * fx;
        ret = c0 * (1 - fy) + c1 * fy;
    } else {
        TF_WARN("Channel %d is out of bounds for image with %d channels", channel, image.component);
    }

    return ret;
}
}
