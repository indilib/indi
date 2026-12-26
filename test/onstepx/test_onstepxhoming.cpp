/*
    OnStepX INDI Driver — test_onstepxhoming.cpp
    Copyright (C) 2026 Ed Lee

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

// Flag sequences come from Jasem Mutlaq's :GU# recording of an MLAstro One on
// OnStepX 10.27p (indilib/indi PR #2530) and from running the firmware with
// simulated home switches (hjd1964/OnStepX issue #163).

#include <gtest/gtest.h>

#include "OnStepXHoming.h"
#include "OnStepXStatus.h"

using Result = OnStepXHoming::Result;
using std::chrono::seconds;

class HomingTest : public ::testing::Test
{
    protected:
        void start(bool hasHomeSense)
        {
            m_homing.start(hasHomeSense, m_now);
        }

        // One poll, a second after the last, with a real :GU# reply.
        Result poll(const char *gu, seconds after = seconds(1))
        {
            MountStatus s;
            EXPECT_TRUE(OnStepXStatus::parseGU(gu, s)) << gu;
            m_now += after;
            return m_homing.update(s.homing, s.atHome, s.gotoActive, m_now);
        }

        OnStepXHoming m_homing;
        OnStepXHoming::Clock::time_point m_now {};
};

TEST_F(HomingTest, IdleUntilStarted)
{
    EXPECT_EQ(poll("nNpHaEo150"), Result::IDLE);
}

TEST_F(HomingTest, RecordedSensorHomeEndsOnlyAtHome)
{
    start(true);
    for (int i = 0; i < 10; i++)
        EXPECT_EQ(poll("nNphgaEo150"), Result::RUNNING);
    EXPECT_EQ(poll("nNpeaEW150"), Result::RUNNING);     // offset move: neither flag
    EXPECT_EQ(poll("nNpeHaEo150"), Result::AT_HOME);
    EXPECT_FALSE(m_homing.active());
}

// request() resets the coordinates to home before the sensor search.
TEST_F(HomingTest, AtHomeWhileHomingIsNotTheEnd)
{
    start(true);
    EXPECT_EQ(poll("nNpHhaEo150"), Result::RUNNING);
    EXPECT_EQ(poll("nNphaEo150"), Result::RUNNING);
    EXPECT_EQ(poll("nNpHhaEo150"), Result::RUNNING);
    EXPECT_EQ(poll("nNpHaEo150"), Result::AT_HOME);
}

// After an abort the firmware reports 'H' wherever the mount stopped.
TEST_F(HomingTest, AbortedHomeIsNotReportedAtHome)
{
    start(true);
    EXPECT_EQ(poll("nNphgaEo150"), Result::RUNNING);
    m_homing.stop();
    EXPECT_EQ(poll("nNpHaEo150"), Result::IDLE);
}

TEST_F(HomingTest, LongOffsetMoveIsNotAFailure)
{
    start(true);
    EXPECT_EQ(poll("nNphaEo150"), Result::RUNNING);
    for (int i = 1; i < OnStepXHoming::OFFSET_MOVE_LIMIT.count(); i++)
        ASSERT_EQ(poll("nNpaEo150"), Result::RUNNING) << i;
    EXPECT_EQ(poll("nNpaEo150"), Result::FAILED);
    EXPECT_FALSE(m_homing.active());
}

// The time limit runs from the last sign of movement, not from the start.
TEST_F(HomingTest, SlowSearchDoesNotTimeOut)
{
    start(true);
    for (int i = 0; i < 1000; i++)
        ASSERT_EQ(poll("nNphaEo150"), Result::RUNNING);
    EXPECT_EQ(poll("nNpaEo150"), Result::RUNNING);
    EXPECT_EQ(poll("nNpHaEo150"), Result::AT_HOME);
}

// A refusal that the driver could not read: 'h' never shows.
TEST_F(HomingTest, HomeThatNeverStartsFailsSoon)
{
    start(true);
    for (int i = 1; i < OnStepXHoming::NO_FLAG_LIMIT.count(); i++)
        ASSERT_EQ(poll("nNpaEo150"), Result::RUNNING) << i;
    EXPECT_EQ(poll("nNpaEo150"), Result::FAILED);
}

// Without sensors the home is a goto, stopped from the hand controller here.
TEST_F(HomingTest, SensorlessHomeStoppedElsewhereFailsSoon)
{
    start(false);
    EXPECT_EQ(poll("nphaEo150"), Result::RUNNING);      // no 'N': goto active
    for (int i = 1; i < OnStepXHoming::NO_FLAG_LIMIT.count(); i++)
        ASSERT_EQ(poll("nNpaEo150"), Result::RUNNING) << i;
    EXPECT_EQ(poll("nNpaEo150"), Result::FAILED);
}

TEST_F(HomingTest, SlowPollingNeedsSeveralPollsToFail)
{
    start(false);
    EXPECT_EQ(poll("nNpaEo150", seconds(30)), Result::RUNNING);
    EXPECT_EQ(poll("nNpHaEo150", seconds(30)), Result::AT_HOME);
}

// libindidriver has its own main(); this one must win.
int main(int argc, char **argv)
{
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
