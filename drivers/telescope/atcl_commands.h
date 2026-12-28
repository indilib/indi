/*
    ATCL mnemonics used by the driver.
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

    Every mnemonic below is a 4-character code from ATCL2_Client240605.xlsx
    (PrimeTCS-Ui sheets). Setters that change soft limits, axial hard limits,
    motors, gearing, encoders, or factory defaults are intentionally absent.
*/

#pragma once

#include <cstring>
#include <string>

namespace atcl
{

/* sizeof("XXXX") == 5 including the terminating NUL. */
#define ATCL_MNEM(name, code)                       \
    constexpr const char *name = code;              \
    static_assert(sizeof(code) == 5, #name " must be a 4-character ATCL mnemonic")

/* Administrative */
ATCL_MNEM(kGetFirmware, "HGfv");
ATCL_MNEM(kGetModel, "HGsm");
ATCL_MNEM(kGetDspVersion, "HGpv");
ATCL_MNEM(kGetSerialNumber, "HGsn");
ATCL_MNEM(kGetPacketSeq, "QGps");
ATCL_MNEM(kEnablePacketSeq, "QEps");
ATCL_MNEM(kDisablePacketSeq, "QDps");
ATCL_MNEM(kSetCmdTimeout, "QSct");
ATCL_MNEM(kGetCmdTimeout, "QGct");
ATCL_MNEM(kSetAsync, "QSau");
ATCL_MNEM(kEnableSscn, "QEcn");
ATCL_MNEM(kDisableSscn, "QDcn");
ATCL_MNEM(kGetVerifyActive, "QGva");
ATCL_MNEM(kGetVerifyString, "QGvs");
ATCL_MNEM(kVerifyOk, "QAvo");
ATCL_MNEM(kVerifyCancel, "QAvc");
ATCL_MNEM(kGetNumCommands, "QGnc");
ATCL_MNEM(kGetNumExtraneous, "QGnx");
ATCL_MNEM(kGetNumOverlapped, "QGno");
ATCL_MNEM(kGetNumOverflows, "QGnv");
ATCL_MNEM(kGetNumOverrun, "QGne");
ATCL_MNEM(kGetNumFraming, "QGnf");
ATCL_MNEM(kGetNumTimeouts, "QGnt");

/* Coordinates, goto, motion */
ATCL_MNEM(kSetCoordFormat, "CScf");
ATCL_MNEM(kGetCoordFormat, "CGcf");
ATCL_MNEM(kSetEpoch, "PSep");
ATCL_MNEM(kGetEpoch, "PGep");
ATCL_MNEM(kSetTargetRa, "CStr");
ATCL_MNEM(kSetTargetDec, "CStd");
ATCL_MNEM(kGotoRaDecNow, "GTrn");
ATCL_MNEM(kGetAgg2, "CGa2");
ATCL_MNEM(kGetAgg3, "CGa3");
ATCL_MNEM(kGetPmodelAgg, "PGpa");
ATCL_MNEM(kKillAuto, "XXam");
ATCL_MNEM(kKillLeftRight, "XXlr");
ATCL_MNEM(kKillUpDown, "XXud");
ATCL_MNEM(kKillAll, "XXxx");
ATCL_MNEM(kStartUp, "KSpu");
ATCL_MNEM(kStartDown, "KSpd");
ATCL_MNEM(kStartLeft, "KSpl");
ATCL_MNEM(kStartRight, "KSpr");
ATCL_MNEM(kSetViewMode, "KSvm");
ATCL_MNEM(kGetViewMode, "KGvm");
ATCL_MNEM(kGetInvert, "KGvi");
ATCL_MNEM(kGetMirror, "KGvr");
ATCL_MNEM(kClearSlew, "KCsl");
ATCL_MNEM(kSetSlew, "KSsl");
ATCL_MNEM(kGetSlew, "KGsl");
ATCL_MNEM(kSetCurrentViewVel, "KScv");
ATCL_MNEM(kGetCurrentViewVel, "KGcv");
ATCL_MNEM(kGetViewVel1, "KGv1");
ATCL_MNEM(kGetViewVel2, "KGv2");
ATCL_MNEM(kGetViewVel3, "KGv3");
ATCL_MNEM(kGetViewVel4, "KGv4");

/* The hand paddle has one Q key. It is quick-key slot 1, stored on the controller
   as KSq1 immediately followed by the function name (KSq1DriftToggle).
   Names are the Maestro Q-key functions from ATCL2_Client240605.xlsx / PrimeTCS-Ui.
   Slots 2-7 are not read or written by this driver. */
ATCL_MNEM(kGetQuickKey, "KGq1");
ATCL_MNEM(kSetQuickKey, "KSq1");
inline constexpr const char *kQuickKeyFunctions[] =
{
    "CalFromEnc", "CalFromLastGoTo", "DriftToggle", "FocusPulseToggle", "GoToAnchor", "GoToLast",
    "GoToPark", "Hunt", "InvertToggle", "Mark", "MarkReturn", "MirrorToggle", "Momentary1",
    "Momentary2", "Momentary3", "Nothing", "OneShot", "Return", "TimeStamp", "TrackLockOn",
    "Toggle1", "Toggle2", "Toggle3", "Wobble"
};
inline constexpr int kQuickKeyFunctionCount =
    static_cast<int>(sizeof(kQuickKeyFunctions) / sizeof(kQuickKeyFunctions[0]));
static_assert(kQuickKeyFunctionCount == 24, "Maestro publishes 24 Q-key functions");

/* Names are sent as the KSq1 parameter, so each one must be unique, printable, and
   short enough that mnemonic + parameter fits in one ATCP command (49 characters). */
constexpr bool quickKeyNamesFit()
{
    for (int i = 0; i < kQuickKeyFunctionCount; ++i)
    {
        const char *name = kQuickKeyFunctions[i];
        if (name == nullptr || name[0] == '\0')
            return false;
        int length = 0;
        for (const char *p = name; *p != '\0'; ++p)
        {
            if (static_cast<unsigned char>(*p) <= 0x20 || static_cast<unsigned char>(*p) > 0x7E)
                return false;
            ++length;
        }
        if (4 + length > 49)
            return false;
        for (int j = 0; j < i; ++j)
        {
            const char *other = kQuickKeyFunctions[j];
            int k = 0;
            while (name[k] != '\0' && name[k] == other[k])
                ++k;
            if (name[k] == '\0' && other[k] == '\0')
                return false;
        }
    }
    return true;
}
static_assert(quickKeyNamesFit(), "Q-key names must be unique, printable, and fit in one ATCL command");

inline int quickKeyIndex(const char *value)
{
    if (value == nullptr)
        return -1;
    for (int i = 0; i < kQuickKeyFunctionCount; ++i)
    {
        if (std::strcmp(value, kQuickKeyFunctions[i]) == 0)
            return i;
    }
    return -1;
}
ATCL_MNEM(kGetGuideVel, "KGvg");
ATCL_MNEM(kSetGuideVel, "KSvg");
ATCL_MNEM(kGetViewAccel, "KGva");

/* Tracking */
ATCL_MNEM(kSetTrackRate, "RStr");
ATCL_MNEM(kGetTrackRate, "RGtr");
ATCL_MNEM(kSetOffsetRa, "RSor");
ATCL_MNEM(kSetOffsetDec, "RSod");

/* Alignment, park, home, PEC */
ATCL_MNEM(kGetAlignState, "AGas");
ATCL_MNEM(kGetCalBlocking, "AGcb");
ATCL_MNEM(kSetCalBlocking, "AScb");
ATCL_MNEM(kCalFromTargetNow, "ACrn");
ATCL_MNEM(kAlignFromTargetNow, "AFcn");
ATCL_MNEM(kAlignFromLast, "AFlp");
ATCL_MNEM(kAlignFromStart, "AFsp");
ATCL_MNEM(kAlignFromAltAz, "AFlz");
ATCL_MNEM(kAlignVoid, "AVoi");
ATCL_MNEM(kGetStartPosNonFull, "AGpn");
/* Starting position for a fork (NonFull). Not a limit, motor, gearing, or factory setter. */
ATCL_MNEM(kSetStartPosNonFull, "ASpn");
ATCL_MNEM(kSetTargetAlt, "CStl");
ATCL_MNEM(kSetTargetAz, "CStz");
ATCL_MNEM(kGotoPark, "GTop");
ATCL_MNEM(kGetAtPark, "AGak");
ATCL_MNEM(kGetParkMark, "AGpm");
ATCL_MNEM(kMarkPark, "AMpp");
ATCL_MNEM(kGetParkX, "AGpx");
ATCL_MNEM(kGetParkY, "AGpy");
ATCL_MNEM(kSetParkX, "ASpx");
ATCL_MNEM(kSetParkY, "ASpy");
ATCL_MNEM(kHomeSeek, "AHsk");
ATCL_MNEM(kHomeDiscover, "AHds");
ATCL_MNEM(kGetAtHome, "AGah");
ATCL_MNEM(kGetHomeError, "AGhe");
ATCL_MNEM(kAlignFromHome, "AFhi");
ATCL_MNEM(kGetHomeDiscovered, "AGhd");
ATCL_MNEM(kGetHomeTimeout, "AGht");
ATCL_MNEM(kSetHomeTimeout, "ASht");
ATCL_MNEM(kGetHomeX, "AGhx");
ATCL_MNEM(kGetHomeY, "AGhy");
ATCL_MNEM(kGetHomeDirX, "AGdx");
ATCL_MNEM(kGetHomeDirY, "AGdy");
ATCL_MNEM(kSetHomeDirX, "ASdx");
ATCL_MNEM(kSetHomeDirY, "ASdy");
ATCL_MNEM(kSetPec, "MSpe");
ATCL_MNEM(kGetPec, "MGpe");
ATCL_MNEM(kGetPecTrained, "MGpt");

/* Mount configuration. Soft limits, GoTo horizon, and meridian avoidance are writable.
   Hard-limit setters are not named here. Steps/rev setters MSsx and MSsy are not named
   constants either; the driver sends them from the Motors setup property.
   The controller stores those two values across a power cycle, so this list adds no
   separate save command. */
ATCL_MNEM(kGetAvoidance, "NGam");
ATCL_MNEM(kSetAvoidance, "NSam");
ATCL_MNEM(kGetAlignType, "NGat");
ATCL_MNEM(kSetAlignType, "NSat");
ATCL_MNEM(kGetMountType, "NGmt");
ATCL_MNEM(kGetSoftDown, "NGad");
ATCL_MNEM(kSetSoftDown, "NSad");
ATCL_MNEM(kGetSoftUp, "NGau");
ATCL_MNEM(kSetSoftUp, "NSau");
ATCL_MNEM(kGetSoftUpEnabled, "NGeu");
ATCL_MNEM(kSetSoftUpEnabled, "NSeu");
ATCL_MNEM(kGetSoftEast, "NGle");
ATCL_MNEM(kSetSoftEast, "NSle");
ATCL_MNEM(kGetSoftWest, "NGlw");
ATCL_MNEM(kSetSoftWest, "NSlw");
ATCL_MNEM(kGetMeridianWarn, "NGmw");
ATCL_MNEM(kSetMeridianWarn, "NSmw");
ATCL_MNEM(kGetSoftViolation, "NGtl");
ATCL_MNEM(kGetGotoHorizon, "GGgh");
ATCL_MNEM(kSetGotoHorizon, "GSgh");
ATCL_MNEM(kGetGotoOrient, "GGgo");
ATCL_MNEM(kSetGotoOrient, "GSgo");
ATCL_MNEM(kSetGotoBlocksAg, "GSga");
ATCL_MNEM(kGetGotoBlocksAg, "GGga");
ATCL_MNEM(kSetConsistApproach, "GSca");
ATCL_MNEM(kGetConsistApproach, "GGca");
ATCL_MNEM(kSetConsistDec, "GScd");
ATCL_MNEM(kGetConsistDec, "GGcd");
ATCL_MNEM(kSetConsistOffset, "GSco");
ATCL_MNEM(kGetConsistOffset, "GGco");
ATCL_MNEM(kGetEncX, "EGnx");
ATCL_MNEM(kGetEncY, "EGny");
ATCL_MNEM(kGetStepsX, "MGsx");
ATCL_MNEM(kGetStepsY, "MGsy");
ATCL_MNEM(kGetVelMaxX, "NGvx");
ATCL_MNEM(kGetVelMaxY, "NGvy");
ATCL_MNEM(kGetAccelX, "NGax");
ATCL_MNEM(kGetAccelY, "NGay");
ATCL_MNEM(kGetDyna, "PGde");
ATCL_MNEM(kGetRefract, "PGre");
ATCL_MNEM(kGetPressure, "PGrp");
ATCL_MNEM(kGetTemperature, "PGrt");

/* Hardware */
ATCL_MNEM(kGetHw1, "HGh1");
ATCL_MNEM(kGetHw2, "HGh2");
ATCL_MNEM(kGetFault, "HGtf");
ATCL_MNEM(kClearEventFaults, "HCef");
ATCL_MNEM(kGetAgState, "HGas");
/* LED brightness is 0..8. There is no absolute setter, only one step at a time. */
ATCL_MNEM(kGetLedBrightness, "FGlb");
ATCL_MNEM(kIncLedBrightness, "FIlb");
ATCL_MNEM(kDecLedBrightness, "FDlb");

/* Time and site. Site latitude/longitude/timezone/name getters are SGaN.. with N = 1..7. */
ATCL_MNEM(kGetTimeFormat, "TGlf");
ATCL_MNEM(kSetTimeFormat, "TSlf");
ATCL_MNEM(kGetDateFormat, "TGdf");
ATCL_MNEM(kGetUtc, "TGut");
ATCL_MNEM(kGetTimeAgg, "TGta");
ATCL_MNEM(kGetUt1, "TGo1");
ATCL_MNEM(kSetUt1, "TSo1");
ATCL_MNEM(kGetLst, "TGit");
ATCL_MNEM(kSetDate, "TSsd");
ATCL_MNEM(kSetTime, "TSst");
ATCL_MNEM(kGetUsingSite, "SGuu");
/* Firmware 4.00.103 GPS. Time and position are independent. Setters take Yes or No. */
ATCL_MNEM(kSetGpsTimeEnabled, "TSgt");
ATCL_MNEM(kGetGpsTimeEnabled, "TGgt");
ATCL_MNEM(kSetGpsPositionEnabled, "TSgp");
ATCL_MNEM(kGetGpsPositionEnabled, "TGgp");
ATCL_MNEM(kGetGpsTimeValid, "TGvt");
ATCL_MNEM(kGetGpsPositionValid, "TGvp");
ATCL_MNEM(kGetGpsLatitude, "SGga");
ATCL_MNEM(kGetGpsLongitude, "SGgo");
ATCL_MNEM(kGetGpsElevation, "SGge");
ATCL_MNEM(kGetSiteNameByNumber, "SGsn");
ATCL_MNEM(kSelectSite, "SSuu");

#undef ATCL_MNEM

inline std::string siteGetMnemonic(char field, int site)
{
    /* field: 'a' latitude, 'o' longitude, 'z' timezone. Codes SGa1..SGz7. */
    std::string m = "SG";
    m.push_back(field);
    m.push_back(static_cast<char>('0' + site));
    return m;
}

inline std::string siteSetMnemonic(char field, int site)
{
    /* field: 'n' name, 'a' latitude, 'o' longitude, 'z' timezone. Codes SSn7..SSz7. */
    std::string m = "SS";
    m.push_back(field);
    m.push_back(static_cast<char>('0' + site));
    return m;
}

} // namespace atcl
