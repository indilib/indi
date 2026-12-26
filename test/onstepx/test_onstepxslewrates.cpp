/*
    Tests for the OnStepX manual-move (slew) rate table, OnStepXSlewRates.h.

    Expectations come from the firmware's :R<n># handler (Guide.command.cpp)
    and GuideRateSelect (Guide.h): 0 = 0.25x, 1 = 0.5x, 2 = 1x, 3 = 2x,
    4 = 4x, 5 = 8x, 6 = 20x, 7 = 48x, 8 = half the goto rate, 9 = goto rate.
*/

#include "OnStepXSlewRates.h"

#include <gtest/gtest.h>

#include <set>
#include <string>

using OnStepXSlewRates::COUNT;
using OnStepXSlewRates::DEFAULT_INDEX;
using OnStepXSlewRates::RATES;

// The firmware rate select a :R<digit># command picks.
static int rateSelect(const char *command)
{
    const std::string c(command);
    if (c.size() != 4 || c[0] != ':' || c[1] != 'R' || c[3] != '#' || c[2] < '0' || c[2] > '9')
        return -1;
    return c[2] - '0';
}

// Clients (Ekos mount control, joystick, Polar Alignment) take the last
// entry as "Max". It must be the goto rate, :R9#, not :RS# (half of it).
TEST(SlewRates, LastEntryIsTheGotoRate)
{
    EXPECT_STREQ(RATES[COUNT - 1].command, ":R9#");
    EXPECT_STREQ(RATES[COUNT - 1].label, "Max");
}

// 1x and slower (:R0# to :R2#, :RG#) also set the NV pulse-guide rate.
TEST(SlewRates, NoRateWritesThePulseGuideRate)
{
    for (int i = 0; i < COUNT; i++)
    {
        const int select = rateSelect(RATES[i].command);
        ASSERT_GE(select, 0) << RATES[i].command << " is not a :R<digit># command";
        EXPECT_GE(select, 3) << RATES[i].command << " is 1x or slower";
    }
}

// Every firmware rate from 2x up to the goto rate, slowest first, no gaps.
TEST(SlewRates, CoversTwoXToMaxInOrder)
{
    ASSERT_EQ(COUNT, 7);
    for (int i = 0; i < COUNT; i++)
        EXPECT_EQ(rateSelect(RATES[i].command), 3 + i) << "entry " << i;
}

TEST(SlewRates, LabelsMatchTheFirmwareRates)
{
    const char *expected[] = { "2x", "4x", "8x", "20x", "48x", "Half-Max", "Max" };
    ASSERT_EQ(sizeof(expected) / sizeof(expected[0]), static_cast<size_t>(COUNT));
    std::set<std::string> seen;
    for (int i = 0; i < COUNT; i++)
    {
        EXPECT_STREQ(RATES[i].label, expected[i]);
        EXPECT_TRUE(seen.insert(RATES[i].label).second) << "duplicate label " << RATES[i].label;
    }
}

TEST(SlewRates, DefaultIsEightX)
{
    ASSERT_GE(DEFAULT_INDEX, 0);
    ASSERT_LT(DEFAULT_INDEX, COUNT);
    EXPECT_STREQ(RATES[DEFAULT_INDEX].command, ":R5#");
}
