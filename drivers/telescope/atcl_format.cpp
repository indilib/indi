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

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace atcl
{
namespace
{

bool isSpace(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

std::string lower(std::string_view text)
{
    std::string out;
    out.reserve(text.size());
    for (unsigned char c : text)
        out.push_back(static_cast<char>(std::tolower(c)));
    return out;
}

} // namespace

std::string trim(std::string_view text)
{
    std::size_t begin = 0;
    while (begin < text.size() && isSpace(static_cast<unsigned char>(text[begin])))
        ++begin;
    std::size_t end = text.size();
    while (end > begin && isSpace(static_cast<unsigned char>(text[end - 1])))
        --end;
    return std::string(text.substr(begin, end - begin));
}

bool iequals(std::string_view a, std::string_view b)
{
    return lower(trim(a)) == lower(trim(b));
}

bool isNA(std::string_view text)
{
    return iequals(text, "N/A");
}

std::vector<std::string> splitPipe(std::string_view text)
{
    std::vector<std::string> fields;
    std::string cur;
    for (char c : text)
    {
        if (c == '|')
        {
            fields.push_back(cur);
            cur.clear();
        }
        else
            cur.push_back(c);
    }
    fields.push_back(cur);
    return fields;
}

std::optional<double> parseNumber(std::string_view text)
{
    std::string s = trim(text);
    if (s.empty() || isNA(s))
        return std::nullopt;

    const bool hasDot = s.find('.') != std::string::npos;
    const bool hasComma = s.find(',') != std::string::npos;
    if (hasDot && hasComma)
    {
        s.erase(std::remove(s.begin(), s.end(), ','), s.end());
    }
    else if (hasComma)
    {
        /* "7,560" / "1,234,567" are thousands. "12,5" is a decimal mark. */
        bool thousands = true;
        std::size_t start = (s[0] == '+' || s[0] == '-') ? 1 : 0;
        int digits = 0;
        int group = 0;
        bool sawComma = false;
        for (std::size_t i = start; i < s.size(); ++i)
        {
            if (s[i] == ',')
            {
                if (digits == 0 || (sawComma && group != 3) || (!sawComma && (digits < 1 || digits > 3)))
                {
                    thousands = false;
                    break;
                }
                sawComma = true;
                group = 0;
            }
            else if (std::isdigit(static_cast<unsigned char>(s[i])))
            {
                ++digits;
                if (sawComma)
                    ++group;
            }
            else
            {
                thousands = false;
                break;
            }
        }
        if (thousands && sawComma && group == 3)
            s.erase(std::remove(s.begin(), s.end(), ','), s.end());
        else
            std::replace(s.begin(), s.end(), ',', '.');
    }

    char *end = nullptr;
    const double value = std::strtod(s.c_str(), &end);
    if (end == s.c_str() || end == nullptr || *end != '\0')
        return std::nullopt;
    return value;
}

std::optional<long> parseInteger(std::string_view text)
{
    auto n = parseNumber(text);
    if (!n)
        return std::nullopt;
    return std::lround(*n);
}

std::optional<double> parseSexagesimal(std::string_view text)
{
    std::string s = trim(text);
    if (s.empty() || isNA(s))
        return std::nullopt;

    int sign = 1;
    if (s[0] == '+' || s[0] == '-')
    {
        if (s[0] == '-')
            sign = -1;
        s.erase(s.begin());
    }

    std::vector<std::string> parts;
    std::string cur;
    for (char c : s)
    {
        if (c == ':' || c == ' ' || c == '\t')
        {
            if (!cur.empty())
            {
                parts.push_back(cur);
                cur.clear();
            }
        }
        else
            cur.push_back(c);
    }
    if (!cur.empty())
        parts.push_back(cur);
    if (parts.empty() || parts.size() > 3)
        return std::nullopt;

    auto deg = parseNumber(parts[0]);
    if (!deg)
        return std::nullopt;
    double minutes = 0.0;
    double seconds = 0.0;
    if (parts.size() > 1)
    {
        auto m = parseNumber(parts[1]);
        if (!m || *m < 0.0)
            return std::nullopt;
        minutes = *m;
    }
    if (parts.size() > 2)
    {
        auto sec = parseNumber(parts[2]);
        if (!sec || *sec < 0.0)
            return std::nullopt;
        seconds = *sec;
    }

    const double magnitude = std::fabs(*deg) + minutes / 60.0 + seconds / 3600.0;
    return sign * magnitude;
}

namespace
{

std::optional<double> parseHemisphere(std::string_view text, char positive, char negative)
{
    std::string s = trim(text);
    if (s.empty() || isNA(s))
        return std::nullopt;
    int sign = 1;
    const char hem = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    if (hem == positive || hem == negative)
    {
        sign = hem == negative ? -1 : 1;
        s.pop_back();
    }
    auto value = parseSexagesimal(s);
    if (!value)
        return std::nullopt;
    return sign * std::fabs(*value);
}

void splitDms(double absValue, int &deg, int &min, int &sec)
{
    long total = std::lround(std::fabs(absValue) * 3600.0);
    if (total < 0)
        total = 0;
    deg = static_cast<int>(total / 3600);
    total %= 3600;
    min = static_cast<int>(total / 60);
    sec = static_cast<int>(total % 60);
}

} // namespace

std::optional<double> parseLatitude(std::string_view text)
{
    return parseHemisphere(text, 'N', 'S');
}

std::optional<double> parseLongitude(std::string_view text)
{
    return parseHemisphere(text, 'E', 'W');
}

std::optional<double> parseTimezone(std::string_view text)
{
    std::string s = trim(text);
    if (s.empty())
        return std::nullopt;
    const char hem = static_cast<char>(std::toupper(static_cast<unsigned char>(s.back())));
    int sign = 1;
    if (hem == 'E' || hem == 'W')
    {
        sign = hem == 'W' ? -1 : 1;
        s.pop_back();
    }
    auto hours = parseSexagesimal(s);
    if (!hours)
        hours = parseNumber(s);
    if (!hours)
        return std::nullopt;
    return sign * std::fabs(*hours);
}

std::optional<bool> parseFlag(std::string_view text)
{
    if (iequals(text, "Yes"))
        return true;
    if (iequals(text, "No"))
        return false;
    return std::nullopt;
}

std::optional<double> parseAngularRate(std::string_view text)
{
    std::string s = trim(text);
    if (s.empty() || isNA(s))
        return std::nullopt;

    std::size_t i = 0;
    if (s[0] == '+' || s[0] == '-')
        ++i;
    while (i < s.size())
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        if (std::isdigit(c) || s[i] == '.' || s[i] == ',')
            ++i;
        else
            break;
    }
    auto magnitude = parseNumber(s.substr(0, i));
    if (!magnitude)
        return std::nullopt;

    std::string unit = lower(trim(s.substr(i)));
    double scale = 1.0;
    if (unit.rfind("deg/sec", 0) == 0)
        scale = 3600.0;
    else if (unit.rfind("amin/sec", 0) == 0)
        scale = 60.0;
    else if (unit.rfind("asec/sec", 0) == 0)
        scale = 1.0;
    else if (unit == "x" || unit.empty())
        scale = unit.empty() ? 1.0 : kSiderealArcsecPerSec;
    else
        return std::nullopt;
    return *magnitude * scale;
}

std::optional<int> parsePercent(std::string_view text)
{
    std::string s = trim(text);
    if (!s.empty() && s.back() == '%')
        s.pop_back();
    auto n = parseNumber(s);
    if (!n)
        return std::nullopt;
    return static_cast<int>(std::lround(*n));
}

std::optional<CoordinateAggregate3> parseCoordinateAggregate3(std::string_view text)
{
    auto fields = splitPipe(text);
    if (fields.size() < 6)
        return std::nullopt;
    CoordinateAggregate3 sky;
    sky.raHours = parseSexagesimal(fields[0]);
    sky.decDeg = parseSexagesimal(fields[1]);
    sky.haHours = parseSexagesimal(fields[2]);
    sky.azDeg = parseSexagesimal(fields[3]);
    sky.altDeg = parseSexagesimal(fields[4]);
    sky.percent = parsePercent(fields[5]);
    return sky;
}

EquatorialPublish equatorialPublishState(bool slewingOrParking)
{
    return slewingOrParking ? EquatorialPublish::Busy : EquatorialPublish::Ok;
}

GpsStatus maestroGpsStatus(const GpsStatusInput &in)
{
    GpsStatus status;
    if (!in.commandsAvailable)
    {
        status.text = "No GPS commands";
        status.lamp = GpsLamp::Idle;
        return status;
    }
    if (!in.timeEnabled && !in.positionEnabled)
    {
        status.text = "No GPS";
        status.lamp = GpsLamp::Idle;
        return status;
    }
    const bool timeReady = !in.timeEnabled || in.timeValid;
    const bool positionReady = !in.positionEnabled || in.positionValid;
    if (!timeReady || !positionReady)
    {
        status.text = "GPS: no lock";
        status.lamp = GpsLamp::Busy;
        return status;
    }
    if (in.timeEnabled && in.positionEnabled)
        status.text = "GPS: T&P valid";
    else if (in.timeEnabled)
        status.text = "GPS: T valid";
    else
        status.text = "GPS: P valid";
    status.lamp = GpsLamp::Ok;
    return status;
}

std::optional<double> parseSeconds(std::string_view text)
{
    std::string s = lower(trim(text));
    if (s.size() > 3 && s.compare(s.size() - 3, 3, "sec") == 0)
        s.resize(s.size() - 3);
    return parseNumber(s);
}

std::optional<double> parseWithUnit(std::string_view text)
{
    const std::string s = trim(text);
    std::size_t i = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-'))
        ++i;
    while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.' || s[i] == ','))
        ++i;
    return parseNumber(s.substr(0, i));
}

std::optional<double> parseElevationMeters(std::string_view text)
{
    if (isNA(text))
        return std::nullopt;
    const std::string s = lower(trim(text));
    std::size_t i = 0;
    if (i < s.size() && (s[i] == '+' || s[i] == '-'))
        ++i;
    while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.' || s[i] == ','))
        ++i;
    auto value = parseNumber(s.substr(0, i));
    if (!value)
        return std::nullopt;
    const std::string unit = trim(s.substr(i));
    if (unit == "ft" || unit == "feet")
        return *value * 0.3048;
    if (unit.empty() || unit == "m" || unit == "meter" || unit == "meters")
        return *value;
    return std::nullopt;
}

std::optional<int> parseMeridianSeconds(std::string_view text)
{
    std::string s = trim(text);
    const std::string prefix = "Meridian ";
    if (s.size() < prefix.size() + 3)
        return std::nullopt;
    if (lower(s.substr(0, prefix.size())) != "meridian ")
        return std::nullopt;
    /* "Meridian MM:SS" is minutes and seconds until the limit, not hours. */
    int minutes = 0;
    int seconds = 0;
    if (std::sscanf(s.c_str() + prefix.size(), "%d:%d", &minutes, &seconds) != 2)
        return std::nullopt;
    if (minutes < 0 || seconds < 0)
        return std::nullopt;
    return minutes * 60 + seconds;
}

std::string formatHours(double hours)
{
    double wrapped = std::fmod(hours, 24.0);
    if (wrapped < 0.0)
        wrapped += 24.0;
    long tenths = std::lround(wrapped * 36000.0);
    if (tenths >= 24L * 36000L)
        tenths = 0;
    const int h = static_cast<int>(tenths / 36000);
    tenths %= 36000;
    const int m = static_cast<int>(tenths / 600);
    tenths %= 600;
    const int sec = static_cast<int>(tenths / 10);
    const int tenth = static_cast<int>(tenths % 10);
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d.%d", h, m, sec, tenth);
    return buf;
}

namespace
{

std::string formatSigned(double degrees, int width)
{
    int sign = degrees < 0.0 ? -1 : 1;
    int deg = 0, min = 0, sec = 0;
    splitDms(degrees, deg, min, sec);
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%c%0*d:%02d:%02d", sign < 0 ? '-' : '+', width, deg, min, sec);
    return buf;
}

std::string formatAbs(double degrees, int width, char suffix)
{
    int deg = 0, min = 0, sec = 0;
    splitDms(degrees, deg, min, sec);
    char buf[40];
    if (suffix)
        std::snprintf(buf, sizeof(buf), "%0*d:%02d:%02d%c", width, deg, min, sec, suffix);
    else
        std::snprintf(buf, sizeof(buf), "%0*d:%02d:%02d", width, deg, min, sec);
    return buf;
}

} // namespace

std::string formatSigned2(double degrees)
{
    return formatSigned(degrees, 2);
}

std::string formatSigned3(double degrees)
{
    return formatSigned(degrees, 3);
}

std::string formatUnsigned3(double degrees)
{
    double wrapped = std::fmod(degrees, 360.0);
    if (wrapped < 0.0)
        wrapped += 360.0;
    return formatAbs(wrapped, 3, '\0');
}

std::string formatLatitude(double degrees)
{
    const char hem = degrees < 0.0 ? 'S' : 'N';
    return formatAbs(degrees, 2, hem);
}

double toIndiLongitude(double eastSignedDegrees)
{
    double lon = std::fmod(eastSignedDegrees, 360.0);
    if (lon < 0.0)
        lon += 360.0;
    return lon;
}

std::string formatLongitudeIndi(double indiEastDegrees)
{
    double east = std::fmod(indiEastDegrees, 360.0);
    if (east < 0.0)
        east += 360.0;
    if (east > 180.0)
        return formatAbs(360.0 - east, 3, 'W');
    return formatAbs(east, 3, 'E');
}

std::string formatTimezone(double hoursEast)
{
    const char hem = hoursEast < 0.0 ? 'W' : 'E';
    const int minutes = static_cast<int>(std::lround(std::fabs(hoursEast) * 60.0));
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%02d:%02d%c", minutes / 60, minutes % 60, hem);
    return buf;
}

std::string formatRefractionTemperature(double celsius)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%+05.1fdegC", celsius);
    return buf;
}

std::string formatRefractionPressure(double millibars)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%07.2fmb", millibars);
    return buf;
}

std::string formatVelocity(double arcsecPerSec)
{
    char buf[64];
    const double a = std::fabs(arcsecPerSec);
    if (a >= 3600.0)
        std::snprintf(buf, sizeof(buf), "%.4fdeg/sec", arcsecPerSec / 3600.0);
    else if (a >= 60.0)
        std::snprintf(buf, sizeof(buf), "%.4famin/sec", arcsecPerSec / 60.0);
    else
        std::snprintf(buf, sizeof(buf), "%.4fasec/sec", arcsecPerSec);
    return buf;
}

std::string sanitizeUserString(std::string_view text, std::size_t maxLen)
{
    std::string out;
    out.reserve(std::min(text.size(), maxLen));
    for (char c : text)
    {
        if (c == '!' || c == ';' || c == '*')
            continue;
        out.push_back(c);
        if (out.size() >= maxLen)
            break;
    }
    return out;
}

namespace
{

bool parseHms(std::string_view text, int &hour, int &minute, int &second)
{
    const std::string s(text);
    int h = 0, m = 0, sec = 0;
    if (std::sscanf(s.c_str(), "%d:%d:%d", &h, &m, &sec) != 3)
        return false;
    if (h < 0 || h > 23 || m < 0 || m > 59 || sec < 0 || sec > 60)
        return false;
    hour = h;
    minute = m;
    second = sec;
    return true;
}

bool parseCivilDate(std::string_view text, std::string_view dateFormat, int &year, int &month, int &day)
{
    const std::string s(text);
    int a = 0, b = 0, c = 0;
    if (std::sscanf(s.c_str(), "%d/%d/%d", &a, &b, &c) != 3)
        return false;
    if (dateFormat.find("dd/mm") != std::string_view::npos)
    {
        day = a;
        month = b;
    }
    else
    {
        month = a;
        day = b;
    }
    year = c < 70 ? 2000 + c : 1900 + c;
    return month >= 1 && month <= 12 && day >= 1 && day <= 31;
}

std::optional<std::time_t> epochFromCivil(int year, int month, int day, int hour, int minute, int second)
{
    std::tm when {};
    when.tm_year = year - 1900;
    when.tm_mon = month - 1;
    when.tm_mday = day;
    when.tm_hour = hour;
    when.tm_min = minute;
    when.tm_sec = second;
    when.tm_isdst = 0;
    const std::time_t stamp = timegm(&when);
    if (stamp == static_cast<std::time_t>(-1))
        return std::nullopt;
    return stamp;
}

} // namespace

std::optional<std::time_t> utcFromTimeAggregate(std::string_view aggregate, std::string_view dateFormat,
        double tzHoursEast)
{
    /* Field 0 is standard time and belongs with the standard date. Treating that
       civil time as UTC and removing the site offset recovers the UTC instant. */
    const std::vector<std::string> fields = splitPipe(aggregate);
    if (fields.size() < 4 || fields[3].find('/') == std::string::npos)
        return std::nullopt;
    int hour = 0, minute = 0, second = 0, year = 0, month = 0, day = 0;
    if (!parseHms(fields[0], hour, minute, second))
        return std::nullopt;
    if (!parseCivilDate(fields[3], dateFormat, year, month, day))
        return std::nullopt;
    const std::optional<std::time_t> standard = epochFromCivil(year, month, day, hour, minute, second);
    if (!standard)
        return std::nullopt;
    return *standard - static_cast<std::time_t>(std::llround(tzHoursEast * 3600.0));
}

std::optional<StandardClock> standardClockFromUtc(int year, int month, int day, int hour, int minute, int second,
        double tzHoursEast)
{
    const std::optional<std::time_t> utc = epochFromCivil(year, month, day, hour, minute, second);
    if (!utc)
        return std::nullopt;
    const std::time_t localStamp = *utc + static_cast<std::time_t>(std::llround(tzHoursEast * 3600.0));
    std::tm local {};
    if (gmtime_r(&localStamp, &local) == nullptr)
        return std::nullopt;
    StandardClock clock;
    clock.year = local.tm_year + 1900;
    clock.month = local.tm_mon + 1;
    clock.day = local.tm_mday;
    clock.hour = local.tm_hour;
    clock.minute = local.tm_min;
    clock.second = local.tm_sec;
    return clock;
}

} // namespace atcl
