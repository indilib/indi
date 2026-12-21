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

#include "atcl_format.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <string>

#include <gtest/gtest.h>

TEST(Format, NotAvailableAndBlank)
{
    EXPECT_FALSE(atcl::parseSexagesimal("N/A"));
    EXPECT_FALSE(atcl::parseSexagesimal(" n/a "));
    EXPECT_FALSE(atcl::parseLatitude("N/A"));
    EXPECT_TRUE(atcl::isNA(" N/A "));
}

TEST(Format, SpacesCommasAndLeadingZeros)
{
    auto hours = atcl::parseSexagesimal(" 01 02 03.5 ");
    ASSERT_TRUE(hours);
    EXPECT_NEAR(*hours, 1.0 + 2.0 / 60.0 + 3.5 / 3600.0, 1e-9);

    auto comma = atcl::parseSexagesimal("12:30:00,5");
    ASSERT_TRUE(comma);
    EXPECT_NEAR(*comma, 12.5 + 0.5 / 3600.0, 1e-9);

    auto thousands = atcl::parseInteger("7,560");
    ASSERT_TRUE(thousands);
    EXPECT_EQ(*thousands, 7560);

    auto decimal = atcl::parseNumber("12,5");
    ASSERT_TRUE(decimal);
    EXPECT_NEAR(*decimal, 12.5, 1e-9);
}

TEST(Format, HemisphereAndIndiLongitude)
{
    auto lat = atcl::parseLatitude("32:30:00S");
    ASSERT_TRUE(lat);
    EXPECT_NEAR(*lat, -32.5, 1e-9);

    auto lon = atcl::parseLongitude("110:00:00W");
    ASSERT_TRUE(lon);
    EXPECT_NEAR(*lon, -110.0, 1e-6);
    EXPECT_NEAR(atcl::toIndiLongitude(*lon), 250.0, 1e-6);

    EXPECT_EQ(atcl::formatLongitudeIndi(250.0), "110:00:00W");
    EXPECT_EQ(atcl::formatLatitude(-32.5), "32:30:00S");
}

TEST(Format, HoursRoundTripAndSignedDec)
{
    EXPECT_EQ(atcl::formatHours(5.5), "05:30:00.0");
    EXPECT_EQ(atcl::formatSigned2(-12.5), "-12:30:00");
    EXPECT_EQ(atcl::formatSigned2(0), "+00:00:00");
    auto back = atcl::parseSexagesimal(atcl::formatHours(15.25));
    ASSERT_TRUE(back);
    EXPECT_NEAR(*back, 15.25, 1.0 / 36000.0);
}

TEST(Format, VelocitySecondsPercentMeridian)
{
    auto slow = atcl::parseAngularRate("+15.041067asec/sec");
    ASSERT_TRUE(slow);
    EXPECT_NEAR(*slow, atcl::kSiderealArcsecPerSec, 1e-6);

    auto fast = atcl::parseAngularRate("0.8deg/sec");
    ASSERT_TRUE(fast);
    EXPECT_NEAR(*fast, 0.8 * 3600.0, 1e-6);

    auto guide = atcl::parseAngularRate("1.5X");
    ASSERT_TRUE(guide);
    EXPECT_NEAR(*guide, 1.5 * atcl::kSiderealArcsecPerSec, 1e-4);

    auto accel = atcl::parseAngularRate("1.00deg/sec2");
    ASSERT_TRUE(accel);
    EXPECT_NEAR(*accel, 3600.0, 1e-6);

    auto pct = atcl::parsePercent("042%");
    ASSERT_TRUE(pct);
    EXPECT_EQ(*pct, 42);

    auto sec = atcl::parseSeconds("60.000sec");
    ASSERT_TRUE(sec);
    EXPECT_NEAR(*sec, 60.0, 1e-9);

    auto mer = atcl::parseMeridianSeconds("Meridian 01:30");
    ASSERT_TRUE(mer);
    EXPECT_EQ(*mer, 90);
    EXPECT_FALSE(atcl::parseMeridianSeconds("None"));
}

TEST(Format, CoordinateAggregateKeepsRaHoursAndSouthAzimuth)
{
    /* Osoyoos, due south, altitude about 41 degrees. RA stays in hours.
       Azimuth 180 must not be read as altitude, and hour angle must not
       be published as azimuth (that pair sits near the north celestial pole). */
    const char *wire = "13:17:06|-03:50:52|00:00:12|180:00:00|+41:00:00|100%";
    auto sky = atcl::parseCoordinateAggregate3(wire);
    ASSERT_TRUE(sky);
    ASSERT_TRUE(sky->raHours);
    ASSERT_TRUE(sky->decDeg);
    ASSERT_TRUE(sky->haHours);
    ASSERT_TRUE(sky->azDeg);
    ASSERT_TRUE(sky->altDeg);
    EXPECT_NEAR(*sky->raHours, 13.0 + 17.0 / 60.0 + 6.0 / 3600.0, 1e-9);
    EXPECT_LT(*sky->raHours, 24.0);
    EXPECT_NEAR(*sky->decDeg, -(3.0 + 50.0 / 60.0 + 52.0 / 3600.0), 1e-9);
    EXPECT_NEAR(*sky->haHours, 12.0 / 3600.0, 1e-9);
    EXPECT_NEAR(*sky->azDeg, 180.0, 1e-9);
    EXPECT_NEAR(*sky->altDeg, 41.0, 1e-9);
    EXPECT_EQ(sky->percent.value_or(-1), 100);

    auto missing = atcl::parseCoordinateAggregate3("N/A|N/A|N/A|N/A|N/A|0%");
    ASSERT_TRUE(missing);
    EXPECT_FALSE(missing->raHours);
    EXPECT_FALSE(missing->decDeg);
    EXPECT_FALSE(missing->azDeg);
    EXPECT_FALSE(missing->altDeg);
    EXPECT_FALSE(atcl::parseCoordinateAggregate3("13:17:06|-03:50:52"));

    EXPECT_EQ(atcl::equatorialPublishState(false), atcl::EquatorialPublish::Ok);
    EXPECT_EQ(atcl::equatorialPublishState(true), atcl::EquatorialPublish::Busy);
}

TEST(Format, MaestroGpsStatus)
{
    atcl::GpsStatusInput off;
    off.commandsAvailable = true;
    auto none = atcl::maestroGpsStatus(off);
    EXPECT_EQ(none.text, "No GPS");
    EXPECT_EQ(none.lamp, atcl::GpsLamp::Idle);

    atcl::GpsStatusInput waiting = off;
    waiting.timeEnabled = true;
    waiting.positionEnabled = true;
    auto nolock = atcl::maestroGpsStatus(waiting);
    EXPECT_EQ(nolock.text, "GPS: no lock");
    EXPECT_EQ(nolock.lamp, atcl::GpsLamp::Busy);

    waiting.timeValid = true;
    EXPECT_EQ(atcl::maestroGpsStatus(waiting).text, "GPS: no lock");

    waiting.positionValid = true;
    auto both = atcl::maestroGpsStatus(waiting);
    EXPECT_EQ(both.text, "GPS: T&P valid");
    EXPECT_EQ(both.lamp, atcl::GpsLamp::Ok);

    atcl::GpsStatusInput timeOnly = off;
    timeOnly.timeEnabled = true;
    timeOnly.timeValid = true;
    EXPECT_EQ(atcl::maestroGpsStatus(timeOnly).text, "GPS: T valid");

    atcl::GpsStatusInput posOnly = off;
    posOnly.positionEnabled = true;
    posOnly.positionValid = true;
    EXPECT_EQ(atcl::maestroGpsStatus(posOnly).text, "GPS: P valid");

    EXPECT_EQ(atcl::maestroGpsStatus({}).text, "No GPS commands");
}

TEST(Format, GpsElevationToMeters)
{
    auto meters = atcl::parseElevationMeters("312.4m");
    ASSERT_TRUE(meters);
    EXPECT_NEAR(*meters, 312.4, 1e-6);

    auto feet = atcl::parseElevationMeters("1025.0ft");
    ASSERT_TRUE(feet);
    EXPECT_NEAR(*feet, 1025.0 * 0.3048, 1e-6);

    EXPECT_FALSE(atcl::parseElevationMeters("N/A"));
    EXPECT_FALSE(atcl::parseElevationMeters("1013.25mb"));
}

TEST(Format, NumberWithUnitSuffix)
{
    /* DOC-11 DEG is "XX.Xdeg" and TEMP is "XX.XdegC". The workbook lists some angles with no unit. */
    auto horizon = atcl::parseWithUnit("10.00deg");
    ASSERT_TRUE(horizon);
    EXPECT_NEAR(*horizon, 10.0, 1e-9);

    auto negative = atcl::parseWithUnit("-12.5deg");
    ASSERT_TRUE(negative);
    EXPECT_NEAR(*negative, -12.5, 1e-9);

    auto temperature = atcl::parseWithUnit("10.0degC");
    ASSERT_TRUE(temperature);
    EXPECT_NEAR(*temperature, 10.0, 1e-9);

    auto bare = atcl::parseWithUnit("225.00");
    ASSERT_TRUE(bare);
    EXPECT_NEAR(*bare, 225.0, 1e-9);

    auto comma = atcl::parseWithUnit("12,5deg");
    ASSERT_TRUE(comma);
    EXPECT_NEAR(*comma, 12.5, 1e-9);

    EXPECT_FALSE(atcl::parseWithUnit("N/A"));
    EXPECT_FALSE(atcl::parseWithUnit("deg"));
    EXPECT_FALSE(atcl::parseWithUnit(""));
}

TEST(Format, TimezoneAndSanitize)
{
    auto tz = atcl::parseTimezone("07:00W");
    ASSERT_TRUE(tz);
    EXPECT_NEAR(*tz, -7.0, 1e-9);
    EXPECT_EQ(atcl::formatTimezone(-7.0), "07:00W");
    EXPECT_EQ(atcl::formatTimezone(5.5), "05:30E");
    EXPECT_EQ(atcl::sanitizeUserString("A!B;C*D", 14), "ABCD");
}

TEST(Format, Flag)
{
    auto yes = atcl::parseFlag(" yes ");
    ASSERT_TRUE(yes);
    EXPECT_TRUE(*yes);
    auto no = atcl::parseFlag("No");
    ASSERT_TRUE(no);
    EXPECT_FALSE(*no);
    EXPECT_FALSE(atcl::parseFlag("Maybe"));
}

namespace
{

std::time_t utcEpoch(int year, int month, int day, int hour, int minute, int second)
{
    std::tm when {};
    when.tm_year = year - 1900;
    when.tm_mon = month - 1;
    when.tm_mday = day;
    when.tm_hour = hour;
    when.tm_min = minute;
    when.tm_sec = second;
    when.tm_isdst = 0;
    return timegm(&when);
}

/* TGta as the controller sends it: standard time, UTC time of day, LAST, standard date, JD.
   The date is the local calendar day, not the UTC date. */
std::string aggregateAt(std::time_t utc, double tzHoursEast)
{
    const std::time_t localStamp = utc + static_cast<std::time_t>(std::llround(tzHoursEast * 3600.0));
    std::tm utcTm {};
    std::tm localTm {};
    gmtime_r(&utc, &utcTm);
    gmtime_r(&localStamp, &localTm);
    char buf[128];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d|%02d:%02d:%02d|00:00:00|%02d/%02d/%02d|0",
                  localTm.tm_hour, localTm.tm_min, localTm.tm_sec,
                  utcTm.tm_hour, utcTm.tm_min, utcTm.tm_sec,
                  localTm.tm_mon + 1, localTm.tm_mday, localTm.tm_year % 100);
    return buf;
}

/* What warnIfConfigLooksWrong used to do: timegm(standard date + UTC time of day). */
std::time_t naiveUtc(const std::string &aggregate)
{
    const std::vector<std::string> fields = atcl::splitPipe(aggregate);
    int hour = 0, minute = 0, second = 0, month = 0, day = 0, year = 0;
    std::sscanf(fields[1].c_str(), "%d:%d:%d", &hour, &minute, &second);
    std::sscanf(fields[3].c_str(), "%d/%d/%d", &month, &day, &year);
    const int fullYear = year < 70 ? 2000 + year : 1900 + year;
    return utcEpoch(fullYear, month, day, hour, minute, second);
}

struct ClockCase
{
    const char *name;
    int year;
    int month;
    int day;
    int hour;
    int minute;
    int second;
    double tzHoursEast;
    bool dateLine;
};

} // namespace

TEST(Format, TimeAggregateUtcAcrossDateLine)
{
    /* The reported host was America/Los_Angeles. The result must not depend on that zone. */
    const char *previousTz = std::getenv("TZ");
    const std::string savedTz = previousTz != nullptr ? previousTz : "";
    const bool hadTz = previousTz != nullptr;
    setenv("TZ", "America/Los_Angeles", 1);
    tzset();

    const ClockCase cases[] =
    {
        {"pacific just before UTC midnight", 2026, 12, 11, 23, 59, 59, -8.0, false},
        {"pacific just after UTC midnight", 2026, 12, 12, 0, 0, 1, -8.0, true},
        {"pacific one second before local midnight", 2026, 12, 12, 7, 59, 59, -8.0, true},
        {"pacific at local midnight", 2026, 12, 12, 8, 0, 0, -8.0, false},
        {"east of UTC just before UTC midnight", 2026, 12, 11, 23, 59, 59, 10.0, true},
        {"east of UTC just after UTC midnight", 2026, 12, 12, 0, 0, 1, 10.0, false},
        {"half-hour zone just before its date line", 2026, 12, 11, 18, 29, 59, 5.5, false},
        {"half-hour zone just after its date line", 2026, 12, 11, 18, 30, 0, 5.5, true},
    };

    for (const ClockCase &item : cases)
    {
        SCOPED_TRACE(item.name);
        const std::time_t host = utcEpoch(item.year, item.month, item.day, item.hour, item.minute, item.second);
        const std::string aggregate = aggregateAt(host, item.tzHoursEast);
        const double naive = std::fabs(std::difftime(naiveUtc(aggregate), host));
        if (item.dateLine)
            EXPECT_EQ(naive, 86400.0) << aggregate;
        else
            EXPECT_EQ(naive, 0.0) << aggregate;

        const auto got = atcl::utcFromTimeAggregate(aggregate, "mm/dd/yy", item.tzHoursEast);
        ASSERT_TRUE(got) << aggregate;
        EXPECT_EQ(std::difftime(*got, host), 0.0) << aggregate;
    }

    /* 2026-12-12 00:53:01 UTC, controller 1 s behind, site -8 h. The log was 86401 s. */
    const std::time_t host = utcEpoch(2026, 12, 12, 0, 53, 1);
    const char *aggregate = "16:53:00|00:53:00|00:00:00|12/11/26|0";
    EXPECT_EQ(std::fabs(std::difftime(naiveUtc(aggregate), host)), 86401.0);
    const auto got = atcl::utcFromTimeAggregate(aggregate, "mm/dd/yy", -8.0);
    ASSERT_TRUE(got);
    EXPECT_EQ(std::difftime(*got, host), -1.0);

    /* Same instant, controller date format dd/mm/yy. 11/12/26 is 11 December, not 12 November. */
    const std::time_t afterMidnight = utcEpoch(2026, 12, 12, 0, 0, 1);
    const auto dmy = atcl::utcFromTimeAggregate("16:00:01|00:00:01|00:00:00|11/12/26|0", "dd/mm/yy", -8.0);
    ASSERT_TRUE(dmy);
    EXPECT_EQ(*dmy, afterMidnight);

    if (hadTz)
        setenv("TZ", savedTz.c_str(), 1);
    else
        unsetenv("TZ");
    tzset();
}

TEST(Format, StandardClockFromUtcAcrossDateLine)
{
    const auto pacific = atcl::standardClockFromUtc(2026, 12, 12, 0, 53, 0, -8.0);
    ASSERT_TRUE(pacific);
    EXPECT_EQ(pacific->year, 2026);
    EXPECT_EQ(pacific->month, 12);
    EXPECT_EQ(pacific->day, 11);
    EXPECT_EQ(pacific->hour, 16);
    EXPECT_EQ(pacific->minute, 53);
    EXPECT_EQ(pacific->second, 0);

    const auto east = atcl::standardClockFromUtc(2026, 12, 11, 18, 30, 0, 5.5);
    ASSERT_TRUE(east);
    EXPECT_EQ(east->year, 2026);
    EXPECT_EQ(east->month, 12);
    EXPECT_EQ(east->day, 12);
    EXPECT_EQ(east->hour, 0);
    EXPECT_EQ(east->minute, 0);
    EXPECT_EQ(east->second, 0);

    /* The date Push writes, read back, is the original UTC instant. */
    char date[16];
    std::snprintf(date, sizeof(date), "%02d/%02d/%02d", pacific->month, pacific->day, pacific->year % 100);
    EXPECT_STREQ(date, "12/11/26");
    char aggregate[96];
    std::snprintf(aggregate, sizeof(aggregate), "%02d:%02d:%02d|00:53:00|00:00:00|%s|0",
                  pacific->hour, pacific->minute, pacific->second, date);
    const auto back = atcl::utcFromTimeAggregate(aggregate, "mm/dd/yy", -8.0);
    ASSERT_TRUE(back);
    EXPECT_EQ(*back, utcEpoch(2026, 12, 12, 0, 53, 0));
}
