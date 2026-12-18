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

// Filesystem helpers shared across the format test suites: uniquely-named, auto-cleaned temp
// directories and small file writers. Header-only (like the rest of gtest_common) so any suite
// linking gtestCommon can reuse them without a separate translation unit.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

// Creates a fresh, uniquely-named directory under the system temp dir; `prefix` keeps suites from
// colliding. Returns an empty path if none could be created after many attempts.
inline std::filesystem::path
makeUniqueTempDir(const std::string& prefix = "usdff_test_")
{
    namespace fs = std::filesystem;
    static int counter = 0;
    for (int attempt = 0; attempt < 1000; ++attempt) {
        fs::path candidate = fs::temp_directory_path() / (prefix + std::to_string(counter++));
        std::error_code ec;
        if (fs::create_directory(candidate, ec)) {
            return candidate;
        }
    }
    return {};
}

// Removes its directory (and everything under it) on destruction, so a failed ASSERT that returns
// early still cleans up.
struct ScopedTempDir
{
    std::filesystem::path path;
    explicit ScopedTempDir(const std::string& prefix = "usdff_test_")
      : path(makeUniqueTempDir(prefix))
    {}
    ~ScopedTempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

// Writes raw bytes to a file (binary mode). Returns false if the file can't be written.
inline bool
writeBytes(const std::filesystem::path& p, const std::string& data)
{
    std::ofstream f(p, std::ios::binary);
    if (!f.is_open()) {
        return false;
    }
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    return f.good();
}

// Writes bytes to a file (binary mode), failing the current test if the file can't be opened.
inline void
writeFile(const std::filesystem::path& p, const std::string& contents)
{
    std::ofstream f(p, std::ios::out | std::ios::binary);
    ASSERT_TRUE(f.is_open()) << "failed to open for write: " << p.string();
    f.write(contents.data(), static_cast<std::streamsize>(contents.size()));
}
