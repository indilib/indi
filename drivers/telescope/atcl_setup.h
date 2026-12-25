/*
    Catalog of ATCS commissioning settings that Maestro can change.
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

    Factory reset, bootloader, hard-limit override, and mount-default
    presets are not in this catalog.
*/

#pragma once

namespace atcl
{

enum class SetupKind
{
    Integer,
    YesNo,
    Velocity,
    Accel,
    Number
};

struct SetupField
{
    const char *property;
    const char *element;
    const char *label;
    const char *getMnem;
    const char *setMnem;
    SetupKind kind;
    double minv;
    double maxv;
};

struct SetupGroup
{
    const char *property;
    const char *label;
    int begin;
    int count;
    const char *tab;
};

struct ChoiceField
{
    const char *property;
    const char *label;
    const char *getMnem;
    const char *setMnem;
    const char *first;
    const char *second;
};

inline constexpr SetupField kSetupFields[] =
{
    /* Set on ATCS_MOTOR_VALUES writes MSsx/MSsy while parked or idle. Drift Trim only
       computes the next count; the user types it into Steps/rev and presses Set. */
    {"ATCS_MOTOR_VALUES", "STEPS_X", "Steps/rev X", "MGsx", "MSsx", SetupKind::Integer, 1000, 99999998},
    {"ATCS_MOTOR_VALUES", "STEPS_Y", "Steps/rev Y", "MGsy", "MSsy", SetupKind::Integer, 1000, 99999998},
    {"ATCS_MOTOR_VALUES", "VELMAX_X", "VelMax X (\"/s)", "NGvx", "NSvx", SetupKind::Velocity, 0, 200000},
    {"ATCS_MOTOR_VALUES", "VELMAX_Y", "VelMax Y (\"/s)", "NGvy", "NSvy", SetupKind::Velocity, 0, 200000},
    {"ATCS_MOTOR_VALUES", "ACCEL_X", "AccelMax X (\"/s^2)", "NGax", "NSax", SetupKind::Accel, 0, 200000},
    {"ATCS_MOTOR_VALUES", "ACCEL_Y", "AccelMax Y (\"/s^2)", "NGay", "NSay", SetupKind::Accel, 0, 200000},

    {"ATCS_ENCODERS", "ENABLE_X", "Enabled X", "EGnx", "ESnx", SetupKind::YesNo, 0, 1},
    {"ATCS_ENCODERS", "ENABLE_Y", "Enabled Y", "EGny", "ESny", SetupKind::YesNo, 0, 1},
    {"ATCS_ENCODERS", "CPR_X", "Counts/rev X", "EGcx", "EScx", SetupKind::Integer, 100, 99999998},
    {"ATCS_ENCODERS", "CPR_Y", "Counts/rev Y", "EGcy", "EScy", SetupKind::Integer, 100, 99999998},
    {"ATCS_ENCODERS", "DISPARITY", "Cal disparity (deg)", "EGda", "ESda", SetupKind::Number, 0, 180},
    {"ATCS_ENCODERS", "TRACK_LOCK", "Track lock", "EGtl", "EStl", SetupKind::YesNo, 0, 1},
    {"ATCS_ENCODERS", "CORR_X", "Track-lock corr X", "EGax", "ESax", SetupKind::Integer, 0, 10},
    {"ATCS_ENCODERS", "CORR_Y", "Track-lock corr Y", "EGay", "ESay", SetupKind::Integer, 0, 10},
    {"ATCS_ENCODERS", "CADENCE", "Track-lock cadence", "EGac", "ESac", SetupKind::Integer, 1, 1000},
    {"ATCS_ENCODERS", "ERR_LIMIT", "Track-lock error limit", "EGel", "ESel", SetupKind::Integer, 0, 10000},
    {"ATCS_ENCODERS", "AFTER_GOTO", "Track lock after GoTo", "EGtg", "EStg", SetupKind::YesNo, 0, 1},
    {"ATCS_ENCODERS", "DISABLE_Y", "Disable Y track lock", "EGts", "ESts", SetupKind::YesNo, 0, 1},

    {"ATCS_BACKLASH", "ENABLE_X", "Enabled X", "MGbx", "MSbx", SetupKind::YesNo, 0, 1},
    {"ATCS_BACKLASH", "ENABLE_Y", "Enabled Y", "MGby", "MSby", SetupKind::YesNo, 0, 1},
    {"ATCS_BACKLASH", "RATE_X", "Burst X (steps/s)", "MGrx", "MSrx", SetupKind::Integer, 1, 30000},
    {"ATCS_BACKLASH", "RATE_Y", "Burst Y (steps/s)", "MGry", "MSry", SetupKind::Integer, 1, 30000},
    {"ATCS_BACKLASH", "MAG_X", "Magnitude X (steps)", "MGmx", "MSmx", SetupKind::Integer, 1, 30000},
    {"ATCS_BACKLASH", "MAG_Y", "Magnitude Y (steps)", "MGmy", "MSmy", SetupKind::Integer, 1, 30000},

    {"ATCS_GEAR", "PERIOD_X", "Period X (steps)", "MGix", "MSix", SetupKind::Integer, 100, 99999998},
    {"ATCS_GEAR", "INDEX", "Index enabled", "MGex", "MSex", SetupKind::YesNo, 0, 1},
    {"ATCS_GEAR", "HYSTERESIS", "Index hysteresis", "MGhx", "MShx", SetupKind::Integer, 0, 100000},
    {"ATCS_GEAR", "GATE", "Index gate", "MGgx", "MSgx", SetupKind::YesNo, 0, 1},

    {"ATCS_HARD_LIMITS", "EAST", "East angle (deg)", "HGae", "HSae", SetupKind::Number, -360, 360},
    {"ATCS_HARD_LIMITS", "WEST", "West angle (deg)", "HGaw", "HSaw", SetupKind::Number, -360, 360},
    {"ATCS_HARD_LIMITS", "UP", "Up angle (deg)", "HGau", "HSau", SetupKind::Number, -360, 360},
    {"ATCS_HARD_LIMITS", "DOWN", "Down angle (deg)", "HGad", "HSad", SetupKind::Number, -360, 360},
    {"ATCS_HARD_LIMITS", "EW_ENABLED", "East/west enabled", "HGew", "HSew", SetupKind::YesNo, 0, 1},
    {"ATCS_HARD_LIMITS", "UP_ENABLED", "Up enabled", "HGeu", "HSeu", SetupKind::YesNo, 0, 1},
    {"ATCS_HARD_LIMITS", "DOWN_ENABLED", "Down enabled", "HGed", "HSed", SetupKind::YesNo, 0, 1},

    {"ATCS_REFRACTION_SET", "ENABLED", "Refraction enabled", "PGre", "PSre", SetupKind::YesNo, 0, 1},
    {"ATCS_REFRACTION_SET", "PRESSURE", "Pressure", "PGrp", "PSrp", SetupKind::Number, 0, 2000},
    {"ATCS_REFRACTION_SET", "TEMPERATURE", "Temperature", "PGrt", "PSrt", SetupKind::Number, -80, 60},
    {"ATCS_REFRACTION_SET", "DYNACORR", "DynaCorr enabled", "PGde", "PSde", SetupKind::YesNo, 0, 1},

    {"ATCS_POINTING_TERMS", "IX", "Index X (\")", "PGix", "PSix", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "IY", "Index Y (\")", "PGiy", "PSiy", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "SX", "Scale X", "PGsx", "PSsx", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "SY", "Scale Y", "PGsy", "PSsy", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "YX", "Y non-perp", "PGyx", "PSyx", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "YXD", "Y dynamic non-perp", "PGyd", "PSyd", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "OY", "Optical non-perp", "PGoy", "PSoy", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "FF", "Fork flexure", "PGff", "PSff", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "SA", "Pole angle", "PGsa", "PSsa", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "SH", "Pole horizontal", "PGsh", "PSsh", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "FL", "Flop", "PGfl", "PSfl", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "FS", "Tube flexure sin", "PGfs", "PSfs", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "FT", "Tube flexure tan", "PGft", "PSft", SetupKind::Number, -10000, 10000},
    {"ATCS_POINTING_TERMS", "X1F", "X1 frequency", "Px1f", "PX1f", SetupKind::Number, 1, 20},
    {"ATCS_POINTING_TERMS", "X1M", "X1 magnitude", "Px1m", "PX1m", SetupKind::Number, 0, 900},
    {"ATCS_POINTING_TERMS", "X1P", "X1 phase", "Px1p", "PX1p", SetupKind::Number, -180, 180},
    {"ATCS_POINTING_TERMS", "X2F", "X2 frequency", "Px2f", "PX2f", SetupKind::Number, 1, 20},
    {"ATCS_POINTING_TERMS", "X2M", "X2 magnitude", "Px2m", "PX2m", SetupKind::Number, 0, 900},
    {"ATCS_POINTING_TERMS", "X2P", "X2 phase", "Px2p", "PX2p", SetupKind::Number, -180, 180},
    {"ATCS_POINTING_TERMS", "Y1F", "Y1 frequency", "Py1f", "PY1f", SetupKind::Number, 1, 20},
    {"ATCS_POINTING_TERMS", "Y1M", "Y1 magnitude", "Py1m", "PY1m", SetupKind::Number, 0, 900},
    {"ATCS_POINTING_TERMS", "Y1P", "Y1 phase", "Py1p", "PY1p", SetupKind::Number, -180, 180},
    {"ATCS_POINTING_TERMS", "Y2F", "Y2 frequency", "Py2f", "PY2f", SetupKind::Number, 1, 20},
    {"ATCS_POINTING_TERMS", "Y2M", "Y2 magnitude", "Py2m", "PY2m", SetupKind::Number, 0, 900},
    {"ATCS_POINTING_TERMS", "Y2P", "Y2 phase", "Py2p", "PY2p", SetupKind::Number, -180, 180},
    {"ATCS_POINTING_TERMS", "U1F", "U1 frequency", "Pu1f", "PU1f", SetupKind::Number, 1, 20},
    {"ATCS_POINTING_TERMS", "U1M", "U1 magnitude", "Pu1m", "PU1m", SetupKind::Number, 0, 900},
    {"ATCS_POINTING_TERMS", "U1P", "U1 phase", "Pu1p", "PU1p", SetupKind::Number, -180, 180},
    {"ATCS_POINTING_TERMS", "V1F", "V1 frequency", "Pv1f", "PV1f", SetupKind::Number, 1, 20},
    {"ATCS_POINTING_TERMS", "V1M", "V1 magnitude", "Pv1m", "PV1m", SetupKind::Number, 0, 900},
    {"ATCS_POINTING_TERMS", "V1P", "V1 phase", "Pv1p", "PV1p", SetupKind::Number, -180, 180},
};

inline constexpr int kSetupFieldCount = static_cast<int>(sizeof(kSetupFields) / sizeof(kSetupFields[0]));

inline constexpr char kSetupTab[] = "ATCS Setup";
inline constexpr char kPointingTab[] = "Pointing";

inline constexpr SetupGroup kSetupGroups[] =
{
    {"ATCS_MOTOR_VALUES", "Motors", 0, 6, kSetupTab},
    {"ATCS_ENCODERS", "Encoders", 6, 12, kSetupTab},
    {"ATCS_BACKLASH", "Backlash", 18, 6, kSetupTab},
    {"ATCS_GEAR", "Gearing", 24, 4, kSetupTab},
    {"ATCS_HARD_LIMITS", "Hard Limits", 28, 7, kSetupTab},
    {"ATCS_REFRACTION_SET", "Refraction", 35, 4, kPointingTab},
    {"ATCS_POINTING_TERMS", "Pointing Terms", 39, 31, kPointingTab},
};

inline constexpr int kSetupGroupCount = static_cast<int>(sizeof(kSetupGroups) / sizeof(kSetupGroups[0]));

static_assert(kSetupGroups[kSetupGroupCount - 1].begin + kSetupGroups[kSetupGroupCount - 1].count == kSetupFieldCount,
              "setup groups must cover every field");

inline constexpr ChoiceField kChoiceFields[] =
{
    {"ATCS_MOTOR_POLARITY_X", "Motor polarity X", "MGpx", "MSpx", "Positive", "Negative"},
    {"ATCS_MOTOR_POLARITY_Y", "Motor polarity Y", "MGpy", "MSpy", "Positive", "Negative"},
    {"ATCS_MOTOR_Y_VALID", "Y polarity valid in", "MGyv", "MSyv", "InEast", "InWest"},
    {"ATCS_ENCODER_POLARITY_X", "Encoder polarity X", "EGpx", "ESpx", "Positive", "Negative"},
    {"ATCS_ENCODER_POLARITY_Y", "Encoder polarity Y", "EGpy", "ESpy", "Positive", "Negative"},
};

inline constexpr int kChoiceCount = static_cast<int>(sizeof(kChoiceFields) / sizeof(kChoiceFields[0]));

} // namespace atcl
