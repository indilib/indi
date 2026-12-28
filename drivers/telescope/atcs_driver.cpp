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

#include "atcs_driver.h"

#include "atcl_align.h"
#include "atcl_commands.h"
#include "atcl_format.h"
#include "atcl_settings_file.h"
#include "atcl_steps.h"
#include "atcs_version.h"

#include <connectionplugins/connectionserial.h>
#include <connectionplugins/connectiontcp.h>

#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <filesystem>
#include <fstream>
#include <vector>

#include <sys/ioctl.h>
#include <termios.h>

namespace
{

constexpr const char *TAB_ATCS = "ATCS";
constexpr const char *TAB_LIMITS = "ATCS Limits";
constexpr const char *TAB_STATUS = "ATCS Status";

bool isYes(const std::string &text)
{
    return atcl::iequals(text, "Yes");
}

const char *trackNameForIndex(int index)
{
    switch (index)
    {
        case INDI::Telescope::TRACK_SIDEREAL:
            return "Sidereal";
        case INDI::Telescope::TRACK_SOLAR:
            return "Solar";
        case INDI::Telescope::TRACK_LUNAR:
            return "Lunar";
        case INDI::Telescope::TRACK_CUSTOM:
            return "Custom";
        default:
            return "Sidereal";
    }
}

int trackIndexForName(const std::string &rate)
{
    if (rate == "Solar")
        return INDI::Telescope::TRACK_SOLAR;
    if (rate == "Lunar")
        return INDI::Telescope::TRACK_LUNAR;
    if (rate == "Custom")
        return INDI::Telescope::TRACK_CUSTOM;
    if (rate == "Sidereal")
        return INDI::Telescope::TRACK_SIDEREAL;
    return -1;
}

double secondsSince(std::chrono::steady_clock::time_point when)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - when).count();
}

/* A leading "~/" is the home directory of the account that runs the driver. */
std::string expandPath(const std::string &typed)
{
    std::string path = atcl::trim(typed);
    const char *home = std::getenv("HOME");
    if (path.rfind("~/", 0) == 0 && home != nullptr)
        path = home + path.substr(1);
    return path;
}

/* A settings file is a few kilobytes. The cap keeps a wrong path from filling memory. */
bool readWholeFile(const std::string &path, std::string &text)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    text.resize(1 << 20);
    in.read(&text[0], static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    return true;
}

std::string joinNames(const std::vector<std::string> &names)
{
    std::string out;
    for (const std::string &name : names)
        out += (out.empty() ? "" : " ") + name;
    return out;
}

/* Four decimal integers in 0..255. The workbook has no getter for these fields. */
bool isDottedQuad(const std::string &text)
{
    std::size_t i = 0;
    for (int part = 0; part < 4; ++part)
    {
        if (i >= text.size() || !std::isdigit(static_cast<unsigned char>(text[i])))
            return false;
        int value = 0;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])))
        {
            value = value * 10 + (text[i] - '0');
            if (value > 255)
                return false;
            ++i;
        }
        if (part < 3)
        {
            if (i >= text.size() || text[i] != '.')
                return false;
            ++i;
        }
    }
    return i == text.size();
}

bool parseSnoopNumber(const char *text, double &out)
{
    if (text == nullptr)
        return false;
    while (*text == ' ' || *text == '\t')
        ++text;
    if (*text == '\0')
        return false;
    char *end = nullptr;
    out = std::strtod(text, &end);
    return end != text;
}

bool parsePasscode(const std::string &text, uint32_t &out)
{
    const std::string trimmed = atcl::trim(text);
    std::string digits = trimmed;
    if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
        digits = digits.substr(2);
    if (digits.empty())
        return false;
    for (unsigned char c : digits)
    {
        if (!std::isxdigit(c))
            return false;
    }
    try
    {
        const unsigned long value = std::stoul(trimmed, nullptr, 16);
        if (value > 0xFFFFFFFFul)
            return false;
        out = static_cast<uint32_t>(value);
        return true;
    }
    catch (const std::exception &)
    {
        return false;
    }
}

/* Harmonic frequencies (Px1f, Py2f, ...) are kept to 0.01. Every other pointing
   term is kept to 0.1. Zero means the field is not one of those terms. */
int pointingTermDecimals(const atcl::SetupField &field)
{
    if (std::strcmp(field.property, "ATCS_POINTING_TERMS") != 0 || field.kind != atcl::SetupKind::Number)
        return 0;
    const char *mnem = field.getMnem;
    if (mnem != nullptr && mnem[0] == 'P' && mnem[1] != '\0' && mnem[1] != 'G' && mnem[2] != '\0' && mnem[3] == 'f'
            && mnem[4] == '\0')
        return 2;
    return 1;
}

} // namespace

ATCS::ATCS()
{
    setVersion(ATCS_VERSION_MAJOR, ATCS_VERSION_MINOR);
}

const char *ATCS::getDefaultName()
{
    return "Astrometric ATCS";
}

bool ATCS::initProperties()
{
    /* The baud rate and TCP port are set after the base class creates the connection plugins. */
    setTelescopeConnection(CONNECTION_SERIAL | CONNECTION_TCP);
    SetTelescopeCapability(TELESCOPE_CAN_GOTO | TELESCOPE_CAN_SYNC | TELESCOPE_CAN_PARK | TELESCOPE_CAN_ABORT |
                           TELESCOPE_HAS_TIME | TELESCOPE_HAS_LOCATION | TELESCOPE_HAS_PEC |
                           TELESCOPE_HAS_TRACK_MODE | TELESCOPE_CAN_CONTROL_TRACK | TELESCOPE_HAS_TRACK_RATE |
                           TELESCOPE_CAN_HOME_FIND,
                           5);
    SetParkDataType(PARK_SIMPLE);
    AddTrackMode("TRACK_SIDEREAL", "Sidereal", true);
    AddTrackMode("TRACK_SOLAR", "Solar");
    AddTrackMode("TRACK_LUNAR", "Lunar");
    AddTrackMode("TRACK_CUSTOM", "Custom");

    INDI::Telescope::initProperties();
    /* ActiveDeviceTP is a two-slot base member: index 0 is GPS and index 1 is Dome.
       libindi 2.2.6 and current master both index those slots from initProperties,
       ISNewText, ISSnoopDevice, and the dome lock, and operator[] uses vector::at.
       Dropping the GPS element makes the dome slot out of range. Blank the name
       instead. The controller's own GPS is ATCS_GPS, and ISSnoopDevice drops any
       external GEOGRAPHIC_COORD or TIME_UTC, including one subscribed before this
       blank from an older configuration. */
    if (ActiveDeviceTP.count() > ACTIVE_GPS)
        ActiveDeviceTP[ACTIVE_GPS].setText("");
    serialConnection->setDefaultBaudRate(Connection::Serial::B_115200);
    tcpConnection->setDefaultPort(atcl::kAtcpPort);

    /* Ekos looks for a switch named HOME_FIND and so shows no button. The libindi name is FIND.
       This button only slews to the home index. Aligning is the Align row. */
    if (HomeSP.count() > 0)
    {
        HomeSP.setLabel("Find home");
        HomeSP[0].setLabel("Find home");
    }

    setDefaultPollingPeriod(1000);
    setPollingPeriodRange(200, 5000);

    if (MountTypeSP.count() >= 3)
    {
        MountTypeSP.reset();
        MountTypeSP[MOUNT_EQ_FORK].setState(ISS_ON);
    }

    SyncModeSP[0].fill("AUTO", "Auto", ISS_ON);
    SyncModeSP[1].fill("CALIBRATE", "Calibrate only", ISS_OFF);
    SyncModeSP[2].fill("ALIGN", "Align only", ISS_OFF);
    SyncModeSP.fill(getDeviceName(), "ATCS_SYNC_MODE", "Sync Mode", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    TimePolicySP[0].fill("READ_ONLY", "Read controller", ISS_ON);
    TimePolicySP[1].fill("PUSH", "Push to controller", ISS_OFF);
    TimePolicySP.fill(getDeviceName(), "ATCS_TIME_POLICY", "Time Policy", OPTIONS_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    LocationPolicySP[0].fill("READ_ONLY", "Read controller", ISS_ON);
    LocationPolicySP[1].fill("PUSH_SITE", "Push to selected site", ISS_OFF);
    LocationPolicySP.fill(getDeviceName(), "ATCS_LOCATION_POLICY", "Location Policy", OPTIONS_TAB, IP_RW, ISR_1OFMANY, 60,
                          IPS_IDLE);

    DisconnectPolicySP[0].fill("KEEP", "Keep tracking and GoTo", ISS_ON);
    DisconnectPolicySP[1].fill("STOP", "Stop motion on disconnect", ISS_OFF);
    DisconnectPolicySP.fill(getDeviceName(), "ATCS_ON_DISCONNECT", "On Disconnect", OPTIONS_TAB, IP_RW, ISR_1OFMANY, 60,
                            IPS_IDLE);

    /* Filled here and defined at connect. INDI can save the whole configuration during a connect,
       before updateProperties, and that save has to keep these paths. */
    const char *home = std::getenv("HOME");
    char saved[1024];
    if (IUGetConfigText(getDeviceName(), "ATCS_POINTING_FILE", "PATH", saved, sizeof(saved)) == 0)
        pointingPath_ = atcl::trim(saved);
    if (IUGetConfigText(getDeviceName(), "ATCS_SETTINGS_FILE", "PATH", saved, sizeof(saved)) == 0)
        settingsPath_ = atcl::trim(saved);
    if (pointingPath_.empty() && home != nullptr)
        pointingPath_ = std::string(home) + "/.indi/ATCS_pointing.txt";
    if (settingsPath_.empty() && home != nullptr)
        settingsPath_ = std::string(home) + "/.indi/ATCS_settings.txt";
    PointingFileTP[0].fill("PATH", "File", pointingPath_.c_str());
    PointingFileTP.fill(getDeviceName(), "ATCS_POINTING_FILE", "Pointing File", atcl::kPointingTab, IP_RW, 60, IPS_IDLE);
    SettingsFileTP[0].fill("PATH", "File", settingsPath_.c_str());
    SettingsFileTP.fill(getDeviceName(), "ATCS_SETTINGS_FILE", "Settings File", atcl::kSetupTab, IP_RW, 60, IPS_IDLE);

    /* Written to the controller only while USB is the live connection. The passcode is also kept
       locally so a later TCP connect can carry it. ATCL2_Client240605.xlsx has no getter for these. */
    NetAddressTP[0].fill("ADDRESS", "Address", "0.0.0.0");
    NetAddressTP.fill(getDeviceName(), "ATCS_NET_ADDRESS", "IPv4 Address", CONNECTION_TAB, IP_RW, 60, IPS_IDLE);
    NetSubnetTP[0].fill("SUBNET", "Subnet", "0.0.0.0");
    NetSubnetTP.fill(getDeviceName(), "ATCS_NET_SUBNET", "Subnet", CONNECTION_TAB, IP_RW, 60, IPS_IDLE);
    NetGatewayTP[0].fill("GATEWAY", "Gateway", "0.0.0.0");
    NetGatewayTP.fill(getDeviceName(), "ATCS_NET_GATEWAY", "Gateway", CONNECTION_TAB, IP_RW, 60, IPS_IDLE);
    NetPasscodeTP[0].fill("PASSCODE", "Passcode (plain text)", "");
    NetPasscodeTP.fill(getDeviceName(), "ATCS_NET_PASSCODE", "ATCP Passcode", CONNECTION_TAB, IP_RW, 60, IPS_IDLE);

    /* The base class owns ACTIVE_DEVICES (GPS and dome) on the Options tab.
       Weather is another element of that vector. Load only that element: reloading
       the vector would put a saved GPS name back after the blank above. */
    ensureActiveWeather();

    RefractionSourceSP[0].fill("MANUAL", "Manual", ISS_ON);
    RefractionSourceSP[1].fill("WEATHER", "Auto (Weather)", ISS_OFF);
    RefractionSourceSP.fill(getDeviceName(), "ATCS_REFRACTION_SOURCE", "Refraction Source", atcl::kPointingTab, IP_RW,
                            ISR_1OFMANY, 60, IPS_IDLE);
    RefractionSourceSP.load();
    /* Refraction needs local station pressure. Several weather drivers publish sea-level
       pressure instead, so the driver can convert with the site elevation. */
    WeatherPressureSP[0].fill("ATCS_PRESSURE_STATION", "Station (Local)", ISS_ON);
    WeatherPressureSP[1].fill("ATCS_PRESSURE_SEALEVEL", "Sea-Level (QNH)", ISS_OFF);
    WeatherPressureSP.fill(getDeviceName(), "ATCS_WEATHER_PRESSURE_TYPE", "Weather Pressure", atcl::kPointingTab, IP_RW,
                           ISR_1OFMANY, 60, IPS_IDLE);
    WeatherPressureSP.load();
    return true;
}

void ATCS::ISGetProperties(const char *dev)
{
    char saved[64];
    bool loadedPasscode = false;
    bool loadedAddress = false;
    if (IUGetConfigText(getDeviceName(), "ATCS_NET_PASSCODE", "PASSCODE", saved, sizeof(saved)) == 0)
    {
        uint32_t parsed = 0;
        if (parsePasscode(saved, parsed))
        {
            netPasscode_ = parsed;
            loadedPasscode = true;
        }
    }
    char savedAddress[64];
    char savedSubnet[64];
    char savedGateway[64];
    bool loadedSubnet = false;
    bool loadedGateway = false;
    if (IUGetConfigText(getDeviceName(), "ATCS_NET_ADDRESS", "ADDRESS", savedAddress, sizeof(savedAddress)) == 0 &&
            isDottedQuad(atcl::trim(savedAddress)))
        loadedAddress = true;
    if (IUGetConfigText(getDeviceName(), "ATCS_NET_SUBNET", "SUBNET", savedSubnet, sizeof(savedSubnet)) == 0 &&
            isDottedQuad(atcl::trim(savedSubnet)))
        loadedSubnet = true;
    if (IUGetConfigText(getDeviceName(), "ATCS_NET_GATEWAY", "GATEWAY", savedGateway, sizeof(savedGateway)) == 0 &&
            isDottedQuad(atcl::trim(savedGateway)))
        loadedGateway = true;
    INDI::Telescope::ISGetProperties(dev);
    /* fill() does not register the vector, so the property sweep never defines it
       and a client newTextVector is rejected. initProperties has now created the
       element; put the saved text on it before the row is sent. */
    if (loadedPasscode)
        NetPasscodeTP[0].setText(atcl::trim(saved).c_str());
    if (loadedAddress)
        NetAddressTP[0].setText(atcl::trim(savedAddress).c_str());
    if (loadedSubnet)
        NetSubnetTP[0].setText(atcl::trim(savedSubnet).c_str());
    if (loadedGateway)
        NetGatewayTP[0].setText(atcl::trim(savedGateway).c_str());
    defineProperty(NetPasscodeTP);
    /* KStars shows this on the row. The value is also written to the driver's config file. */
    NetPasscodeTP.apply("Stored in plain text in the INDI configuration.");
    defineProperty(NetAddressTP);
    defineProperty(NetSubnetTP);
    defineProperty(NetGatewayTP);
    defineProperty(TimePolicySP);
    defineProperty(LocationPolicySP);
    defineProperty(DisconnectPolicySP);
    watchWeather();
}

bool ATCS::updateProperties()
{
    INDI::Telescope::updateProperties();

    if (isConnected())
    {
        const char *dev = getDeviceName();

        defineProperty(SyncModeSP);

        EstopSP[0].fill("STOP", "KILL ALL MOTION", ISS_OFF);
        /* The title is plain text. KStars elides a title whose raw text, markup included, is wider
           than the label, which breaks the markup and leaves the label blank. The red lamp comes
           from IPS_ALERT. */
        EstopSP.fill(dev, "ATCS_ESTOP", "KILL ALL MOTION", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_ALERT);

        VerifyTextTP[0].fill("TEXT", "Prompt from Controller", "");
        VerifyTextTP.fill(dev, "ATCS_VERIFY_TEXT", "Verify Prompt", TAB_ATCS, IP_RO, 60, IPS_IDLE);
        VerifyActionSP[0].fill("OK", "OK", ISS_OFF);
        VerifyActionSP[1].fill("CANCEL", "Cancel", ISS_OFF);
        VerifyActionSP.fill(dev, "ATCS_VERIFY_ACTION", "Verify Answer", TAB_ATCS, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);
        VerifyTimeoutNP[0].fill("TIMEOUT", "Send Cancel after (s)", "%g", 5, 600, 1, verifyTimeoutSec_);
        VerifyTimeoutNP.fill(dev, "ATCS_VERIFY_TIMEOUT", "Verify Timeout", TAB_ATCS, IP_RW, 60, IPS_IDLE);
        /* Positive arcsec/min means the mount tracks fast. Set only stages the next count. */
        DriftTrimNP[0].fill("DRIFT_X", "RA/X arcsec/min", "%g", -2000, 2000, 0.001, 0);
        DriftTrimNP[1].fill("DRIFT_Y", "DEC/Y arcsec/min", "%g", -2000, 2000, 0.001, 0);
        DriftTrimNP.fill(dev, "ATCS_DRIFT_TRIM", "Drift Trim", atcl::kSetupTab, IP_RW, 60, IPS_IDLE);
        DriftNoteTP[0].fill("X", "X", "-");
        DriftNoteTP[1].fill("Y", "Y", "-");
        DriftNoteTP.fill(dev, "ATCS_DRIFT_RESULT", "Drift Result", atcl::kSetupTab, IP_RO, 60, IPS_IDLE);

        ControllerTP[0].fill("ID", "Controller", "");
        ControllerTP.fill(dev, "ATCS_CONTROLLER", "Controller", TAB_ATCS, IP_RO, 60, IPS_IDLE);
        LinkTP[0].fill("LINK", "Link", "OK");
        LinkTP.fill(dev, "ATCS_LINK", "Link", TAB_ATCS, IP_RO, 60, IPS_OK);
        MessageTP[0].fill("TEXT", "Last message", "");
        MessageTP.fill(dev, "ATCS_MESSAGE", "Controller Message", TAB_ATCS, IP_RO, 60, IPS_IDLE);
        MoveModeTP[0].fill("MODE", "Mode", "");
        MoveModeTP.fill(dev, "ATCS_MOVE_MODE", "Move Mode", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);
        OrientationTP[0].fill("SIDE", "Orientation", "N/A");
        OrientationTP.fill(dev, "ATCS_SCOPE_ORIENTATION", "Scope Orientation", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);
        AlignStateTP[0].fill("STATE", "State", alignState_.c_str());
        AlignStateTP.fill(dev, "ATCS_ALIGNMENT", "Alignment", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);
        FaultTP[0].fill("FAULT", "Fault", "None");
        FaultTP.fill(dev, "ATCS_FAULT", "Fault", MAIN_CONTROL_TAB, IP_RO, 60, IPS_OK);
        SoftLimitTP[0].fill("LIMIT", "Soft limit", "None");
        SoftLimitTP.fill(dev, "ATCS_SOFT_LIMIT", "Soft Limit", TAB_LIMITS, IP_RO, 60, IPS_OK);
        TimeToLimitNP[0].fill("SECONDS", "Seconds to E/W limit", "%g", 0, 86400, 0, 0);
        TimeToLimitNP.fill(dev, "ATCS_TIME_TO_LIMIT", "Time To Limit", TAB_LIMITS, IP_RO, 60, IPS_IDLE);
        GotoProgressNP[0].fill("PERCENT", "GoTo %", "%g", 0, 100, 0, 0);
        GotoProgressNP.fill(dev, "ATCS_GOTO_PROGRESS", "GoTo Progress", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

        HorizontalNP[0].fill("ALT", "Alt (dd:mm:ss)", "%010.6m", -90, 90, 0, 0);
        HorizontalNP[1].fill("AZ", "Az (dd:mm:ss)", "%010.6m", 0, 360, 0, 0);
        HorizontalNP.fill(dev, "HORIZONTAL_COORD", "Horizontal Coords", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

        const char *limName[] = {"DOWN", "UP", "EAST_WEST", "MERIDIAN", "HARD_RA", "HARD_DEC",
                                 "AXIAL_EAST", "AXIAL_WEST", "AXIAL_UP", "AXIAL_DOWN"
                                };
        const char *limLabel[] = {"Down soft", "Up soft", "East/West soft", "Meridian warn", "Hard RA", "Hard Dec",
                                  "Axial east", "Axial west", "Axial up", "Axial down"
                                 };
        for (int i = 0; i < 10; ++i)
            LimitsLP[i].fill(limName[i], limLabel[i], IPS_IDLE);
        LimitsLP.fill(dev, "ATCS_LIMITS", "Limit Status", TAB_LIMITS, IPS_IDLE);

        const char *softName[] = {"EAST", "WEST", "DOWN", "UP", "UP_ENABLED", "MERIDIAN_WARN", "GOTO_HORIZON"};
        const char *softLabel[] = {"East (deg)", "West (deg)", "Down (deg)", "Up (deg)", "Up enabled",
                                   "Meridian warn (deg)", "GoTo horizon (deg)"
                                  };
        /* Firmware 4.00.103 allows down to 95° and east/west to 275°. Full avoidance uses ±45°. */
        const double softMin[] = {-45, -45, -45, -45, 0, 0, 0};
        const double softMax[] = {275, 275, 95, 135, 1, 90, 45};
        for (int i = 0; i < 7; ++i)
            SoftLimitsNP[i].fill(softName[i], softLabel[i], "%g", softMin[i], softMax[i], 0,
                                 i < 6 ? softLimits_[i] : gotoHorizon_);
        SoftLimitsNP.fill(dev, "ATCS_SOFT_LIMITS", "Soft Limits", TAB_LIMITS, IP_RW, 60, IPS_IDLE);

        const char *avoid[] = {"None", "Lower", "Full(GEM)"};
        for (int i = 0; i < 3; ++i)
            AvoidanceSP[i].fill(avoid[i], avoid[i], avoidance_ == avoid[i] ? ISS_ON : ISS_OFF);
        AvoidanceSP.fill(dev, "ATCS_MERIDIAN_AVOIDANCE", "Meridian Avoidance", TAB_LIMITS, IP_RW, ISR_1OFMANY, 60,
                         IPS_IDLE);
        MountInfoTP[0].fill("INFO", "Type", "");
        MountInfoTP.fill(dev, "ATCS_MOUNT_INFO", "Mount", TAB_ATCS, IP_RO, 60, IPS_IDLE);
        MotorNP[0].fill("X", "Steps/rev X", "%.0f", 0, 1e9, 0, atcl::parseNumber(stepsX_).value_or(0));
        MotorNP[1].fill("Y", "Steps/rev Y", "%.0f", 0, 1e9, 0, atcl::parseNumber(stepsY_).value_or(0));
        MotorNP.fill(dev, "ATCS_MOTOR_STEPS", "Motor Steps", TAB_STATUS, IP_RO, 60, IPS_IDLE);

        const char *velName[] = {"VIEW1", "VIEW2", "VIEW3", "VIEW4", "VELMAX_X", "VELMAX_Y"};
        const char *velLabel[] = {"View 1 (\")", "View 2 (\")", "View 3 (\")", "View 4 (\")", "VelMax X (\")",
                                  "VelMax Y (\")"
                                 };
        const std::string *velText[] = {&viewVel_[0], &viewVel_[1], &viewVel_[2], &viewVel_[3], &velMaxX_, &velMaxY_};
        for (int i = 0; i < 6; ++i)
            VelocityNP[i].fill(velName[i], velLabel[i], "%.3f", 0, 36000, 0,
                               atcl::parseAngularRate(*velText[i]).value_or(0));
        VelocityNP.fill(dev, "ATCS_VELOCITIES", "Velocities (\"/s)", MOTION_TAB, IP_RO, 60, IPS_IDLE);

        GuideRateNP[0].fill("RATE", "Guide (\")", "%.3f", 0.1, 7200, 0.1, guideRate_);
        GuideRateNP.fill(dev, "ATCS_GUIDE_RATE", "AG Guide Rate", MOTION_TAB, IP_RW, 60, IPS_IDLE);

        ViewTP[0].fill("VIEW", "View", "");
        ViewTP.fill(dev, "ATCS_VIEW", "View Motion", MOTION_TAB, IP_RO, 60, IPS_IDLE);

        AxialNP[0].fill("X", "Axial X (deg)", "%g", -360, 360, 0, 0);
        AxialNP[1].fill("Y", "Axial Y (deg)", "%g", -360, 360, 0, 0);
        AxialNP[2].fill("VX", "Vel X (\"/s)", "%g", -7200, 7200, 0, 0);
        AxialNP[3].fill("VY", "Vel Y (\"/s)", "%g", -7200, 7200, 0, 0);
        AxialNP.fill(dev, "ATCS_AXIAL", "Axial Position", TAB_STATUS, IP_RO, 60, IPS_IDLE);

        PointingTP[0].fill("MODEL", "Model",
                           ("DynaCorr " + (dynaCorr_.empty() ? "?" : dynaCorr_) + ", refraction " +
                            (refraction_.empty() ? "?" : refraction_))
                           .c_str());
        PointingTP.fill(dev, "ATCS_POINTING", "Pointing Model", TAB_STATUS, IP_RO, 60, IPS_IDLE);
        RefractionNP[0].fill("PRESSURE", "Pressure", "%g", 0, 2000, 0, pressure_);
        RefractionNP[1].fill("TEMPERATURE", "Temperature", "%g", -80, 60, 0, temperature_);
        RefractionNP.fill(dev, "ATCS_REFRACTION", "Refraction Inputs", TAB_STATUS, IP_RO, 60, IPS_IDLE);

        SiteTP[0].fill("SITE", "Site", "");
        SiteTP.fill(dev, "ATCS_SITE", "Controller Site", SITE_TAB, IP_RO, 60, IPS_IDLE);
        TimeStatusTP[0].fill("TIME", "Controller time", "");
        TimeStatusTP.fill(dev, "ATCS_TIME", "Controller Time", SITE_TAB, IP_RO, 60, IPS_IDLE);
        GpsTP[0].fill("STATUS", "Status", "No GPS");
        GpsTP[1].fill("TIME", "Time source", "");
        GpsTP[2].fill("POSITION", "Position source", "");
        GpsTP[3].fill("LATITUDE", "GPS latitude", "");
        GpsTP[4].fill("LONGITUDE", "GPS longitude", "");
        GpsTP[5].fill("ELEVATION", "Elevation above sea level", "");
        GpsTP.fill(dev, "ATCS_GPS", "GPS", SITE_TAB, IP_RO, 60, IPS_IDLE);
        PowerTP[0].fill("POWER", "Supply", "");
        PowerTP.fill(dev, "ATCS_POWER", "Supply", TAB_STATUS, IP_RO, 60, IPS_IDLE);
        AgTP[0].fill("AG", "UDLR", "0000");
        AgTP.fill(dev, "ATCS_AG_INPUTS", "Autoguider Inputs", TAB_STATUS, IP_RO, 60, IPS_IDLE);

        const char *comName[] = {"COMMANDS", "EXTRANEOUS", "OVERLAPPED", "OVERFLOWS", "OVERRUNS", "FRAMING", "TIMEOUTS"};
        for (int i = 0; i < 7; ++i)
            CommsNP[i].fill(comName[i], comName[i], "%.0f", 0, 1e12, 0, 0);
        CommsNP.fill(dev, "ATCS_COMMS", "Comms Counters", TAB_STATUS, IP_RO, 60, IPS_IDLE);

        HomeTP[0].fill("HOME", "Home", "");
        HomeTP.fill(dev, "ATCS_HOME_STATUS", "Home", TAB_ATCS, IP_RO, 60, IPS_IDLE);
        HomePosNP[0].fill("X", "Index X (deg)", "%g", -360, 360, 0, homeIndex_[0]);
        HomePosNP[1].fill("Y", "Index Y (deg)", "%g", -360, 360, 0, homeIndex_[1]);
        HomePosNP.fill(dev, "ATCS_HOME_POSITION", "Home Index", TAB_ATCS, IP_RO, 60, IPS_IDLE);
        HomeTimeoutNP[0].fill("TIMEOUT", "Timeout (s)", "%g", 10, 180, 1, homeTimeoutSec_);
        /* KStars keeps each property name in a 130px column. "Home Seek …" was cut off there. */
        HomeTimeoutNP.fill(dev, "ATCS_HOME_TIMEOUT", "Home Timeout", TAB_ATCS, IP_RW, 60, IPS_IDLE);
        HomeDirXSP[0].fill("Positive", "Positive", homeDirX_ == "Negative" ? ISS_OFF : ISS_ON);
        HomeDirXSP[1].fill("Negative", "Negative", homeDirX_ == "Negative" ? ISS_ON : ISS_OFF);
        HomeDirXSP.fill(dev, "ATCS_HOME_DIR_X", "Home Direction X", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        HomeDirYSP[0].fill("Positive", "Positive", homeDirY_ == "Negative" ? ISS_OFF : ISS_ON);
        HomeDirYSP[1].fill("Negative", "Negative", homeDirY_ == "Negative" ? ISS_ON : ISS_OFF);
        HomeDirYSP.fill(dev, "ATCS_HOME_DIR_Y", "Home Direction Y", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        ParkAxialNP[0].fill("X", "Park X (deg)", "%g", -360, 360, 0, parkAxial_[0]);
        ParkAxialNP[1].fill("Y", "Park Y (deg)", "%g", -360, 360, 0, parkAxial_[1]);
        ParkAxialNP.fill(dev, "ATCS_PARK_AXIAL", "Park Axial", SITE_TAB, IP_RW, 60, IPS_IDLE);
        AlignTypeSP[0].fill("Polar", "Polar", alignType_ == "AltAz" ? ISS_OFF : ISS_ON);
        AlignTypeSP[1].fill("AltAz", "AltAz", alignType_ == "AltAz" ? ISS_ON : ISS_OFF);
        if (alignType_ != "Polar" && alignType_ != "AltAz")
            AlignTypeSP.reset();
        AlignTypeSP.fill(dev, "ATCS_ALIGN_TYPE", "Alignment Type", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        CalBlockSP[0].fill("YES", "Yes", isYes(calBlocking_) ? ISS_ON : ISS_OFF);
        CalBlockSP[1].fill("NO", "No", isYes(calBlocking_) ? ISS_OFF : ISS_ON);
        CalBlockSP.fill(dev, "ATCS_CAL_BLOCK", "Cal Blocking", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        ConsistSP[0].fill("YES", "Yes", consistOn_ ? ISS_ON : ISS_OFF);
        ConsistSP[1].fill("NO", "No", consistOn_ ? ISS_OFF : ISS_ON);
        ConsistSP.fill(dev, "ATCS_CONSISTENT_APPROACH", "Cons Approach", MOTION_TAB, IP_RW, ISR_1OFMANY, 60,
                       IPS_IDLE);
        ConsistDecSP[0].fill("North", "North", consistDec_ == "South" ? ISS_OFF : ISS_ON);
        ConsistDecSP[1].fill("South", "South", consistDec_ == "South" ? ISS_ON : ISS_OFF);
        ConsistDecSP.fill(dev, "ATCS_CONSISTENT_DEC", "Approach Dec", MOTION_TAB, IP_RW, ISR_1OFMANY, 60,
                          IPS_IDLE);
        ConsistOffsetNP[0].fill("OFFSET", "Offset (arcmin)", "%g", 1, 60, 1, consistOffset_);
        ConsistOffsetNP.fill(dev, "ATCS_CONSISTENT_OFFSET", "Approach Offset", MOTION_TAB, IP_RW, 60, IPS_IDLE);
        for (int i = 0; i < 7; ++i)
        {
            char id[2] = {static_cast<char>('1' + i), '\0'};
            char label[12];
            std::snprintf(label, sizeof(label), "Site %d", i + 1);
            SiteSelectSP[i].fill(id, label, (i + 1) == siteNumber_ ? ISS_ON : ISS_OFF);
        }
        SiteSelectSP.fill(dev, "ATCS_SITE_SELECT", "Site", SITE_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        SiteNameTP[0].fill("NAME", "Name", siteName_.c_str());
        SiteNameTP.fill(dev, "ATCS_SITE_NAME", "Site Name", SITE_TAB, IP_RW, 60, IPS_IDLE);
        SitePlaceNP[0].fill("LAT", "Latitude (deg)", "%g", -90, 90, 0, siteLat_);
        SitePlaceNP[1].fill("LON", "Longitude east (deg)", "%g", -180, 180, 0, siteLonEast_);
        SitePlaceNP[2].fill("TZ", "Timezone (h east)", "%g", -12, 14, 0.25, siteTzHours_);
        SitePlaceNP.fill(dev, "ATCS_SITE_PLACE", "Site Place", SITE_TAB, IP_RW, 60, IPS_IDLE);
        Ut1NP[0].fill("OFFSET", "UT1-UTC (s)", "%+.3f", -1, 1, 0.001, ut1Sec_);
        Ut1NP.fill(dev, "ATCS_UT1", "UT1-UTC", SITE_TAB, IP_RW, 60, IPS_IDLE);

        const char *orient[] = {"Primary", "Secondary", "Current", "Fastest"};
        for (int i = 0; i < 4; ++i)
            GotoOrientSP[i].fill(orient[i], orient[i], gotoOrient_ == orient[i] ? ISS_ON : ISS_OFF);
        GotoOrientSP.fill(dev, "ATCS_GOTO_ORIENTATION", "GoTo Orientation", MOTION_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

        GotoBlocksAgSP[0].fill("YES", "Yes", isYes(gotoBlocksAg_) ? ISS_ON : ISS_OFF);
        GotoBlocksAgSP[1].fill("NO", "No", isYes(gotoBlocksAg_) ? ISS_OFF : ISS_ON);
        GotoBlocksAgSP.fill(dev, "ATCS_GOTO_BLOCKS_AG", "GoTo Blocks AG", MOTION_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

        FaultConfirmSP[0].fill("NO", "Not armed", ISS_ON);
        FaultConfirmSP[1].fill("ARM", "Arm clear", ISS_OFF);
        FaultConfirmSP.fill(dev, "ATCS_FAULT_CONFIRM", "Fault Clear Arm", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        FaultClearSP[0].fill("CLEAR", "Clear stall/overcurrent/overspeed", ISS_OFF);
        FaultClearSP.fill(dev, "ATCS_FAULT_CLEAR", "Clear Event Faults", TAB_ATCS, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

        AlignConfirmSP[0].fill("NO", "Not armed", ISS_ON);
        AlignConfirmSP[1].fill("ARM", "Arm void", ISS_OFF);
        AlignConfirmSP.fill(dev, "ATCS_ALIGN_CONFIRM", "Void Align Arm", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        AlignActionSP[0].fill("VOID", "Void alignment", ISS_OFF);
        AlignActionSP.fill(dev, "ATCS_ALIGN_ACTION", "Void Alignment", TAB_ATCS, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

        AlignActionsSP[0].fill("FIND_HOME", "Find home and align", ISS_OFF);
        AlignActionsSP[1].fill("FROM_HOME", "Align from home (already at home)", ISS_OFF);
        AlignActionsSP[2].fill("FROM_LAST", "Align from last position", ISS_OFF);
        AlignActionsSP[3].fill("FROM_START", "Align from starting position", ISS_OFF);
        AlignActionsSP.fill(dev, "ATCS_ALIGNMENT_ACTIONS", "Align", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

        {
            const atcl::StartPosition *matched = atcl::matchStartPosition(startPosition_);
            for (int i = 0; i < atcl::kNonFullStartPositionCount; ++i)
            {
                const bool on = matched != nullptr && std::strcmp(matched->wire, atcl::kNonFullStartPositions[i].wire) == 0;
                StartPosSP[i].fill(atcl::kNonFullStartPositions[i].wire, atcl::kNonFullStartPositions[i].label,
                                   on ? ISS_ON : ISS_OFF);
            }
        }
        StartPosSP.fill(dev, "ATCS_START_POSITION", "Starting Position", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

        AlignAltAzNP[0].fill("ALT", "Alt (dd:mm:ss)", "%010.6m", -90, 90, 0, 0);
        AlignAltAzNP[1].fill("AZ", "Az (ddd:mm:ss)", "%010.6m", 0, 360, 0, 0);
        AlignAltAzNP.fill(dev, "ATCS_ALIGN_ALTAZ", "Align Alt/Az", MAIN_CONTROL_TAB, IP_RW, 60, IPS_IDLE);
        AlignAltAzSP[0].fill("ALIGN", "Align at this Alt/Az", ISS_OFF);
        AlignAltAzSP.fill(dev, "ATCS_ALIGN_ALTAZ_GO", "Align at Alt/Az", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

        HomeConfirmSP[0].fill("NO", "Not at the telescope", ISS_ON);
        HomeConfirmSP[1].fill("AT_TELESCOPE", "I am at the telescope", ISS_OFF);
        HomeConfirmSP.fill(dev, "ATCS_HOME_CONFIRM", "Discover Confirm", TAB_ATCS, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        HomeDiscoverSP[0].fill("DISCOVER", "Discover home indexes", ISS_OFF);
        HomeDiscoverSP.fill(dev, "ATCS_HOME_DISCOVER", "Home Discover", TAB_ATCS, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);
        LedNP[0].fill("LEVEL", "Level (0-8)", "%.0f", 0, 8, 1, ledBrightness_);
        LedNP.fill(dev, "ATCS_LED_BRIGHTNESS", "LED Brightness", TAB_ATCS, IP_RW, 60, IPS_IDLE);

        PecTrainedTP[0].fill("STATUS", "Status", "-");
        PecTrainedTP.fill(dev, "ATCS_PEC_TRAINED", "PEC Training", MOTION_TAB, IP_RO, 60, IPS_IDLE);
        publishPecTrained();

        defineProperty(EstopSP);
        defineProperty(VerifyTextTP);
        defineProperty(VerifyActionSP);
        defineProperty(VerifyTimeoutNP);
        defineProperty(ControllerTP);
        defineProperty(LinkTP);
        defineProperty(MessageTP);
        defineProperty(MoveModeTP);
        defineProperty(OrientationTP);
        defineProperty(AlignStateTP);
        defineProperty(FaultTP);
        defineProperty(SoftLimitTP);
        defineProperty(TimeToLimitNP);
        defineProperty(GotoProgressNP);
        defineProperty(HorizontalNP);
        defineProperty(LimitsLP);
        defineProperty(SoftLimitsNP);
        defineProperty(AvoidanceSP);
        defineProperty(MountInfoTP);
        defineProperty(MotorNP);
        defineProperty(VelocityNP);
        defineProperty(GuideRateNP);
        defineProperty(ViewTP);
        defineProperty(AxialNP);
        defineProperty(PointingTP);
        defineProperty(RefractionNP);
        /* Defined ahead of the setup groups so they head the Pointing tab. */
        PointingFileSP[0].fill("SAVE", "Save pointing parameters", ISS_OFF);
        PointingFileSP[1].fill("LOAD", "Load pointing parameters", ISS_OFF);
        PointingFileSP.fill(dev, "ATCS_POINTING_FILE_ACTION", "Pointing Params", atcl::kPointingTab, IP_RW, ISR_ATMOST1,
                            60, IPS_IDLE);
        defineProperty(PointingFileTP);
        defineProperty(PointingFileSP);
        /* Motor, encoder, backlash, gearing, and hard-limit writes need this. It stays armed until
           it is switched off or the driver disconnects. */
        SetupArmSP[0].fill("NO", "Not armed", ISS_ON);
        SetupArmSP[1].fill("ARM", "Arm setup writes", ISS_OFF);
        SetupArmSP.fill(dev, "ATCS_SETUP_ARM", "Setup Arm", atcl::kSetupTab, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
        defineProperty(SetupArmSP);
        /* Immediately under Setup Arm. A full load still requires the arm. */
        SettingsFileSP[0].fill("SAVE", "Save all settings", ISS_OFF);
        SettingsFileSP[1].fill("LOAD", "Load all settings", ISS_OFF);
        SettingsFileSP.fill(dev, "ATCS_SETTINGS_FILE_ACTION", "All Settings", atcl::kSetupTab, IP_RW, ISR_ATMOST1, 60,
                            IPS_IDLE);
        defineProperty(SettingsFileTP);
        defineProperty(SettingsFileSP);
        QKeySP.resize(0);
        const int qSelected = atcl::quickKeyIndex(qKey_.c_str());
        for (int f = 0; f < atcl::kQuickKeyFunctionCount; ++f)
        {
            INDI::WidgetSwitch node;
            node.fill(atcl::kQuickKeyFunctions[f], atcl::kQuickKeyFunctions[f],
                      f == qSelected ? ISS_ON : ISS_OFF);
            QKeySP.push(std::move(node));
        }
        QKeySP.fill(dev, "ATCS_Q_KEY", "Q Key", atcl::kSetupTab, IP_RW, ISR_1OFMANY, 60, qKeyState());
        defineProperty(QKeySP);
        for (int g = 0; g < atcl::kSetupGroupCount; ++g)
        {
            INDI::PropertyNumber &np = setupProperty(g);
            const atcl::SetupGroup &spec = atcl::kSetupGroups[g];
            for (int i = 0; i < spec.count; ++i)
            {
                const atcl::SetupField &field = atcl::kSetupFields[spec.begin + i];
                /* %g prints large counts such as steps/rev as 7.56e+03. Integers are whole numbers.
                   Pointing terms use the controller's step: 0.1, or 0.01 for a harmonic frequency. */
                const char *fmt = field.kind == atcl::SetupKind::Integer ? "%.0f" : "%g";
                double step = 0;
                const int decimals = pointingTermDecimals(field);
                if (decimals == 1)
                {
                    fmt = "%.1f";
                    step = 0.1;
                }
                else if (decimals == 2)
                {
                    fmt = "%.2f";
                    step = 0.01;
                }
                np[i].fill(field.element, field.label, fmt, field.minv, field.maxv, step,
                           setupValue_[spec.begin + i]);
            }
            np.fill(dev, spec.property, spec.label, spec.tab, IP_RW, 60, IPS_IDLE);
            defineProperty(np);
            /* After Refraction, still on the Pointing tab, so the tab order stays put. */
            if (std::strcmp(spec.property, "ATCS_REFRACTION_SET") == 0)
            {
                defineProperty(RefractionSourceSP);
                defineProperty(WeatherPressureSP);
            }
            if (g == 0)
            {
                defineProperty(DriftTrimNP);
                defineProperty(DriftNoteTP);
            }
        }
        for (int c = 0; c < atcl::kChoiceCount; ++c)
        {
            INDI::PropertySwitch &sp = choiceProperty(c);
            const atcl::ChoiceField &field = atcl::kChoiceFields[c];
            const bool first = choiceValue_[c].empty() || choiceValue_[c] == field.first;
            sp[0].fill(field.first, field.first, first ? ISS_ON : ISS_OFF);
            sp[1].fill(field.second, field.second, first ? ISS_OFF : ISS_ON);
            sp.fill(dev, field.property, field.label, atcl::kSetupTab, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
            defineProperty(sp);
        }
        defineProperty(SiteTP);
        defineProperty(TimeStatusTP);
        if (gpsSupported_)
        {
            GpsTimeSP[0].fill("YES", "Enabled", gpsTimeOn_ ? ISS_ON : ISS_OFF);
            GpsTimeSP[1].fill("NO", "Disabled", gpsTimeOn_ ? ISS_OFF : ISS_ON);
            GpsTimeSP.fill(dev, "ATCS_GPS_TIME", "GPS Time", SITE_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
            GpsPositionSP[0].fill("YES", "Enabled", gpsPositionOn_ ? ISS_ON : ISS_OFF);
            GpsPositionSP[1].fill("NO", "Disabled", gpsPositionOn_ ? ISS_OFF : ISS_ON);
            GpsPositionSP.fill(dev, "ATCS_GPS_POSITION", "GPS Position", SITE_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
            defineProperty(GpsTimeSP);
            defineProperty(GpsPositionSP);
        }
        defineProperty(GpsTP);
        defineProperty(PowerTP);
        defineProperty(AgTP);
        defineProperty(CommsNP);
        defineProperty(HomeTP);
        defineProperty(HomePosNP);
        defineProperty(HomeTimeoutNP);
        defineProperty(HomeDirXSP);
        defineProperty(HomeDirYSP);
        defineProperty(ParkAxialNP);
        defineProperty(AlignTypeSP);
        defineProperty(CalBlockSP);
        defineProperty(ConsistSP);
        defineProperty(ConsistDecSP);
        defineProperty(ConsistOffsetNP);
        defineProperty(SiteSelectSP);
        defineProperty(SiteNameTP);
        defineProperty(SitePlaceNP);
        defineProperty(Ut1NP);
        defineProperty(GotoOrientSP);
        defineProperty(GotoBlocksAgSP);
        defineProperty(FaultConfirmSP);
        defineProperty(FaultClearSP);
        defineProperty(AlignConfirmSP);
        defineProperty(AlignActionSP);
        defineProperty(AlignActionsSP);
        defineProperty(StartPosSP);
        defineProperty(AlignAltAzNP);
        defineProperty(AlignAltAzSP);
        defineProperty(HomeConfirmSP);
        defineProperty(HomeDiscoverSP);
        defineProperty(LedNP);
        defineProperty(PecTrainedTP);

        for (int i = 0; i < 4; ++i)
        {
            if (!viewVel_[i].empty())
                SlewRateSP[i].setLabel(viewVel_[i].c_str());
        }
        if (!velMaxX_.empty())
            SlewRateSP[4].setLabel(("Max " + velMaxX_).c_str());
        else
            SlewRateSP[4].setLabel("Max");
        SlewRateSP.apply();

        propsDefined_ = true;
        if (atPark_)
            SetParked(true);
        else
        {
            SetParked(false);
            if (!trackRate_.empty() && trackRate_ != "Drift")
            {
                TrackState = SCOPE_TRACKING;
                rememberTrackMode(trackRate_);
            }
        }
        setPECState(isYes(pecEnabled_) ? PEC_ON : PEC_OFF);
        warnIfConfigLooksWrong();
        publishStatus();
        publishCoordinates();
    }
    else
    {
        propsDefined_ = false;
        deleteProperty(SyncModeSP);
        deleteProperty(EstopSP);
        deleteProperty(VerifyTextTP);
        deleteProperty(VerifyActionSP);
        deleteProperty(VerifyTimeoutNP);
        deleteProperty(DriftTrimNP);
        deleteProperty(DriftNoteTP);
        stepsStaged_[0] = false;
        stepsStaged_[1] = false;
        stepsStageAlert_ = false;
        deleteProperty(ControllerTP);
        deleteProperty(LinkTP);
        deleteProperty(MessageTP);
        deleteProperty(MoveModeTP);
        deleteProperty(OrientationTP);
        deleteProperty(AlignStateTP);
        deleteProperty(FaultTP);
        deleteProperty(SoftLimitTP);
        deleteProperty(TimeToLimitNP);
        deleteProperty(GotoProgressNP);
        deleteProperty(HorizontalNP);
        deleteProperty(LimitsLP);
        deleteProperty(SoftLimitsNP);
        deleteProperty(AvoidanceSP);
        deleteProperty(MountInfoTP);
        deleteProperty(MotorNP);
        deleteProperty(VelocityNP);
        deleteProperty(GuideRateNP);
        deleteProperty(ViewTP);
        deleteProperty(AxialNP);
        deleteProperty(PointingTP);
        deleteProperty(RefractionNP);
        for (int g = 0; g < atcl::kSetupGroupCount; ++g)
            deleteProperty(setupProperty(g));
        deleteProperty(RefractionSourceSP);
        deleteProperty(WeatherPressureSP);
        for (int c = 0; c < atcl::kChoiceCount; ++c)
            deleteProperty(choiceProperty(c));
        deleteProperty(SetupArmSP);
        deleteProperty(PointingFileTP);
        deleteProperty(PointingFileSP);
        deleteProperty(SettingsFileTP);
        deleteProperty(SettingsFileSP);
        deleteProperty(QKeySP);
        deleteProperty(SiteTP);
        deleteProperty(TimeStatusTP);
        deleteProperty(GpsTimeSP);
        deleteProperty(GpsPositionSP);
        deleteProperty(GpsTP);
        deleteProperty(PowerTP);
        deleteProperty(AgTP);
        deleteProperty(CommsNP);
        deleteProperty(HomeTP);
        deleteProperty(HomePosNP);
        deleteProperty(HomeTimeoutNP);
        deleteProperty(HomeDirXSP);
        deleteProperty(HomeDirYSP);
        deleteProperty(ParkAxialNP);
        deleteProperty(AlignTypeSP);
        deleteProperty(CalBlockSP);
        deleteProperty(ConsistSP);
        deleteProperty(ConsistDecSP);
        deleteProperty(ConsistOffsetNP);
        deleteProperty(SiteSelectSP);
        deleteProperty(SiteNameTP);
        deleteProperty(SitePlaceNP);
        deleteProperty(Ut1NP);
        deleteProperty(GotoOrientSP);
        deleteProperty(GotoBlocksAgSP);
        deleteProperty(FaultConfirmSP);
        deleteProperty(FaultClearSP);
        deleteProperty(AlignConfirmSP);
        deleteProperty(AlignActionSP);
        deleteProperty(AlignActionsSP);
        deleteProperty(StartPosSP);
        deleteProperty(AlignAltAzNP);
        deleteProperty(AlignAltAzSP);
        deleteProperty(HomeConfirmSP);
        deleteProperty(HomeDiscoverSP);
        deleteProperty(LedNP);
        deleteProperty(PecTrainedTP);
    }
    return true;
}

bool ATCS::saveConfigItems(FILE *fp)
{
    INDI::Telescope::saveConfigItems(fp);
    SyncModeSP.save(fp);
    TimePolicySP.save(fp);
    LocationPolicySP.save(fp);
    DisconnectPolicySP.save(fp);
    RefractionSourceSP.save(fp);
    WeatherPressureSP.save(fp);
    PointingFileTP.save(fp);
    SettingsFileTP.save(fp);
    NetPasscodeTP.save(fp);
    NetAddressTP.save(fp);
    NetSubnetTP.save(fp);
    NetGatewayTP.save(fp);
    if (propsDefined_)
        VerifyTimeoutNP.save(fp);
    /* Steps/rev, the stage, drift trim, and the Q key are not saved. A config load must not
       write MSsx/MSsy or KSq1. The controller stores those values; drift is a one-shot measurement. */
    return true;
}

void ATCS::setLinkMessage(const char *text, IPState state)
{
    if (!propsDefined_)
        return;
    LinkTP[0].setText(text);
    LinkTP.setState(state);
    LinkTP.apply();
}

std::string ATCS::lastAsyncText() const
{
    std::string text;
    for (const auto &msg : recentAsync_)
    {
        if (msg.kind == atcl::AsyncKind::Sscn || msg.text.empty())
            continue;
        if (!text.empty())
            text += " ";
        text += msg.text;
    }
    return text;
}

void ATCS::onAsync(const atcl::AsyncMessage &message)
{
    recentAsync_.push_back(message);
    if (message.kind == atcl::AsyncKind::Sscn)
    {
        sscn_[message.sscnMnemonic] = message.sscnValue;
        sscnPending_.push_back(message.sscnMnemonic);
        return;
    }
    if (message.kind == atcl::AsyncKind::Internal)
    {
        internal_ = true;
        LOGF_ERROR("ATCS internal error: %s. Power-cycle the controller and do not send further commands.",
                   message.text.c_str());
        return;
    }
    if (message.kind == atcl::AsyncKind::Verify)
    {
        verifyPending_ = true;
        verifyText_ = message.text;
        verifySince_ = std::chrono::steady_clock::now();
        LOGF_WARN("ATCS is asking for confirmation: %s", message.text.c_str());
        showVerifyPrompt();
        return;
    }
    if (message.kind == atcl::AsyncKind::Syntax)
        LOGF_ERROR("ATCL syntax error: %s", message.text.c_str());
    else if (message.kind == atcl::AsyncKind::Alert)
        LOGF_ERROR("ATCS: %s", message.text.c_str());
    else if (message.kind == atcl::AsyncKind::Warning)
        LOGF_WARN("ATCS: %s", message.text.c_str());
    else if (!message.text.empty())
        LOGF_INFO("ATCS: %s", message.text.c_str());

    if (!message.text.empty())
        lastMessage_ = message.text;
    if (message.text.find("GoTo completed") != std::string::npos)
        gotoHint_ = true;
}

void ATCS::applySscn(const std::string &mnemonic, const std::string &value)
{
    if (mnemonic == atcl::kGetAtPark)
        atPark_ = isYes(value);
    else if (mnemonic == atcl::kGetAtHome)
        atHome_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetAlignState)
        alignState_ = value;
    else if (mnemonic == atcl::kGetCalBlocking)
        calBlocking_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetTrackRate)
        trackRate_ = value;
    else if (mnemonic == atcl::kGetHomeDiscovered)
        homeDiscovered_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetHomeError)
        homeError_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetVerifyActive && isYes(value))
        verifyPending_ = true;
    else if (mnemonic == atcl::kGetPec)
        pecEnabled_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetInvert)
        viewInvert_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetMirror)
        viewMirror_ = isYes(value) ? "Yes" : "No";
    else if (mnemonic == atcl::kGetAvoidance)
        avoidance_ = value;
    else if (mnemonic == atcl::kGetSoftViolation)
        softViolation_ = value;
}

void ATCS::consumeSscn()
{
    for (const auto &key : sscnPending_)
    {
        auto it = sscn_.find(key);
        if (it != sscn_.end())
            applySscn(it->first, it->second);
    }
    sscnPending_.clear();
}

void ATCS::noteResult(const ExecResult &result)
{
    if (result.kind == atcl::ReplyKind::Internal)
        internal_ = true;
    if (result.ok)
    {
        timeouts_ = 0;
        return;
    }
    if (result.kind == atcl::ReplyKind::Timeout || result.kind == atcl::ReplyKind::Transport)
    {
        ++timeouts_;
        /* recoverLink() is the only thing that clears seeking_, and it needs the serial
           session. A TCP failure must not enter that loop. */
        if (link_ || seeking_ || timeouts_ < 3)
            return;
        seeking_ = true;
        LOG_ERROR("ATCS link lost. Looking for the controller.");
        setLinkMessage("Looking for controller", IPS_ALERT);
    }
}

ATCS::ExecResult ATCS::exec(const char *mnemonic, const std::string &param)
{
    ExecResult result;
    if ((!session_ && !link_) || internal_)
    {
        result.kind = internal_ ? atcl::ReplyKind::Internal : atcl::ReplyKind::Transport;
        return result;
    }
    recentAsync_.clear();
    const atcl::Reply reply = link_
                              ? link_->transact(mnemonic, param, replyTimeoutMs_)
                              : session_->transact(mnemonic, param, replyTimeoutMs_);
    result.kind = reply.kind;
    result.data = atcl::trim(reply.data);
    result.ok = reply.kind == atcl::ReplyKind::Ack || reply.kind == atcl::ReplyKind::Data;
    if (link_ && reply.kind == atcl::ReplyKind::Transport && !reply.data.empty())
        LOGF_WARN("%s", reply.data.c_str());
    if (reply.echoMismatch)
        LOG_WARN("ATCL packet-sequence echo did not match. Check the link for dropped replies.");
    if (reply.retried)
        LOGF_WARN("ATCL %s was sent again after the controller reported a framing or overrun error. Check the serial link.",
                  mnemonic);
    if (reply.kind == atcl::ReplyKind::Nack)
    {
        /* TCP has no serial async text. The NACK reason is the reply body. */
        const std::string why = link_ ? reply.data : lastAsyncText();
        LOGF_WARN("ATCL %s%s was rejected. %s", mnemonic, param.c_str(), why.c_str());
    }
    noteResult(result);
    if (!link_)
        consumeSscn();
    if (result.ok)
        lastCommand_ = std::chrono::steady_clock::now();
    return result;
}

bool ATCS::execOk(const char *mnemonic, const std::string &param)
{
    return exec(mnemonic, param).ok;
}

bool ATCS::readText(const char *mnemonic, std::string &dest)
{
    ExecResult result = exec(mnemonic);
    if (!result.ok || result.kind != atcl::ReplyKind::Data)
        return false;
    dest = result.data;
    return true;
}

bool ATCS::refreshAlignState()
{
    std::string state;
    if (!readText(atcl::kGetAlignState, state))
        return false;
    alignState_ = state;
    if (propsDefined_)
    {
        AlignStateTP[0].setText(alignState_.c_str());
        AlignStateTP.setState(alignState_ == "NotAligned" ? IPS_BUSY : IPS_OK);
        AlignStateTP.apply();
    }
    return true;
}

void ATCS::publishUnalignedCoords(bool force)
{
    if (!propsDefined_ || alignState_ != "NotAligned")
    {
        if (alignState_ != "NotAligned")
            unalignedCoordAlert_ = false;
        return;
    }
    /* A poll skips a repeat. An explicit void or home seek sends it again,
       because an earlier alert's text may already have been cleared. */
    if (!force && unalignedCoordAlert_ && EqNP.getState() == IPS_ALERT)
        return;
    EqNP.setState(IPS_ALERT);
    EqNP.apply("not aligned, sync or align first");
    unalignedCoordAlert_ = true;
}

bool ATCS::establish(int enterAttempts)
{
    /* PrimeTCS-Ui firmware 4.00.103 answers ATCL straight away, and Maestro never sends 0xB1 to it.
       Send the enter byte only when the first command gets no reply, as DOC-11 describes for ACL mode. */
    session_->setPacketSeq(false);
    ExecResult seq = exec(atcl::kGetPacketSeq, "X");
    if (seq.kind == atcl::ReplyKind::Timeout)
    {
        if (!session_->enterATCL(enterAttempts, 1000))
        {
            /* Stay quiet while recoverLink() retries on every poll. */
            if (!seeking_)
                LOG_ERROR("Controller did not answer ATCL or the enter byte (0xB1). Check the port and the baud rate (115200).");
            return false;
        }
        seq = exec(atcl::kGetPacketSeq, "X");
    }
    bool seqOn = false;
    if (seq.ok)
    {
        const std::string &v = seq.data;
        if (v == "YesX" || v == "NoX")
            seqOn = v.compare(0, 3, "Yes") == 0;
        else if (v != "Yes" && v != "No")
            LOGF_WARN("Unexpected packet-sequence probe reply '%s'. Assuming it is off.", v.c_str());
        else
            seqOn = false;
        if (v == "YesX")
            seqOn = true;
    }
    const bool seqWasOn = seqOn;
    if (!seqOn)
    {
        if (!execOk(atcl::kEnablePacketSeq))
            LOG_WARN("Could not enable packet-sequence checking. Continuing without it.");
        else
            seqOn = true;
    }
    session_->setPacketSeq(seqOn);

    ExecResult fw = exec(atcl::kGetFirmware);
    if (!fw.ok)
    {
        LOG_ERROR("No firmware version (HGfv).");
        return false;
    }
    firmware_ = fw.data;
    if (firmware_ == "0.00.000")
    {
        LOG_ERROR("ATCS firmware is unprogrammed (0.00.000). Use Maestro or SW_Firmup. Refusing to connect.");
        return false;
    }
    ExecResult model = exec(atcl::kGetModel);
    if (model.ok)
        model_ = model.data;
    LOGF_INFO("Connected to %s firmware %s.", model_.empty() ? "ATCS" : model_.c_str(), firmware_.c_str());

    /* Link recovery runs this again, and by then the controller holds the driver's own values. */
    if (!found_.valid)
    {
        found_.valid = true;
        found_.packetSeq = seqWasOn;
        readText(atcl::kGetCoordFormat, found_.coordFormat);
        readText(atcl::kGetEpoch, found_.epoch);
        readText(atcl::kGetCmdTimeout, found_.cmdTimeout);
    }

    if (!execOk(atcl::kSetCmdTimeout, "Yes"))
        LOG_WARN("Could not enable the controller command timeout.");
    if (!execOk(atcl::kSetAsync, "Yes"))
        LOG_WARN("Could not enable asynchronous messages.");
    if (!execOk(atcl::kSetCoordFormat, "Precise"))
        LOG_WARN("Could not set Precise coordinate format.");
    if (!execOk(atcl::kSetEpoch, "Now"))
        LOG_WARN("Could not set Epoch of Entry to Now.");

    readStaticConfig();

    if (!execOk(atcl::kEnableSscn))
        LOG_WARN("Static status notifications (SSCN) are off. Status will come from polling only.");

    ExecResult verify = exec(atcl::kGetVerifyActive);
    if (verify.ok && isYes(verify.data))
    {
        verifyPending_ = true;
        ExecResult text = exec(atcl::kGetVerifyString);
        if (text.ok)
            verifyText_ = text.data;
        verifySince_ = std::chrono::steady_clock::now();
        LOGF_WARN("A verify prompt is pending: %s", verifyText_.c_str());
    }
    return true;
}

bool ATCS::readStaticConfig()
{
    auto take = [this](const char *mnem, std::string & dest)
    {
        ExecResult r = exec(mnem);
        if (r.ok && r.kind == atcl::ReplyKind::Data)
            dest = r.data;
        return r.ok;
    };

    take(atcl::kGetAvoidance, avoidance_);
    take(atcl::kGetAlignType, alignType_);
    take(atcl::kGetMountType, mountType_);
    take(atcl::kGetParkMark, parkMark_);
    take(atcl::kGetHomeDiscovered, homeDiscovered_);
    take(atcl::kGetHomeError, homeError_);
    take(atcl::kGetAlignState, alignState_);
    take(atcl::kGetCalBlocking, calBlocking_);
    take(atcl::kGetStartPosNonFull, startPosition_);
    take(atcl::kGetEncX, encX_);
    take(atcl::kGetEncY, encY_);
    take(atcl::kGetViewMode, viewMode_);
    take(atcl::kGetInvert, viewInvert_);
    take(atcl::kGetMirror, viewMirror_);
    take(atcl::kGetSlew, slewHardware_);
    take(atcl::kGetGotoOrient, gotoOrient_);
    take(atcl::kGetPec, pecEnabled_);
    take(atcl::kGetPecTrained, pecTrained_);
    take(atcl::kGetTrackRate, trackRate_);
    take(atcl::kGetTimeFormat, timeFormat_);
    take(atcl::kGetDateFormat, dateFormat_);

    std::string raw;
    if (take(atcl::kGetLedBrightness, raw))
    {
        if (auto n = atcl::parseInteger(raw))
            ledBrightness_ = static_cast<int>(*n);
    }
    if (take(atcl::kGetAtPark, raw))
        atPark_ = isYes(raw);
    if (take(atcl::kGetAtHome, raw))
        atHome_ = isYes(raw) ? "Yes" : "No";
    if (take(atcl::kGetHomeTimeout, raw))
    {
        if (auto sec = atcl::parseSeconds(raw))
            homeTimeoutSec_ = *sec;
    }
    take(atcl::kGetHomeDirX, homeDirX_);
    take(atcl::kGetHomeDirY, homeDirY_);
    if (take(atcl::kGetConsistApproach, raw))
        consistOn_ = isYes(raw);
    if (take(atcl::kGetConsistDec, raw))
        consistDec_ = raw;
    if (take(atcl::kGetConsistOffset, raw))
    {
        if (auto v = atcl::parseWithUnit(raw))
            consistOffset_ = *v;
    }
    if (take(atcl::kGetUt1, raw))
    {
        if (auto v = atcl::parseSeconds(raw))
            ut1Sec_ = *v;
    }
    if (take(atcl::kGetGotoHorizon, raw))
    {
        if (auto deg = atcl::parseWithUnit(raw))
            gotoHorizon_ = *deg;
    }

    /* Read-only panels. Each value keeps its last reading when a reply is missing or unreadable. */
    const char *limits[] = {atcl::kGetSoftEast, atcl::kGetSoftWest, atcl::kGetSoftDown, atcl::kGetSoftUp, nullptr,
                            atcl::kGetMeridianWarn
                           };
    for (int i = 0; i < 6; ++i)
    {
        if (limits[i] == nullptr)
            continue;
        if (take(limits[i], raw))
        {
            if (auto deg = atcl::parseWithUnit(raw))
                softLimits_[i] = *deg;
        }
    }
    if (take(atcl::kGetSoftUpEnabled, raw))
        softLimits_[4] = isYes(raw) ? 1 : 0;
    take(atcl::kGetStepsX, stepsX_);
    take(atcl::kGetStepsY, stepsY_);
    take(atcl::kGetDyna, dynaCorr_);
    take(atcl::kGetRefract, refraction_);
    if (take(atcl::kGetPressure, raw))
    {
        if (auto v = atcl::parseWithUnit(raw))
            pressure_ = *v;
    }
    if (take(atcl::kGetTemperature, raw))
    {
        if (auto v = atcl::parseWithUnit(raw))
            temperature_ = *v;
    }
    const char *axial[] = {atcl::kGetParkX, atcl::kGetParkY, atcl::kGetHomeX, atcl::kGetHomeY};
    double *axialDest[] = {&parkAxial_[0], &parkAxial_[1], &homeIndex_[0], &homeIndex_[1]};
    for (int i = 0; i < 4; ++i)
    {
        if (take(axial[i], raw))
        {
            if (auto deg = atcl::parseSexagesimal(raw))
                * axialDest[i] = *deg;
        }
    }
    if (take(atcl::kGetGuideVel, raw))
    {
        if (auto rate = atcl::parseAngularRate(raw))
            guideRate_ = *rate;
    }
    take(atcl::kGetGotoBlocksAg, gotoBlocksAg_);

    const char *vels[] = {atcl::kGetViewVel1, atcl::kGetViewVel2, atcl::kGetViewVel3, atcl::kGetViewVel4};
    for (int i = 0; i < 4; ++i)
        take(vels[i], viewVel_[i]);
    {
        std::string quickKey;
        const bool got = readText(atcl::kGetQuickKey, quickKey);
        if (got && atcl::quickKeyIndex(quickKey.c_str()) >= 0)
        {
            qKey_ = quickKey;
            qKeyUnreadable_ = false;
        }
        else
        {
            qKey_.clear();
            if (got && !quickKey.empty())
            {
                /* The controller answered with a function this driver does not publish.
                   Leave the switch Idle so a later choice still replaces that one slot. */
                qKeyUnreadable_ = false;
                LOGF_WARN("Q Key is '%s', which is not a known function. Nothing is selected.", quickKey.c_str());
            }
            else
            {
                qKeyUnreadable_ = true;
                LOG_ERROR("Q Key was not read.");
            }
        }
    }
    take(atcl::kGetVelMaxX, velMaxX_);
    take(atcl::kGetVelMaxY, velMaxY_);

    std::string siteNo;
    if (take(atcl::kGetUsingSite, siteNo))
    {
        if (auto n = atcl::parseInteger(siteNo))
            siteNumber_ = static_cast<int>(*n);
    }
    if (siteNumber_ < 1 || siteNumber_ > 7)
        siteNumber_ = 1;
    readSiteFields();

    ExecResult clock = exec(atcl::kGetTimeAgg);
    if (clock.ok)
    {
        auto fields = atcl::splitPipe(clock.data);
        if (fields.size() >= 4)
        {
            controllerTimeAgg_ = clock.data;
            controllerUtc_ = fields[1];
            controllerDate_ = fields[3];
        }
    }

    int mountIndex = MOUNT_EQ_FORK;
    if (alignType_.find("Alt") != std::string::npos || mountType_.find("Alt") != std::string::npos)
        mountIndex = MOUNT_ALTAZ;
    else if (avoidance_.find("Full") != std::string::npos)
        mountIndex = MOUNT_EQ_GEM;
    if (mountIndex >= 0 && MountTypeSP.count() > static_cast<size_t>(mountIndex))
    {
        MountTypeSP.reset();
        MountTypeSP[mountIndex].setState(ISS_ON);
        MountTypeSP.apply();
    }

    readGps();
    applySiteLocation();
    readSetup();
    return true;
}

void ATCS::applySiteLocation()
{
    const double elev = haveSiteElev_ ? siteElevMeters_ : 0.0;
    LocationNP[LOCATION_LATITUDE].setValue(siteLat_);
    LocationNP[LOCATION_LONGITUDE].setValue(atcl::toIndiLongitude(siteLonEast_));
    /* SGge is the GPS site elevation above sea level. INDI stores meters.
       The controller has no site-elevation setting, so Scope Location carries this. */
    LocationNP[LOCATION_ELEVATION].setValue(elev);
    if (siteLat_ != 0.0 || siteLonEast_ != 0.0)
    {
        LocationNP.setState(IPS_OK);
        LocationNP.apply();
    }
    updateObserverLocation(siteLat_, atcl::toIndiLongitude(siteLonEast_), elev);
}

namespace
{

std::string formatSetupValue(const atcl::SetupField &field, double value)
{
    char buf[48];
    switch (field.kind)
    {
        case atcl::SetupKind::YesNo:
            return value >= 0.5 ? "Yes" : "No";
        case atcl::SetupKind::Integer:
            std::snprintf(buf, sizeof(buf), "%.0f", value);
            return buf;
        case atcl::SetupKind::Velocity:
            return atcl::formatVelocity(value);
        case atcl::SetupKind::Accel:
            std::snprintf(buf, sizeof(buf), "%.4fdeg/sec2", value / 3600.0);
            return buf;
        case atcl::SetupKind::Number:
        {
            if (std::strcmp(field.setMnem, "PSrt") == 0)
                return atcl::formatRefractionTemperature(value);
            if (std::strcmp(field.setMnem, "PSrp") == 0)
                return atcl::formatRefractionPressure(value);
            /* %.4g keeps four significant digits, so 1234.56 becomes 1235 and 9999.6
               becomes 1e+04. Pointing terms are fixed point at the catalog step. */
            const int decimals = pointingTermDecimals(field);
            if (decimals > 0)
                std::snprintf(buf, sizeof(buf), "%.*f", decimals, value);
            else
                std::snprintf(buf, sizeof(buf), "%.4g", value);
            return buf;
        }
    }
    return {};
}

double parseSetupValue(const atcl::SetupField &field, const std::string &text)
{
    if (field.kind == atcl::SetupKind::YesNo)
    {
        auto flag = atcl::parseFlag(text);
        return flag && *flag ? 1.0 : 0.0;
    }
    if (field.kind == atcl::SetupKind::Velocity || field.kind == atcl::SetupKind::Accel)
    {
        if (auto rate = atcl::parseAngularRate(text))
            return *rate;
    }
    if (field.kind == atcl::SetupKind::Integer)
    {
        if (auto n = atcl::parseInteger(text))
            return static_cast<double>(*n);
    }
    if (auto n = atcl::parseWithUnit(text))
        return *n;
    if (auto n = atcl::parseNumber(text))
        return *n;
    return 0.0;
}

int pointingTermsGroup()
{
    for (int g = 0; g < atcl::kSetupGroupCount; ++g)
    {
        if (std::strcmp(atcl::kSetupGroups[g].property, "ATCS_POINTING_TERMS") == 0)
            return g;
    }
    return -1;
}

} // namespace

void ATCS::readSetup()
{
    for (int i = 0; i < atcl::kSetupFieldCount; ++i)
    {
        std::string text;
        if (!readText(atcl::kSetupFields[i].getMnem, text))
            continue;
        setupValue_[i] = parseSetupValue(atcl::kSetupFields[i], text);
    }
    for (int i = 0; i < atcl::kChoiceCount; ++i)
    {
        std::string text;
        if (readText(atcl::kChoiceFields[i].getMnem, text))
            choiceValue_[i] = text;
    }
}

INDI::PropertyNumber &ATCS::setupProperty(int group)
{
    switch (group)
    {
        case 0:
            return MotorValuesNP;
        case 1:
            return EncoderSetupNP;
        case 2:
            return BacklashNP;
        case 3:
            return GearNP;
        case 4:
            return HardLimitSetupNP;
        case 5:
            return RefractionSetNP;
        default:
            return PointingTermsNP;
    }
}

INDI::PropertySwitch &ATCS::choiceProperty(int index)
{
    switch (index)
    {
        case 0:
            return MotorPolXSP;
        case 1:
            return MotorPolYSP;
        case 2:
            return MotorYValidSP;
        case 3:
            return EncPolXSP;
        default:
            return EncPolYSP;
    }
}

/* Null when a setup or limit write may go out. Otherwise the reason it may not. */
const char *ATCS::setupWriteBlocked(bool needsArm)
{
    if (TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING || homePhase_ != HomePhase::Idle || manualNs_ || manualWe_)
        return "The mount is moving. Wait for it to stop, then set the value again.";
    if (needsArm && SetupArmSP[1].getState() != ISS_ON)
        return "Arm ATCS_SETUP_ARM on the ATCS Setup tab first.";
    return nullptr;
}

bool ATCS::applySetupGroup(int group, const double previous[])
{
    INDI::PropertyNumber &np = setupProperty(group);
    const atcl::SetupGroup &spec = atcl::kSetupGroups[group];
    int sent[64];
    int nsent = 0;
    for (int i = 0; i < spec.count; ++i)
    {
        const int index = spec.begin + i;
        const double now = np[i].getValue();
        if (std::fabs(now - previous[i]) < 0.001)
            continue;
        if (!execOk(atcl::kSetupFields[index].setMnem, formatSetupValue(atcl::kSetupFields[index], now)))
        {
            for (int j = 0; j < nsent; ++j)
            {
                const int back = spec.begin + sent[j];
                execOk(atcl::kSetupFields[back].setMnem, formatSetupValue(atcl::kSetupFields[back], previous[sent[j]]));
            }
            return false;
        }
        sent[nsent++] = i;
    }
    for (int j = 0; j < nsent; ++j)
        setupValue_[spec.begin + sent[j]] = np[sent[j]].getValue();
    return true;
}

bool ATCS::readPointingTerms()
{
    const int group = pointingTermsGroup();
    if (group < 0)
        return false;
    const atcl::SetupGroup &spec = atcl::kSetupGroups[group];
    bool ok = true;
    for (int i = 0; i < spec.count; ++i)
    {
        const int index = spec.begin + i;
        std::string text;
        if (!readText(atcl::kSetupFields[index].getMnem, text))
        {
            LOGF_ERROR("Pointing term %s could not be read back.", atcl::kSetupFields[index].element);
            ok = false;
            continue;
        }
        setupValue_[index] = parseSetupValue(atcl::kSetupFields[index], text);
    }
    return ok;
}

bool ATCS::writePointingTerms(double values[], char *names[], int n)
{
    if (!propsDefined_ || !isConnected())
    {
        LOG_ERROR("Pointing terms were not written. The driver is not connected to the controller.");
        if (propsDefined_)
        {
            PointingTermsNP.setState(IPS_ALERT);
            PointingTermsNP.apply();
        }
        return false;
    }
    if (const char *why = setupWriteBlocked(false))
    {
        PointingTermsNP.setState(IPS_ALERT);
        PointingTermsNP.apply();
        LOGF_ERROR("Pointing terms were not written. %s", why);
        return false;
    }
    const int group = pointingTermsGroup();
    if (group < 0 || n <= 0)
    {
        PointingTermsNP.setState(IPS_ALERT);
        PointingTermsNP.apply();
        LOG_ERROR("Pointing terms were not written. No terms were in the request.");
        return false;
    }
    const atcl::SetupGroup &spec = atcl::kSetupGroups[group];
    for (int i = 0; i < n; ++i)
    {
        if (names[i] == nullptr)
        {
            PointingTermsNP.setState(IPS_ALERT);
            PointingTermsNP.apply();
            LOG_ERROR("Pointing terms were not written. A term name was missing.");
            return false;
        }
        const atcl::SetupField *field = nullptr;
        for (int e = 0; e < spec.count; ++e)
        {
            if (std::strcmp(atcl::kSetupFields[spec.begin + e].element, names[i]) == 0)
            {
                field = &atcl::kSetupFields[spec.begin + e];
                break;
            }
        }
        if (field == nullptr)
        {
            PointingTermsNP.setState(IPS_ALERT);
            PointingTermsNP.apply();
            LOGF_ERROR("Pointing term %s was rejected. ATCS_POINTING_TERMS has no such element. Nothing was sent.",
                       names[i]);
            return false;
        }
        if (!std::isfinite(values[i]) || values[i] < field->minv || values[i] > field->maxv)
        {
            PointingTermsNP.setState(IPS_ALERT);
            PointingTermsNP.apply();
            LOGF_ERROR("Pointing term %s was rejected. It must be from %g to %g. Nothing was sent.",
                       field->element, field->minv, field->maxv);
            return false;
        }
    }

    double previous[64] {};
    for (int i = 0; i < spec.count; ++i)
        previous[i] = PointingTermsNP[i].getValue();
    PointingTermsNP.update(values, names, n);
    if (!applySetupGroup(group, previous))
    {
        for (int i = 0; i < spec.count; ++i)
            PointingTermsNP[i].setValue(previous[i]);
        PointingTermsNP.setState(IPS_ALERT);
        PointingTermsNP.apply();
        LOG_ERROR("A pointing term was rejected. The previous values are restored.");
        return false;
    }
    const bool readBack = readPointingTerms();
    for (int i = 0; i < spec.count; ++i)
        PointingTermsNP[i].setValue(setupValue_[spec.begin + i]);
    PointingTermsNP.setState(readBack ? IPS_OK : IPS_ALERT);
    PointingTermsNP.apply();
    if (!readBack)
        return false;
    LOG_INFO("Pointing terms saved on the controller.");
    return true;
}

void ATCS::publishSetup()
{
    for (int g = 0; g < atcl::kSetupGroupCount; ++g)
    {
        INDI::PropertyNumber &np = setupProperty(g);
        const atcl::SetupGroup &spec = atcl::kSetupGroups[g];
        for (int i = 0; i < spec.count; ++i)
            np[i].setValue(setupValue_[spec.begin + i]);
        np.apply();
    }
    for (int c = 0; c < atcl::kChoiceCount; ++c)
    {
        INDI::PropertySwitch &sp = choiceProperty(c);
        const bool first = choiceValue_[c].empty() || choiceValue_[c] == atcl::kChoiceFields[c].first;
        sp[0].setState(first ? ISS_ON : ISS_OFF);
        sp[1].setState(first ? ISS_OFF : ISS_ON);
        sp.apply();
    }
    /* A full settings file can change KSq1. readStaticConfig() has already stored the reply. */
    showQKey(qKeyState());
}

bool ATCS::readFileSetting(const std::string &getter, std::string &value)
{
    /* The driver holds these two at Precise and Now while it is connected. A file carries what the
       controller had before, which is what disconnect puts back. */
    if (getter == atcl::kGetCoordFormat && !found_.coordFormat.empty())
    {
        value = found_.coordFormat;
        return true;
    }
    if (getter == atcl::kGetEpoch && !found_.epoch.empty())
    {
        value = found_.epoch;
        return true;
    }
    /* Each command to a controller that has gone quiet costs a full reply timeout. */
    return !seeking_ && readText(getter.c_str(), value) && !value.empty();
}

bool ATCS::saveSettingsFile(const std::string &typed, bool pointingOnly)
{
    const std::string path = expandPath(typed);
    if (path.empty() || path[0] != '/')
    {
        LOG_ERROR("Give the full path of the file, starting with / or ~/.");
        return false;
    }
    std::string existing;
    if (readWholeFile(path, existing) && !atcl::looksLikeSettingsFile(existing))
    {
        LOGF_ERROR("%s exists and is not a settings file. It was not overwritten.", path.c_str());
        return false;
    }

    std::vector<atcl::FileLine> lines;
    std::vector<std::string> missing;
    for (const atcl::FileSetting &entry : atcl::kFileSettings)
    {
        if (pointingOnly && !atcl::isPointingSetting(entry.set))
            continue;
        std::string value;
        if (readFileSetting(atcl::fileGetter(entry.set), value))
            lines.push_back({entry.set, value});
        else
            missing.push_back(entry.set);
        if (seeking_ || internal_)
        {
            LOG_ERROR("The controller stopped answering. Nothing was saved.");
            return false;
        }
    }
    if (lines.empty())
    {
        LOG_ERROR("No settings could be read. Nothing was saved.");
        return false;
    }

    atcl::FileHeader header;
    header.model = model_;
    header.firmware = firmware_;
    readText(atcl::kGetDspVersion, header.dsp);
    readText(atcl::kGetSerialNumber, header.serial);
    char when[32];
    const std::time_t now = std::time(nullptr);
    struct tm local {};
    localtime_r(&now, &local);
    std::strftime(when, sizeof(when), "%m/%d/%Y %H:%M:%S", &local);
    header.when = when;

    std::error_code ignored; /* a folder that cannot be made shows up as the write error below */
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ignored);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << atcl::formatSettingsFile(header, lines);
    out.close();
    if (!out)
    {
        LOGF_ERROR("Could not write %s: %s", path.c_str(), std::strerror(errno));
        return false;
    }
    LOGF_INFO("Saved %d %s to %s.", static_cast<int>(lines.size()), pointingOnly ? "pointing parameters" : "settings",
              path.c_str());
    if (!missing.empty())
        LOGF_WARN("The controller did not report these, so they are not in the file: %s", joinNames(missing).c_str());
    return true;
}

bool ATCS::loadSettingsFile(const std::string &typed, bool pointingOnly)
{
    const std::string path = expandPath(typed);
    if (path.empty() || path[0] != '/')
    {
        LOG_ERROR("Give the full path of the file, starting with / or ~/.");
        return false;
    }
    std::string text;
    if (!readWholeFile(path, text))
    {
        LOGF_ERROR("Could not read %s: %s", path.c_str(), std::strerror(errno));
        return false;
    }
    const atcl::ParsedFile file = atcl::parseSettingsFile(text, pointingOnly);
    if (!file.error.empty())
    {
        LOGF_ERROR("%s was not loaded. %s Nothing was sent.", path.c_str(), file.error.c_str());
        return false;
    }

    auto read = [this](const std::string & getter, std::string & value)
    {
        return readFileSetting(getter, value);
    };
    auto write = [this](const std::string & set, const std::string & value)
    {
        /* See readFileSetting. Disconnect sends these two. */
        if (set == atcl::kSetCoordFormat)
        {
            found_.coordFormat = value;
            return atcl::WriteOutcome::Ok;
        }
        if (set == atcl::kSetEpoch)
        {
            found_.epoch = value;
            return atcl::WriteOutcome::Ok;
        }
        const ExecResult result = exec(set.c_str(), value);
        if (verifyPending_ || (!result.ok && result.kind != atcl::ReplyKind::Nack))
            return atcl::WriteOutcome::Stop;
        return result.ok ? atcl::WriteOutcome::Ok : atcl::WriteOutcome::Rejected;
    };
    const atcl::LoadResult result = atcl::applySettings(file.lines, read, write);

    if (!result.stopped)
    {
        if (pointingOnly)
            readSetup();
        else
            readStaticConfig();
        publishSetup();
    }

    const std::string changed = joinNames(result.changed);
    if (result.stopped)
    {
        LOGF_ERROR("Loading %s stopped at %s: %s Settings sent so far: %s", path.c_str(), result.changed.back().c_str(),
                   verifyPending_ ? "the controller asks for confirmation. Answer it on the ATCS tab, then load the file again."
                   : "the controller did not answer.",
                   changed.c_str());
        return false;
    }
    if (!result.ok)
    {
        LOGF_ERROR("%s was not loaded. The controller refused: %s. The settings sent before that were put back.",
                   path.c_str(), joinNames(result.rejected).c_str());
        return false;
    }
    if (result.changed.empty())
        LOGF_INFO("%s matches the controller. Nothing was sent.", path.c_str());
    else
    {
        LOGF_INFO("Loaded %s. Changed %d: %s", path.c_str(), static_cast<int>(result.changed.size()), changed.c_str());
        if (!pointingOnly)
            LOG_WARN("Disconnect and connect again so every tab shows the loaded settings.");
    }
    /* PSrt/PSrp in the file replace the station sample, but Auto still owns refraction.
       Forget the last push and send the station values now, without waiting for a 0.5 C
       or 1 hPa change. */
    if (refractionFromWeather())
    {
        resetWeatherTracking();
        pushWeather();
    }
    return true;
}

bool ATCS::readGps()
{
    if (gpsProbed_ && !gpsSupported_)
        return false;
    std::string timeOn;
    if (!readText(atcl::kGetGpsTimeEnabled, timeOn))
    {
        if (!gpsProbed_)
            LOG_INFO("Controller has no GPS status (TGgt). Firmware before 4.00.103 does not report it.");
        gpsProbed_ = true;
        gpsSupported_ = false;
        return false;
    }
    gpsProbed_ = true;
    gpsSupported_ = true;
    gpsTimeOn_ = isYes(timeOn);
    std::string text;
    if (readText(atcl::kGetGpsPositionEnabled, text))
        gpsPositionOn_ = isYes(text);
    if (readText(atcl::kGetGpsTimeValid, text))
        gpsTimeValid_ = isYes(text);
    if (readText(atcl::kGetGpsPositionValid, text))
        gpsPositionValid_ = isYes(text);
    /* With GPS position off the controller reports 0 m for height and must not
       replace the latitude, longitude, or elevation already in use. */
    if (!gpsPositionOn_)
        return true;
    if (readText(atcl::kGetGpsLatitude, text))
        gpsLat_ = text;
    if (readText(atcl::kGetGpsLongitude, text))
        gpsLon_ = text;
    if (readText(atcl::kGetGpsElevation, text))
    {
        gpsElev_ = text;
        if (auto meters = atcl::parseElevationMeters(text))
        {
            const bool changed = !haveSiteElev_ || std::fabs(siteElevMeters_ - *meters) > 0.05;
            haveSiteElev_ = true;
            siteElevMeters_ = *meters;
            if (changed && propsDefined_)
                applySiteLocation();
        }
    }
    return true;
}

void ATCS::publishGps()
{
    if (!propsDefined_)
        return;
    atcl::GpsStatusInput in;
    in.commandsAvailable = gpsSupported_;
    in.timeEnabled = gpsTimeOn_;
    in.positionEnabled = gpsPositionOn_;
    in.timeValid = gpsTimeValid_;
    in.positionValid = gpsPositionValid_;
    const atcl::GpsStatus status = atcl::maestroGpsStatus(in);
    GpsTP[0].setText(status.text.c_str());
    if (!gpsSupported_)
    {
        GpsTP[1].setText("");
        GpsTP[2].setText("");
        GpsTP[3].setText("");
        GpsTP[4].setText("");
        GpsTP[5].setText("");
    }
    else
    {
        GpsTP[1].setText(gpsTimeOn_ ? "GPS" : "clock chip");
        GpsTP[2].setText(gpsPositionOn_ ? "GPS" : "saved site");
        GpsTP[3].setText(gpsLat_.c_str());
        GpsTP[4].setText(gpsLon_.c_str());
        GpsTP[5].setText(gpsElev_.c_str());
    }
    IPState lamp = IPS_IDLE;
    if (status.lamp == atcl::GpsLamp::Ok)
        lamp = IPS_OK;
    else if (status.lamp == atcl::GpsLamp::Busy)
        lamp = IPS_BUSY;
    GpsTP.setState(lamp);
    GpsTP.apply();
    if (gpsSupported_)
    {
        showGpsSwitch(GpsTimeSP, gpsTimeOn_);
        showGpsSwitch(GpsPositionSP, gpsPositionOn_);
    }
}

void ATCS::showGpsSwitch(INDI::PropertySwitch &sp, bool enabled)
{
    if (sp.count() < 2)
        return;
    sp.reset();
    sp[enabled ? 0 : 1].setState(ISS_ON);
    sp.setState(IPS_OK);
    sp.apply();
}

void ATCS::warnIfConfigLooksWrong()
{
    if (!avoidance_.empty() && avoidance_ != "Lower")
        LOGF_WARN("Meridian avoidance is '%s'. This fork is expected to use Lower. The driver will not change it.",
                  avoidance_.c_str());
    if (!alignType_.empty() && alignType_.find("Polar") == std::string::npos && alignType_.find("Alt") == std::string::npos)
        LOGF_WARN("Alignment type is '%s'. Polar and AltAz are the types this driver sets.", alignType_.c_str());
    if (isYes(encX_) || isYes(encY_))
        LOG_WARN("An axis encoder is enabled. This mount is expected to run with encoders off.");
    if (parkMark_ != "Yes")
        LOG_WARN("Park position is not marked. Park is disabled until Mark Park is used at the telescope.");
    if (homeDiscovered_ != "Yes")
        LOG_WARN("Home indexes have not been discovered. Find Home is disabled.");
    if (alignState_ == "NotAligned")
        LOG_WARN("ATCS is not aligned. GoTo is refused and manual motion is capped at view rates 1-2. Soft limits are disabled until alignment. Use the Main Control align buttons, or sync on a known star.");
    if (!startPosition_.empty() && atcl::matchStartPosition(startPosition_) == nullptr)
        LOGF_WARN("Controller starting position '%s' is not in the NonFull name table. The command reference does not list the legal names (SkyWalker manual). The switch was left off.",
                  startPosition_.c_str());

    if (!stepsX_.empty() || !stepsY_.empty())
    {
        long long stepsXCount = 0;
        long long stepsYCount = 0;
        const bool xOk = atcl::isWholeSteps(atcl::parseNumber(stepsX_).value_or(0), stepsXCount) && stepsXCount > 0;
        const bool yOk = atcl::isWholeSteps(atcl::parseNumber(stepsY_).value_or(0), stepsYCount) && stepsYCount > 0;
        if (xOk && yOk)
            LOGF_INFO("%s", atcl::formatMotorStepsLog(stepsXCount, stepsYCount).c_str());
        else
            LOGF_INFO("Motor steps/rev X=%s Y=%s.", stepsX_.c_str(), stepsY_.c_str());
    }

    /* TGta's date is the standard (local) date. Its UTC field is only a time of day. */
    if (!controllerTimeAgg_.empty())
    {
        const auto controller = atcl::utcFromTimeAggregate(controllerTimeAgg_, dateFormat_, siteTzHours_);
        if (!controller)
            return;
        const double delta = std::fabs(difftime(time(nullptr), *controller));
        if (delta > 2.0)
            LOGF_WARN("Controller UTC differs from this computer by %.1f s. Time policy is read-only unless ATCS_TIME_POLICY is Push.",
                      delta);
    }
}

bool ATCS::Handshake()
{
    if (tcpConnection != nullptr && getActiveConnection() == tcpConnection)
        return handshakeTcp();

    /* A reconnect must send the current weather again. The previous controller
       may not hold what this driver last wrote. The Q key is read again below;
       do not keep the previous controller's assignment. */
    resetWeatherTracking();
    weatherObs_ = {};
    resetQuickKey();
    link_.reset();
    transport_ = std::make_unique<atcl::FdTransport>(PortFD);
    session_ = std::make_unique<atcl::ATCLSession>(*transport_);
    session_->setAsyncHandler([this](const atcl::AsyncMessage & message)
    {
        onAsync(message);
    });
    internal_ = false;
    loggedInternal_ = false;
    seeking_ = false;
    timeouts_ = 0;
    found_ = {};
    /* The controller only talks at 115200, so do not trust a saved or mistyped baud setting. */
    termios tio {};
    if (tcgetattr(PortFD, &tio) == 0 && (cfgetispeed(&tio) != B115200 || cfgetospeed(&tio) != B115200))
    {
        LOG_WARN("The baud rate is fixed at 115200. Ignoring the selected rate.");
        cfsetispeed(&tio, B115200);
        cfsetospeed(&tio, B115200);
        tcsetattr(PortFD, TCSANOW, &tio);
    }
    /* Maestro holds RTS low and DTR high. Linux raises both on open. A pty has no modem lines, so ignore a failure. */
    int rts = TIOCM_RTS;
    ioctl(PortFD, TIOCMBIC, &rts);
    if (!establish(5))
    {
        session_.reset();
        transport_.reset();
        return false;
    }
    return true;
}

bool ATCS::handshakeTcp()
{
    /* Drop the previous link before replacing the transport it references.
       No termios, RTS, enter byte, packet-sequence enable, or SSCN on this path.
       Same weather-state and Q-key reset as the serial handshake. readStaticConfig()
       reads KGq1 again before the switch is published. */
    resetWeatherTracking();
    weatherObs_ = {};
    resetQuickKey();
    link_.reset();
    session_.reset();
    internal_ = false;
    loggedInternal_ = false;
    seeking_ = false;
    timeouts_ = 0;
    transport_ = std::make_unique<atcl::FdTransport>(PortFD);
    link_ = std::make_unique<atcl::ATCPLink>(*transport_, netPasscode_);
    keepalive_ = useBgup_ ? "BGup" : "HGfv";
    lastCommand_ = std::chrono::steady_clock::now();
    const ExecResult fw = exec(atcl::kGetFirmware);
    if (!fw.ok)
    {
        link_.reset();
        transport_.reset();
        return false;
    }
    firmware_ = fw.data;
    if (firmware_ == "0.00.000")
    {
        LOG_ERROR("ATCS firmware is unprogrammed (0.00.000). Use Maestro or SW_Firmup. Refusing to connect.");
        link_.reset();
        transport_.reset();
        return false;
    }

    /* Same post-firmware tail as establish(), without enterATCL, QEps, QDps, QSau, or QEcn.
       ATCPLink does not demux async packets. Packet sequence stays off. */
    ExecResult model = exec(atcl::kGetModel);
    if (model.ok)
        model_ = model.data;
    LOGF_INFO("Connected to %s firmware %s.", model_.empty() ? "ATCS" : model_.c_str(), firmware_.c_str());

    if (!found_.valid)
    {
        found_.valid = true;
        found_.packetSeq = false;
        readText(atcl::kGetCoordFormat, found_.coordFormat);
        readText(atcl::kGetEpoch, found_.epoch);
        readText(atcl::kGetCmdTimeout, found_.cmdTimeout);
    }

    if (!execOk(atcl::kSetCmdTimeout, "Yes"))
        LOG_WARN("Could not enable the controller command timeout.");
    if (!execOk(atcl::kSetCoordFormat, "Precise"))
        LOG_WARN("Could not set Precise coordinate format.");
    if (!execOk(atcl::kSetEpoch, "Now"))
        LOG_WARN("Could not set Epoch of Entry to Now.");

    readStaticConfig();

    /* Connect() arms the first poll from this period after Handshake returns.
       The 1000 ms default would sit on the controller's 1 second idle drop. */
    setCurrentPollingPeriod(500);
    LOGF_INFO("ATCP connected. Idle keepalive is %s.", keepalive_.c_str());
    return true;
}

void ATCS::shutdownLink()
{
    /* A failed ATCP keepalive already knows the socket is dead. Sending the
       disconnect commands would each wait out the 1 s reply timeout. */
    if (linkDown_)
    {
        manualNs_ = false;
        manualWe_ = false;
        found_.valid = false;
        return;
    }
    if ((!session_ && !link_) || internal_)
        return;
    execOk(atcl::kKillLeftRight);
    execOk(atcl::kKillUpDown);
    if (stopOnDisconnect_)
    {
        execOk(atcl::kKillAuto);
        LOG_INFO("Disconnect: stopped automatic motion. Tracking is unchanged.");
    }
    else
        LOG_INFO("Disconnect: left tracking and any GoTo running. ATCS enforces its own soft limits.");
    if (session_)
        execOk(atcl::kDisableSscn);
    /* Same coord format, epoch, and command timeout put-back as USB. On TCP this
       still goes out over link_, before Disconnect() destroys it. Packet sequence
       stays a serial-only restore. */
    restoreFoundSettings();
    manualNs_ = false;
    manualWe_ = false;
}

void ATCS::restoreFoundSettings()
{
    /* Only what establish() changed, and only where the original value was read. */
    if (!found_.valid)
        return;
    if (!found_.coordFormat.empty() && found_.coordFormat != "Precise")
        execOk(atcl::kSetCoordFormat, found_.coordFormat);
    if (!found_.epoch.empty() && found_.epoch != "Now")
        execOk(atcl::kSetEpoch, found_.epoch);
    if (atcl::iequals(found_.cmdTimeout, "No"))
        execOk(atcl::kSetCmdTimeout, "No");
    /* Last, because every later command would need no echo character. */
    if (!found_.packetSeq && session_ && execOk(atcl::kDisablePacketSeq))
        session_->setPacketSeq(false);
    found_.valid = false;
}

void ATCS::useControllerAddressForTcp()
{
    if (tcpConnection == nullptr)
        return;
    const char *raw = NetAddressTP[0].getText();
    const std::string address = atcl::trim(raw != nullptr ? raw : "");
    if (!isDottedQuad(address) || address == "0.0.0.0")
        return;
    const char *current = tcpConnection->host();
    const std::string host = current != nullptr ? current : "";
    const uint32_t currentPort = tcpConnection->port();
    const uint32_t port = currentPort == 0 ? atcl::kAtcpPort : currentPort;
    if (host == address && currentPort == port)
        return;
    char hostBuf[64];
    char portBuf[16];
    std::snprintf(hostBuf, sizeof(hostBuf), "%s", address.c_str());
    std::snprintf(portBuf, sizeof(portBuf), "%u", port);
    char *texts[] = {hostBuf, portBuf};
    char nameAddress[] = "ADDRESS";
    char namePort[] = "PORT";
    char *names[] = {nameAddress, namePort};
    tcpConnection->ISNewText(getDeviceName(), "DEVICE_ADDRESS", texts, names, 2);
    if (host != address)
        LOGF_INFO("Network connection address is %s, from IPv4 Address.", hostBuf);
}

bool ATCS::Connect()
{
    if (tcpConnection != nullptr && getActiveConnection() == tcpConnection)
    {
        useControllerAddressForTcp();
        const char *host = tcpConnection->host();
        if (host == nullptr || host[0] == '\0' || std::strcmp(host, "0.0.0.0") == 0)
        {
            LOG_ERROR("Set IPv4 Address to the controller's address. The network connection uses that address.");
            return false;
        }
        if (netPasscode_ == 0 || netPasscode_ == atcl::kAtcpFactoryPasscode)
        {
            LOG_ERROR("Set ATCS_NET_PASSCODE to a value other than 0xFFFF0000 before connecting over TCP.");
            return false;
        }
    }
    /* INDI's Auto Search opens every serial port on the machine and runs our handshake on it,
       which sends ATCL to unrelated devices. Only ever talk to the port the user chose. */
    auto search = getSwitch("DEVICE_AUTO_SEARCH");
    if (search.isValid() && search[INDI_ENABLED].getState() == ISS_ON)
    {
        search.reset();
        search[INDI_DISABLED].setState(ISS_ON);
        search.setState(IPS_OK);
        search.apply();
        LOG_INFO("Auto Search is turned off for this driver. Set the controller's port in the Connection tab.");
    }
    return INDI::Telescope::Connect();
}

bool ATCS::Disconnect()
{
    stepsStaged_[0] = false;
    stepsStaged_[1] = false;
    stepsStageAlert_ = false;
    publishStagedNote();
    shutdownLink();
    link_.reset();
    session_.reset();
    transport_.reset();
    seeking_ = false;
    homePhase_ = HomePhase::Idle;
    const bool closed = INDI::Telescope::Disconnect();
    linkDown_ = false;
    return closed;
}

bool ATCS::recoverLink()
{
    if (!session_)
        return false;
    if (!establish(1))
        return false;
    execOk(atcl::kKillLeftRight);
    execOk(atcl::kKillUpDown);
    seeking_ = false;
    timeouts_ = 0;
    LOG_INFO("ATCS link restored. Persistent motion was stopped.");
    setLinkMessage("Link restored", IPS_OK);
    return true;
}

bool ATCS::pollFast()
{
    ExecResult coord = exec(atcl::kGetAgg3);
    if (coord.ok)
    {
        if (auto sky = atcl::parseCoordinateAggregate3(coord.data))
        {
            haveSky_ = sky->raHours && sky->decDeg;
            if (haveSky_)
            {
                ra_ = *sky->raHours;
                dec_ = *sky->decDeg;
            }
            if (sky->haHours)
                ha_ = *sky->haHours;
            haveHoriz_ = sky->azDeg && sky->altDeg;
            if (haveHoriz_)
            {
                az_ = *sky->azDeg;
                alt_ = *sky->altDeg;
            }
            if (sky->percent)
                gotoProgress_ = *sky->percent;
        }
    }

    ExecResult model = exec(atcl::kGetPmodelAgg);
    if (model.ok)
    {
        auto fields = atcl::splitPipe(model.data);
        if (!fields.empty())
            moveMode_ = fields[0];
        if (moveMode_.rfind("Track/", 0) == 0)
            trackRate_ = moveMode_.substr(6);
    }
    return !seeking_ && !internal_;
}

bool ATCS::pollMotion()
{
    ExecResult agg = exec(atcl::kGetAgg2);
    if (!agg.ok)
        return false;
    auto fields = atcl::splitPipe(agg.data);
    if (fields.size() < 2)
        return false;
    if (auto flag = atcl::parseFlag(fields[0]))
        autoMove_ = *flag;
    orientation_ = fields[1];
    if (fields.size() >= 4)
    {
        auto x = atcl::parseSexagesimal(fields[2]);
        auto y = atcl::parseSexagesimal(fields[3]);
        if (x && y)
        {
            axialX_ = *x;
            axialY_ = *y;
            haveAxial_ = true;
        }
    }
    if (fields.size() >= 6)
    {
        auto vx = atcl::parseAngularRate(fields[4]);
        auto vy = atcl::parseAngularRate(fields[5]);
        if (vx && vy)
        {
            velX_ = *vx;
            velY_ = *vy;
            haveVel_ = true;
        }
    }
    return true;
}

bool ATCS::pollHealth()
{
    ExecResult hw = exec(atcl::kGetHw1);
    if (hw.ok)
    {
        auto fields = atcl::splitPipe(hw.data);
        if (fields.size() >= 5)
        {
            if (propsDefined_)
            {
                PowerTP[0].setText((fields[0] + " " + fields[1]).c_str());
                PowerTP.apply();
                AgTP[0].setText(fields[2].c_str());
                AgTP.apply();
            }
            fault_ = fields[3];
            softViolation_ = fields[4];
        }
    }
    if ((pollCount_ % 6) == 0)
    {
        ExecResult hw2 = exec(atcl::kGetHw2);
        if (hw2.ok && propsDefined_)
        {
            auto fields = atcl::splitPipe(hw2.data);
            const int map[] = {LIM_AX_E, LIM_AX_W, LIM_AX_U, LIM_AX_D};
            for (int i = 0; i < 4 && i < static_cast<int>(fields.size()); ++i)
                LimitsLP[map[i]].setState(isYes(fields[i]) ? IPS_ALERT : IPS_OK);
        }
    }
    return true;
}

void ATCS::pollStatic()
{
    const char *commands[] = {atcl::kGetAtPark,     atcl::kGetAtHome,         atcl::kGetAlignState,
                              atcl::kGetCalBlocking, atcl::kGetTrackRate,     atcl::kGetHomeDiscovered,
                              atcl::kGetHomeError,  atcl::kGetVerifyActive,   atcl::kGetSoftViolation,
                              atcl::kGetPec,        atcl::kGetLedBrightness,  atcl::kGetNumCommands,
                              atcl::kGetNumExtraneous,
                              atcl::kGetNumOverlapped, atcl::kGetNumOverflows, atcl::kGetNumOverrun,
                              atcl::kGetNumFraming, atcl::kGetNumTimeouts
                             };
    const int n = static_cast<int>(sizeof(commands) / sizeof(commands[0]));
    const char *mnem = commands[staticCursor_ % n];
    ++staticCursor_;
    ExecResult result = exec(mnem);
    if (!result.ok)
        return;
    if (std::strcmp(mnem, atcl::kGetAtPark) == 0)
        atPark_ = isYes(result.data);
    else if (std::strcmp(mnem, atcl::kGetAtHome) == 0)
        atHome_ = isYes(result.data) ? "Yes" : "No";
    else if (std::strcmp(mnem, atcl::kGetAlignState) == 0)
        alignState_ = result.data;
    else if (std::strcmp(mnem, atcl::kGetCalBlocking) == 0)
        calBlocking_ = isYes(result.data) ? "Yes" : "No";
    else if (std::strcmp(mnem, atcl::kGetTrackRate) == 0)
        trackRate_ = result.data;
    else if (std::strcmp(mnem, atcl::kGetHomeDiscovered) == 0)
        homeDiscovered_ = isYes(result.data) ? "Yes" : "No";
    else if (std::strcmp(mnem, atcl::kGetHomeError) == 0)
        homeError_ = isYes(result.data) ? "Yes" : "No";
    else if (std::strcmp(mnem, atcl::kGetVerifyActive) == 0 && isYes(result.data))
        verifyPending_ = true;
    else if (std::strcmp(mnem, atcl::kGetSoftViolation) == 0)
        softViolation_ = result.data;
    else if (std::strcmp(mnem, atcl::kGetPec) == 0)
        pecEnabled_ = isYes(result.data) ? "Yes" : "No";
    else if (std::strcmp(mnem, atcl::kGetLedBrightness) == 0)
    {
        if (auto n = atcl::parseInteger(result.data))
        {
            ledBrightness_ = static_cast<int>(*n);
            if (propsDefined_)
            {
                LedNP[0].setValue(ledBrightness_);
                LedNP.setState(IPS_OK);
                LedNP.apply();
            }
        }
    }
    else if (propsDefined_)
    {
        const char *order[] = {atcl::kGetNumCommands, atcl::kGetNumExtraneous, atcl::kGetNumOverlapped,
                               atcl::kGetNumOverflows, atcl::kGetNumOverrun,    atcl::kGetNumFraming,
                               atcl::kGetNumTimeouts
                              };
        for (int i = 0; i < 7; ++i)
        {
            if (std::strcmp(mnem, order[i]) == 0)
            {
                if (auto n = atcl::parseNumber(result.data))
                {
                    CommsNP[i].setValue(*n);
                    CommsNP.apply();
                }
            }
        }
    }
}

void ATCS::syncTrackState()
{
    if (TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING || homePhase_ != HomePhase::Idle || atPark_)
        return;
    if (trackRate_ == "Drift" && TrackState == SCOPE_TRACKING)
        TrackState = SCOPE_IDLE;
    else if (trackRate_ != "Drift" && !trackRate_.empty() && TrackState == SCOPE_IDLE)
        TrackState = SCOPE_TRACKING;
    if (trackRate_ != "Drift")
        rememberTrackMode(trackRate_);
}

void ATCS::publishCoordinates()
{
    /* Track rate decides Idle versus Tracking. That has to happen before
       NewRaDec, which reads TrackState. */
    syncTrackState();
    /* 0/0 from an unaligned controller is not a sky position. An aligned
       position is published every poll. NewRaDec stores RA hours and Dec
       degrees, then forces Idle when the mount is not tracking. A live
       position is Ok, or Busy while slewing or parking. */
    if (haveSky_ && !seeking_ && alignState_ != "NotAligned")
    {
        NewRaDec(ra_, dec_);
        const bool slewing = TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING;
        const bool busy = atcl::equatorialPublishState(slewing) == atcl::EquatorialPublish::Busy;
        EqNP.setState(busy ? IPS_BUSY : IPS_OK);
        EqNP.apply();
    }
    if (!propsDefined_)
        return;
    /* Azimuth 0 with a real altitude is the north horizon, a few degrees from
       the pole at this latitude. Publish horizontal only when both axes parsed. */
    if (haveHoriz_)
    {
        HorizontalNP[0].setValue(alt_);
        HorizontalNP[1].setValue(az_);
        HorizontalNP.setState(IPS_OK);
        HorizontalNP.apply();
    }
    GotoProgressNP[0].setValue(gotoProgress_);
    GotoProgressNP.apply();
    if (haveAxial_)
    {
        AxialNP[0].setValue(axialX_);
        AxialNP[1].setValue(axialY_);
        AxialNP[2].setValue(velX_);
        AxialNP[3].setValue(velY_);
        AxialNP.apply();
    }
}

void ATCS::publishPecTrained()
{
    if (PecTrainedTP.count() < 1)
        return;
    const char *text = "-";
    IPState state = IPS_IDLE;
    if (isYes(pecTrained_))
    {
        text = "Trained";
        state = IPS_OK;
    }
    else if (atcl::iequals(pecTrained_, "No"))
        text = "Not trained";
    PecTrainedTP[0].setText(text);
    PecTrainedTP.setState(state);
    if (propsDefined_)
        PecTrainedTP.apply();
}

void ATCS::publishStatus()
{
    if (!propsDefined_)
        return;

    ControllerTP[0].setText((model_ + " " + firmware_).c_str());
    ControllerTP.apply();
    MessageTP[0].setText(lastMessage_.c_str());
    MessageTP.apply();
    MoveModeTP[0].setText(moveMode_.c_str());
    MoveModeTP.apply();
    OrientationTP[0].setText(orientation_.c_str());
    OrientationTP.apply();
    AlignStateTP[0].setText(alignState_.c_str());
    AlignStateTP.setState(alignState_ == "NotAligned" ? IPS_BUSY : IPS_OK);
    AlignStateTP.apply();

    FaultTP[0].setText(fault_.c_str());
    const bool faulted = !fault_.empty() && fault_ != "None";
    FaultTP.setState(faulted ? IPS_ALERT : IPS_OK);
    FaultTP.apply();

    SoftLimitTP[0].setText(softViolation_.c_str());
    SoftLimitTP.setState(softViolation_.empty() || softViolation_ == "None" ? IPS_OK : IPS_BUSY);
    SoftLimitTP.apply();

    auto setLim = [this](int index, bool active, IPState activeState)
    {
        LimitsLP[index].setState(active ? activeState : IPS_OK);
    };
    setLim(LIM_DOWN, softViolation_.find("Down") != std::string::npos, IPS_ALERT);
    setLim(LIM_UP, softViolation_.find("Up") != std::string::npos, IPS_ALERT);
    setLim(LIM_EW, softViolation_.find("East/West") != std::string::npos, IPS_ALERT);
    setLim(LIM_MERIDIAN, softViolation_.find("Meridian") != std::string::npos, IPS_BUSY);
    setLim(LIM_HARD_RA, fault_.find("HardLimitRA") != std::string::npos, IPS_ALERT);
    setLim(LIM_HARD_DEC, fault_.find("HardLimitDec") != std::string::npos, IPS_ALERT);
    LimitsLP.setState(faulted ? IPS_ALERT : IPS_OK);
    LimitsLP.apply();

    if (auto seconds = atcl::parseMeridianSeconds(softViolation_))
    {
        TimeToLimitNP[0].setValue(*seconds);
        TimeToLimitNP.setState(IPS_BUSY);
    }
    else
    {
        TimeToLimitNP[0].setValue(0);
        TimeToLimitNP.setState(IPS_IDLE);
    }
    TimeToLimitNP.apply();

    AvoidanceSP.reset();
    bool avoidanceKnown = false;
    for (size_t i = 0; i < AvoidanceSP.count(); ++i)
    {
        if (avoidance_ == AvoidanceSP[i].getName())
        {
            AvoidanceSP[i].setState(ISS_ON);
            avoidanceKnown = true;
        }
    }
    AvoidanceSP.setState(avoidanceKnown ? IPS_OK : IPS_BUSY);
    AvoidanceSP.apply();

    char mount[160];
    std::snprintf(mount, sizeof(mount), "%s / %s, encoders X=%s Y=%s",
                  alignType_.empty() ? "?" : alignType_.c_str(), mountType_.empty() ? "?" : mountType_.c_str(),
                  encX_.c_str(), encY_.c_str());
    MountInfoTP[0].setText(mount);
    MountInfoTP.apply();

    char view[160];
    std::snprintf(view, sizeof(view), "%s, mirror %s, invert %s, slew %s", viewMode_.c_str(), viewMirror_.c_str(),
                  viewInvert_.c_str(), slewHardware_.c_str());
    ViewTP[0].setText(view);
    ViewTP.apply();

    char home[160];
    std::snprintf(home, sizeof(home), "discovered %s, at home %s, error %s", homeDiscovered_.c_str(), atHome_.c_str(),
                  homeError_.c_str());
    HomeTP[0].setText(home);
    HomeTP.apply();
    HomeTimeoutNP[0].setValue(homeTimeoutSec_);
    HomeTimeoutNP.setState(IPS_OK);
    HomeTimeoutNP.apply();

    publishPecTrained();
    if (isYes(pecEnabled_) != (getPECState() == PEC_ON))
        setPECState(isYes(pecEnabled_) ? PEC_ON : PEC_OFF);

    char site[200];
    if (haveSiteElev_ && gpsPositionOn_)
        std::snprintf(site, sizeof(site),
                      "Site %d %s  lat %.4f  lon(E) %.4f  tz %+.2f h. Elevation %.1f m above sea level, from GPS.",
                      siteNumber_, siteName_.c_str(), siteLat_, siteLonEast_, siteTzHours_, siteElevMeters_);
    else if (haveSiteElev_)
        std::snprintf(site, sizeof(site),
                      "Site %d %s  lat %.4f  lon(E) %.4f  tz %+.2f h. Elevation %.1f m above sea level.",
                      siteNumber_, siteName_.c_str(), siteLat_, siteLonEast_, siteTzHours_, siteElevMeters_);
    else
        std::snprintf(site, sizeof(site),
                      "Site %d %s  lat %.4f  lon(E) %.4f  tz %+.2f h. No elevation set.",
                      siteNumber_, siteName_.c_str(), siteLat_, siteLonEast_, siteTzHours_);
    SiteTP[0].setText(site);
    SiteTP.apply();

    char clk[160];
    std::snprintf(clk, sizeof(clk), "UTC %s  date %s  format %s %s", controllerUtc_.c_str(), controllerDate_.c_str(),
                  timeFormat_.c_str(), dateFormat_.c_str());
    TimeStatusTP[0].setText(clk);
    TimeStatusTP.apply();
    publishGps();

    showVerifyPrompt();

    publishUnalignedCoords();
}

void ATCS::rememberTrackMode(const std::string &rate)
{
    trackRate_ = rate;
    const int index = trackIndexForName(rate);
    if (index < 0 || !TrackModeSP.isValid() || index >= static_cast<int>(TrackModeSP.count()))
        return;
    if (TrackModeSP[index].getState() == ISS_ON)
        return;
    TrackModeSP.reset();
    TrackModeSP[index].setState(ISS_ON);
    TrackModeSP.setState(IPS_OK);
    TrackModeSP.apply();
}

void ATCS::finishSlewIfDone()
{
    if (TrackState != SCOPE_SLEWING || homePhase_ != HomePhase::Idle)
        return;
    const auto elapsed = std::chrono::steady_clock::now() - motionSince_;
    if (elapsed < std::chrono::milliseconds(1500))
        return;
    const bool still = autoMove_ || moveMode_ == "GoTo" || moveMode_ == "Decel" || moveMode_ == "Slew" ||
                       moveMode_ == "TMove" || moveMode_ == "Anchor";
    if (still)
        return;
    if (slewOnly_)
    {
        execOk(atcl::kSetTrackRate, "Drift");
        trackRate_ = "Drift";
        TrackState = SCOPE_IDLE;
        LOG_INFO("Slew complete. Tracking left at Drift.");
    }
    else
    {
        if (trackRate_ != "Custom")
            rememberTrackMode("Sidereal");
        TrackState = SCOPE_TRACKING;
        LOG_INFO("GoTo complete.");
    }
    slewOnly_ = false;
    gotoHint_ = false;
}

void ATCS::finishParkIfDone()
{
    if (TrackState != SCOPE_PARKING)
        return;
    if (atPark_)
    {
        trackRate_ = "Drift";
        SetParked(true);
        LOG_INFO("Park complete.");
        return;
    }
    const auto elapsed = std::chrono::steady_clock::now() - parkSince_;
    if (elapsed > std::chrono::duration<double>(atcl::kParkSlewAllowanceSec))
    {
        LOG_ERROR("Park timed out. Aborting.");
        Abort();
        ParkSP.setState(IPS_ALERT);
        ParkSP.apply();
    }
}

void ATCS::failHome(const char *why)
{
    LOGF_ERROR("%s", why);
    execOk(atcl::kKillAuto);
    homePhase_ = HomePhase::Idle;
    sawHomeAnchor_ = false;
    homeClockArmed_ = false;
    /* Left at slewing, the next poll would report this as a finished GoTo and start tracking. */
    TrackState = RememberTrackState;
    if (propsDefined_)
    {
        HomeSP.reset();
        HomeSP.setState(IPS_ALERT);
        HomeSP.apply();
    }
    homeAlignAfterSeek_ = false;
    finishAlignmentAction(false);
}

void ATCS::completeHomeSeek()
{
    homePhase_ = HomePhase::Idle;
    sawHomeAnchor_ = false;
    homeClockArmed_ = false;
    homeAlignAfterSeek_ = false;
    if (!refreshAlignState())
        LOG_WARN("Home seek finished, but the alignment state (AGas) could not be read.");
    /* HomeSeek moves the mount, so a park position is no longer where it is. */
    if (isParked())
    {
        atPark_ = false;
        SetParked(false);
    }
    trackRate_ = "Drift";
    TrackState = SCOPE_IDLE;
    if (propsDefined_)
    {
        HomeSP.reset();
        HomeSP.setState(IPS_OK);
        HomeSP.apply();
    }
    LOG_INFO("Home seek finished. The mount is at the home index. Align-from-home was not sent.");
    if (alignState_ == "NotAligned")
        publishUnalignedCoords(true);
}

void ATCS::completeHomeAlign()
{
    homePhase_ = HomePhase::Aligning;
    if (!execOk(atcl::kAlignFromHome))
    {
        failHome("Align from home was rejected.");
        return;
    }
    bool stateOk = true;
    if (!refreshAlignState())
        LOG_WARN("Align from home was accepted, but the alignment state (AGas) could not be read.");
    else if (alignState_ != "Complete")
    {
        LOGF_WARN("Align from home left the alignment state at %s.", alignState_.c_str());
        stateOk = false;
    }
    execOk(atcl::kSetTrackRate, "Sidereal");
    rememberTrackMode("Sidereal");
    if (isParked())
    {
        atPark_ = false;
        SetParked(false);
    }
    TrackState = SCOPE_TRACKING;
    homePhase_ = HomePhase::Idle;
    sawHomeAnchor_ = false;
    homeClockArmed_ = false;
    homeAlignAfterSeek_ = false;
    if (propsDefined_)
    {
        HomeSP.reset();
        HomeSP.setState(stateOk ? IPS_OK : IPS_ALERT);
        HomeSP.apply();
    }
    finishAlignmentAction(stateOk);
    LOG_INFO("Home seek and align-from-home finished. Sidereal tracking is on.");
    if (alignState_ == "NotAligned")
        publishUnalignedCoords();
}

void ATCS::finishAlignmentAction(bool ok)
{
    if (!propsDefined_ || !AlignActionsSP.isValid() || AlignActionsSP.getState() != IPS_BUSY)
        return;
    AlignActionsSP.reset();
    AlignActionsSP.setState(ok ? IPS_OK : IPS_ALERT);
    AlignActionsSP.apply();
}

void ATCS::finishHomeIfDone()
{
    if (homePhase_ == HomePhase::Idle)
        return;
    if (isYes(homeError_))
    {
        failHome("Home seek failed.");
        return;
    }
    if (homePhase_ == HomePhase::Seeking && atHome_ == "Yes" && !autoMove_)
    {
        if (homeAlignAfterSeek_)
            completeHomeAlign();
        else
            completeHomeSeek();
        return;
    }
    atcl::HomeSeekClock clock {sawHomeAnchor_, homeClockArmed_};
    const double sinceCommand = secondsSince(homeCommandedAt_);
    const double sinceArm = homeClockArmed_ ? secondsSince(homeSince_) : 0.0;
    const atcl::HomeSeekTick tick = atcl::homeSeekTick(clock, moveMode_, sinceCommand, sinceArm, homeTimeoutSec_);
    sawHomeAnchor_ = clock.sawAnchor;
    homeClockArmed_ = clock.armed;
    if (tick == atcl::HomeSeekTick::ArmSeekClock)
    {
        homeSince_ = std::chrono::steady_clock::now();
        LOGF_INFO("Home index seek timer started (%.0f s plus 30 s). Time in the anchor slew is not counted.",
                  homeTimeoutSec_);
        return;
    }
    if (tick == atcl::HomeSeekTick::TimedOut)
        failHome("Home seek failed or timed out.");
}

void ATCS::checkAbortEscalation()
{
    if (!abortEscalationArmed_)
        return;
    if (std::chrono::steady_clock::now() - abortSince_ < std::chrono::seconds(2))
        return;
    abortEscalationArmed_ = false;
    const bool tracking = moveMode_.rfind("Track", 0) == 0;
    if (!tracking && haveVel_ && (std::fabs(velX_) > 1.0 || std::fabs(velY_) > 1.0))
    {
        LOG_WARN("Velocity is still nonzero after abort. Sending KillAllMotion, which sets track rate Drift.");
        execOk(atcl::kKillAll);
        trackRate_ = "Drift";
        if (TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING)
            TrackState = SCOPE_IDLE;
    }
}

void ATCS::checkVerifyTimeout()
{
    if (!verifyPending_)
        return;
    if (std::chrono::steady_clock::now() - verifySince_ < std::chrono::seconds(verifyTimeoutSec_))
        return;
    LOG_WARN("Verify prompt timed out. Sending Cancel. The driver never auto-confirms.");
    execOk(atcl::kVerifyCancel);
    verifyPending_ = false;
    verifyText_.clear();
    showVerifyPrompt();
}

bool ATCS::ReadScopeStatus()
{
    if (!session_ && !link_)
        return false;
    if (link_ && !seeking_ && std::chrono::steady_clock::now() - lastCommand_ >= std::chrono::milliseconds(500))
    {
        const ExecResult keep = exec(keepalive_.c_str());
        /* A dead socket is a Timeout when the read fails, or a Transport with no text when the
           write fails. NotConnected ("not connected to hardware") and any other Transport that
           carries text are replies from a live socket, so they must not switch to BGup. */
        const bool socketDown = keep.kind == atcl::ReplyKind::Timeout ||
                                (keep.kind == atcl::ReplyKind::Transport && keep.data.empty());
        if (socketDown)
        {
            if (!useBgup_)
                LOG_INFO("ATCP keepalive switched to BGup.");
            useBgup_ = true;
            /* Drop the INDI connection without talking to the dead socket.
               The next Connect() opens with BGup. Staying up would sit in the
               serial seek loop, which cannot send it. */
            linkDown_ = true;
            Disconnect();
            setConnected(false, IPS_ALERT);
            updateProperties();
            return true;
        }
    }
    if (internal_)
    {
        if (!loggedInternal_)
        {
            loggedInternal_ = true;
            setLinkMessage("Internal error — power-cycle the controller", IPS_ALERT);
        }
        return false;
    }
    if (seeking_)
    {
        if (!recoverLink())
            return false;
    }

    if (!pollFast())
        return false;
    const bool wantMotion = TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING || homePhase_ != HomePhase::Idle ||
                            !haveSky_ || abortEscalationArmed_ || manualNs_ || manualWe_;
    if (wantMotion)
        pollMotion();
    if ((pollCount_ % 3) == 0)
        pollHealth();
    /* Lock can take several seconds after power-up. Refresh while idle, not during a slew. */
    if (gpsSupported_ && (pollCount_ % 5) == 0 && TrackState != SCOPE_SLEWING && TrackState != SCOPE_PARKING &&
            homePhase_ == HomePhase::Idle)
        readGps();
    pollStatic();
    ++pollCount_;

    checkAbortEscalation();
    checkVerifyTimeout();
    finishSlewIfDone();
    finishParkIfDone();
    finishHomeIfDone();
    publishCoordinates();
    publishStatus();
    pushWeather();

    const bool busy = TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING || homePhase_ != HomePhase::Idle ||
                      manualNs_ || manualWe_;
    /* TCP idle traffic has to stay inside the controller's 1 second drop. Poll at the keepalive cadence. */
    setCurrentPollingPeriod(link_ ? 500 : (busy ? 500 : 1000));
    return !seeking_ && !internal_;
}

bool ATCS::Goto(double ra, double dec)
{
    if (alignState_ == "NotAligned")
    {
        LOG_ERROR("GoTo refused: ATCS is not aligned, so soft limits are disabled. Sync on a known star first.");
        return false;
    }
    if (!execOk(atcl::kSetTargetRa, atcl::formatHours(ra)))
        return false;
    if (!execOk(atcl::kSetTargetDec, atcl::formatSigned2(dec)))
        return false;
    if (!execOk(atcl::kGotoRaDecNow))
        return false;
    slewOnly_ = CoordSP.isSwitchOn("SLEW");
    gotoHint_ = false;
    TrackState = SCOPE_SLEWING;
    motionSince_ = std::chrono::steady_clock::now();
    setCurrentPollingPeriod(500);
    LOGF_INFO("GoTo %s %s (%s).", atcl::formatHours(ra).c_str(), atcl::formatSigned2(dec).c_str(),
              slewOnly_ ? "slew, then Drift" : "then track");
    return true;
}

bool ATCS::Sync(double ra, double dec)
{
    refreshAlignState();
    std::string type;
    if (readText(atcl::kGetAlignType, type))
        alignType_ = type;
    const bool wantAlign = syncMode_ == SyncMode::Align ||
                           (syncMode_ == SyncMode::Auto && atcl::autoModeAligns(alignState_));
    if (wantAlign && atcl::alignmentTypeRefusesSyncAlign(alignType_))
    {
        LOGF_ERROR("Align-from-sync is refused for alignment type %s. NearlyPolar and NearlyAltAz do not take a single RA/Dec sync (AFcn). Use Find home and align, Align from starting position, or Align at this Alt/Az.",
                   alignType_.c_str());
        return false;
    }
    if (!wantAlign && alignState_ == "NotAligned")
    {
        LOG_ERROR("Calibrate-only sync needs an existing alignment.");
        return false;
    }
    if (!wantAlign && isYes(calBlocking_))
    {
        LOG_ERROR("Calibration is blocked (GetCalibrationBlocking = Yes).");
        return false;
    }
    if (!execOk(atcl::kSetTargetRa, atcl::formatHours(ra)) || !execOk(atcl::kSetTargetDec, atcl::formatSigned2(dec)))
        return false;
    const char *cmd = wantAlign ? atcl::kAlignFromTargetNow : atcl::kCalFromTargetNow;
    if (!execOk(cmd))
        return false;
    if (!refreshAlignState())
        LOG_WARN("Sync was accepted, but the alignment state (AGas) could not be read.");
    else
        LOGF_INFO("%s. Alignment state is %s.", wantAlign ? "Align-from-sync sent" : "Calibrated", alignState_.c_str());
    if (alignState_ == "NotAligned")
    {
        haveSky_ = false;
        publishUnalignedCoords();
        return true;
    }
    haveSky_ = true;
    ra_ = ra;
    dec_ = dec;
    NewRaDec(ra, dec);
    EqNP.setState(IPS_OK);
    EqNP.apply();
    return true;
}

bool ATCS::Abort()
{
    const bool autoOk = execOk(atcl::kKillAuto);
    const bool lrOk = execOk(atcl::kKillLeftRight);
    const bool udOk = execOk(atcl::kKillUpDown);
    manualNs_ = false;
    manualWe_ = false;
    slewOnly_ = false;
    abortEscalationArmed_ = true;
    abortSince_ = std::chrono::steady_clock::now();
    if (homePhase_ != HomePhase::Idle)
    {
        homePhase_ = HomePhase::Idle;
        sawHomeAnchor_ = false;
        homeClockArmed_ = false;
        if (propsDefined_)
        {
            HomeSP.reset();
            HomeSP.setState(IPS_ALERT);
            HomeSP.apply();
        }
        finishAlignmentAction(false);
    }
    LOG_INFO("Abort sent (automatic, left/right, and up/down). Tracking is left as it was.");
    return autoOk && lrOk && udOk;
}

bool ATCS::Park()
{
    if (!isYes(parkMark_))
    {
        LOG_ERROR("Park is not marked on the controller. Set the current position as park first.");
        return false;
    }
    if (!execOk(atcl::kGotoPark))
        return false;
    TrackState = SCOPE_PARKING;
    parkSince_ = std::chrono::steady_clock::now();
    setCurrentPollingPeriod(500);
    LOG_INFO("Parking.");
    return true;
}

bool ATCS::UnPark()
{
    if (alignState_ != "Complete")
    {
        if (!execOk(atcl::kAlignFromLast))
        {
            LOG_ERROR("Align-from-last failed, so alignment was not restored. Tracking was not started.");
            return false;
        }
        if (!refreshAlignState())
            LOG_WARN("Align-from-last was accepted, but the alignment state (AGas) could not be read.");
        else if (alignState_ == "NotAligned")
        {
            LOG_ERROR("Align-from-last left the mount NotAligned. Tracking was not started.");
            publishUnalignedCoords();
            return false;
        }
    }
    if (!execOk(atcl::kSetTrackRate, "Sidereal"))
        return false;
    atPark_ = false;
    rememberTrackMode("Sidereal");
    SetParked(false);
    TrackState = SCOPE_TRACKING;
    LOG_INFO("Unparked with sidereal tracking.");
    return true;
}

bool ATCS::SetCurrentPark()
{
    /* The status poll walks AGas slowly. Read it now so PARK_CURRENT sees the alignment just finished.
       TELESCOPE_PARK_OPTION / PARK_CURRENT calls this. It sends the controller's mark-park command. */
    if (!refreshAlignState())
    {
        LOG_ERROR("Could not read the alignment state (AGas). Park was not marked.");
        return false;
    }
    if (alignState_ != "Complete")
    {
        LOG_ERROR("Marking park requires a completed alignment.");
        return false;
    }
    if (!execOk(atcl::kMarkPark))
        return false;
    parkMark_ = "Yes";
    std::string raw;
    if (readText(atcl::kGetParkX, raw))
        if (auto deg = atcl::parseSexagesimal(raw))
            parkAxial_[0] = *deg;
    if (readText(atcl::kGetParkY, raw))
        if (auto deg = atcl::parseSexagesimal(raw))
            parkAxial_[1] = *deg;
    if (propsDefined_ && ParkAxialNP.isValid())
    {
        ParkAxialNP[0].setValue(parkAxial_[0]);
        ParkAxialNP[1].setValue(parkAxial_[1]);
        ParkAxialNP.setState(IPS_OK);
        ParkAxialNP.apply();
    }
    LOG_INFO("Current mount position stored as the park position.");
    return true;
}

bool ATCS::SetDefaultPark()
{
    LOG_INFO("ATCS has no default-park command. Park position lives in the controller.");
    return false;
}

void ATCS::resetQuickKey()
{
    qKey_.clear();
    qKeyUnreadable_ = true;
}

IPState ATCS::qKeyState() const
{
    if (atcl::quickKeyIndex(qKey_.c_str()) >= 0)
        return IPS_OK;
    return qKeyUnreadable_ ? IPS_ALERT : IPS_IDLE;
}

void ATCS::showQKey(IPState state)
{
    if (!propsDefined_)
        return;
    QKeySP.reset();
    const int selected = atcl::quickKeyIndex(qKey_.c_str());
    if (selected >= 0)
        QKeySP[selected].setState(ISS_ON);
    QKeySP.setState(state);
    QKeySP.apply();
}

bool ATCS::applySlewIndex(int index, bool allowUnalignedCap)
{
    if (index < 0)
        index = 0;
    if (index > 4)
        index = 4;
    if (allowUnalignedCap && alignState_ == "NotAligned" && index > 1)
    {
        LOG_WARN("Not aligned: manual motion capped at view rate 2.");
        index = 1;
    }
    if (index >= 4)
        return execOk(atcl::kSetSlew);
    if (!execOk(atcl::kClearSlew))
        return false;
    return execOk(atcl::kSetCurrentViewVel, std::to_string(index + 1));
}

bool ATCS::reportedPecMatches(bool on)
{
    std::string current;
    if (!readText(atcl::kGetPec, current))
        return false;
    return isYes(current) == on;
}

bool ATCS::reportedSlewIndexMatches(int index)
{
    std::string slew;
    if (!readText(atcl::kGetSlew, slew))
        return false;
    if (index >= 4)
        return isYes(slew);
    if (isYes(slew))
        return false;
    std::string current;
    if (!readText(atcl::kGetCurrentViewVel, current))
        return false;
    const auto selected = atcl::parseInteger(current);
    return selected && *selected == static_cast<long>(index + 1);
}

bool ATCS::SetSlewRate(int index)
{
    /* A config load resends the saved slew rate. Skip the write when the controller
       already has that slew or view-rate selection. */
    if (isConfigLoading() && reportedSlewIndexMatches(index))
    {
        slewHardware_ = index >= 4 ? "Yes" : "No";
        return true;
    }
    const bool ok = applySlewIndex(index, false);
    if (ok)
        slewHardware_ = index >= 4 ? "Yes" : "No";
    return ok;
}

bool ATCS::ensurePanRaDec()
{
    if (viewMode_ == "PanRA/Dec")
        return true;
    if (!execOk(atcl::kSetViewMode, "PanRA/Dec"))
        return false;
    viewMode_ = "PanRA/Dec";
    return true;
}

bool ATCS::startManual(bool northSouth, bool positive)
{
    if (!ensurePanRaDec())
        return false;
    const int selected = SlewRateSP.findOnSwitchIndex();
    if (!applySlewIndex(selected < 0 ? 1 : selected, true))
        return false;
    bool forward = positive;
    if (southern_)
        forward = !forward;
    if (northSouth && isYes(viewInvert_))
        forward = !forward;
    if (!northSouth && isYes(viewMirror_))
        forward = !forward;
    const char *mnem = nullptr;
    if (northSouth)
        mnem = forward ? atcl::kStartUp : atcl::kStartDown;
    else
        mnem = forward ? atcl::kStartLeft : atcl::kStartRight;
    if (!execOk(mnem, "100"))
        return false;
    if (northSouth)
        manualNs_ = true;
    else
        manualWe_ = true;
    return true;
}

bool ATCS::stopManual(bool northSouth)
{
    const bool ok = execOk(northSouth ? atcl::kKillUpDown : atcl::kKillLeftRight);
    if (northSouth)
        manualNs_ = false;
    else
        manualWe_ = false;
    if (!manualNs_ && !manualWe_)
    {
        const int selected = SlewRateSP.findOnSwitchIndex();
        if (selected >= 0)
            applySlewIndex(selected, false);
    }
    return ok;
}

bool ATCS::MoveNS(INDI_DIR_NS dir, TelescopeMotionCommand command)
{
    if (command == MOTION_STOP)
        return stopManual(true);
    static bool noted = false;
    if (!noted)
    {
        noted = true;
        LOG_INFO("Manual directions: north is +Dec, east is +RA. Mirror swaps left/right and Invert swaps up/down.");
    }
    return startManual(true, dir == DIRECTION_NORTH);
}

bool ATCS::MoveWE(INDI_DIR_WE dir, TelescopeMotionCommand command)
{
    if (command == MOTION_STOP)
        return stopManual(false);
    return startManual(false, dir == DIRECTION_EAST);
}

bool ATCS::sendTrackRateName(const char *name)
{
    if (!execOk(atcl::kSetTrackRate, name))
        return false;
    trackRate_ = name;
    return true;
}

bool ATCS::SetTrackMode(uint8_t mode)
{
    if (TrackState != SCOPE_TRACKING)
        return true;
    if (mode == TRACK_CUSTOM)
        return SetTrackRate(TrackRateNP[AXIS_RA].getValue(), TrackRateNP[AXIS_DE].getValue());
    return sendTrackRateName(trackNameForIndex(mode));
}

bool ATCS::SetTrackEnabled(bool enabled)
{
    if (!enabled)
        return sendTrackRateName("Drift");
    const int index = TrackModeSP.findOnSwitchIndex();
    if (index == TRACK_CUSTOM)
        return SetTrackRate(TrackRateNP[AXIS_RA].getValue(), TrackRateNP[AXIS_DE].getValue());
    return sendTrackRateName(trackNameForIndex(index < 0 ? 0 : index));
}

bool ATCS::SetTrackRate(double raRate, double deRate)
{
    const double raOff = (raRate - atcl::kSiderealArcsecPerSec) * 3600.0;
    const double deOff = deRate * 3600.0;
    if (std::fabs(raOff) > 1000000.0 || std::fabs(deOff) > 1000000.0)
    {
        LOG_ERROR("Custom track offset exceeds ±1,000,000 arcsec/hour.");
        return false;
    }
    char raBuf[32];
    char deBuf[32];
    std::snprintf(raBuf, sizeof(raBuf), "%+.2f", raOff);
    std::snprintf(deBuf, sizeof(deBuf), "%+.2f", deOff);
    if (!execOk(atcl::kSetOffsetRa, raBuf) || !execOk(atcl::kSetOffsetDec, deBuf))
        return false;
    return sendTrackRateName("Custom");
}

bool ATCS::updateTime(ln_date *utc, double utc_offset)
{
    (void)utc_offset;
    if (!pushTime_)
    {
        LOG_INFO("Time policy is read-only. Controller clock was not changed.");
        return true;
    }
    if (utc == nullptr)
        return false;
    return pushTime(*utc);
}

bool ATCS::pushTime(const ln_date &utc)
{
    const auto local = atcl::standardClockFromUtc(utc.years, utc.months, utc.days, utc.hours, utc.minutes,
                       static_cast<int>(utc.seconds), siteTzHours_);
    if (!local)
        return false;

    char date[32];
    if (dateFormat_.find("dd/mm") != std::string::npos)
        std::snprintf(date, sizeof(date), "%02d/%02d/%02d", local->day, local->month, local->year % 100);
    else
        std::snprintf(date, sizeof(date), "%02d/%02d/%02d", local->month, local->day, local->year % 100);
    char clock[20];
    std::snprintf(clock, sizeof(clock), "%02d:%02d:%02d.00", local->hour, local->minute, local->second);

    if (!execOk(atcl::kSetTimeFormat, "24hr"))
        return false;
    timeFormat_ = "24hr";
    if (!execOk(atcl::kSetDate, date) || !execOk(atcl::kSetTime, clock))
        return false;
    LOGF_INFO("Controller standard time set to %s %s using site timezone %+.2f h.", date, clock, siteTzHours_);
    return true;
}

bool ATCS::updateLocation(double latitude, double longitude, double elevation)
{
    if (!gpsPositionOn_)
    {
        siteElevMeters_ = elevation;
        haveSiteElev_ = true;
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%.1fm", siteElevMeters_);
        gpsElev_ = buf;
        publishGps();
    }
    if (!pushLocation_)
    {
        applySiteLocation();
        LOG_INFO("Location policy is read-only. Latitude and longitude stay on the controller site.");
        return true;
    }
    if (!gpsPositionOn_)
        LOGF_INFO("Elevation %.1f m kept in the driver. Latitude and longitude will be written to site %d.",
                  siteElevMeters_, siteNumber_);
    return pushLocation(latitude, longitude);
}

bool ATCS::readSiteFields()
{
    if (siteNumber_ < 1 || siteNumber_ > 7)
        siteNumber_ = 1;
    ExecResult name = exec(atcl::kGetSiteNameByNumber, std::to_string(siteNumber_));
    if (name.ok)
        siteName_ = name.data;
    ExecResult lat = exec(atcl::siteGetMnemonic('a', siteNumber_).c_str());
    ExecResult lon = exec(atcl::siteGetMnemonic('o', siteNumber_).c_str());
    ExecResult tz = exec(atcl::siteGetMnemonic('z', siteNumber_).c_str());
    if (lat.ok)
    {
        if (auto v = atcl::parseLatitude(lat.data))
            siteLat_ = *v;
    }
    if (lon.ok)
    {
        if (auto v = atcl::parseLongitude(lon.data))
            siteLonEast_ = *v;
    }
    if (tz.ok)
    {
        if (auto v = atcl::parseTimezone(tz.data))
            siteTzHours_ = *v;
    }
    southern_ = siteLat_ < 0.0;
    return lat.ok && lon.ok;
}

void ATCS::publishSiteControls()
{
    if (!propsDefined_)
        return;
    SiteSelectSP.reset();
    if (siteNumber_ >= 1 && siteNumber_ <= 7)
        SiteSelectSP[static_cast<size_t>(siteNumber_ - 1)].setState(ISS_ON);
    SiteSelectSP.setState(IPS_OK);
    SiteSelectSP.apply();
    SiteNameTP[0].setText(siteName_.c_str());
    SiteNameTP.setState(IPS_OK);
    SiteNameTP.apply();
    SitePlaceNP[0].setValue(siteLat_);
    SitePlaceNP[1].setValue(siteLonEast_);
    SitePlaceNP[2].setValue(siteTzHours_);
    SitePlaceNP.setState(IPS_OK);
    SitePlaceNP.apply();
    applySiteLocation();
}

bool ATCS::pushLocation(double latitude, double longitude)
{
    const int site = siteNumber_ < 1 || siteNumber_ > 7 ? 1 : siteNumber_;
    if (!execOk(atcl::siteSetMnemonic('a', site).c_str(), atcl::formatLatitude(latitude)))
        return false;
    if (!execOk(atcl::siteSetMnemonic('o', site).c_str(), atcl::formatLongitudeIndi(longitude)))
        return false;
    siteLat_ = latitude;
    siteLonEast_ = longitude > 180.0 ? longitude - 360.0 : longitude;
    southern_ = siteLat_ < 0.0;
    updateObserverLocation(latitude, longitude, haveSiteElev_ ? siteElevMeters_ : 0.0);
    LOGF_INFO("Site %d latitude and longitude updated.", site);
    return true;
}

IPState ATCS::ExecuteHomeAction(TelescopeHomeAction action)
{
    if (action != HOME_FIND)
        return IPS_ALERT;
    std::string discovered;
    if (!readText(atcl::kGetHomeDiscovered, discovered))
    {
        LOG_ERROR("Could not read whether the home index switches are discovered (AGhd).");
        return IPS_ALERT;
    }
    homeDiscovered_ = isYes(discovered) ? "Yes" : "No";
    if (!isYes(homeDiscovered_))
    {
        LOG_ERROR("Home index switches are not discovered. Run Discover once (Maestro: Encoders & Limits, then Home Index; or ATCS_HOME_DISCOVER here). It needs an aligned scope.");
        return IPS_ALERT;
    }
    if (!execOk(atcl::kHomeSeek))
        return IPS_ALERT;
    if (propsDefined_ && HomeSP.isValid())
    {
        HomeSP.reset();
        if (HomeSP.count() > 0)
            HomeSP[0].setState(ISS_ON);
        HomeSP.setState(IPS_BUSY);
        HomeSP.apply();
    }
    homePhase_ = HomePhase::Seeking;
    sawHomeAnchor_ = false;
    homeClockArmed_ = false;
    homeCommandedAt_ = std::chrono::steady_clock::now();
    atHome_ = "No";
    /* The last seek's error must not fail this one before the controller reports on it. */
    homeError_ = "No";
    /* During a slew the base class already holds the state from before it. */
    if (TrackState != SCOPE_SLEWING && TrackState != SCOPE_PARKING)
        RememberTrackState = TrackState;
    TrackState = SCOPE_SLEWING;
    setCurrentPollingPeriod(500);
    LOGF_INFO("Home seek started. The %.0f s index-seek timeout starts when the move leaves the anchor slew. That slew is capped at %.0f s.",
              homeTimeoutSec_, atcl::kHomeAnchorSlewAllowanceSec);
    return IPS_BUSY;
}

bool ATCS::applySoftLimits(double previous[7])
{
    struct Spec
    {
        const char *mnemonic;
        const char *fmt;
        bool yesNo;
    };
    const Spec specs[7] =
    {
        {atcl::kSetSoftEast, "%+.2f", false}, {atcl::kSetSoftWest, "%+.2f", false},
        {atcl::kSetSoftDown, "%+.1f", false}, {atcl::kSetSoftUp, "%+.2f", false},
        {atcl::kSetSoftUpEnabled, nullptr, true}, {atcl::kSetMeridianWarn, "%.2f", false},
        {atcl::kSetGotoHorizon, "%.1fdeg", false},
    };
    int sent[7];
    int nsent = 0;
    auto send = [&](int index, double value)
    {
        std::string param;
        if (specs[index].yesNo)
            param = value >= 0.5 ? "Yes" : "No";
        else
        {
            char buf[32];
            std::snprintf(buf, sizeof(buf), specs[index].fmt, value);
            param = buf;
        }
        return execOk(specs[index].mnemonic, param);
    };
    for (int i = 0; i < 7; ++i)
    {
        const double now = SoftLimitsNP[i].getValue();
        if (std::fabs(now - previous[i]) < 0.001)
            continue;
        if (!send(i, now))
        {
            for (int j = 0; j < nsent; ++j)
                send(sent[j], previous[sent[j]]);
            return false;
        }
        sent[nsent++] = i;
    }
    for (int j = 0; j < nsent; ++j)
    {
        const int i = sent[j];
        const double now = SoftLimitsNP[i].getValue();
        if (i == 6)
            gotoHorizon_ = now;
        else if (i == 4)
            softLimits_[4] = now >= 0.5 ? 1.0 : 0.0;
        else
            softLimits_[i] = now;
    }
    return true;
}

bool ATCS::setLedBrightness(int target)
{
    if (target < 0)
        target = 0;
    if (target > 8)
        target = 8;
    std::string text;
    if (!readText(atcl::kGetLedBrightness, text))
        return false;
    auto parsed = atcl::parseInteger(text);
    if (!parsed || *parsed < 0 || *parsed > 8)
        return false;
    int current = static_cast<int>(*parsed);
    const char *step = target >= current ? atcl::kIncLedBrightness : atcl::kDecLedBrightness;
    const int dir = target >= current ? 1 : -1;
    while (current != target)
    {
        if (!execOk(step))
        {
            ledBrightness_ = current;
            return false;
        }
        current += dir;
    }
    ledBrightness_ = current;
    return true;
}

void ATCS::showVerifyPrompt()
{
    if (!propsDefined_)
        return;
    if (verifyPending_)
    {
        VerifyTextTP[0].setText(verifyText_.c_str());
        VerifyTextTP.setState(IPS_BUSY);
    }
    else
    {
        VerifyTextTP[0].setText("");
        VerifyTextTP.setState(IPS_IDLE);
    }
    VerifyTextTP.apply();
}

bool ATCS::stepsMotionAllowed(const char * &why) const
{
    if (homePhase_ != HomePhase::Idle || manualNs_ || manualWe_)
    {
        why = "The mount is moving. Steps/rev can change only while parked or idle, with tracking, slewing, and GoTo stopped.";
        return false;
    }
    if (TrackState == SCOPE_PARKED || TrackState == SCOPE_IDLE)
    {
        why = nullptr;
        return true;
    }
    why = "Steps/rev can change only while the mount is parked or idle. Stop tracking, slewing, and GoTo, then set the value again.";
    return false;
}

long long ATCS::controllerSteps(int axis) const
{
    if (axis < 0 || axis > 1)
        return 0;
    double value = setupValue_[axis];
    if (value < 1.0)
    {
        const std::string &text = axis == 0 ? stepsX_ : stepsY_;
        if (auto parsed = atcl::parseInteger(text))
            value = static_cast<double>(*parsed);
    }
    long long steps = 0;
    if (!atcl::isWholeSteps(value, steps) || steps <= 0)
        return 0;
    return steps;
}

void ATCS::clearDriftInput(IPState state)
{
    if (DriftTrimNP.count() < 2)
        return;
    for (int i = 0; i < 2; ++i)
        DriftTrimNP[i].setValue(0);
    DriftTrimNP.setState(state);
    if (propsDefined_)
        DriftTrimNP.apply();
}

bool ATCS::controllerVerifyBlocksSteps()
{
    if (verifyPending_)
    {
        LOG_ERROR("Steps/rev not changed. Answer the controller's verify prompt on the ATCS tab first.");
        return true;
    }
    return false;
}

void ATCS::publishStagedNote()
{
    if (!propsDefined_ || DriftNoteTP.count() < 2)
        return;
    const char *axisName[2] = {"X", "Y"};
    for (int axis = 0; axis < 2; ++axis)
    {
        if (!stepsStaged_[axis])
        {
            DriftNoteTP[axis].setText("-");
            continue;
        }
        const std::string text = atcl::formatStepsStageLine(axisName[axis], stepsStagedFrom_[axis], stepsStagedTo_[axis]);
        DriftNoteTP[axis].setText(text.c_str());
    }
    if (!stepsStaged_[0] && !stepsStaged_[1])
        stepsStageAlert_ = false;
    const IPState state = (!stepsStaged_[0] && !stepsStaged_[1]) ? IPS_IDLE
                          : (stepsStageAlert_ ? IPS_ALERT : IPS_BUSY);
    DriftNoteTP.setState(state);
    DriftNoteTP.apply();
}

bool ATCS::messageWritesStagedSteps(double values[], char *names[], int n) const
{
    for (int k = 0; k < n; ++k)
    {
        if (names[k] == nullptr)
            continue;
        int axis = -1;
        if (std::strcmp(names[k], "STEPS_X") == 0)
            axis = 0;
        else if (std::strcmp(names[k], "STEPS_Y") == 0)
            axis = 1;
        if (axis < 0 || !stepsStaged_[axis])
            continue;
        long long submitted = 0;
        if (!atcl::isWholeSteps(values[k], submitted))
            continue;
        if (submitted == controllerSteps(axis))
            return true;
    }
    return false;
}

void ATCS::clearStepsStage()
{
    stepsStaged_[0] = false;
    stepsStaged_[1] = false;
    stepsStageAlert_ = false;
    publishStagedNote();
}

void ATCS::readBackSteps()
{
    const char *getMnem[2] = {atcl::kGetStepsX, atcl::kGetStepsY};
    std::string *stored[2] = {&stepsX_, &stepsY_};
    for (int axis = 0; axis < 2; ++axis)
    {
        std::string reply;
        if (!readText(getMnem[axis], reply))
        {
            LOGF_ERROR("Steps/rev %s read-back (%s) failed.", axis == 0 ? "X" : "Y", getMnem[axis]);
            continue;
        }
        *stored[axis] = reply;
        if (auto parsed = atcl::parseInteger(reply))
            setupValue_[axis] = static_cast<double>(*parsed);
    }
    if (propsDefined_ && MotorValuesNP.count() >= 2)
    {
        MotorValuesNP[0].setValue(setupValue_[0]);
        MotorValuesNP[1].setValue(setupValue_[1]);
    }
    if (propsDefined_ && MotorNP.count() >= 2)
    {
        MotorNP[0].setValue(setupValue_[0]);
        MotorNP[1].setValue(setupValue_[1]);
        MotorNP.apply();
    }
}

bool ATCS::handleDriftTrim(double values[], char *names[], int n)
{
    if (!propsDefined_)
        return true;
    DriftTrimNP.update(values, names, n);

    const double drift[2] = {DriftTrimNP[0].getValue(), DriftTrimNP[1].getValue()};
    const long long current[2] = {controllerSteps(0), controllerSteps(1)};
    long long requested[2] = {current[0], current[1]};
    bool change[2] = {false, false};
    bool anyInput = false;

    for (int axis = 0; axis < 2; ++axis)
    {
        if (std::fabs(drift[axis]) <= 1e-6)
            continue;
        anyInput = true;
        const double rateError = atcl::rateErrorFromDriftArcsecPerMin(drift[axis]);
        const long long proposed = atcl::stepsForRateError(current[axis], rateError);
        if (proposed < 0)
        {
            LOGF_ERROR("Drift trim %s could not be turned into a steps/rev count. Nothing was sent.",
                       axis == 0 ? "X" : "Y");
            clearDriftInput(IPS_ALERT);
            return true;
        }
        if (proposed == current[axis])
            continue;
        std::string why;
        if (!atcl::explainStepsProposal(current[axis], proposed, why))
        {
            LOGF_ERROR("Drift trim %s not staged. %s Nothing was sent.", axis == 0 ? "X" : "Y", why.c_str());
            clearDriftInput(IPS_ALERT);
            return true;
        }
        requested[axis] = proposed;
        change[axis] = true;
    }

    clearDriftInput(IPS_OK);
    if (!anyInput || (!change[0] && !change[1]))
    {
        clearStepsStage();
        LOG_INFO("Drift trim cleared.");
        return true;
    }

    stepsStageAlert_ = false;
    for (int axis = 0; axis < 2; ++axis)
    {
        stepsStaged_[axis] = change[axis];
        stepsStagedFrom_[axis] = current[axis];
        stepsStagedTo_[axis] = requested[axis];
    }
    publishStagedNote();
    LOGF_INFO("%s", atcl::formatDriftStagedLog(change[0], requested[0], change[1], requested[1]).c_str());
    return true;
}

bool ATCS::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev != nullptr && std::strcmp(dev, getDeviceName()) == 0)
    {
        if (HomeTimeoutNP.isNameMatch(name))
        {
            const double previous = homeTimeoutSec_;
            HomeTimeoutNP.update(values, names, n);
            const double seconds = HomeTimeoutNP[0].getValue();
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.3fsec", seconds);
            if (seconds < 10.0 || seconds > 180.0 || !execOk(atcl::kSetHomeTimeout, buf))
            {
                homeTimeoutSec_ = previous;
                HomeTimeoutNP[0].setValue(previous);
                HomeTimeoutNP.setState(IPS_ALERT);
                HomeTimeoutNP.apply();
                LOG_ERROR("Home seek timeout was rejected. It must be from 10 to 180 seconds.");
                return true;
            }
            homeTimeoutSec_ = seconds;
            HomeTimeoutNP.setState(IPS_OK);
            HomeTimeoutNP.apply();
            LOGF_INFO("Home seek timeout is %.0f s.", homeTimeoutSec_);
            return true;
        }
        if (ParkAxialNP.isNameMatch(name))
        {
            const double previous[2] = {parkAxial_[0], parkAxial_[1]};
            ParkAxialNP.update(values, names, n);
            const double x = ParkAxialNP[0].getValue();
            const double y = ParkAxialNP[1].getValue();
            const bool wrote = execOk(atcl::kSetParkX, atcl::formatSigned3(x)) &&
                               execOk(atcl::kSetParkY, atcl::formatSigned3(y));
            std::string raw;
            if (readText(atcl::kGetParkX, raw))
                if (auto deg = atcl::parseSexagesimal(raw))
                    parkAxial_[0] = *deg;
            if (readText(atcl::kGetParkY, raw))
                if (auto deg = atcl::parseSexagesimal(raw))
                    parkAxial_[1] = *deg;
            ParkAxialNP[0].setValue(parkAxial_[0]);
            ParkAxialNP[1].setValue(parkAxial_[1]);
            if (!wrote)
            {
                parkAxial_[0] = previous[0];
                parkAxial_[1] = previous[1];
                ParkAxialNP[0].setValue(previous[0]);
                ParkAxialNP[1].setValue(previous[1]);
                ParkAxialNP.setState(IPS_ALERT);
                ParkAxialNP.apply();
                LOG_ERROR("Park axial position was rejected. The previous angles are restored.");
                return true;
            }
            ParkAxialNP.setState(IPS_OK);
            ParkAxialNP.apply();
            LOGF_INFO("Park axial position is %.2f, %.2f deg.", parkAxial_[0], parkAxial_[1]);
            return true;
        }
        if (ConsistOffsetNP.isNameMatch(name))
        {
            const double previous = consistOffset_;
            ConsistOffsetNP.update(values, names, n);
            const double minutes = ConsistOffsetNP[0].getValue();
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.0famin", minutes);
            if (minutes < 1.0 || minutes > 60.0 || !execOk(atcl::kSetConsistOffset, buf))
            {
                consistOffset_ = previous;
                ConsistOffsetNP[0].setValue(previous);
                ConsistOffsetNP.setState(IPS_ALERT);
                ConsistOffsetNP.apply();
                LOG_ERROR("Consistent-approach offset was rejected. It must be from 1 to 60 arcmin.");
                return true;
            }
            consistOffset_ = minutes;
            ConsistOffsetNP.setState(IPS_OK);
            ConsistOffsetNP.apply();
            LOGF_INFO("Consistent-approach offset is %.0f arcmin.", consistOffset_);
            return true;
        }
        if (SitePlaceNP.isNameMatch(name))
        {
            const double previous[3] = {siteLat_, siteLonEast_, siteTzHours_};
            SitePlaceNP.update(values, names, n);
            const double lat = SitePlaceNP[0].getValue();
            const double lonEast = SitePlaceNP[1].getValue();
            const double tz = SitePlaceNP[2].getValue();
            const int site = siteNumber_;
            const bool wrote = execOk(atcl::siteSetMnemonic('a', site).c_str(), atcl::formatLatitude(lat)) &&
                               execOk(atcl::siteSetMnemonic('o', site).c_str(),
                                      atcl::formatLongitudeIndi(atcl::toIndiLongitude(lonEast))) &&
                               execOk(atcl::siteSetMnemonic('z', site).c_str(), atcl::formatTimezone(tz));
            if (!wrote || !readSiteFields())
            {
                siteLat_ = previous[0];
                siteLonEast_ = previous[1];
                siteTzHours_ = previous[2];
                publishSiteControls();
                SitePlaceNP.setState(IPS_ALERT);
                SitePlaceNP.apply();
                LOG_ERROR("Site place was rejected. The previous latitude, longitude, and timezone are restored.");
                return true;
            }
            publishSiteControls();
            LOGF_INFO("Site %d place saved.", site);
            return true;
        }
        if (Ut1NP.isNameMatch(name))
        {
            const double previous = ut1Sec_;
            Ut1NP.update(values, names, n);
            const double seconds = Ut1NP[0].getValue();
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%+.3fsec", seconds);
            if (seconds < -1.0 || seconds > 1.0 || !execOk(atcl::kSetUt1, buf))
            {
                ut1Sec_ = previous;
                Ut1NP[0].setValue(previous);
                Ut1NP.setState(IPS_ALERT);
                Ut1NP.apply();
                LOG_ERROR("UT1-UTC was rejected. It must be from -1 to +1 seconds.");
                return true;
            }
            ut1Sec_ = seconds;
            Ut1NP.setState(IPS_OK);
            Ut1NP.apply();
            LOGF_INFO("UT1-UTC is %+.3f s.", ut1Sec_);
            return true;
        }
        if (propsDefined_ && DriftTrimNP.isNameMatch(name))
            return handleDriftTrim(values, names, n);
        for (int g = 0; g < atcl::kSetupGroupCount; ++g)
        {
            INDI::PropertyNumber &np = setupProperty(g);
            if (!np.isNameMatch(name))
                continue;
            if (std::strcmp(atcl::kSetupGroups[g].property, "ATCS_POINTING_TERMS") == 0)
            {
                writePointingTerms(values, names, n);
                return true;
            }
            if (const char *why = setupWriteBlocked(std::strcmp(atcl::kSetupGroups[g].tab, atcl::kSetupTab) == 0))
            {
                np.setState(IPS_ALERT);
                np.apply();
                LOGF_WARN("%s not changed. %s", atcl::kSetupGroups[g].label, why);
                if (std::strcmp(atcl::kSetupGroups[g].property, "ATCS_MOTOR_VALUES") == 0
                        && messageWritesStagedSteps(values, names, n))
                {
                    stepsStageAlert_ = true;
                    publishStagedNote();
                }
                return true;
            }
            double previous[64] {};
            const int count = atcl::kSetupGroups[g].count;
            for (int i = 0; i < count; ++i)
                previous[i] = np[i].getValue();
            bool named[2] = {false, false};
            double rawIn[2] = {0, 0};
            for (int k = 0; k < n; ++k)
            {
                if (names[k] == nullptr)
                    continue;
                int axis = -1;
                if (std::strcmp(names[k], "STEPS_X") == 0)
                    axis = 0;
                else if (std::strcmp(names[k], "STEPS_Y") == 0)
                    axis = 1;
                if (axis < 0)
                    continue;
                named[axis] = true;
                rawIn[axis] = values[k];
            }
            np.update(values, names, n);
            bool stepsChanged = false;
            bool stepsRejected = false;
            bool refusedStagedNow = false;
            bool otherChanged = false;
            long long stepsFrom[2] = {0, 0};
            bool stepsAxis[2] = {false, false};
            bool stepsFromStage[2] = {false, false};
            for (int i = 0; i < count; ++i)
            {
                const atcl::SetupField &field = atcl::kSetupFields[atcl::kSetupGroups[g].begin + i];
                const bool steps = std::strcmp(field.element, "STEPS_X") == 0 || std::strcmp(field.element, "STEPS_Y") == 0;
                if (!steps)
                {
                    if (std::fabs(np[i].getValue() - previous[i]) >= 0.001)
                        otherChanged = true;
                    continue;
                }
                const int axis = std::strcmp(field.element, "STEPS_Y") == 0 ? 1 : 0;
                if (!named[axis])
                    continue;
                long long submitted = 0;
                std::string why;
                const long long current = static_cast<long long>(std::llround(previous[i]));
                const char *motion = nullptr;
                bool stagedTarget = false;
                if (!atcl::isWholeSteps(rawIn[axis], submitted))
                    why = "Steps/rev must be a whole number.";
                else
                {
                    long long target = submitted;
                    if (submitted == current && stepsStaged_[axis])
                    {
                        target = stepsStagedTo_[axis];
                        stagedTarget = true;
                    }
                    else if (submitted == current)
                        continue;
                    if (atcl::explainStepsProposal(current, target, why) && stepsMotionAllowed(motion) && !verifyPending_)
                    {
                        np[i].setValue(static_cast<double>(target));
                        stepsChanged = true;
                        stepsAxis[axis] = true;
                        stepsFrom[axis] = current;
                        stepsFromStage[axis] = stagedTarget;
                        continue;
                    }
                    if (why.empty() && motion != nullptr)
                        why = motion;
                    else if (why.empty() && verifyPending_)
                        why = "Answer the controller's verify prompt on the ATCS tab first.";
                    else if (why.empty())
                        why = "The mount is not parked or idle.";
                }
                if (!why.empty())
                {
                    LOGF_ERROR("Steps/rev %s not changed. %s Nothing was sent.", axis == 0 ? "X" : "Y", why.c_str());
                    np[i].setValue(previous[i]);
                    stepsRejected = true;
                    if (stagedTarget)
                    {
                        stepsStageAlert_ = true;
                        refusedStagedNow = true;
                    }
                }
            }
            if (!stepsChanged && !otherChanged)
            {
                np.setState(stepsRejected ? IPS_ALERT : IPS_OK);
                np.apply();
                if (stepsStageAlert_)
                    publishStagedNote();
                /* Set with the values already shown is still a manual choice. Auto (Weather)
                   switches to Manual here too, and nothing is sent to the controller. */
                if (!stepsRejected && std::strcmp(atcl::kSetupGroups[g].property, "ATCS_REFRACTION_SET") == 0)
                    switchRefractionToManual();
                return true;
            }
            if (!applySetupGroup(g, previous))
            {
                for (int i = 0; i < count; ++i)
                    np[i].setValue(previous[i]);
                np.setState(IPS_ALERT);
                np.apply();
                LOG_ERROR("A setup value was rejected. The previous values are restored.");
                if (stepsFromStage[0] || stepsFromStage[1])
                {
                    stepsStageAlert_ = true;
                    publishStagedNote();
                }
                return true;
            }
            if (stepsChanged)
            {
                readBackSteps();
                for (int i = 0; i < count && i < 2; ++i)
                    np[i].setValue(setupValue_[atcl::kSetupGroups[g].begin + i]);
                for (int axis = 0; axis < 2; ++axis)
                {
                    if (!stepsAxis[axis])
                        continue;
                    const std::string warning = atcl::formatStepsChangedWarning(axis == 0 ? "X" : "Y", stepsFrom[axis],
                                                controllerSteps(axis));
                    LOGF_WARN("%s", warning.c_str());
                    stepsStaged_[axis] = false;
                }
                refreshAlignState();
                if (!refusedStagedNow)
                    stepsStageAlert_ = false;
                publishStagedNote();
            }
            else if (stepsStageAlert_)
                publishStagedNote();
            np.setState(stepsRejected ? IPS_ALERT : IPS_OK);
            np.apply();
            if (std::strcmp(atcl::kSetupGroups[g].property, "ATCS_REFRACTION_SET") == 0)
            {
                adoptRefractionBaseline();
                /* A successful Set is a manual entry. Auto (Weather) switches to Manual. */
                switchRefractionToManual();
            }
            if (!stepsChanged)
                LOGF_INFO("%s saved on the controller.", atcl::kSetupGroups[g].label);
            return true;
        }
        if (VerifyTimeoutNP.isNameMatch(name))
        {
            VerifyTimeoutNP.update(values, names, n);
            verifyTimeoutSec_ = static_cast<int>(VerifyTimeoutNP[0].getValue());
            VerifyTimeoutNP.setState(IPS_OK);
            VerifyTimeoutNP.apply();
            return true;
        }
        if (LedNP.isNameMatch(name))
        {
            LedNP.update(values, names, n);
            const int target = static_cast<int>(LedNP[0].getValue() + 0.5);
            if (!setLedBrightness(target))
            {
                LedNP[0].setValue(ledBrightness_);
                LedNP.setState(IPS_ALERT);
                LedNP.apply();
                LOG_ERROR("LED brightness was rejected. The level shown is the controller's.");
                return true;
            }
            LedNP[0].setValue(ledBrightness_);
            LedNP.setState(IPS_OK);
            LedNP.apply();
            LOGF_INFO("LED brightness is %d.", ledBrightness_);
            return true;
        }
        if (GuideRateNP.isNameMatch(name))
        {
            GuideRateNP.update(values, names, n);
            const double rate = GuideRateNP[0].getValue();
            if (!execOk(atcl::kSetGuideVel, atcl::formatVelocity(rate)))
            {
                GuideRateNP.setState(IPS_ALERT);
                GuideRateNP.apply();
                return true;
            }
            GuideRateNP.setState(IPS_OK);
            GuideRateNP.apply();
            LOGF_INFO("Autoguider velocity set to %s.", atcl::formatVelocity(rate).c_str());
            return true;
        }
        if (LocationNP.isNameMatch(name) && !pushLocation_)
        {
            /* Latitude and longitude stay on the controller site. Elevation is editable
               once GPS position is off; while it is on, the GPS height wins. */
            bool tookElev = false;
            if (!gpsPositionOn_)
            {
                for (int i = 0; i < n; ++i)
                {
                    if (names[i] != nullptr && std::strcmp(names[i], "ELEV") == 0)
                    {
                        const bool changed = !haveSiteElev_ || std::fabs(siteElevMeters_ - values[i]) > 0.05;
                        siteElevMeters_ = values[i];
                        haveSiteElev_ = true;
                        char buf[32];
                        std::snprintf(buf, sizeof(buf), "%.1fm", siteElevMeters_);
                        gpsElev_ = buf;
                        tookElev = changed;
                    }
                }
            }
            applySiteLocation();
            if (tookElev)
            {
                publishGps();
                LOGF_INFO("Elevation set to %.1f m. GPS position is off, so this value is kept.", siteElevMeters_);
            }
            else if (gpsPositionOn_)
                LOG_INFO("Location policy is read-only. Latitude and longitude stay on the controller site. GPS position supplies the elevation.");
            else
                LOG_INFO("Location policy is read-only. Latitude and longitude stay on the controller site.");
            return true;
        }
        if (SoftLimitsNP.isNameMatch(name))
        {
            if (const char *why = setupWriteBlocked(false))
            {
                SoftLimitsNP.setState(IPS_ALERT);
                SoftLimitsNP.apply();
                LOGF_WARN("Soft limits not changed. %s", why);
                return true;
            }
            double previous[7];
            for (int i = 0; i < 7; ++i)
                previous[i] = SoftLimitsNP[i].getValue();
            SoftLimitsNP.update(values, names, n);
            if (!applySoftLimits(previous))
            {
                for (int i = 0; i < 7; ++i)
                    SoftLimitsNP[i].setValue(previous[i]);
                SoftLimitsNP.setState(IPS_ALERT);
                SoftLimitsNP.apply();
                LOG_ERROR("A soft limit was rejected. Previous values are restored. The controller enforces the range for the current meridian avoidance.");
                return true;
            }
            SoftLimitsNP.setState(IPS_OK);
            SoftLimitsNP.apply();
            LOG_INFO("Soft limits saved on the controller.");
            return true;
        }
        if (propsDefined_ && AlignAltAzNP.isNameMatch(name))
        {
            AlignAltAzNP.update(values, names, n);
            AlignAltAzNP.setState(IPS_OK);
            AlignAltAzNP.apply();
            return true;
        }
    }
    return INDI::Telescope::ISNewNumber(dev, name, values, names, n);
}

bool ATCS::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev != nullptr && std::strcmp(dev, getDeviceName()) == 0)
    {
        // Neither homing nor an alignment, which is like a sync, may override a park in progress. The park carries on.
        if (propsDefined_ && TrackState == SCOPE_PARKING)
        {
            INDI::PropertySwitch refused[] = {AlignActionsSP, AlignAltAzSP, HomeDiscoverSP, HomeSP};
            for (auto &sp : refused)
            {
                if (!sp.isNameMatch(name))
                    continue;
                LOG_WARN("Mount is parking. Abort parking before homing or aligning.");
                // As in the base class, TELESCOPE_HOME is left as it is.
                if (!HomeSP.isNameMatch(name))
                    sp.setState(IPS_ALERT);
                sp.apply();
                return true;
            }
        }
        if (std::strcmp(name, "CONNECTION_MODE") == 0)
        {
            /* A config load re-sends the current mode. Only a different mode closes the port. */
            const char *requested = nullptr;
            for (int i = 0; i < n; ++i)
                if (states[i] == ISS_ON)
                    requested = names[i];
            Connection::Interface *active = getActiveConnection();
            const bool sameMode = requested != nullptr && active != nullptr && active->name() == requested;
            if (isConnected() && !sameMode)
            {
                LOG_INFO("Closing the open port before changing connection mode.");
                Disconnect();
                setConnected(false, IPS_IDLE);
                updateProperties();
            }
            const bool ok = INDI::Telescope::ISNewSwitch(dev, name, states, names, n);
            if (tcpConnection != nullptr && getActiveConnection() == tcpConnection)
                useControllerAddressForTcp();
            return ok;
        }
        if (propsDefined_ && QKeySP.isNameMatch(name))
        {
            /* KSq1 stores which function the hand controller's Q key runs. It does not
               move the mount, so Setup Arm and a stopped mount are not required.
               The controller keeps the assignment. A config load must not write it back. */
            if (isConfigLoading())
            {
                showQKey(qKeyState());
                return true;
            }
            const std::string previous = qKey_;
            const bool previousUnreadable = qKeyUnreadable_;
            /* update() rejects a 1-of-many message with no switch on and puts the old
               choice back as Idle. That is still a rejected change. */
            const bool accepted = QKeySP.update(states, names, n);
            const int index = QKeySP.findOnSwitchIndex();
            if (!accepted || index < 0 || index >= atcl::kQuickKeyFunctionCount)
            {
                qKey_ = previous;
                qKeyUnreadable_ = previousUnreadable;
                showQKey(IPS_ALERT);
                LOG_ERROR("Q Key was not changed. Select one function.");
                return true;
            }
            const char *value = atcl::kQuickKeyFunctions[index];
            /* previous is the last value this driver read. Maestro can change KSq1 after that.
               Read KGq1 before skipping the write, and write when the controller differs. */
            if (previous == value)
            {
                std::string live;
                if (readText(atcl::kGetQuickKey, live) && live == value)
                {
                    qKeyUnreadable_ = false;
                    showQKey(IPS_OK);
                    return true;
                }
            }
            if (!execOk(atcl::kSetQuickKey, value))
            {
                qKey_ = previous;
                qKeyUnreadable_ = previousUnreadable;
                showQKey(IPS_ALERT);
                LOG_ERROR("Q Key was not changed.");
                return true;
            }
            std::string readback;
            if (!readText(atcl::kGetQuickKey, readback))
            {
                qKey_.clear();
                qKeyUnreadable_ = true;
                showQKey(IPS_ALERT);
                LOG_ERROR("Q Key was written but the controller did not report it back.");
                return true;
            }
            if (atcl::quickKeyIndex(readback.c_str()) < 0)
            {
                qKey_.clear();
                qKeyUnreadable_ = true;
                showQKey(IPS_ALERT);
                LOGF_ERROR("Q Key reported '%s', which is not a known function.", readback.c_str());
                return true;
            }
            qKey_ = readback;
            qKeyUnreadable_ = false;
            if (readback != value)
            {
                showQKey(IPS_ALERT);
                LOGF_ERROR("Q Key was set to %s, but the controller reported %s.", value, readback.c_str());
                return true;
            }
            showQKey(IPS_OK);
            return true;
        }
        if (AlignTypeSP.isNameMatch(name))
        {
            const std::string previous = alignType_;
            AlignTypeSP.update(states, names, n);
            const int index = AlignTypeSP.findOnSwitchIndex();
            const char *wire = index == 1 ? "AltAz" : "Polar";
            if (index < 0 || !execOk(atcl::kSetAlignType, wire) || !readText(atcl::kGetAlignType, alignType_))
            {
                alignType_ = previous;
                AlignTypeSP.reset();
                if (previous == "AltAz")
                    AlignTypeSP[1].setState(ISS_ON);
                else if (previous == "Polar")
                    AlignTypeSP[0].setState(ISS_ON);
                AlignTypeSP.setState(IPS_ALERT);
                AlignTypeSP.apply();
                LOG_ERROR("Alignment type was rejected. Polar and AltAz are the choices.");
                return true;
            }
            AlignTypeSP.setState(IPS_OK);
            AlignTypeSP.apply();
            LOGF_INFO("Alignment type set to %s.", alignType_.c_str());
            return true;
        }
        if (CalBlockSP.isNameMatch(name))
        {
            const std::string previous = calBlocking_;
            CalBlockSP.update(states, names, n);
            const bool yes = CalBlockSP[0].getState() == ISS_ON;
            if (!execOk(atcl::kSetCalBlocking, yes ? "Yes" : "No"))
            {
                CalBlockSP.reset();
                CalBlockSP[isYes(previous) ? 0 : 1].setState(ISS_ON);
                CalBlockSP.setState(IPS_ALERT);
                CalBlockSP.apply();
                LOG_ERROR("Calibration blocking was rejected.");
                return true;
            }
            calBlocking_ = yes ? "Yes" : "No";
            CalBlockSP.setState(IPS_OK);
            CalBlockSP.apply();
            LOGF_INFO("Calibration blocking is %s.", calBlocking_.c_str());
            return true;
        }
        if (HomeDirXSP.isNameMatch(name) || HomeDirYSP.isNameMatch(name))
        {
            const bool axisX = HomeDirXSP.isNameMatch(name);
            INDI::PropertySwitch &sp = axisX ? HomeDirXSP : HomeDirYSP;
            const std::string previous = axisX ? homeDirX_ : homeDirY_;
            sp.update(states, names, n);
            const int index = sp.findOnSwitchIndex();
            const char *wire = index == 1 ? "Negative" : "Positive";
            const char *mnemonic = axisX ? atcl::kSetHomeDirX : atcl::kSetHomeDirY;
            if (index < 0 || !execOk(mnemonic, wire))
            {
                sp.reset();
                sp[previous == "Negative" ? 1 : 0].setState(ISS_ON);
                sp.setState(IPS_ALERT);
                sp.apply();
                LOG_ERROR("Home seek direction was rejected.");
                return true;
            }
            if (axisX)
                homeDirX_ = wire;
            else
                homeDirY_ = wire;
            std::string discovered;
            if (readText(atcl::kGetHomeDiscovered, discovered))
                homeDiscovered_ = isYes(discovered) ? "Yes" : "No";
            sp.setState(IPS_OK);
            sp.apply();
            LOGF_INFO("Home seek direction %s is %s. Changing it clears HomeDiscovered.", axisX ? "X" : "Y", wire);
            return true;
        }
        if (ConsistSP.isNameMatch(name))
        {
            const bool previous = consistOn_;
            ConsistSP.update(states, names, n);
            const bool yes = ConsistSP[0].getState() == ISS_ON;
            if (!execOk(atcl::kSetConsistApproach, yes ? "Yes" : "No"))
            {
                ConsistSP.reset();
                ConsistSP[previous ? 0 : 1].setState(ISS_ON);
                ConsistSP.setState(IPS_ALERT);
                ConsistSP.apply();
                LOG_ERROR("Consistent approach was rejected.");
                return true;
            }
            consistOn_ = yes;
            ConsistSP.setState(IPS_OK);
            ConsistSP.apply();
            LOGF_INFO("Consistent approach is %s.", yes ? "on" : "off");
            return true;
        }
        if (ConsistDecSP.isNameMatch(name))
        {
            const std::string previous = consistDec_;
            ConsistDecSP.update(states, names, n);
            const int index = ConsistDecSP.findOnSwitchIndex();
            const char *wire = index == 1 ? "South" : "North";
            if (index < 0 || !execOk(atcl::kSetConsistDec, wire))
            {
                ConsistDecSP.reset();
                ConsistDecSP[previous == "South" ? 1 : 0].setState(ISS_ON);
                ConsistDecSP.setState(IPS_ALERT);
                ConsistDecSP.apply();
                LOG_ERROR("Consistent-approach declination direction was rejected.");
                return true;
            }
            consistDec_ = wire;
            ConsistDecSP.setState(IPS_OK);
            ConsistDecSP.apply();
            LOGF_INFO("Consistent-approach declination direction is %s.", wire);
            return true;
        }
        if (SiteSelectSP.isNameMatch(name))
        {
            const int previous = siteNumber_;
            SiteSelectSP.update(states, names, n);
            const int index = SiteSelectSP.findOnSwitchIndex();
            const int site = index + 1;
            if (index < 0 || !execOk(atcl::kSelectSite, std::to_string(site)))
            {
                SiteSelectSP.reset();
                if (previous >= 1 && previous <= 7)
                    SiteSelectSP[static_cast<size_t>(previous - 1)].setState(ISS_ON);
                SiteSelectSP.setState(IPS_ALERT);
                SiteSelectSP.apply();
                LOG_ERROR("Selecting that site was rejected.");
                return true;
            }
            siteNumber_ = site;
            readSiteFields();
            publishSiteControls();
            LOGF_INFO("Site %d is selected.", site);
            return true;
        }
        if (AvoidanceSP.isNameMatch(name))
        {
            if (const char *why = setupWriteBlocked(false))
            {
                AvoidanceSP.setState(IPS_ALERT);
                AvoidanceSP.apply();
                LOGF_WARN("Meridian avoidance not changed. %s", why);
                return true;
            }
            const std::string previous = avoidance_;
            AvoidanceSP.update(states, names, n);
            const int index = AvoidanceSP.findOnSwitchIndex();
            const char *wire = index >= 0 ? AvoidanceSP[index].getName() : "";
            if (index < 0 || !execOk(atcl::kSetAvoidance, wire))
            {
                AvoidanceSP.reset();
                for (size_t i = 0; i < AvoidanceSP.count(); ++i)
                {
                    if (previous == AvoidanceSP[i].getName())
                        AvoidanceSP[i].setState(ISS_ON);
                }
                AvoidanceSP.setState(IPS_ALERT);
                AvoidanceSP.apply();
                LOG_ERROR("Meridian avoidance was rejected. The previous method is restored.");
                return true;
            }
            avoidance_ = wire;
            AvoidanceSP.setState(IPS_OK);
            AvoidanceSP.apply();
            LOGF_INFO("Meridian avoidance set to %s.", wire);
            return true;
        }
        for (int c = 0; c < atcl::kChoiceCount; ++c)
        {
            INDI::PropertySwitch &sp = choiceProperty(c);
            if (!sp.isNameMatch(name))
                continue;
            if (const char *why = setupWriteBlocked(true))
            {
                sp.setState(IPS_ALERT);
                sp.apply();
                LOGF_WARN("%s not changed. %s", atcl::kChoiceFields[c].label, why);
                return true;
            }
            const std::string previous = choiceValue_[c];
            sp.update(states, names, n);
            const int index = sp.findOnSwitchIndex();
            const char *wire = index == 0 ? atcl::kChoiceFields[c].first : atcl::kChoiceFields[c].second;
            if (index < 0 || !execOk(atcl::kChoiceFields[c].setMnem, wire))
            {
                sp.reset();
                const bool first = previous.empty() || previous == atcl::kChoiceFields[c].first;
                sp[first ? 0 : 1].setState(ISS_ON);
                sp.setState(IPS_ALERT);
                sp.apply();
                LOG_ERROR("That choice was rejected. The previous value is restored.");
                return true;
            }
            choiceValue_[c] = wire;
            sp.setState(IPS_OK);
            sp.apply();
            LOGF_INFO("%s set to %s.", atcl::kChoiceFields[c].label, wire);
            return true;
        }
        if (GpsTimeSP.isNameMatch(name) || GpsPositionSP.isNameMatch(name))
        {
            const bool time = GpsTimeSP.isNameMatch(name);
            INDI::PropertySwitch &sp = time ? GpsTimeSP : GpsPositionSP;
            const bool previous = time ? gpsTimeOn_ : gpsPositionOn_;
            sp.update(states, names, n);
            const bool on = sp[0].getState() == ISS_ON;
            const char *mnemonic = time ? atcl::kSetGpsTimeEnabled : atcl::kSetGpsPositionEnabled;
            if (!execOk(mnemonic, on ? "Yes" : "No"))
            {
                sp.reset();
                sp[previous ? 0 : 1].setState(ISS_ON);
                sp.setState(IPS_ALERT);
                sp.apply();
                LOG_ERROR(time ? "GPS time was rejected. The previous setting is restored."
                          : "GPS position was rejected. The previous setting is restored.");
                return true;
            }
            readGps();
            publishGps();
            if (time)
                LOG_INFO(on ? "GPS time is on. The controller clock follows the GPS."
                         : "GPS time is off. The controller clock chip keeps the time.");
            else
                LOG_INFO(on ? "GPS position is on. Elevation follows the GPS height."
                         : "GPS position is off. Latitude, longitude, and elevation are left as they are.");
            return true;
        }
        if (SyncModeSP.isNameMatch(name))
        {
            SyncModeSP.update(states, names, n);
            if (SyncModeSP[1].getState() == ISS_ON)
                syncMode_ = SyncMode::Calibrate;
            else if (SyncModeSP[2].getState() == ISS_ON)
                syncMode_ = SyncMode::Align;
            else
                syncMode_ = SyncMode::Auto;
            SyncModeSP.setState(IPS_OK);
            SyncModeSP.apply();
            return true;
        }
        if (TimePolicySP.isNameMatch(name))
        {
            TimePolicySP.update(states, names, n);
            pushTime_ = TimePolicySP[1].getState() == ISS_ON;
            TimePolicySP.setState(IPS_OK);
            TimePolicySP.apply();
            LOGF_INFO("Time policy: %s.", pushTime_ ? "push to controller" : "read only");
            return true;
        }
        if (LocationPolicySP.isNameMatch(name))
        {
            LocationPolicySP.update(states, names, n);
            pushLocation_ = LocationPolicySP[1].getState() == ISS_ON;
            LocationPolicySP.setState(IPS_OK);
            LocationPolicySP.apply();
            LOGF_INFO("Location policy: %s.", pushLocation_ ? "push to selected site" : "read only");
            return true;
        }
        if (DisconnectPolicySP.isNameMatch(name))
        {
            DisconnectPolicySP.update(states, names, n);
            stopOnDisconnect_ = DisconnectPolicySP[1].getState() == ISS_ON;
            DisconnectPolicySP.setState(IPS_OK);
            DisconnectPolicySP.apply();
            return true;
        }
        if (propsDefined_ && EstopSP.isNameMatch(name))
        {
            EstopSP.reset();
            execOk(atcl::kKillAll);
            manualNs_ = false;
            manualWe_ = false;
            abortEscalationArmed_ = false;
            trackRate_ = "Drift";
            homePhase_ = HomePhase::Idle;
            sawHomeAnchor_ = false;
            homeClockArmed_ = false;
            finishAlignmentAction(false);
            if (TrackState == SCOPE_SLEWING || TrackState == SCOPE_PARKING)
                TrackState = SCOPE_IDLE;
            EstopSP.setState(IPS_ALERT);
            EstopSP.apply();
            LOG_WARN("KILL ALL MOTION. All motion killed and track rate set to Drift.");
            return true;
        }
        if (propsDefined_ && VerifyActionSP.isNameMatch(name))
        {
            VerifyActionSP.update(states, names, n);
            const bool ok = VerifyActionSP[0].getState() == ISS_ON;
            VerifyActionSP.reset();
            if (verifyPending_)
            {
                execOk(ok ? atcl::kVerifyOk : atcl::kVerifyCancel);
                verifyPending_ = false;
                verifyText_.clear();
                showVerifyPrompt();
                LOGF_INFO("Verify %s.", ok ? "OK" : "Cancel");
            }
            VerifyActionSP.setState(IPS_OK);
            VerifyActionSP.apply();
            return true;
        }
        if (propsDefined_ && GotoOrientSP.isNameMatch(name))
        {
            GotoOrientSP.update(states, names, n);
            const int index = GotoOrientSP.findOnSwitchIndex();
            const char *label = index >= 0 ? GotoOrientSP[index].getName() : "Current";
            if (!execOk(atcl::kSetGotoOrient, label))
            {
                GotoOrientSP.setState(IPS_ALERT);
                GotoOrientSP.apply();
                return true;
            }
            gotoOrient_ = label;
            GotoOrientSP.setState(IPS_OK);
            GotoOrientSP.apply();
            return true;
        }
        if (propsDefined_ && GotoBlocksAgSP.isNameMatch(name))
        {
            GotoBlocksAgSP.update(states, names, n);
            const bool yes = GotoBlocksAgSP[0].getState() == ISS_ON;
            if (!execOk(atcl::kSetGotoBlocksAg, yes ? "Yes" : "No"))
            {
                GotoBlocksAgSP.setState(IPS_ALERT);
                GotoBlocksAgSP.apply();
                return true;
            }
            GotoBlocksAgSP.setState(IPS_OK);
            GotoBlocksAgSP.apply();
            return true;
        }
        for (const bool pointing :
                {
                    true, false
                })
        {
            INDI::PropertySwitch &sp = pointing ? PointingFileSP : SettingsFileSP;
            if (!propsDefined_ || !sp.isNameMatch(name))
                continue;
            sp.update(states, names, n);
            const int which = sp.findOnSwitchIndex();
            sp.reset();
            const std::string &path = pointing ? pointingPath_ : settingsPath_;
            bool ok = false;
            if (which == 0)
                ok = saveSettingsFile(path, pointing);
            else if (which == 1)
            {
                /* A full file holds motors, encoders, gearing, and hard limits, so it needs the Setup arm. */
                const char *why = verifyPending_ ? "Answer the controller's question on the ATCS tab first."
                                  : setupWriteBlocked(!pointing);
                if (why != nullptr)
                    LOGF_WARN("The file was not loaded. %s", why);
                else
                    ok = loadSettingsFile(path, pointing);
            }
            sp.setState(ok ? IPS_OK : IPS_ALERT);
            sp.apply();
            return true;
        }
        if (propsDefined_ && SetupArmSP.isNameMatch(name))
        {
            SetupArmSP.update(states, names, n);
            SetupArmSP.setState(IPS_OK);
            SetupArmSP.apply();
            if (SetupArmSP[1].getState() == ISS_ON)
                LOG_WARN("Setup writes are armed until you switch this off or disconnect.");
            return true;
        }
        if (propsDefined_ && FaultConfirmSP.isNameMatch(name))
        {
            FaultConfirmSP.update(states, names, n);
            FaultConfirmSP.setState(IPS_OK);
            FaultConfirmSP.apply();
            return true;
        }
        if (propsDefined_ && FaultClearSP.isNameMatch(name))
        {
            FaultClearSP.reset();
            if (FaultConfirmSP[1].getState() != ISS_ON)
            {
                LOG_WARN("Arm ATCS_FAULT_CONFIRM before clearing event faults.");
                FaultClearSP.setState(IPS_ALERT);
            }
            else if (execOk(atcl::kClearEventFaults))
            {
                FaultClearSP.setState(IPS_OK);
                FaultConfirmSP.reset();
                FaultConfirmSP[0].setState(ISS_ON);
                FaultConfirmSP.apply();
                LOG_INFO("Event faults cleared (stall, overcurrent, overspeed).");
            }
            else
                FaultClearSP.setState(IPS_ALERT);
            FaultClearSP.apply();
            return true;
        }
        if (propsDefined_ && AlignConfirmSP.isNameMatch(name))
        {
            AlignConfirmSP.update(states, names, n);
            AlignConfirmSP.setState(IPS_OK);
            AlignConfirmSP.apply();
            return true;
        }
        if (propsDefined_ && AlignActionSP.isNameMatch(name))
        {
            AlignActionSP.reset();
            if (AlignConfirmSP[1].getState() != ISS_ON)
            {
                LOG_WARN("Arm ATCS_ALIGN_CONFIRM before voiding alignment.");
                AlignActionSP.setState(IPS_ALERT);
            }
            else if (execOk(atcl::kAlignVoid))
            {
                if (!refreshAlignState())
                {
                    alignState_ = "NotAligned";
                    LOG_WARN("Alignment void was accepted, but AGas could not be read. Showing NotAligned.");
                }
                AlignConfirmSP.reset();
                AlignConfirmSP[0].setState(ISS_ON);
                AlignConfirmSP.apply();
                publishUnalignedCoords(true);
                LOG_WARN("Alignment voided.");
                AlignActionSP.setState(IPS_OK);
            }
            else
                AlignActionSP.setState(IPS_ALERT);
            AlignActionSP.apply();
            return true;
        }
        if (propsDefined_ && AlignActionsSP.isNameMatch(name))
        {
            AlignActionsSP.update(states, names, n);
            const int which = AlignActionsSP.findOnSwitchIndex();
            AlignActionsSP.reset();
            bool ok = false;
            if (which == 0)
            {
                homeAlignAfterSeek_ = true;
                const IPState home = ExecuteHomeAction(HOME_FIND);
                if (home != IPS_BUSY)
                    homeAlignAfterSeek_ = false;
                AlignActionsSP.setState(home);
                AlignActionsSP.apply();
                return true;
            }
            if (which == 1)
            {
                std::string atHome;
                if (!readText(atcl::kGetAtHome, atHome))
                    LOG_WARN("Could not read AtHome (AGah).");
                else if (!isYes(atHome))
                    LOG_WARN("The mount is not at home (AGah is not Yes). Use Find home and align.");
                else if ((ok = execOk(atcl::kAlignFromHome)))
                {
                    if (!refreshAlignState())
                        LOG_WARN("Align from home was accepted, but AGas could not be read.");
                    else
                        LOGF_INFO("Align from home sent. Alignment state is %s.", alignState_.c_str());
                }
            }
            else if (which == 2)
            {
                if ((ok = execOk(atcl::kAlignFromLast)))
                {
                    if (!refreshAlignState())
                        LOG_WARN("Align from last position was accepted, but AGas could not be read.");
                    else
                        LOGF_INFO("Align from last position sent. Alignment state is %s.", alignState_.c_str());
                }
            }
            else if (which == 3)
            {
                if ((ok = execOk(atcl::kAlignFromStart)))
                {
                    if (!refreshAlignState())
                        LOG_WARN("Align from starting position was accepted, but AGas could not be read.");
                    else if (alignState_ != "Preliminary")
                        LOGF_WARN("Align from starting position left the alignment state at %s. Expected Preliminary.",
                                  alignState_.c_str());
                    else
                        LOG_INFO("Align from starting position sent. Alignment state is Preliminary.");
                }
            }
            else
                LOG_WARN("No alignment action was selected.");
            if (ok && alignState_ == "NotAligned")
                publishUnalignedCoords();
            AlignActionsSP.setState(ok ? IPS_OK : IPS_ALERT);
            AlignActionsSP.apply();
            return true;
        }
        if (propsDefined_ && StartPosSP.isNameMatch(name))
        {
            StartPosSP.update(states, names, n);
            const int index = StartPosSP.findOnSwitchIndex();
            if (index < 0 || index >= atcl::kNonFullStartPositionCount)
            {
                StartPosSP.setState(IPS_ALERT);
                StartPosSP.apply();
                return true;
            }
            const char *wire = atcl::kNonFullStartPositions[index].wire;
            if (!execOk(atcl::kSetStartPosNonFull, wire))
            {
                StartPosSP.setState(IPS_ALERT);
                StartPosSP.apply();
                return true;
            }
            startPosition_ = wire;
            StartPosSP.setState(IPS_OK);
            StartPosSP.apply();
            LOGF_INFO("Starting position set to %s.", wire);
            return true;
        }
        if (propsDefined_ && AlignAltAzSP.isNameMatch(name))
        {
            AlignAltAzSP.reset();
            const double alt = AlignAltAzNP[0].getValue();
            const double az = AlignAltAzNP[1].getValue();
            const std::string altText = atcl::formatSigned2(alt);
            const std::string azText = atcl::formatUnsigned3(az);
            bool ok = execOk(atcl::kSetTargetAlt, altText) && execOk(atcl::kSetTargetAz, azText) &&
                      execOk(atcl::kAlignFromAltAz);
            if (ok)
            {
                if (!refreshAlignState())
                    LOG_WARN("Alt/Az align was accepted, but AGas could not be read.");
                else
                    LOGF_INFO("Alt/Az align sent (%s, %s). Alignment state is %s.",
                              altText.c_str(), azText.c_str(), alignState_.c_str());
                if (alignState_ == "NotAligned")
                    publishUnalignedCoords();
            }
            AlignAltAzSP.setState(ok ? IPS_OK : IPS_ALERT);
            AlignAltAzSP.apply();
            return true;
        }
        if (propsDefined_ && HomeConfirmSP.isNameMatch(name))
        {
            HomeConfirmSP.update(states, names, n);
            HomeConfirmSP.setState(IPS_OK);
            HomeConfirmSP.apply();
            return true;
        }
        if (propsDefined_ && HomeDiscoverSP.isNameMatch(name))
        {
            HomeDiscoverSP.reset();
            if (HomeConfirmSP[1].getState() != ISS_ON)
            {
                LOG_ERROR("Home discover moves the mount. Set 'I am at the telescope' first.");
                HomeDiscoverSP.setState(IPS_ALERT);
            }
            else if (execOk(atcl::kHomeDiscover))
            {
                HomeDiscoverSP.setState(IPS_OK);
                LOG_WARN("Home discover started. Stay at the telescope. Find home and align is the button that aligns after a seek.");
            }
            else
                HomeDiscoverSP.setState(IPS_ALERT);
            HomeDiscoverSP.apply();
            return true;
        }
        if (HomeSP.isNameMatch(name))
        {
            /* Handled here so a parked mount still slews home. The base class refuses that. */
            HomeSP.update(states, names, n);
            if (HomeSP.findOnSwitchIndex() < 0)
            {
                if (homePhase_ != HomePhase::Idle)
                    Abort();
                HomeSP.reset();
                HomeSP.setState(IPS_IDLE);
                HomeSP.apply();
                return true;
            }
            homeAlignAfterSeek_ = false;
            const IPState home = ExecuteHomeAction(HOME_FIND);
            if (home != IPS_BUSY)
            {
                homeAlignAfterSeek_ = false;
                HomeSP.reset();
                HomeSP.setState(home);
                HomeSP.apply();
            }
            return true;
        }
        if (PECStateSP.isNameMatch(name))
        {
            PECStateSP.update(states, names, n);
            const bool on = PECStateSP[PEC_ON].getState() == ISS_ON;
            if (on && !isYes(pecTrained_))
            {
                LOG_ERROR("PEC is not trained. Playback was not enabled.");
                /* setPECState does not redraw the switch when playback was already off. */
                PECStateSP.reset();
                PECStateSP[PEC_OFF].setState(ISS_ON);
                PECStateSP.setState(IPS_OK);
                PECStateSP.apply();
                setPECState(PEC_OFF);
                return true;
            }
            /* A config load resends the saved playback switch. Skip SetPec when the controller matches. */
            if (isConfigLoading() && reportedPecMatches(on))
            {
                pecEnabled_ = on ? "Yes" : "No";
                setPECState(on ? PEC_ON : PEC_OFF);
                return true;
            }
            if (!execOk(atcl::kSetPec, on ? "Yes" : "No"))
            {
                setPECState(isYes(pecEnabled_) ? PEC_ON : PEC_OFF);
                return true;
            }
            pecEnabled_ = on ? "Yes" : "No";
            setPECState(on ? PEC_ON : PEC_OFF);
            return true;
        }
        if (RefractionSourceSP.isNameMatch(name))
        {
            const bool was = refractionFromWeather();
            RefractionSourceSP.update(states, names, n);
            RefractionSourceSP.setState(IPS_OK);
            RefractionSourceSP.apply();
            const bool now = refractionFromWeather();
            if (now && !was)
            {
                resetWeatherTracking();
                if (!isConfigLoading())
                    LOG_INFO("Refraction source is the weather station.");
                pushWeather();
            }
            else if (!now && was && !isConfigLoading())
                LOG_INFO("Refraction source is manual.");
            return true;
        }
        if (WeatherPressureSP.isNameMatch(name))
        {
            const bool wasSea = seaLevelPressure();
            WeatherPressureSP.update(states, names, n);
            WeatherPressureSP.setState(IPS_OK);
            WeatherPressureSP.apply();
            if (seaLevelPressure() == wasSea)
                return true;
            resetWeatherTracking();
            if (!isConfigLoading())
            {
                if (seaLevelPressure())
                {
                    LOG_INFO("Weather pressure is sea-level (QNH). It is converted to station pressure.");
                    if (LocationNP[LOCATION_ELEVATION].getValue() == 0.0)
                    {
                        weatherElevWarned_ = true;
                        LOG_WARN("Sea-level pressure is selected and site elevation is 0 m. Set the site "
                                 "elevation, or the sea-level value is used as station pressure.");
                    }
                }
                else
                    LOG_INFO("Weather pressure is local station pressure.");
            }
            if (refractionFromWeather())
                pushWeather();
            return true;
        }
    }
    return INDI::Telescope::ISNewSwitch(dev, name, states, names, n);
}

void ATCS::saveNetworkField(const INDI::PropertyText &tp)
{
    if (!saveConfig(true, tp.getName()))
        LOGF_ERROR("Could not save %s.", tp.getLabel());
    else
        LOGF_INFO("%s saved.", tp.getLabel());
}

bool ATCS::writeNetworkText(INDI::PropertyText &tp, char *texts[], char *names[], int n, const char *setter,
                            bool passcode)
{
    const std::string previous = tp[0].getText() != nullptr ? tp[0].getText() : "";
    tp.update(texts, names, n);
    const char *raw = tp[0].getText();
    const std::string typed = atcl::trim(raw != nullptr ? raw : "");
    uint32_t parsed = 0;
    const bool valid = passcode ? parsePasscode(typed, parsed) : isDottedQuad(typed);
    if (!valid)
    {
        tp.setState(IPS_ALERT);
        tp.apply();
        return true;
    }

    if (isConfigLoading())
    {
        /* Ekos loads the saved configuration at startup. That restores the fields and never
           writes the controller, whichever connection is in use. */
        if (passcode)
            netPasscode_ = parsed;
        tp[0].setText(typed.c_str());
        tp.setState(IPS_OK);
        tp.apply();
        return true;
    }

    const bool serialLive = isConnected() && session_ && serialConnection != nullptr &&
                            getActiveConnection() == serialConnection;
    if (!serialLive)
    {
        /* The passcode has to be set before the TCP socket opens. Address, subnet, and gateway
           are controller settings and are only written over USB. */
        if (passcode)
        {
            netPasscode_ = parsed;
            tp[0].setText(typed.c_str());
            tp.setState(IPS_OK);
            tp.apply();
            saveNetworkField(tp);
            return true;
        }
        tp[0].setText(previous.c_str());
        tp.setState(IPS_ALERT);
        tp.apply();
        LOG_WARN("Connect over USB before writing the controller address, subnet, or gateway.");
        return true;
    }

    std::string outgoing = typed;
    if (passcode)
    {
        char wire[16];
        std::snprintf(wire, sizeof(wire), "0x%08X", static_cast<unsigned>(parsed));
        outgoing = wire;
    }
    if (!execOk(setter, outgoing))
    {
        tp[0].setText(previous.c_str());
        tp.setState(IPS_ALERT);
        tp.apply();
        return true;
    }
    if (passcode)
        netPasscode_ = parsed;
    tp[0].setText(typed.c_str());
    tp.setState(IPS_OK);
    tp.apply();
    LOGF_INFO("ATCS network %s could not be read back", setter);
    LOG_INFO("Power-cycle the controller before Ethernet will answer.");
    saveNetworkField(tp);
    return true;
}

bool ATCS::ISSnoopDevice(XMLEle *root)
{
    /* WeatherInterface defines WEATHER_PARAMETERS as Ok with every element at 0
       before the first reading. That defNumberVector is not a sample: 0 °C would
       be sent and the 5-minute hold would hide the real update that follows. */
    if (root != nullptr)
    {
        const char *tag = tagXMLEle(root);
        if (tag != nullptr && std::strcmp(tag, "setNumberVector") == 0)
            ingestWeather(root);
        else if (tag != nullptr && std::strcmp(tag, "delProperty") == 0)
            clearDeletedWeather(root);
    }
    /* These two properties are the GPS snoops. Ignore them so an external GPS
       cannot replace the controller clock or site. Dome park still reaches the base. */
    if (root != nullptr)
    {
        const char *propName = findXMLAttValu(root, "name");
        if (propName != nullptr && (std::strcmp(propName, "GEOGRAPHIC_COORD") == 0 || std::strcmp(propName, "TIME_UTC") == 0))
            return true;
    }
    return INDI::Telescope::ISSnoopDevice(root);
}

bool ATCS::ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n)
{
    if (dev != nullptr && std::strcmp(dev, getDeviceName()) == 0)
    {
        if (ActiveDeviceTP.isNameMatch(name))
        {
            const char *before = weatherDeviceName();
            const std::string previous = before != nullptr ? before : "";
            ActiveDeviceTP.update(texts, names, n);
            if (ActiveDeviceTP.count() > ACTIVE_GPS)
                ActiveDeviceTP[ACTIVE_GPS].setText("");
            ActiveDeviceTP.setState(IPS_OK);
            ActiveDeviceTP.apply();
            if (ActiveDeviceTP.count() > ACTIVE_DOME)
            {
                IDSnoopDevice(ActiveDeviceTP[ACTIVE_DOME].getText(), "DOME_PARK");
                IDSnoopDevice(ActiveDeviceTP[ACTIVE_DOME].getText(), "DOME_SHUTTER");
            }
            const char *after = weatherDeviceName();
            const std::string current = after != nullptr ? after : "";
            if (previous != current)
            {
                weatherObs_ = {};
                resetWeatherTracking();
            }
            watchWeather();
            if (refractionFromWeather())
                pushWeather();
            saveConfig(ActiveDeviceTP);
            return true;
        }
        if (NetAddressTP.isNameMatch(name))
            return writeNetworkText(NetAddressTP, texts, names, n, "HSi4", false);
        if (NetSubnetTP.isNameMatch(name))
            return writeNetworkText(NetSubnetTP, texts, names, n, "HSs4", false);
        if (NetGatewayTP.isNameMatch(name))
            return writeNetworkText(NetGatewayTP, texts, names, n, "HSg4", false);
        if (NetPasscodeTP.isNameMatch(name))
            return writeNetworkText(NetPasscodeTP, texts, names, n, "HSap", true);
    }
    if (dev != nullptr && std::strcmp(dev, getDeviceName()) == 0 && SiteNameTP.isNameMatch(name))
    {
        const std::string previous = siteName_;
        SiteNameTP.update(texts, names, n);
        const std::string cleaned = atcl::sanitizeUserString(SiteNameTP[0].getText(), 14);
        if (cleaned.empty() || !execOk(atcl::siteSetMnemonic('n', siteNumber_).c_str(), cleaned))
        {
            siteName_ = previous;
            SiteNameTP[0].setText(previous.c_str());
            SiteNameTP.setState(IPS_ALERT);
            SiteNameTP.apply();
            LOG_ERROR("Site name was rejected. It must be 1 to 14 characters.");
            return true;
        }
        siteName_ = cleaned;
        SiteNameTP[0].setText(cleaned.c_str());
        SiteNameTP.setState(IPS_OK);
        SiteNameTP.apply();
        LOGF_INFO("Site %d name is %s.", siteNumber_, siteName_.c_str());
        return true;
    }
    for (const bool pointing :
            {
                true, false
            })
    {
        INDI::PropertyText &tp = pointing ? PointingFileTP : SettingsFileTP;
        if (dev == nullptr || std::strcmp(dev, getDeviceName()) != 0 || !propsDefined_ || !tp.isNameMatch(name))
            continue;
        tp.update(texts, names, n);
        (pointing ? pointingPath_ : settingsPath_) = tp[0].getText();
        tp.setState(IPS_OK);
        tp.apply();
        return true;
    }
    return INDI::Telescope::ISNewText(dev, name, texts, names, n);
}

void ATCS::ensureActiveWeather()
{
    if (ActiveDeviceTP.findWidgetByName("ACTIVE_WEATHER") != nullptr)
        return;
    const int index = static_cast<int>(ActiveDeviceTP.count());
    ActiveDeviceTP.resize(static_cast<size_t>(index) + 1);
    ActiveDeviceTP[index].fill("ACTIVE_WEATHER", "Weather", "");
    char saved[MAXINDINAME];
    if (IUGetConfigText(getDeviceName(), "ACTIVE_DEVICES", "ACTIVE_WEATHER", saved, sizeof(saved)) == 0)
        ActiveDeviceTP[index].setText(saved);
}

const char *ATCS::weatherDeviceName() const
{
    const auto *widget = ActiveDeviceTP.findWidgetByName("ACTIVE_WEATHER");
    if (widget == nullptr)
        return nullptr;
    return widget->getText();
}

void ATCS::watchWeather()
{
    const char *name = weatherDeviceName();
    if (name == nullptr || name[0] == '\0')
        return;
    IDSnoopDevice(name, "WEATHER_PARAMETERS");
}

bool ATCS::refractionFromWeather() const
{
    return RefractionSourceSP.count() > 1 && RefractionSourceSP[1].getState() == ISS_ON;
}

bool ATCS::seaLevelPressure() const
{
    return WeatherPressureSP.count() > 1 && WeatherPressureSP[1].getState() == ISS_ON;
}

void ATCS::resetWeatherTracking()
{
    weatherAttempted_ = false;
    weatherHaveTemp_ = false;
    weatherHavePres_ = false;
    weatherTemp_ = 0;
    weatherPres_ = 0;
    weatherNoted_ = nullptr;
    weatherElevWarned_ = false;
    weatherAttemptAt_ = {};
}

const char *ATCS::refractionSetter(const char *element) const
{
    for (int i = 0; i < atcl::kSetupFieldCount; ++i)
    {
        const atcl::SetupField &field = atcl::kSetupFields[i];
        if (std::strcmp(field.property, "ATCS_REFRACTION_SET") == 0 && std::strcmp(field.element, element) == 0)
            return field.setMnem;
    }
    return nullptr;
}

void ATCS::clearDeletedWeather(XMLEle *root)
{
    if (root == nullptr)
        return;
    const char *device = findXMLAttValu(root, "device");
    const char *want = weatherDeviceName();
    if (want == nullptr || want[0] == '\0' || device == nullptr || device[0] == '\0' || std::strcmp(device, want) != 0)
        return;
    /* No name attribute deletes every property of that device. A named
       delProperty deletes only that property. Either one drops the sample,
       so selecting Auto afterwards cannot send the station's last reading. */
    XMLAtt *nameAtt = findXMLAtt(root, "name");
    if (nameAtt != nullptr)
    {
        const char *name = valuXMLAtt(nameAtt);
        if (name == nullptr || std::strcmp(name, "WEATHER_PARAMETERS") != 0)
            return;
    }
    weatherObs_ = {};
    weatherNoted_ = nullptr;
}

void ATCS::ingestWeather(XMLEle *root)
{
    if (root == nullptr)
        return;
    if (std::strcmp(findXMLAttValu(root, "name"), "WEATHER_PARAMETERS") != 0)
        return;
    const char *device = findXMLAttValu(root, "device");
    const char *want = weatherDeviceName();
    if (want == nullptr || want[0] == '\0' || device == nullptr || std::strcmp(device, want) != 0)
        return;

    std::vector<atcl::WeatherElementView> elements;
    for (XMLEle *ep = nextXMLEle(root, 1); ep != nullptr; ep = nextXMLEle(root, 0))
    {
        const char *elemName = findXMLAttValu(ep, "name");
        if (elemName == nullptr || elemName[0] == '\0')
            continue;
        double value = 0;
        const bool numeric = parseSnoopNumber(pcdataXMLEle(ep), value);
        elements.push_back({elemName, value, numeric});
    }
    atcl::WeatherMessage message;
    message.state = findXMLAttValu(root, "state");
    message.elements = elements.data();
    message.count = static_cast<int>(elements.size());
    weatherObs_ = atcl::readWeatherMessage(message);
    pushWeather();
}

void ATCS::noteWeatherReject(const atcl::WeatherObservation &obs)
{
    if (!refractionFromWeather())
        return;
    const char *reasons[] = {obs.messageReject, obs.temperatureReject, obs.pressureReject};
    for (const char *reason : reasons)
    {
        if (reason == nullptr)
            continue;
        if (std::strcmp(reason, "alert") != 0 && std::strcmp(reason, "non-finite") != 0 &&
                std::strcmp(reason, "out-of-range") != 0 && std::strcmp(reason, "state") != 0)
            continue;
        if (reason == weatherNoted_)
            return;
        weatherNoted_ = reason;
        LOGF_WARN("Weather update ignored (%s).", reason);
        return;
    }
}

void ATCS::publishRefractionUpdate(bool pressure, double mb, bool temperature, double celsius)
{
    if (pressure)
    {
        pressure_ = mb;
        weatherHavePres_ = true;
        weatherPres_ = mb;
    }
    if (temperature)
    {
        temperature_ = celsius;
        weatherHaveTemp_ = true;
        weatherTemp_ = celsius;
    }
    for (int i = 0; i < atcl::kSetupFieldCount; ++i)
    {
        const atcl::SetupField &field = atcl::kSetupFields[i];
        if (std::strcmp(field.property, "ATCS_REFRACTION_SET") != 0)
            continue;
        if (pressure && std::strcmp(field.element, "PRESSURE") == 0)
            setupValue_[i] = mb;
        if (temperature && std::strcmp(field.element, "TEMPERATURE") == 0)
            setupValue_[i] = celsius;
    }
    if (!propsDefined_)
        return;
    for (int i = 0; i < static_cast<int>(RefractionNP.count()); ++i)
    {
        if (pressure && std::strcmp(RefractionNP[i].getName(), "PRESSURE") == 0)
            RefractionNP[i].setValue(mb);
        if (temperature && std::strcmp(RefractionNP[i].getName(), "TEMPERATURE") == 0)
            RefractionNP[i].setValue(celsius);
    }
    RefractionNP.setState(IPS_OK);
    RefractionNP.apply();
    for (int i = 0; i < static_cast<int>(RefractionSetNP.count()); ++i)
    {
        if (pressure && std::strcmp(RefractionSetNP[i].getName(), "PRESSURE") == 0)
            RefractionSetNP[i].setValue(mb);
        if (temperature && std::strcmp(RefractionSetNP[i].getName(), "TEMPERATURE") == 0)
            RefractionSetNP[i].setValue(celsius);
    }
    if (RefractionSetNP.count() > 0)
    {
        RefractionSetNP.setState(IPS_OK);
        RefractionSetNP.apply();
    }
}

void ATCS::switchRefractionToManual()
{
    if (!refractionFromWeather())
        return;
    RefractionSourceSP[0].setState(ISS_ON);
    RefractionSourceSP[1].setState(ISS_OFF);
    RefractionSourceSP.setState(IPS_OK);
    RefractionSourceSP.apply();
    LOG_INFO("Refraction source switched to manual.");
}

void ATCS::adoptRefractionBaseline()
{
    for (int i = 0; i < static_cast<int>(RefractionSetNP.count()); ++i)
    {
        if (std::strcmp(RefractionSetNP[i].getName(), "PRESSURE") == 0)
        {
            weatherHavePres_ = true;
            weatherPres_ = RefractionSetNP[i].getValue();
            pressure_ = weatherPres_;
        }
        else if (std::strcmp(RefractionSetNP[i].getName(), "TEMPERATURE") == 0)
        {
            weatherHaveTemp_ = true;
            weatherTemp_ = RefractionSetNP[i].getValue();
            temperature_ = weatherTemp_;
        }
    }
    weatherAttempted_ = true;
    weatherAttemptAt_ = std::chrono::steady_clock::now();
}

void ATCS::pushWeather()
{
    if (!isConnected() || !propsDefined_ || internal_ || seeking_ || (!session_ && !link_))
        return;
    atcl::WeatherObservation obs = weatherObs_;
    if (seaLevelPressure())
    {
        const double elevation = LocationNP[LOCATION_ELEVATION].getValue();
        const bool havePressure = obs.pressure || (obs.pressureReject != nullptr &&
                                  std::strcmp(obs.pressureReject, "out-of-range") == 0);
        if (havePressure && elevation == 0.0 && !weatherElevWarned_)
        {
            weatherElevWarned_ = true;
            LOG_WARN("Sea-level pressure is selected and site elevation is 0 m. Set the site "
                     "elevation, or the sea-level value is used as station pressure.");
        }
        if (havePressure)
            obs = atcl::seaLevelToStationPressure(obs, elevation);
    }
    atcl::WeatherGate gate;
    gate.automatic = refractionFromWeather();
    gate.attempted = weatherAttempted_;
    gate.secondsSinceAttempt = weatherAttempted_ ? secondsSince(weatherAttemptAt_) : 0;
    gate.haveTemperature = weatherHaveTemp_;
    gate.havePressure = weatherHavePres_;
    gate.temperatureC = weatherTemp_;
    gate.pressureMb = weatherPres_;
    const atcl::WeatherPush push = atcl::selectWeatherPush(obs, gate);
    if (!gate.automatic)
        return;
    noteWeatherReject(obs);
    if (!push.temperature && !push.pressure)
        return;
    if (setupWriteBlocked(false) != nullptr)
        return;

    bool wroteTemp = false;
    bool wrotePressure = false;
    if (push.temperature)
    {
        const char *mnem = refractionSetter("TEMPERATURE");
        wroteTemp = mnem != nullptr && execOk(mnem, atcl::formatRefractionTemperature(push.temperatureC));
        if (!wroteTemp)
            LOG_ERROR("Refraction temperature was rejected by the controller.");
    }
    if (push.pressure)
    {
        const char *mnem = refractionSetter("PRESSURE");
        wrotePressure = mnem != nullptr && execOk(mnem, atcl::formatRefractionPressure(push.pressureMb));
        if (!wrotePressure)
            LOG_ERROR("Refraction pressure was rejected by the controller.");
    }
    weatherAttempted_ = true;
    weatherAttemptAt_ = std::chrono::steady_clock::now();
    if (!wroteTemp && !wrotePressure)
        return;
    publishRefractionUpdate(wrotePressure, push.pressureMb, wroteTemp, push.temperatureC);
    if (obs.messageReject == nullptr && obs.temperatureReject == nullptr && obs.pressureReject == nullptr)
        weatherNoted_ = nullptr;
    const char *from = weatherDeviceName();
    if (from == nullptr || from[0] == '\0')
        from = "weather";
    if (wroteTemp && wrotePressure)
        LOGF_INFO("Refraction updated from %s: pressure %.2f mb, temperature %+.1f C.", from, push.pressureMb,
                  push.temperatureC);
    else if (wrotePressure)
        LOGF_INFO("Refraction pressure updated from %s: %.2f mb.", from, push.pressureMb);
    else
        LOGF_INFO("Refraction temperature updated from %s: %+.1f C.", from, push.temperatureC);
}

static std::unique_ptr<ATCS> atcs(new ATCS());
