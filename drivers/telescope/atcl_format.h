/*
    ATCL value parsers and formatters.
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

    Formats follow DOC-11 §2.13 and the Notes sheet of ATCL2_Client240605.xlsx.
    Replies may use a space instead of ':', a comma as the decimal mark,
    leading zeros, and "N/A" when the mount is not aligned.
*/

#pragma once

#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace atcl
{

std::string trim(std::string_view text);
bool iequals(std::string_view a, std::string_view b);
bool isNA(std::string_view text);

std::vector<std::string> splitPipe(std::string_view text);

/* Thousands separators ("7,560") and comma decimal marks ("12,5"). */
std::optional<double> parseNumber(std::string_view text);
std::optional<long> parseInteger(std::string_view text);

/* Hours or degrees. Nullopt on N/A or a malformed string. */
std::optional<double> parseSexagesimal(std::string_view text);

/* Hemisphere suffix. Latitude: N positive. Longitude: east positive, west negative. */
std::optional<double> parseLatitude(std::string_view text);
std::optional<double> parseLongitude(std::string_view text);

/* TIMEZONE HH:MMh. West is negative (hours added to UTC to get local standard time). */
std::optional<double> parseTimezone(std::string_view text);

std::optional<bool> parseFlag(std::string_view text);

/* VELOCITY / AXIAL_VEL / ACCELERATION. Result is arcsec/sec or arcsec/sec^2.
   A bare trailing X is sidereal-rate multiples (15.041067 arcsec/s each). */
std::optional<double> parseAngularRate(std::string_view text);

/* "NNN%" */
std::optional<int> parsePercent(std::string_view text);

/* CGa3 reply: RA | Dec | HA | Az | Alt | GoTo%.
   RA and HA are hours. Dec, Az and Alt are degrees. Azimuth is east of north,
   so due south is 180. A reply with fewer than six fields is nullopt.
   An N/A field is an empty optional and does not reject the rest. */
struct CoordinateAggregate3
{
    std::optional<double> raHours;
    std::optional<double> decDeg;
    std::optional<double> haHours;
    std::optional<double> azDeg;
    std::optional<double> altDeg;
    std::optional<int> percent;
};
std::optional<CoordinateAggregate3> parseCoordinateAggregate3(std::string_view text);

/* Busy while a slew or a park is in progress. Ok while tracking, idle, or parked.
   INDI::Telescope::NewRaDec reports Idle for idle and parked. The sky map treats
   a live position as Ok or Busy, so the driver replaces Idle after NewRaDec. */
enum class EquatorialPublish
{
    Ok,
    Busy
};
EquatorialPublish equatorialPublishState(bool slewingOrParking);

/* Maestro's main-screen GPS line, from firmware 4.00.103 TGgt/TGgp/TGvt/TGvp.
   "No GPS" when neither source is enabled. "GPS: no lock" while an enabled
   source is not valid yet. Otherwise "GPS: T valid", "GPS: P valid", or
   "GPS: T&P valid". commandsAvailable false means the firmware has no GPS commands. */
struct GpsStatusInput
{
    bool commandsAvailable = false;
    bool timeEnabled = false;
    bool positionEnabled = false;
    bool timeValid = false;
    bool positionValid = false;
};
enum class GpsLamp
{
    Idle,
    Busy,
    Ok
};
struct GpsStatus
{
    std::string text;
    GpsLamp lamp = GpsLamp::Idle;
};
GpsStatus maestroGpsStatus(const GpsStatusInput &in);

/* "XXX.XXXsec" */
std::optional<double> parseSeconds(std::string_view text);

/* A number followed by an optional unit: DEG "XX.Xdeg", TEMP "XX.XdegC", or a bare "225.00".
   The unit is dropped, not converted. */
std::optional<double> parseWithUnit(std::string_view text);

/* SGge: "DD.DDm" or "DD.DDft". Result is meters. Feet are converted (0.3048 m).
   N/A and any other unit are nullopt. */
std::optional<double> parseElevationMeters(std::string_view text);

/* "Meridian MM:SS" -> seconds. Other strings (including "None") -> nullopt. */
std::optional<int> parseMeridianSeconds(std::string_view text);

/* Precise HOURS: HH:MM:SS.T (DOC-11 precise range is written with tenths). */
std::string formatHours(double hours);

/* SIGNED_2DIGIT sDD:MM:SS, sign always present. */
std::string formatSigned2(double degrees);

/* SIGNED_3DIGIT sDDD:MM:SS. */
std::string formatSigned3(double degrees);

/* UNSIGNED_3DIGIT DDD:MM:SS. */
std::string formatUnsigned3(double degrees);

/* LATITUDE DD:MM:SSh and LONGITUDE DDD:MM:SSh.
   indiLongitude is 0..360 degrees east. */
std::string formatLatitude(double degrees);
std::string formatLongitudeIndi(double indiEastDegrees);
std::string formatTimezone(double hoursEast);

/* INDI longitude (0..360 east) from an ATCL signed-east longitude. */
double toIndiLongitude(double eastSignedDegrees);

/* Guide / view velocity. */
std::string formatVelocity(double arcsecPerSec);

/* PSrt sDD.DdegC and PSrp DDDD.DDmb. hPa and mbar are the same unit. */
std::string formatRefractionTemperature(double celsius);
std::string formatRefractionPressure(double millibars);

/* Characters '!', ';' and '*' are illegal in ATCL user strings (DOC-11 §2.11.6). */
std::string sanitizeUserString(std::string_view text, std::size_t maxLen);

constexpr double kSiderealArcsecPerSec = 15.041067;

/* TGta is "std|UTC|LAST|date|JD" (ATCL2_Client240605.xlsx). UTC and LAST are times of
   day. The date is the standard date TSsd stores: the site's local calendar day, not the
   UTC date. tzHoursEast is the hours added to UTC to get that standard time (west negative).
   Pairing the standard date with the UTC time of day is one day off while those dates differ. */
std::optional<std::time_t> utcFromTimeAggregate(std::string_view aggregate, std::string_view dateFormat,
        double tzHoursEast);

/* Civil clock TSsd and TSst take. Inverse of utcFromTimeAggregate for a whole UTC instant. */
struct StandardClock
{
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

std::optional<StandardClock> standardClockFromUtc(int year, int month, int day, int hour, int minute, int second,
        double tzHoursEast);

} // namespace atcl
