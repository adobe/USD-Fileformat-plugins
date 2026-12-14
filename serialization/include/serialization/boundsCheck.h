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

#include <cstddef>

namespace adobe::usd::serialization {

/**
 * Test whether the byte range [offset, offset + size) fits within a buffer of the given
 * capacity, without ever computing offset + size (which can wrap size_t when size or offset
 * is an attacker-controlled value near SIZE_MAX). This is the single validated form of the
 * bounds check that guards reads and writes against untrusted offsets and lengths.
 *
 * offset: start of the range, in bytes from the beginning of the buffer.
 * size: length of the range, in bytes.
 * capacity: total size of the buffer, in bytes.
 *
 * Returns true if the whole range lies within the buffer; false otherwise.
 */
constexpr bool
IsValidRange(size_t offset, size_t size, size_t capacity) noexcept
{
    return offset <= capacity && size <= capacity - offset;
}

} // namespace adobe::usd::serialization
