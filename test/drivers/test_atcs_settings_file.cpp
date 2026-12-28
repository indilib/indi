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

#include "atcl_commands.h"
#include "atcl_settings_file.h"

#include <gtest/gtest.h>

#include <map>
#include <string>
#include <vector>

namespace
{

/* Shaped like a Maestro 4 save: CRLF, the 0x1E squared sign, other controllers, and Maestro's preferences. */
const char kMaestroFile[] =
    "% Copyright 2026 Astrometric Instruments, Inc.\r\n"
    "% Maestro saved settings file.\r\n"
    "\r\n"
    "## Hardware Settings ##\r\n"
    "\r\n"
    "-- Telescope --\r\n"
    "\r\n"
    "% ATCS model: PrimeTCS-Ui\r\n"
    "\r\n"
    "KSva0.500000deg/sec\x1e -- SetViewAccel\r\n"
    "MSsx48,384,000 -- SetMotorStepsPerRevX\r\n"
    "NSad+45.00deg -- SetSoftLimitDownAngle\r\n"
    "PSff+1.5 -- SetDynaCorrFF\r\n"
    "PX1f1.00 -- SetDynaCorrX1F\r\n"
    "SSn1Ridge -- Top -- SetSite1_Name\r\n"
    "\r\n"
    "-- Dome --\r\n"
    "\r\n"
    "DSxx12 -- SetSomethingOnTheDome\r\n"
    "\r\n"
    "-- Focuser --\r\n"
    "\r\n"
    "\t!! Focuser controller not connected !!\r\n"
    "\r\n"
    "## Software Settings ##\r\n"
    "\r\n"
    "ComPortTelescope\t17\r\n";

struct FakeController
{
    std::map<std::string, std::string> values; /* by getter */
    std::map<std::string, int> refuse;         /* setter -> writes still to refuse */
    std::string stopAt;
    std::vector<std::string> writes;

    atcl::ReadSetting reader()
    {
        return [this](const std::string & get, std::string & value)
        {
            auto it = values.find(get);
            if (it == values.end())
                return false;
            value = it->second;
            return true;
        };
    }
    atcl::WriteSetting writer()
    {
        return [this](const std::string & set, const std::string & value)
        {
            writes.push_back(set + value);
            if (set == stopAt)
                return atcl::WriteOutcome::Stop;
            if (refuse[set] > 0)
            {
                --refuse[set];
                return atcl::WriteOutcome::Rejected;
            }
            values[atcl::fileGetter(set)] = value;
            return atcl::WriteOutcome::Ok;
        };
    }
};

} // namespace

TEST(SettingsFile, TableMatchesAMaestroSave)
{
    EXPECT_EQ(atcl::kFileSettingCount, 208);
    int pointing = 0;
    for (int i = 0; i < atcl::kFileSettingCount; ++i)
    {
        const std::string set = atcl::kFileSettings[i].set;
        EXPECT_EQ(atcl::findFileSetting(set), &atcl::kFileSettings[i]) << set;
        EXPECT_EQ(set.size(), 4u);
        if (atcl::isPointingSetting(set))
            ++pointing;
    }
    EXPECT_EQ(pointing, 37);
    EXPECT_TRUE(atcl::findFileSetting("QSfd") == nullptr);
    EXPECT_TRUE(atcl::findFileSetting("HHlo") == nullptr);
}

TEST(SettingsFile, GetterForEachSetter)
{
    EXPECT_EQ(atcl::fileGetter("NSad"), "NGad");
    EXPECT_EQ(atcl::fileGetter("SSa1"), "SGa1");
    EXPECT_EQ(atcl::fileGetter("PX1f"), "Px1f");
    EXPECT_EQ(atcl::fileGetter("PU1p"), "Pu1p");
}

TEST(SettingsFile, ReadsTheTelescopeSectionOnly)
{
    const atcl::ParsedFile file = atcl::parseSettingsFile(kMaestroFile, false);
    ASSERT_TRUE(file.error.empty());
    ASSERT_EQ(file.lines.size(), 6u);
    EXPECT_EQ(file.lines[0].set, "KSva");
    EXPECT_EQ(file.lines[0].value, "0.500000deg/sec\x1e");
    EXPECT_EQ(file.lines[1].value, "48,384,000");
    EXPECT_EQ(file.lines[2].value, "+45.00deg");
    EXPECT_EQ(file.lines[5].set, "SSn1");
    EXPECT_EQ(file.lines[5].value, "Ridge -- Top");
}

TEST(SettingsFile, PointingLoadRefusesAnythingElse)
{
    const atcl::ParsedFile full = atcl::parseSettingsFile(kMaestroFile, true);
    EXPECT_TRUE(full.lines.empty());
    EXPECT_EQ(full.error, "Line 10: KSva is not a pointing parameter.");

    const atcl::ParsedFile pointing =
        atcl::parseSettingsFile("-- Telescope --\nPSff+1.5 -- SetDynaCorrFF\nPX1f1.00 -- SetDynaCorrX1F\n", true);
    ASSERT_TRUE(pointing.error.empty());
    EXPECT_EQ(pointing.lines.size(), 2u);
}

TEST(SettingsFile, RefusesTheWholeFileOnABadLine)
{
    EXPECT_EQ(atcl::parseSettingsFile("PSff+1.5\nQSfdYes -- FactoryDefaults\n", false).error,
              "Line 2: 'QSfd' is not a setting.");
    EXPECT_EQ(atcl::parseSettingsFile("PSff+1.5;!HHloYes -- SetDynaCorrFF\n", false).error,
              "Line 1: PSff has a value that cannot be sent.");
    EXPECT_EQ(atcl::parseSettingsFile("PSff -- SetDynaCorrFF\n", false).error,
              "Line 1: PSff has a value that cannot be sent.");
    EXPECT_EQ(atcl::parseSettingsFile("PSff+1.5\nPSff+2.5\n", false).error, "Line 2: PSff is in the file twice.");
    EXPECT_EQ(atcl::parseSettingsFile("% only a comment\n", false).error,
              "The file has no settings in its Telescope section.");
    EXPECT_FALSE(atcl::parseSettingsFile("\x01\x02garbage\n", false).error.empty());
}

TEST(SettingsFile, WritesWhatItReads)
{
    const std::vector<atcl::FileLine> lines = {{"NSax", "1.000000deg/sec\x1e"}, {"PSff", "+1.5"}};
    const std::string text = atcl::formatSettingsFile({"PrimeTCS-Ui", "4.00.103", "13", "300", "12/02/2026 14:07:25"}, lines);
    EXPECT_TRUE(atcl::looksLikeSettingsFile(text));
    EXPECT_FALSE(atcl::looksLikeSettingsFile("#!/bin/sh\n"));
    EXPECT_NE(text.find("% ATCS firmware version: 4.00.103\r\n"), std::string::npos);
    EXPECT_NE(text.find("PSff+1.5 -- SetDynaCorrFF\r\n"), std::string::npos);
    EXPECT_NE(text.find("-- Telescope --\r\n"), std::string::npos);

    const atcl::ParsedFile back = atcl::parseSettingsFile(text, false);
    ASSERT_TRUE(back.error.empty());
    ASSERT_EQ(back.lines.size(), 2u);
    EXPECT_EQ(back.lines[0].set, "NSax");
    EXPECT_EQ(back.lines[0].value, lines[0].value);
    EXPECT_EQ(back.lines[1].value, "+1.5");
}

TEST(SettingsLoad, SendsOnlyWhatDiffers)
{
    FakeController ctl;
    ctl.values = {{"NGad", "+45.00deg"}, {"PGff", "+0.0"}, {"Px1f", "1.00"}};
    const std::vector<atcl::FileLine> lines = {{"NSad", "+45.00deg"}, {"PSff", "+1.5"}, {"PX1f", "1.00"}};
    const atcl::LoadResult result = atcl::applySettings(lines, ctl.reader(), ctl.writer());
    EXPECT_TRUE(result.ok);
    ASSERT_EQ(ctl.writes.size(), 1u);
    EXPECT_EQ(ctl.writes[0], "PSff+1.5");
    ASSERT_EQ(result.changed.size(), 1u);
    EXPECT_EQ(result.changed[0], "PSff");
}

TEST(SettingsLoad, RetriesALineThatNeededALaterOne)
{
    FakeController ctl;
    ctl.values = {{"NGad", "+45.00deg"}, {"NGam", "None"}};
    ctl.refuse["NSad"] = 1; /* out of range until the avoidance method changes */
    const std::vector<atcl::FileLine> lines = {{"NSad", "+60.00deg"}, {"NSam", "Lower"}};
    const atcl::LoadResult result = atcl::applySettings(lines, ctl.reader(), ctl.writer());
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(ctl.values["NGad"], "+60.00deg");
    EXPECT_EQ(ctl.values["NGam"], "Lower");
    EXPECT_EQ(ctl.writes.size(), 3u);
    EXPECT_EQ(result.changed.size(), 2u);
}

TEST(SettingsLoad, PutsEverythingBackWhenALineIsRefused)
{
    FakeController ctl;
    ctl.values = {{"NGad", "+45.00deg"}, {"PGff", "+0.0"}, {"Px1f", "1.00"}};
    ctl.refuse["PSff"] = 99;
    const std::vector<atcl::FileLine> lines = {{"NSad", "+60.00deg"}, {"PSff", "+900"}, {"PX1f", "2.00"}};
    const atcl::LoadResult result = atcl::applySettings(lines, ctl.reader(), ctl.writer());
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.stopped);
    ASSERT_EQ(result.rejected.size(), 1u);
    EXPECT_EQ(result.rejected[0], "PSff");
    EXPECT_TRUE(result.changed.empty());
    EXPECT_EQ(ctl.values["NGad"], "+45.00deg");
    EXPECT_EQ(ctl.values["Px1f"], "1.00");
    EXPECT_EQ(ctl.values["PGff"], "+0.0");
    /* NSad, PSff, PX1f, PSff again, then PX1f and NSad put back. */
    ASSERT_EQ(ctl.writes.size(), 6u);
    EXPECT_EQ(ctl.writes[4], "PX1f1.00");
    EXPECT_EQ(ctl.writes[5], "NSad+45.00deg");
}

TEST(SettingsLoad, StopsWhenTheControllerAsksAQuestion)
{
    FakeController ctl;
    ctl.values = {{"NGad", "+45.00deg"}, {"NGam", "None"}, {"PGff", "+0.0"}};
    ctl.stopAt = "NSam";
    const std::vector<atcl::FileLine> lines = {{"NSad", "+60.00deg"}, {"NSam", "Lower"}, {"PSff", "+1.5"}};
    const atcl::LoadResult result = atcl::applySettings(lines, ctl.reader(), ctl.writer());
    EXPECT_FALSE(result.ok);
    EXPECT_TRUE(result.stopped);
    EXPECT_EQ(ctl.writes.size(), 2u);
    EXPECT_EQ(result.changed.size(), 2u);
}

TEST(QuickKey, NamesMatchTheControllerAndTheSettingsFile)
{
    EXPECT_STREQ(atcl::kGetQuickKey, "KGq1");
    EXPECT_STREQ(atcl::kSetQuickKey, "KSq1");
    EXPECT_EQ(atcl::kQuickKeyFunctionCount, 24);
    EXPECT_STREQ(atcl::kQuickKeyFunctions[0], "CalFromEnc");
    EXPECT_EQ(atcl::quickKeyIndex("CalFromEnc"), 0);
    EXPECT_EQ(atcl::quickKeyIndex("DriftToggle"), 2);
    EXPECT_EQ(atcl::quickKeyIndex("Wobble"), 23);
    EXPECT_EQ(atcl::quickKeyIndex("hunt"), -1);
    EXPECT_EQ(atcl::quickKeyIndex("DriftToggle "), -1);
    EXPECT_EQ(atcl::quickKeyIndex(""), -1);
    EXPECT_EQ(atcl::quickKeyIndex(nullptr), -1);
    EXPECT_EQ(atcl::quickKeyIndex("NotAFunction"), -1);
    EXPECT_EQ(atcl::fileGetter(atcl::kSetQuickKey), std::string(atcl::kGetQuickKey));

    int slots = 0;
    for (const atcl::FileSetting &entry : atcl::kFileSettings)
    {
        const std::string set = entry.set;
        if (set.size() == 4 && set.compare(0, 3, "KSq") == 0 && set[3] >= '1' && set[3] <= '7')
            ++slots;
    }
    /* Maestro's save lists all seven slots. The Q Key switch writes only KSq1. */
    EXPECT_EQ(slots, 7);
}

TEST(SettingsLoad, SendsALineItCannotReadFirst)
{
    FakeController ctl;
    const std::vector<atcl::FileLine> lines = {{"HSx1", "0xFEDC"}};
    const atcl::LoadResult result = atcl::applySettings(lines, ctl.reader(), ctl.writer());
    EXPECT_TRUE(result.ok);
    EXPECT_EQ(ctl.writes.size(), 1u);
}
