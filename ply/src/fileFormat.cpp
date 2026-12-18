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
#include "fileFormat.h"

#include "debugCodes.h"
#include "dictencoder.h"
#include "plyExport.h"
#include "plyImport.h"

#include <fileformatutils/common.h>
#include <fileformatutils/layerRead.h>
#include <fileformatutils/layerWriteSdfData.h>
#include <fileformatutils/usdData.h>

#include <happly.h>

#include <pxr/base/tf/fileUtils.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

using namespace adobe::usd;
using namespace happly;

PXR_NAMESPACE_OPEN_SCOPE

TF_DEFINE_PUBLIC_TOKENS(UsdPlyFileFormatTokens, USDPLY_FILE_FORMAT_TOKENS);

TF_REGISTRY_FUNCTION(TfType)
{
    SDF_DEFINE_FILE_FORMAT(UsdPlyFileFormat, SdfFileFormat);
}

UsdPlyFileFormat::UsdPlyFileFormat()
  : SdfFileFormat(UsdPlyFileFormatTokens->Id,
                  UsdPlyFileFormatTokens->Version,
                  UsdPlyFileFormatTokens->Target,
                  UsdPlyFileFormatTokens->Id)
{
    TF_DEBUG_MSG(FILE_FORMAT_PLY, "usdply %s\n", FILE_FORMATS_VERSION);
}

UsdPlyFileFormat::~UsdPlyFileFormat() {}

SdfAbstractDataRefPtr
UsdPlyFileFormat::InitData(const FileFormatArguments& args) const
{
    PlyDataRefPtr pd(new PlyData());
    for (auto arg : args) {
        TF_DEBUG_MSG(
          FILE_FORMAT_PLY, "FileFormatArg: %s = %s\n", arg.first.c_str(), arg.second.c_str());
    }
    pd->parseFromFileFormatArgs(args, DEBUG_TAG);
    argReadBool(args, UsdPlyFileFormatTokens->points.GetText(), pd->points, DEBUG_TAG);
    argReadFloat(args, UsdPlyFileFormatTokens->pointWidth.GetText(), pd->pointWidth, DEBUG_TAG);
    argReadBool(args,
                UsdPlyFileFormatTokens->withUpAxisCorrection.GetText(),
                pd->withUpAxisCorrection,
                DEBUG_TAG);
    argReadFloatArray(args,
                      UsdPlyFileFormatTokens->pointsGsplatClippingBox.GetText(),
                      pd->gsplatsClippingBox,
                      DEBUG_TAG);
    return pd;
}

void
UsdPlyFileFormat::ComposeFieldsForFileFormatArguments(const std::string& assetPath,
                                                      const PcpDynamicFileFormatContext& context,
                                                      FileFormatArguments* args,
                                                      VtValue* dependencyContextData) const
{
    argComposeBool(context, args, UsdPlyFileFormatTokens->points, DEBUG_TAG);
    argComposeFloat(context, args, UsdPlyFileFormatTokens->pointWidth, DEBUG_TAG);
    argComposeBool(context, args, UsdPlyFileFormatTokens->withUpAxisCorrection, DEBUG_TAG);
    argComposeFloatArray(context, args, UsdPlyFileFormatTokens->pointsGsplatClippingBox, DEBUG_TAG);
}

bool
UsdPlyFileFormat::CanFieldChangeAffectFileFormatArguments(
  const TfToken& field,
  const VtValue& oldValue,
  const VtValue& newValue,
  const VtValue& dependencyContextData) const
{
    return true;
}

bool
UsdPlyFileFormat::CanRead(const std::string& filePath) const
{
    // Could check to see if it looks like valid ply data...
    return true;
}

namespace {

// A single header-declared property. List properties carry a leading count token in each data
// row followed by that many value tokens; scalar properties are a single token.
struct PlyPropertySpec
{
    bool isList = false;
};

// A single header-declared element: its instance count and its ordered properties.
struct PlyElementSpec
{
    unsigned long long count = 0;
    std::vector<PlyPropertySpec> properties;
};

// Split a data line into tokens the same way happly does: on the space character only, with
// empty tokens and trailing CR/LF dropped. Matching happly's tokenizer exactly keeps our
// token-count validation in lock-step with what its parser will actually consume.
std::vector<std::string>
splitPlyTokens(const std::string& line)
{
    std::vector<std::string> tokens;
    size_t curr = 0;
    while (true) {
        const size_t found = line.find(' ', curr);
        const std::string raw =
          (found == std::string::npos) ? line.substr(curr) : line.substr(curr, found - curr);
        size_t b = 0;
        size_t e = raw.size();
        while (b < e && raw[b] == ' ') {
            ++b;
        }
        while (e > b && (raw[e - 1] == ' ' || raw[e - 1] == '\r' || raw[e - 1] == '\n')) {
            --e;
        }
        if (e > b) {
            tokens.push_back(raw.substr(b, e - b));
        }
        if (found == std::string::npos) {
            break;
        }
        curr = found + 1;
    }
    return tokens;
}

// happly's ASCII data parser is not memory-safe on malformed input. parseNext() indexes the
// per-line token vector without a bounds check, so a row with too few tokens reads past the
// end: a whitespace-only row (e.g. the bare "\r" a CRLF blank line becomes) tokenizes to zero
// tokens and dereferences a null token pointer (SIGSEGV), and a short list/scalar row reads
// adjacent memory (a fault under a hardened allocator). parseASCII() also skips blank lines
// with a `while (line.empty())` loop that never terminates at end-of-stream, so a data section
// with fewer rows than the header declares hangs. None of these surface as a catchable C++
// exception.
//
// Validate the ASCII body against the header up front so only well-formed data reaches happly:
// blank lines are dropped, every data row is checked to carry enough tokens for its element's
// properties (including each list property's count prefix and values), and a data section that
// is shorter than the header declares is rejected. Binary files, and headers we cannot make
// sense of, are passed through untouched; happly's own header validation throws on those, which
// the caller already catches.
//
// Returns false when the ASCII data section is malformed or truncated (the caller should reject
// the file). On success `out` holds the stream to hand to happly.
bool
preparePlyStreamForHapply(std::istream& in, std::istringstream& out)
{
    const std::string content((std::istreambuf_iterator<char>(in)),
                              std::istreambuf_iterator<char>());

    // Walk the header (always ASCII, terminated by "end_header"), capturing the format and the
    // ordered element/property layout.
    bool sawFormat = false;
    bool isAscii = false;
    std::vector<PlyElementSpec> elements;
    size_t headerEnd = std::string::npos; // offset just past the end_header line

    size_t pos = 0;
    while (pos < content.size()) {
        const size_t nl = content.find('\n', pos);
        const size_t lineEnd = (nl == std::string::npos) ? content.size() : nl;
        const size_t next = (nl == std::string::npos) ? content.size() : nl + 1;
        const std::vector<std::string> tokens = splitPlyTokens(content.substr(pos, lineEnd - pos));
        pos = next;

        if (tokens.empty()) {
            continue;
        }
        const std::string& keyword = tokens[0];
        if (keyword == "format") {
            isAscii = (tokens.size() >= 2 && tokens[1] == "ascii");
            sawFormat = true;
        } else if (keyword == "element") {
            PlyElementSpec elem;
            if (tokens.size() >= 3) {
                std::istringstream(tokens[2]) >> elem.count;
            }
            elements.push_back(elem);
        } else if (keyword == "property") {
            // A property before any element is a malformed header; bail to happly, which
            // rejects it by throwing.
            if (elements.empty()) {
                headerEnd = std::string::npos;
                break;
            }
            PlyPropertySpec prop;
            prop.isList = (tokens.size() >= 2 && tokens[1] == "list");
            elements.back().properties.push_back(prop);
        } else if (keyword == "end_header") {
            headerEnd = next;
            break;
        }
    }

    // If the header is not a well-formed ASCII header, let happly parse (and reject) it.
    if (headerEnd == std::string::npos || !sawFormat || !isAscii) {
        out.str(std::move(content));
        return true;
    }

    // Rebuild the sanitized stream in a single pass: emit the verbatim header, then append each
    // non-blank data line (trailing CR stripped) directly into `result` while validating, in
    // lock-step, that every header-declared row carries enough tokens for its element's
    // properties. Building straight into one reserved string drops the separate per-line
    // container (and its full-size copy) that a collect-then-rebuild pass would need.
    std::string result;
    result.reserve(content.size());
    result.append(content, 0, headerEnd);

    // Validation cursor over the declared element/property layout. atDeclaredEnd() advances past
    // exhausted (and zero-count) elements so `elemIdx` always names an element still expecting a
    // row, or reports that every declared row has been consumed. This reproduces the original
    // nested `for (elem) for (i < elem.count)` walk exactly, one row at a time.
    size_t elemIdx = 0;
    unsigned long long rowInElem = 0;
    auto atDeclaredEnd = [&]() {
        while (elemIdx < elements.size() && rowInElem >= elements[elemIdx].count) {
            ++elemIdx;
            rowInElem = 0;
        }
        return elemIdx >= elements.size();
    };

    pos = headerEnd;
    while (pos < content.size()) {
        const size_t nl = content.find('\n', pos);
        const size_t lineEnd = (nl == std::string::npos) ? content.size() : nl;
        const size_t next = (nl == std::string::npos) ? content.size() : nl + 1;
        std::string line = content.substr(pos, lineEnd - pos);
        pos = next;
        // Skip lines that carry no tokens (blank, whitespace-only, or a bare CR from CRLF).
        // splitPlyTokens already drops trailing CR/LF per token, so these tokens match what the
        // validation below would produce on the CR-stripped line.
        const std::vector<std::string> tokens = splitPlyTokens(line);
        if (tokens.empty()) {
            continue;
        }
        // Drop a trailing CR so happly sees clean LF-terminated rows.
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        result += line;
        result += '\n';

        // Validate this row against the current element's property list. Rows beyond the declared
        // counts carry no validation (happly stops consuming once every element is filled) but are
        // still passed through, matching the original rebuild.
        if (!atDeclaredEnd()) {
            const PlyElementSpec& elem = elements[elemIdx];
            size_t cursor = 0;
            for (const PlyPropertySpec& prop : elem.properties) {
                if (cursor >= tokens.size()) {
                    return false; // row shorter than its property list
                }
                if (!prop.isList) {
                    ++cursor;
                    continue;
                }
                // List: the token at the cursor is the value count, followed by that many
                // values. happly parses a non-numeric count as 0.
                unsigned long long listCount = 0;
                std::istringstream(tokens[cursor]) >> listCount;
                ++cursor;
                if (listCount > tokens.size() - cursor) {
                    return false; // not enough value tokens for the declared list count
                }
                cursor += static_cast<size_t>(listCount);
            }
            ++rowInElem;
        }
    }

    // A data section shorter than the header declares is a truncation; reject it.
    if (!atDeclaredEnd()) {
        return false; // truncated: fewer data rows than declared
    }

    out.str(std::move(result));
    return true;
}

} // namespace

bool
UsdPlyFileFormat::Read(SdfLayer* layer, const std::string& resolvedPath, bool metadataOnly) const
{
    TfStopwatch w;
    w.Start();
    TF_DEBUG_MSG(FILE_FORMAT_PLY, "Read: %s\n", resolvedPath.c_str());
    std::string fileType = getFileExtension(resolvedPath, DEBUG_TAG);
    SdfAbstractDataRefPtr layerData = InitData(layer->GetFileFormatArguments());
    PlyDataConstPtr data = TfDynamic_cast<const PlyDataConstPtr>(layerData);
    UsdData usd;
    try {
        ImportPlyOptions options;
        options.importAsPoints = data->points;
        options.pointWidth = data->pointWidth;
        options.importWithUpAxisCorrection = data->withUpAxisCorrection;
        options.importGsplatClippingBox = data->gsplatsClippingBox;
        WriteLayerOptions layerOptions(*data);

        // Since the resolved path may contain non-ascii characters, we convert the string
        // path to a filesystem path and then use it to create an ifstream we can then pass to
        // the PLYData constructor.
        const auto filePath = std::filesystem::u8path(resolvedPath);
        std::ifstream inStream(filePath, std::ios::binary);
        if (!inStream.is_open()) {
            TF_DEBUG_MSG(FILE_FORMAT_PLY, "Failed to open %s\n", resolvedPath.c_str());
        }

        // happly parses attacker-controlled data directly and is not memory-safe on malformed
        // input (unchecked token indexing -> null deref, unbounded blank-line skip at EOF ->
        // hang). Neither failure is a catchable exception, so sanitize/validate the stream
        // before handing it over. A truncated ASCII file is rejected with a warning here.
        std::istringstream sanitizedStream;
        if (!preparePlyStreamForHapply(inStream, sanitizedStream)) {
            TF_WARN("Skipping malformed PLY '%s': a data row is shorter than the header "
                    "requires, or the data section is truncated",
                    resolvedPath.c_str());
            w.Stop();
            return true;
        }
        PLYData ply(sanitizedStream);

        GUARD(importPly(options, ply, usd), "Error translating PLY to USD\n");
        GUARD(
          writeLayer(
            layerOptions, usd, layer, layerData, fileType, DEBUG_TAG, SdfFileFormat::_SetLayerData),
          "Error writing to the USD layer\n");
    } catch (std::exception& e) {
        TF_DEBUG_MSG(FILE_FORMAT_PLY, "Failed to open %s: %s\n", resolvedPath.c_str(), e.what());
    }
    w.Stop();
    TF_DEBUG_MSG(FILE_FORMAT_PLY, "Total time: %ld\n", static_cast<long int>(w.GetMilliseconds()));
    return true;
}

bool
UsdPlyFileFormat::ReadFromString(SdfLayer* layer, const std::string& input) const
{
    // Ply ply;
    // UsdData usd;
    // GUARD(readPly(ply, input.c_str(), input.size()), "Error reading PLY from string\n");
    // ImportPlyOptions options;
    // GUARD(importPly(options, ply, usd), "Error translating PLY to USD\n");
    // SdfLayerRefPtr newLayer = SdfLayer::CreateAnonymous(".usda");
    // WriteLayerOptions layerOptions;
    // GUARD(writeLayer(layerOptions, usd, newLayer), "Error writing to the USD stage\n",
    // DEBUG_TAG); layer->TransferContent(newLayer);
    return true;
}

bool
UsdPlyFileFormat::WriteToFile(const SdfLayer& layer,
                              const std::string& filename,
                              const std::string& comment,
                              const FileFormatArguments& args) const
{
    TfStopwatch w;
    w.Start();
    UsdData usd;
    PLYData ply;
    ReadLayerOptions layerOptions;
    layerOptions.flatten = true;
    // PLY doesn't support invisible primitives, so we filter them out here
    layerOptions.ignoreInvisible = true;
    SdfAbstractDataRefPtr layerData = InitData(layer.GetFileFormatArguments());
    PlyDataConstPtr data = TfDynamic_cast<const PlyDataConstPtr>(layerData);
    GUARD(readLayer(layerOptions, layer, usd, DEBUG_TAG), "Error reading USD\n");
    GUARD(exportPly(usd, ply), "Error translating USD to PLY\n");
    try {
        // TODO: pass file format argument to select binary/ascii
        const std::string parentPath = TfGetPathName(filename);
        TfMakeDirs(parentPath, -1, true);
        ply.write(filename, happly::DataFormat::Binary);
    } catch (std::exception& e) {
        TF_DEBUG_MSG(FILE_FORMAT_PLY, "Error writing PLY to %s: %s\n", filename.c_str(), e.what());
    }
    w.Stop();
    TF_DEBUG_MSG(FILE_FORMAT_PLY, "Total time: %ld\n", static_cast<long int>(w.GetMilliseconds()));
    return true;
}

bool
UsdPlyFileFormat::WriteToString(const SdfLayer& layer,
                                std::string* str,
                                const std::string& comment) const
{
    // Write USD as PLY: Defer to the usda file format for now.
    return SdfFileFormat::FindById(FileFormatsUsdaFileFormatTokensId)
      ->WriteToString(layer, str, comment);
}

bool
UsdPlyFileFormat::WriteToStream(const SdfSpecHandle& spec, std::ostream& out, size_t indent) const
{
    // Write USD as PLY: Defer to the usda file format for now.
    return SdfFileFormat::FindById(FileFormatsUsdaFileFormatTokensId)
      ->WriteToStream(spec, out, indent);
}

PXR_NAMESPACE_CLOSE_SCOPE
