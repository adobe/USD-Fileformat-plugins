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

// Cross-OS lexical path-safety helpers shared by the format importers (obj, gltf, ...) to guard
// content-derived asset paths (texture references, mtllib names, glTF external URIs, ...) before
// they are resolved against an asset's base directory. An asset authored on one OS may be imported
// on another, so every check interprets a path under *any* OS convention. The string checks below
// (normalizePathFromAnyOS / isAbsolutePathFromAnyOS / hasParentTraversal / ...) are purely lexical:
// no filesystem access, so they run identically on every platform and catch a crafted path before
// it ever touches disk. Header-only so callers share one definition without a separate translation
// unit.

#include <algorithm>
#include <cctype>
#include <string>
#include <vector>

namespace adobe::usd {

// Returns `path` with '\' converted to '/' and its '.'/'..' components collapsed lexically,
// operating purely on the raw byte string. It deliberately does NOT route through
// std::filesystem::path: on Windows that stores a path as wide UTF-16 and its narrow
// generic_string() converts back through the process's active ANSI code page, which corrupts (or
// throws std::system_error on) any character outside that code page - so a legitimate non-ASCII
// asset path (e.g. a Japanese mtllib or a Korean texture name) would be mangled, or abort the
// import, on Windows while round-tripping losslessly on POSIX (which stores paths as raw UTF-8
// bytes). That divergence is exactly what made the ImportUnicode / ImportCorrupt asset tests pass
// on macOS/Linux but fail on Windows. A byte-level split is Unicode-safe because no UTF-8 lead or
// continuation byte can equal the ASCII bytes '/' (0x2F), '.' (0x2E) or '\' (0x5C), so multibyte
// sequences are never split or misread; the result is identical on every OS.
inline std::string
normalizePathFromAnyOS(const std::string& path)
{
    std::string unified = path;
    std::replace(unified.begin(), unified.end(), '\\', '/');

    const bool isAbsolute = !unified.empty() && unified.front() == '/';
    std::vector<std::string> components;
    size_t start = 0;
    while (start <= unified.size()) {
        const size_t slash = unified.find('/', start);
        const size_t count = (slash == std::string::npos) ? std::string::npos : slash - start;
        std::string component = unified.substr(start, count);
        if (component.empty() || component == ".") {
            // Drop empty (collapsed "//" or a trailing '/') and current-directory components.
        } else if (component == "..") {
            if (!components.empty() && components.back() != "..") {
                components.pop_back();
            } else if (!isAbsolute) {
                // Keep a leading ".." on a relative path (it genuinely escapes); an absolute path
                // cannot rise above its root, so drop it there (matches lexically_normal).
                components.push_back("..");
            }
        } else {
            components.push_back(std::move(component));
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }

    std::string result(isAbsolute ? "/" : "");
    for (size_t i = 0; i < components.size(); ++i) {
        if (i != 0) {
            result += '/';
        }
        result += components[i];
    }
    return result;
}

// Returns whether the path is absolute OR drive-relative under *any* OS convention: a POSIX path or
// forward-slash UNC ("//host") beginning with '/', a Windows drive-root or backslash UNC beginning
// with '\\', or a drive-qualified path with a leading "<letter>:" (covering drive-absolute "C:\\x"
// / "C:/x" AND the drive-*relative* "C:x", which resolves against that drive's current directory
// and still escapes the asset dir). std::filesystem::path::is_absolute() only recognizes paths
// valid for the *host* OS, so it cannot answer this cross-OS question.
inline bool
isAbsolutePathFromAnyOS(const std::string& path)
{
    if (path.empty()) {
        return false;
    }
    if (path[0] == '/' || path[0] == '\\') {
        return true;
    }
    if (path.size() >= 2 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':') {
        return true;
    }
    return false;
}

// Returns whether a single path component is a parent-directory reference under *any* OS
// convention. Besides a literal "..", Windows strips trailing dots and spaces from a component
// before resolving it, so ".. ", "..." and ". ." all collapse to ".." there (and "..%20" decodes
// to ".. " before this runs). A plain `== ".."` misses these, so treat any component made solely
// of dots plus "filler" bytes — spaces AND ASCII control characters (< 0x20 or DEL 0x7F) — with at
// least two dots as traversal. Control bytes are filler here because they never belong in a real
// component name and the OS may strip or truncate them: a decoded "..\0" (from "..%00") truncates
// to ".." at the filesystem layer, so treating it as an ordinary filename would let a trailing
// control byte downgrade a ".." reference to "safe". A real name like "..foo" carries an ordinary
// character and is therefore NOT traversal; a single "." / ". " is the harmless current-directory
// reference and is not rejected. (This is defense in depth: callers should also reject any URI
// containing control characters outright — see hasControlCharacters.)
inline bool
isParentTraversalComponent(const std::string& component)
{
    size_t dotCount = 0;
    for (const unsigned char c : component) {
        if (c == '.') {
            ++dotCount;
        } else if (c != ' ' && c >= 0x20 && c != 0x7F) {
            // An ordinary (non-space, non-control) character means a real filename, not "..".
            return false;
        }
    }
    return dotCount >= 2;
}

// Returns whether any component of `path` is a parent-directory reference (see
// isParentTraversalComponent), treating both '/' and '\' as separators so a Windows-style traversal
// is caught on POSIX too.
inline bool
hasParentTraversal(const std::string& path)
{
    std::string normalized = path;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    size_t start = 0;
    while (true) {
        const size_t slash = normalized.find('/', start);
        const size_t count = (slash == std::string::npos) ? std::string::npos : slash - start;
        if (isParentTraversalComponent(normalized.substr(start, count))) {
            return true;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return false;
}

// Returns whether `text` contains any ASCII control character (< 0x20, or DEL 0x7F). These never
// appear in a legitimate asset path and are a truncation/smuggling vector: a decoded "..\0" (from
// "..%00") can be truncated to ".." at the filesystem layer, slipping a parent reference past a
// per-component traversal check. Rejecting the whole class outright is the simplest robust defense.
inline bool
hasControlCharacters(const std::string& text)
{
    for (const unsigned char c : text) {
        if (c < 0x20 || c == 0x7F) {
            return true;
        }
    }
    return false;
}

// Returns whether `uri` carries a remote / non-data scheme such as http://, https://, file:// or
// ftp:// (data: URIs are handled earlier and never reach this check).
inline bool
hasRemoteScheme(const std::string& uri)
{
    return uri.find("://") != std::string::npos;
}

}
