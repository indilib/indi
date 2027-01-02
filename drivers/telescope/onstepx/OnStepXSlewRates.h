/*
    OnStepX INDI Driver — manual-move (slew) rates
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

    Header-only, no INDI dependencies.

    TELESCOPE_SLEW_RATE entries and the :R<n># command each one sends (reply:
    nothing).  The firmware's guide rate selects (Guide.h, GuideRateSelect) are
    0 = 0.25x, 1 = 0.5x, 2 = 1x, 3 = 2x, 4 = 4x, 5 = 8x, 6 = 20x, 7 = 48x,
    8 = half the goto rate, 9 = the goto rate.

    Rates 0 to 2 (and :RG#) are left out: a rate of 1x or less also becomes the
    pulse-guide rate and is written to NV (GUIDE_SEPARATE_PULSE_RATE,
    Guide.command.cpp), which would replace the GUIDE_RATE the client set.

    The last entry must be the goto rate (:R9#).  Clients take the last entry
    as "Max" (Ekos's mount control, joystick and Polar Alignment rotation).
    Until 2026-12-09 it was :RS# (half the goto rate), so those moves ran at
    half speed.
*/

#pragma once

namespace OnStepXSlewRates
{

struct Rate
{
    const char *label;
    const char *command;
};

static constexpr Rate RATES[] =
{
    { "2x",       ":R3#" },
    { "4x",       ":R4#" },
    { "8x",       ":R5#" },
    { "20x",      ":R6#" },
    { "48x",      ":R7#" },
    { "Half-Max", ":R8#" },
    { "Max",      ":R9#" },
};

static constexpr int COUNT = sizeof(RATES) / sizeof(RATES[0]);

// Selected at startup, before the config is loaded: 8x, as in indi_lx200_OnStep.
static constexpr int DEFAULT_INDEX = 2;

} // namespace OnStepXSlewRates
