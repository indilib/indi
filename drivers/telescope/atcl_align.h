/*
    Alignment decisions that do not need the INDI driver.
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

#pragma once

#include <cctype>
#include <string_view>

namespace atcl
{

/* Auto sync calibrates only a finished alignment. Preliminary is not aligned. */
inline bool autoModeAligns(std::string_view alignState)
{
    return alignState != "Complete";
}

/* Align-from-sync is AFcn. The workbook's Nearly* types are a different procedure. */
inline bool alignmentTypeRefusesSyncAlign(std::string_view alignType)
{
    return alignType == "NearlyPolar" || alignType == "NearlyAltAz";
}

/*
    NonFull starting positions (fork, meridian avoidance None or Lower).

    ATCL2_Client240605.xlsx Set/GetAlignmentStartingPositionNonFull (ASpn / AGpn)
    says: "See SkyWalker User's Manual for a list of Starting Position names"
    and that the list depends on meridian avoidance. The parameter cell is blank.
    DOC-28 is not in this repo, so the on-wire spelling is not confirmed.
    This is the only table the driver sends. Match ignores spaces and case
    ("Due East" and "DueEast" are the same row) but the wire column is what ASpn gets.
*/
struct StartPosition
{
    const char *wire;
    const char *label;
};

inline constexpr StartPosition kNonFullStartPositions[] =
{
    {"None", "None"},
    {"DueEast", "Due east"},
    {"DueWest", "Due west"},
    {"AtPoleMeridian", "At the pole on the meridian"},
    {"AtZenith", "At zenith"},
    {"DueNorth", "Due north"},
    {"DueSouth", "Due south"},
};

inline constexpr int kNonFullStartPositionCount =
    static_cast<int>(sizeof(kNonFullStartPositions) / sizeof(kNonFullStartPositions[0]));

static_assert(kNonFullStartPositionCount == 7, "fork NonFull starting-position table");

inline bool sameStartToken(std::string_view a, std::string_view b)
{
    std::size_t i = 0;
    std::size_t j = 0;
    while (true)
    {
        while (i < a.size() && a[i] == ' ')
            ++i;
        while (j < b.size() && b[j] == ' ')
            ++j;
        if (i >= a.size() || j >= b.size())
            return i >= a.size() && j >= b.size();
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[j]);
        if (std::tolower(ca) != std::tolower(cb))
            return false;
        ++i;
        ++j;
    }
}

inline const StartPosition *matchStartPosition(std::string_view wire)
{
    for (int i = 0; i < kNonFullStartPositionCount; ++i)
    {
        if (sameStartToken(wire, kNonFullStartPositions[i].wire))
            return &kNonFullStartPositions[i];
    }
    return nullptr;
}

/*
    HomeSeek slews to the anchor, then seeks the index switches.
    GetMoveMode returns "Anchor" for that slew and "Homing" for the seek
    (workbook GetMoveMode: Track, Decel, Slew, View, GoTo, TMove, Homing, Anchor).
    AGht applies to the seek, not the slew. A long slew on the 0.5 m fork
    must not be killed at AGht+30. The anchor phase still has a cap.
*/
inline constexpr double kHomeAnchorSlewAllowanceSec = 900.0;
inline constexpr double kHomeSeekMarginSec = 30.0;

/* GoToPark is the same kind of slew as the one to the home anchor, so it gets the same cap. */
inline constexpr double kParkSlewAllowanceSec = kHomeAnchorSlewAllowanceSec;

enum class HomeSeekTick
{
    Wait,
    ArmSeekClock,
    TimedOut
};

struct HomeSeekClock
{
    bool sawAnchor = false;
    bool armed = false;
};

inline HomeSeekTick homeSeekTick(HomeSeekClock &clock, std::string_view moveMode, double sinceCommandSec,
                                 double sinceArmSec, double homeTimeoutSec,
                                 double anchorAllowanceSec = kHomeAnchorSlewAllowanceSec)
{
    const bool anchor = moveMode.find("Anchor") != std::string_view::npos;
    const bool homing = moveMode.find("Homing") != std::string_view::npos;
    if (!clock.armed)
    {
        if (anchor)
            clock.sawAnchor = true;
        /* Arm once the index seek itself is underway, or the anchor slew has ended. */
        if (homing || (clock.sawAnchor && !anchor))
        {
            clock.armed = true;
            return HomeSeekTick::ArmSeekClock;
        }
        if (sinceCommandSec > anchorAllowanceSec)
            return HomeSeekTick::TimedOut;
        return HomeSeekTick::Wait;
    }
    if (sinceArmSec > homeTimeoutSec + kHomeSeekMarginSec)
        return HomeSeekTick::TimedOut;
    return HomeSeekTick::Wait;
}

} // namespace atcl
