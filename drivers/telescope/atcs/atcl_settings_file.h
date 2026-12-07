/*
    Maestro saved-settings file: the settings it holds, reading, writing, and loading.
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

    The file is a list of ATCL setter commands, one per line, each followed by
    " -- " and the command's name. The text after the mnemonic is the getter's
    reply, units included, which is the form the command workbook gives for the
    setter's parameter. Loading sends each line as it stands.
*/

#pragma once

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace atcl
{

struct FileSetting
{
    const char *set;
    const char *name;
};

/* Every telescope line of a Maestro 4 save from a PrimeTCS-Ui (firmware 4.00.103), in Maestro's order.
   Nothing outside this list is ever sent from a file. */
inline constexpr FileSetting kFileSettings[] =
{
    {"ASap", "SetAlignFromAbsoluteAtPowerUp"}, {"ASax", "SetAbsoluteEncIndexAxialX"},
    {"ASay", "SetAbsoluteEncIndexAxialY"}, {"AScb", "SetCalibrationBlocking"}, {"ASdx", "SetHomeIndexX_DiscoverDir"},
    {"ASdy", "SetHomeIndexY_DiscoverDir"}, {"AShd", "SetHomeDiscovered"}, {"ASht", "SetHomeSeekTimeout"},
    {"AShx", "SetHomeIndexAxialX"}, {"AShy", "SetHomeIndexAxialY"}, {"ASis", "SetAbsoluteEncoderIndexState"},
    {"ASpf", "SetAlignmentStartingPositionFull"}, {"ASpm", "SetParkMarkStatus"},
    {"ASpn", "SetAlignmentStartingPositionNonFull"}, {"ASpx", "SetParkPositionAxialX"},
    {"ASpy", "SetParkPositionAxialY"}, {"CScf", "SetCoordFormat"}, {"ESac", "SetAxialEncoderTrackLockCadence"},
    {"ESax", "SetAxialEncoderTrackLockCorrX"}, {"ESay", "SetAxialEncoderTrackLockCorrY"},
    {"EScx", "SetEncoderCountsPerRevX"}, {"EScy", "SetEncoderCountsPerRevY"},
    {"ESda", "SetCalFromEncoderDisparityAllowed"}, {"ESel", "SetAxialEncoderTrackLockErrorLim"},
    {"ESnx", "SetEncoderEnabledX"}, {"ESny", "SetEncoderEnabledY"}, {"ESpx", "SetEncoderPolarityX"},
    {"ESpy", "SetEncoderPolarityY"}, {"EStg", "SetAxialEncoderTrackLockAfterGoTo"},
    {"ESts", "SetAxialEncoderTrackLockY_Disable"}, {"FSuf", "SetUnitsFormat"}, {"GSab", "SetAutoCalBeyond"},
    {"GSae", "SetAutoCalFromEncEnabled"}, {"GSai", "SetAutoCalFromEncSettleTime"},
    {"GSas", "SetAutoCalFromStarEnabled"}, {"GSat", "SetAutoCalFromEncThreshold"},
    {"GSca", "SetConsistApproachGoToEnabled"}, {"GScd", "SetConsistApproachGoToDirDec"},
    {"GSco", "SetConsistApproachGoToOffset"}, {"GSga", "SetGoToBlocksAutoguider"}, {"GSgh", "SetGoToHorizon"},
    {"GSgo", "SetGoToOrientation"}, {"HSad", "SetAxialLimitDownAngle"}, {"HSae", "SetAxialLimitEastAngle"},
    {"HSap", "SetATCP_Passcode"}, {"HSau", "SetAxialLimitUpAngle"}, {"HSaw", "SetAxialLimitWestAngle"},
    {"HSba", "SetBiDriveA_Assignment"}, {"HSbb", "SetBiDriveB_Assignment"}, {"HScd", "SetLimitEncADC_Down"},
    {"HSce", "SetLimitEncADC_East"}, {"HScu", "SetLimitEncADC_Up"}, {"HScw", "SetLimitEncADC_West"},
    {"HSdp", "SetDomePolarity"}, {"HSe1", "SetDewHeater1_Enabled"}, {"HSe2", "SetDewHeater2_Enabled"},
    {"HSe3", "SetDewHeater3_Enabled"}, {"HSed", "SetAxialLimitDownEnabled"}, {"HSeu", "SetAxialLimitUpEnabled"},
    {"HSew", "SetAxialLimitEastWestEnabled"}, {"HSff", "SetFocusFastRate"}, {"HSfp", "SetFocusPolarity"},
    {"HSfs", "SetFocusSlowRate"}, {"HSi4", "SetNetworkIPv4_Address"}, {"HSs4", "SetNetworkIPv4_Subnet"},
    {"HSg4", "SetNetworkIPv4_Gateway"}, {"HSib", "SetIndicatorBrightness"}, {"HSie", "SetIndicatorEnabled"},
    {"HSio", "SetIndicatorOnTime"}, {"HSip", "SetIndicatorPeriod"}, {"HSld", "SetHardLimitDecelEnabled"},
    {"HSo1", "SetDewHeater1_OnTime"}, {"HSo2", "SetDewHeater2_OnTime"}, {"HSo3", "SetDewHeater3_OnTime"},
    {"HSoo", "SetOneShotOnTime"}, {"HSp1", "SetDewHeater1_Period"}, {"HSp2", "SetDewHeater2_Period"},
    {"HSp3", "SetDewHeater3_Period"}, {"HSua", "SetUniDriveA_Assignment"}, {"HSub", "SetUniDriveB_Assignment"},
    {"HSuc", "SetUniDriveC_Assignment"}, {"HSud", "SetUniDriveD_Assignment"}, {"HSx1", "SetExtTempSensor1_ID"},
    {"HSxd", "SetLimitEncAxialDown"}, {"HSxe", "SetLimitEncAxialEast"}, {"HSxu", "SetLimitEncAxialUp"},
    {"HSxw", "SetLimitEncAxialWest"}, {"KScv", "SetCurrentViewVel"}, {"KSq1", "SetQuickKey1Function"},
    {"KSq2", "SetQuickKey2Function"}, {"KSq3", "SetQuickKey3Function"}, {"KSq4", "SetQuickKey4Function"},
    {"KSq5", "SetQuickKey5Function"}, {"KSq6", "SetQuickKey6Function"}, {"KSq7", "SetQuickKey7Function"},
    {"KSv1", "SetViewVel1"}, {"KSv2", "SetViewVel2"}, {"KSv3", "SetViewVel3"}, {"KSv4", "SetViewVel4"},
    {"KSva", "SetViewAccel"}, {"KSvg", "SetAutoGuiderVel"}, {"KSvi", "SetViewInvertEnabled"}, {"KSvm", "SetViewMode"},
    {"KSvr", "SetViewMirrorEnabled"}, {"LSa0", "SetAlarmTime0"}, {"LSae", "SetAlarmWarningEnabled"},
    {"LSaw", "SetAlarmWarningTime"}, {"LSte", "SetTimerWarningEnabled"}, {"LStf", "SetTimeStampFormat"},
    {"LStp", "SetTimerPeriod"}, {"LStw", "SetTimerWarningTime"}, {"MS1p", "SetTCP1_TTPOS_AckEnabled"},
    {"MS1t", "SetTCP1_DriveDelayTO"}, {"MSbx", "SetBLashEnabledX"}, {"MSby", "SetBLashEnabledY"},
    {"MSd4", "SetTCP_DriveIPv4_Address"}, {"MSdl", "SetMotorDriveLatency"}, {"MSdp", "SetTCP_DrivePortNum"},
    {"MSdt", "SetMotorDriveType"}, {"MSex", "SetGearIndexEnabledX"}, {"MSgx", "SetGearIndexGateEnabledX"},
    {"MShx", "SetGearIndexHysteresisX"}, {"MSix", "SetGearPeriodX"}, {"MSmx", "SetBLashCorrMagX"},
    {"MSmy", "SetBLashCorrMagY"}, {"MSpe", "SetPECorrEnabled"}, {"MSpx", "SetMotorPolarityX"},
    {"MSpy", "SetMotorPolarityY"}, {"MSrx", "SetBLashBurstMaxVelX"}, {"MSry", "SetBLashBurstMaxVelY"},
    {"MSsx", "SetMotorStepsPerRevX"}, {"MSsy", "SetMotorStepsPerRevY"}, {"MSyv", "SetMotorY_PolarityValidIn"},
    {"NSad", "SetSoftLimitDownAngle"}, {"NSam", "SetMeridianAvoidMethod"}, {"NSat", "SetAlignmentType"},
    {"NSau", "SetSoftLimitUpAngle"}, {"NSax", "SetAccelMaxX"}, {"NSay", "SetAccelMaxY"},
    {"NSeu", "SetSoftLimitUpEnabled"}, {"NSle", "SetSoftLimitEastAngle"}, {"NSlw", "SetSoftLimitWestAngle"},
    {"NSmw", "SetMeridianWarningAngle"}, {"NSvx", "SetVelMaxX"}, {"NSvy", "SetVelMaxY"},
    {"PSde", "SetDynaCorrEnabled"}, {"PSep", "SetEpochOfEntry"}, {"PSff", "SetDynaCorrFF"}, {"PSfl", "SetDynaCorrFL"},
    {"PSfs", "SetDynaCorrFS"}, {"PSft", "SetDynaCorrFT"}, {"PSix", "SetDynaCorrIX"}, {"PSiy", "SetDynaCorrIY"},
    {"PSoy", "SetDynaCorrOY"}, {"PSre", "SetRefractionCorrEnabled"}, {"PSrp", "SetRefractionCorrPressure"},
    {"PSrt", "SetRefractionCorrTemperature"}, {"PSrv", "SetRefractionCorrEnvFromHW"}, {"PSsa", "SetDynaCorrSA"},
    {"PSsh", "SetDynaCorrSH"}, {"PSsx", "SetDynaCorrSX"}, {"PSsy", "SetDynaCorrSY"}, {"PSyd", "SetDynaCorrYXD"},
    {"PSyx", "SetDynaCorrYX"}, {"PU1f", "SetDynaCorrU1F"}, {"PU1m", "SetDynaCorrU1M"}, {"PU1p", "SetDynaCorrU1P"},
    {"PV1f", "SetDynaCorrV1F"}, {"PV1m", "SetDynaCorrV1M"}, {"PV1p", "SetDynaCorrV1P"}, {"PX1f", "SetDynaCorrX1F"},
    {"PX1m", "SetDynaCorrX1M"}, {"PX1p", "SetDynaCorrX1P"}, {"PX2f", "SetDynaCorrX2F"}, {"PX2m", "SetDynaCorrX2M"},
    {"PX2p", "SetDynaCorrX2P"}, {"PY1f", "SetDynaCorrY1F"}, {"PY1m", "SetDynaCorrY1M"}, {"PY1p", "SetDynaCorrY1P"},
    {"PY2f", "SetDynaCorrY2F"}, {"PY2m", "SetDynaCorrY2M"}, {"PY2p", "SetDynaCorrY2P"},
    {"RSoa", "SetCustomTRateOffsetAlt"}, {"RSod", "SetCustomTRateOffsetDec"}, {"RSor", "SetCustomTRateOffsetRA"},
    {"RSoz", "SetCustomTRateOffsetAz"}, {"SSa1", "SetSite1_Latitude"}, {"SSa2", "SetSite2_Latitude"},
    {"SSa3", "SetSite3_Latitude"}, {"SSa4", "SetSite4_Latitude"}, {"SSn1", "SetSite1_Name"},
    {"SSn2", "SetSite2_Name"}, {"SSn3", "SetSite3_Name"}, {"SSn4", "SetSite4_Name"}, {"SSo1", "SetSite1_Longitude"},
    {"SSo2", "SetSite2_Longitude"}, {"SSo3", "SetSite3_Longitude"}, {"SSo4", "SetSite4_Longitude"},
    {"SSuu", "SelectSiteToUseByNumber"}, {"SSz1", "SetSite1_TimeZone"}, {"SSz2", "SetSite2_TimeZone"},
    {"SSz3", "SetSite3_TimeZone"}, {"SSz4", "SetSite4_TimeZone"}, {"TSdf", "SetDateFormat"},
    {"TSgp", "SetGPS_PositionEnabled"}, {"TSgt", "SetGPS_TimeEnabled"}, {"TSlf", "SetLocalTimeFormat"},
    {"TSo1", "SetUT1_UTC_Offset"},
};
inline constexpr int kFileSettingCount = static_cast<int>(sizeof(kFileSettings) / sizeof(kFileSettings[0]));

const FileSetting *findFileSetting(std::string_view set);

/* "NSad" is read with "NGad". The harmonic terms ("PX1f") are read with a lower-case second letter ("Px1f"). */
std::string fileGetter(std::string_view set);

/* The commands on the workbook's Pointing Model sheet all start with P. */
inline bool isPointingSetting(std::string_view set)
{
    return !set.empty() && set[0] == 'P';
}

struct FileLine
{
    std::string set;
    std::string value;
};

struct ParsedFile
{
    std::vector<FileLine> lines;
    std::string error; /* empty when the file is good */
};

/* Reads the Telescope section. Any line that is not a known setting fails the whole file, and so does
   a non-pointing setting when pointingOnly is set. */
ParsedFile parseSettingsFile(std::string_view text, bool pointingOnly);

struct FileHeader
{
    std::string model;
    std::string firmware;
    std::string dsp;
    std::string serial;
    std::string when; /* mm/dd/yyyy hh:mm:ss, local time */
};

std::string formatSettingsFile(const FileHeader &header, const std::vector<FileLine> &lines);

/* True for text that starts with the header formatSettingsFile and Maestro write. */
bool looksLikeSettingsFile(std::string_view text);

enum class WriteOutcome
{
    Ok,
    Rejected,
    Stop /* the controller wants an answer before it takes more commands */
};

struct LoadResult
{
    bool ok = false;
    bool stopped = false;
    std::vector<std::string> changed;  /* setters that were sent and kept */
    std::vector<std::string> rejected; /* setters the controller refused twice */
};

using ReadSetting  = std::function<bool(const std::string &getter, std::string &value)>;
using WriteSetting = std::function<WriteOutcome(const std::string &set, const std::string &value)>;

/* Sends the lines whose value differs from the controller's. A refused line is tried once more after
   the others, because some ranges depend on another setting. If a line is still refused, every line
   already sent is put back, last first. */
LoadResult applySettings(const std::vector<FileLine> &lines, const ReadSetting &read, const WriteSetting &write);

} // namespace atcl
