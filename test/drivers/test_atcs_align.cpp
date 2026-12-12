/*
    Copyright (C) 2026 Ajai Sehgal

    This library is free software; you can redistribute it and/or
    modify it under the terms of the GNU Lesser General Public
    License as published by the Free Software Foundation; either
    version 2.1 of the License, or (at your option) any later version.

    This library is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
    Lesser General Public License for more details.

    You should have received a copy of the GNU Lesser General Public
    License along with this library; if not, write to the Free Software
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include "atcl_align.h"

#include <gtest/gtest.h>

#include <string>

TEST(AlignPolicy, AutoSyncAlignsUntilComplete)
{
    EXPECT_TRUE(atcl::autoModeAligns("NotAligned"));
    EXPECT_TRUE(atcl::autoModeAligns("Preliminary"));
    EXPECT_TRUE(atcl::autoModeAligns(""));
    EXPECT_FALSE(atcl::autoModeAligns("Complete"));
}

TEST(AlignPolicy, NearlyTypesRefuseAlignFromSync)
{
    EXPECT_TRUE(atcl::alignmentTypeRefusesSyncAlign("NearlyPolar"));
    EXPECT_TRUE(atcl::alignmentTypeRefusesSyncAlign("NearlyAltAz"));
    EXPECT_FALSE(atcl::alignmentTypeRefusesSyncAlign("Polar"));
    EXPECT_FALSE(atcl::alignmentTypeRefusesSyncAlign("AltAz"));
    EXPECT_FALSE(atcl::alignmentTypeRefusesSyncAlign(""));
}

TEST(AlignPolicy, NonFullStartPositionTable)
{
    ASSERT_EQ(atcl::kNonFullStartPositionCount, 7);
    const char *wires[] = {"None", "DueEast", "DueWest", "AtPoleMeridian", "AtZenith", "DueNorth", "DueSouth"};
    for (int i = 0; i < 7; ++i)
    {
        EXPECT_STREQ(atcl::kNonFullStartPositions[i].wire, wires[i]);
        const atcl::StartPosition *found = atcl::matchStartPosition(wires[i]);
        ASSERT_NE(found, nullptr);
        EXPECT_STREQ(found->wire, wires[i]);
    }
    const atcl::StartPosition *spaced = atcl::matchStartPosition("Due East");
    ASSERT_NE(spaced, nullptr);
    EXPECT_STREQ(spaced->wire, "DueEast");
    const atcl::StartPosition *lower = atcl::matchStartPosition("dueeast");
    ASSERT_NE(lower, nullptr);
    EXPECT_STREQ(lower->wire, "DueEast");
    EXPECT_EQ(atcl::matchStartPosition("Coude"), nullptr);
    EXPECT_EQ(atcl::matchStartPosition("FullEast"), nullptr);
}

TEST(AlignPolicy, HomeSeekClockWaitsThroughAnchorSlew)
{
    atcl::HomeSeekClock clock;
    EXPECT_EQ(atcl::homeSeekTick(clock, "Anchor", 120.0, 0.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_TRUE(clock.sawAnchor);
    EXPECT_FALSE(clock.armed);

    EXPECT_EQ(atcl::homeSeekTick(clock, "Anchor", atcl::kHomeAnchorSlewAllowanceSec, 0.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_EQ(atcl::homeSeekTick(clock, "Anchor", atcl::kHomeAnchorSlewAllowanceSec + 0.1, 0.0, 60.0),
              atcl::HomeSeekTick::TimedOut);
}

TEST(AlignPolicy, HomeSeekClockStartsWhenAnchorEndsOrHomingBegins)
{
    atcl::HomeSeekClock afterAnchor;
    ASSERT_EQ(atcl::homeSeekTick(afterAnchor, "Anchor", 40.0, 0.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_EQ(atcl::homeSeekTick(afterAnchor, "Slew", 50.0, 0.0, 60.0), atcl::HomeSeekTick::ArmSeekClock);
    EXPECT_TRUE(afterAnchor.armed);

    atcl::HomeSeekClock homing;
    EXPECT_EQ(atcl::homeSeekTick(homing, "Homing", 5.0, 0.0, 60.0), atcl::HomeSeekTick::ArmSeekClock);
    EXPECT_TRUE(homing.armed);
    EXPECT_EQ(atcl::homeSeekTick(homing, "Homing", 100.0, 50.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_EQ(atcl::homeSeekTick(homing, "Homing", 200.0, 90.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_EQ(atcl::homeSeekTick(homing, "Homing", 200.0, 90.1, 60.0), atcl::HomeSeekTick::TimedOut);
}

TEST(AlignPolicy, UnclassifiedSlewUsesTheAnchorAllowance)
{
    atcl::HomeSeekClock clock;
    EXPECT_EQ(atcl::homeSeekTick(clock, "GoTo", 200.0, 0.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_EQ(atcl::homeSeekTick(clock, "Slew", 400.0, 0.0, 60.0), atcl::HomeSeekTick::Wait);
    EXPECT_FALSE(clock.armed);
    EXPECT_EQ(atcl::homeSeekTick(clock, "GoTo", atcl::kHomeAnchorSlewAllowanceSec + 1.0, 0.0, 60.0),
              atcl::HomeSeekTick::TimedOut);
}

TEST(AlignPolicy, ParkSlewGetsTheSameAllowanceAsTheAnchorSlew)
{
    /* GoToPark is the same kind of long slew on this fork. Three minutes aborted it part-way. */
    EXPECT_GE(atcl::kParkSlewAllowanceSec, atcl::kHomeAnchorSlewAllowanceSec);
}
