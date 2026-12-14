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

#include <serialization/boundsCheck.h>

#include <gtest/gtest.h>

#include <cstdint>

using namespace adobe::usd::serialization;

TEST(BoundsCheckTests, RangesInsideCapacityAreValid)
{
    EXPECT_TRUE(IsValidRange(0, 0, 0));   // empty range in an empty buffer
    EXPECT_TRUE(IsValidRange(0, 10, 10)); // exact fit from the start
    EXPECT_TRUE(IsValidRange(4, 6, 10));  // exact fit ending at capacity
    EXPECT_TRUE(IsValidRange(10, 0, 10)); // empty range at the end of the buffer
}

TEST(BoundsCheckTests, RangesPastCapacityAreInvalid)
{
    EXPECT_FALSE(IsValidRange(0, 11, 10)); // size alone exceeds capacity
    EXPECT_FALSE(IsValidRange(11, 0, 10)); // offset alone exceeds capacity
    EXPECT_FALSE(IsValidRange(5, 6, 10));  // offset + size exceeds capacity
    EXPECT_FALSE(IsValidRange(10, 1, 10)); // one byte past the end
}

// The reason the check never computes offset + size: with a hostile size or offset the sum
// wraps size_t and a naive `offset + size > capacity` would pass. These must all be rejected.
TEST(BoundsCheckTests, OverflowingRangesAreRejected)
{
    EXPECT_FALSE(IsValidRange(1, SIZE_MAX, 10));
    EXPECT_FALSE(IsValidRange(8, SIZE_MAX - 4, 10));
    EXPECT_FALSE(IsValidRange(SIZE_MAX, SIZE_MAX, 10));
    EXPECT_FALSE(IsValidRange(SIZE_MAX, 1, 10));
}
