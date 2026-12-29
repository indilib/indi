/*******************************************************************************
  Copyright(c) 2021 Chrysikos Efstathios. All rights reserved.

  Pegasus NYX

  This program is free software; you can redistribute it and/or modify it
  under the terms of the GNU General Public License as published by the Free
  Software Foundation; either version 2 of the License, or (at your option)
  any later version.

  This program is distributed in the hope that it will be useful, but WITHOUT
  ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
  more details.

  You should have received a copy of the GNU Library General Public License
  along with this library; see the file COPYING.LIB.  If not, write to
  the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
  Boston, MA 02110-1301, USA.

  The full GNU General Public License is included in this distribution in the
  file called LICENSE.
*******************************************************************************/

#include "lx200_pegasus_nyx101.h"
#include "lx200driver.h"
#include "indicom.h"
#include "connectionplugins/connectionserial.h"
#include <libnova/transform.h>

#include <cmath>
#include <cstring>
#include <stdio.h>
#include <termios.h>
#include <unistd.h>
#include <regex>

const char *SETTINGS_TAB  = "Settings";
const char *STATUS_TAB = "Status";

LX200NYX101::LX200NYX101()
{
    setVersion(2, 6);

    setLX200Capability(LX200_HAS_PULSE_GUIDING);

    SetTelescopeCapability(TELESCOPE_CAN_PARK |
                           TELESCOPE_CAN_SYNC |
                           TELESCOPE_CAN_GOTO |
                           TELESCOPE_CAN_ABORT |
                           TELESCOPE_CAN_CONTROL_TRACK |
                           TELESCOPE_HAS_TIME |
                           TELESCOPE_HAS_LOCATION |
                           TELESCOPE_HAS_TRACK_MODE |
                           TELESCOPE_CAN_HOME_SET |
                           TELESCOPE_CAN_HOME_GO |
                           TELESCOPE_CAN_SET_MOUNT_TYPE,
                           SLEW_MODES
                          );
}

bool LX200NYX101::initProperties()
{
    LX200Generic::initProperties();

    // The mount stores the park position itself; PARK_SIMPLE offers TELESCOPE_PARK_OPTION to set it.
    SetParkDataType(PARK_SIMPLE);
    timeFormat = LX200_24;
    serialConnection->setDefaultBaudRate(Connection::Serial::B_115200);

    // The last known mount type decides the pier side capability before connecting.
    MountTypeSP.load();

    if (getMountType() != MOUNT_ALTAZ)
        SetTelescopeCapability(GetTelescopeCapability() | TELESCOPE_HAS_PIER_SIDE, SLEW_MODES);

    // Overwrite TRACK_CUSTOM, with TRACK_KING
    TrackModeSP[TRACK_KING].fill("TRACK_KING", "King", ISS_OFF);

    // Elevation Limits
    ElevationLimitNP[OVERHEAD].fill("ELEVATION_OVERHEAD", "Overhead", "%g", 60, 90,   1, 90);
    ElevationLimitNP[HORIZON].fill("ELEVATION_HORIZON", "Horizon", "%g", -30, 0,   1, 0);
    ElevationLimitNP.fill(getDeviceName(), "ELEVATION_LIMIT", "Elevation Limit", MAIN_CONTROL_TAB, IP_RW, 0,
                          IPS_IDLE);

    // Meridian
    MeridianLimitNP[0].fill("VALUE", "Degrees (+/- 120)", "%.f", -120, 120, 1, 0);
    MeridianLimitNP.fill(getDeviceName(), "MERIDIAN_LIMIT", "Limit", MAIN_CONTROL_TAB, IP_RW, 60, IPS_IDLE);

    // Flip
    FlipSP[0].fill("Flip", "Flip", ISS_OFF);
    FlipSP.fill(getDeviceName(), "FLIP", "Pier Side", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    // Refraction
    RefractSP[REFRACT_ON].fill("REFRACTION_ON", "On", ISS_OFF);
    RefractSP[REFRACT_OFF].fill("REFRACTION_OFF", "Off", ISS_OFF);
    RefractSP.fill(getDeviceName(), "REFRACTION",
                   "Refraction", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    // Safety Limits
    SafetyLimitSP[SET_SAFETY_LIMIT].fill("SET_SAFETY_LIMIT", "Set", ISS_OFF);
    SafetyLimitSP[CLEAR_SAFETY_LIMIT].fill("CLEAR_SAFETY_LIMIT", "Clear", ISS_OFF);
    SafetyLimitSP.fill(getDeviceName(), "SAFETY_LIMIT",
                       "Custom Limits", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);
    // Guide Rate: standard number property, so clients such as PHD2 can read it.
    GuideRateNP[AXIS_RA].fill("GUIDE_RATE_WE", "W/E Rate", "%.2f", 0.25, 1.0, 0.25, 0.5);
    GuideRateNP[AXIS_DE].fill("GUIDE_RATE_NS", "N/S Rate", "%.2f", 0.25, 1.0, 0.25, 0.5);
    GuideRateNP.fill(getDeviceName(), "GUIDE_RATE", "Guide Rate", SETTINGS_TAB, IP_RW, 60, IPS_IDLE);

    //Go Home
    // HomeSP[0].fill("GO", "Go", ISS_OFF);
    // HomeSP.fill(getDeviceName(), "TELESCOPE_HOME", "Home go", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // //Reset Home
    // ResetHomeSP[0].fill("Home", "Reset", ISS_OFF);
    // ResetHomeSP.fill(getDeviceName(), "HOME_RESET", "Home Reset", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    verboseReport = false;
    VerboseReportSP[0].fill("On", "On",  ISS_OFF);
    VerboseReportSP[1].fill("Off", "Off", ISS_ON);
    VerboseReportSP.fill(getDeviceName(), "REPORT_VERBOSE", "Verbose", STATUS_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    Report[0].fill("Report", "GU", "-");
    Report.fill(getDeviceName(), "Report", "Report", STATUS_TAB, IP_RO, 60, IPS_IDLE);

#ifdef DEBUG_NYX
    DebugCommandTP[0].fill("Command", "", "");
    DebugCommandTP.fill(getDeviceName(), "DebugCommand", "", MAIN_CONTROL_TAB, IP_RW, 0,
                        IPS_IDLE);
#endif

    IsTracking[0].fill("IsTracking", "n", "-");
    IsTracking.fill(getDeviceName(), "IsTracking", "IsTracking", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    IsSlewCompleted[0].fill("IsSlewCompleted", "N", "-");
    IsSlewCompleted.fill(getDeviceName(), "IsSlewCompleted", "IsSlewCompleted", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    IsParked[0].fill("IsParked", "p/P", "-");
    IsParked.fill(getDeviceName(), "IsParked", "IsParked", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    IsParkginInProgress[0].fill("IsParkginInProgress", "I", "-");
    IsParkginInProgress.fill(getDeviceName(), "IsParkginInProgress", "IsParkginInProgress", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    IsAtHomePosition[0].fill("IsAtHomePosition", "H", "-");
    IsAtHomePosition.fill(getDeviceName(), "IsAtHomePosition", "IsAtHomePosition", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    MountAltAz[0].fill("MountAltAz", "A", "-");
    MountAltAz.fill(getDeviceName(), "MountAltAz", "MountAltAz", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    MountEquatorial[0].fill("MountEquatorial", "E", "-");
    MountEquatorial.fill(getDeviceName(), "MountEquatorial", "MountEquatorial", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    PierNone[0].fill("PierNone", "", "-");
    PierNone.fill(getDeviceName(), "PierNone", "PierNone", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    PierEast[0].fill("PierEast", "T", "-");
    PierEast.fill(getDeviceName(), "PierEast", "PierEast", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    PierWest[0].fill("PierWest", "W", "-");
    PierWest.fill(getDeviceName(), "PierWest", "PierWest", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    DoesRefractionComp[0].fill("DoesRefractionComp", "r", "-");
    DoesRefractionComp.fill(getDeviceName(), "DoesRefractionComp", "DoesRefractionComp", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    WaitingAtHome[0].fill("WaitingAtHome", "w", "-");
    WaitingAtHome.fill(getDeviceName(), "WaitingAtHome", "WaitingAtHome", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    IsHomePaused[0].fill("IsHomePaused", "u", "-");
    IsHomePaused.fill(getDeviceName(), "IsHomePaused", "IsHomePaused", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    ParkFailed[0].fill("ParkFailed", "F", "-");
    ParkFailed.fill(getDeviceName(), "ParkFailed", "ParkFailed", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    SlewingHome[0].fill("SlewingHome", "h", "-");
    SlewingHome.fill(getDeviceName(), "SlewingHome", "SlewingHome", STATUS_TAB, IP_RO, 60, IPS_IDLE);

    // Reboot
    RebootSP[0].fill("Reboot", "Reboot", ISS_OFF);
    RebootSP.fill(getDeviceName(), "REBOOT", "Reboot", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    // Slew Rates
    SlewRateSP[0].setLabel("2x");
    SlewRateSP[1].setLabel("8x");
    SlewRateSP[2].setLabel("16x");
    SlewRateSP[3].setLabel("64x");
    SlewRateSP[4].setLabel("128x");
    SlewRateSP[5].setLabel("200x");
    SlewRateSP[6].setLabel("300x");
    SlewRateSP[7].setLabel("600x");
    SlewRateSP[8].setLabel("900x");
    SlewRateSP[9].setLabel("1200x");
    SlewRateSP.reset();

    SlewRateSP[9].setState(ISS_ON);


    return true;
}

bool LX200NYX101::updateProperties()
{
    LX200Generic::updateProperties();

    if (isConnected())
    {
        char status[DRIVER_LEN] = {0};
        if (sendCommand(":GU#", status))
        {
            if(strchr(status, 'P'))
                SetParked(true);
            else
                SetParked(false);

            if (strchr(status, 'A'))
                setMountType(MOUNT_ALTAZ);
            else if (strchr(status, 'E'))
                setMountType(MOUNT_EQ_GEM);
        }

        if(sendCommand(":GX90#", status))
        {
            GuideRateNP[AXIS_RA].setValue(GUIDE_RATES[nearestGuideRate(std::strtod(status, nullptr))]);
            GuideRateNP[AXIS_DE].setValue(GuideRateNP[AXIS_RA].getValue());
            GuideRateNP.setState(IPS_OK);
        }

        if(sendCommand(":Go#", status))
        {
            std::string c = status;
            ElevationLimitNP[OVERHEAD].value = std::stoi(c);
        }

        if(sendCommand(":Gh#", status))
        {
            std::string c = status;
            ElevationLimitNP[HORIZON].value = std::stoi(c);
        }

        if(sendCommand(":GXE9#", status))
        {
            std::string c = status;
            MeridianLimitNP[0].setValue(std::stoi(c));
        }

        defineProperty(GuideRateNP);
        // defineProperty(HomeSP);
        // defineProperty(ResetHomeSP);
        defineProperty(Report);
        defineProperty(FlipSP);
        defineProperty(MeridianLimitNP);
        defineProperty(ElevationLimitNP);
        defineProperty(RefractSP);
        defineProperty(SafetyLimitSP);
#ifdef DEBUG_NYX
        defineProperty(DebugCommandTP);
#endif
        defineProperty(RebootSP);
        defineProperty(VerboseReportSP);
        defineProperty(IsTracking);
        defineProperty(IsSlewCompleted);
        defineProperty(IsParked);
        defineProperty(IsParkginInProgress);
        defineProperty(IsAtHomePosition);
        defineProperty(MountAltAz);
        defineProperty(MountEquatorial);
        defineProperty(PierNone);
        defineProperty(PierEast);
        defineProperty(PierWest);
        defineProperty(DoesRefractionComp);
        defineProperty(WaitingAtHome);
        defineProperty(IsHomePaused);
        defineProperty(ParkFailed);
        defineProperty(SlewingHome);
    }
    else
    {
        deleteProperty(GuideRateNP);
        //deleteProperty(HomeSP);
        deleteProperty(MeridianLimitNP);
        deleteProperty(FlipSP);
        deleteProperty(ElevationLimitNP);
        deleteProperty(SafetyLimitSP);
        //deleteProperty(ResetHomeSP);
        deleteProperty(Report);
#ifdef DEBUG_NYX
        deleteProperty(DebugCommandTP);
#endif
        deleteProperty(RebootSP);
        deleteProperty(VerboseReportSP);
        deleteProperty(RefractSP);
        deleteProperty(IsTracking);
        deleteProperty(IsSlewCompleted);
        deleteProperty(IsParked);
        deleteProperty(IsParkginInProgress);
        deleteProperty(IsAtHomePosition);
        deleteProperty(MountAltAz);
        deleteProperty(MountEquatorial);
        deleteProperty(PierNone);
        deleteProperty(PierEast);
        deleteProperty(PierWest);
        deleteProperty(DoesRefractionComp);
        deleteProperty(WaitingAtHome);
        deleteProperty(IsHomePaused);
        deleteProperty(ParkFailed);
        deleteProperty(SlewingHome);

    }

    return true;
}


const char *LX200NYX101::getDefaultName()
{
    return "Pegasus NYX-101";
}

const char *ON = "ON";
const char *OFF = "OFF";

void LX200NYX101::SetPropertyText(INDI::PropertyText propertyTxt, IPState state)
{
    if(!verboseReport)
        return;

    if(state == IPS_OK)
    {
        propertyTxt[0].setText(ON);
    }
    else if(state == IPS_BUSY)
    {
        propertyTxt[0].setText(OFF);
    }
    else if(state == IPS_IDLE)
    {
        propertyTxt[0].setText("-");
    }
    propertyTxt.setState(state);
    propertyTxt.apply();
}

bool LX200NYX101::ReadScopeStatus()
{
    if (!isConnected())
        return false;

    bool _IsTracking = true;
    SetPropertyText(IsTracking, IPS_OK);

    bool _IsSlewCompleted = false;
    SetPropertyText(IsSlewCompleted, IPS_BUSY);

    bool _IsParked = false;
    SetPropertyText(IsParked, IPS_BUSY);

    bool _IsParkingInProgress = false;
    SetPropertyText(IsParkginInProgress, IPS_BUSY);

    //bool _IsAtHomePosition = false;
    SetPropertyText(IsAtHomePosition, IPS_BUSY);

    NYXTelescopeTrackMode _TrackingMode = TRACK_SIDEREAL;

    //MountType _MountType = Equatorial;

    TelescopePierSide _PierSide = PIER_UNKNOWN;

    bool _DoesRefractionComp = false;
    SetPropertyText(DoesRefractionComp, IPS_BUSY);

    //bool _WaitingAtHome = false;
    SetPropertyText(WaitingAtHome, IPS_BUSY);

    //bool _IsHomePaused = false;
    SetPropertyText(IsHomePaused, IPS_BUSY);

    bool _ParkFailed = false;
    SetPropertyText(ParkFailed, IPS_BUSY);

    //bool _SlewingHome = false;
    SetPropertyText(SlewingHome, IPS_BUSY);

    char status[DRIVER_LEN] = {0};
    const bool statusRead = sendCommand(":GU#", status);
    if(statusRead)
    {
        Report[0].setText(status);
        Report.apply();
        int index = 0;
        while(true)
        {
            switch (status[index++])
            {
                case 'n':
                    _IsTracking = false;
                    SetPropertyText(IsTracking, IPS_BUSY);
                    continue;
                case 'N':
                    _IsSlewCompleted = true;
                    SetPropertyText(IsSlewCompleted, IPS_OK);
                    continue;
                case 'p':
                    _IsParked = false;
                    SetPropertyText(IsParked, IPS_BUSY);
                    continue;
                case 'P':
                    _IsParked = true;
                    SetPropertyText(IsParked, IPS_OK);
                    continue;
                case 'I':
                    _IsParkingInProgress = true;
                    SetPropertyText(IsParkginInProgress, IPS_OK);
                    continue;
                case 'H':
                    //_IsAtHomePosition = true;
                    SetPropertyText(IsAtHomePosition, IPS_OK);
                    continue;
                case '(':
                    _TrackingMode = TRACK_LUNAR;
                    continue;
                case 'O':
                    _TrackingMode = TRACK_SOLAR;
                    continue;
                case 'k':
                    _TrackingMode = TRACK_KING;
                    continue;
                case 'A':
                    //_MountType = AltAz;
                    SetPropertyText(MountAltAz, IPS_OK);
                    SetPropertyText(MountEquatorial, IPS_BUSY);
                    continue;
                case 'E':
                    //_MountType = Equatorial;
                    SetPropertyText(MountEquatorial, IPS_OK);
                    SetPropertyText(MountAltAz, IPS_BUSY);
                    continue;
                case 'T':
                    _PierSide = PIER_EAST;
                    continue;
                case 'W':
                    _PierSide = PIER_WEST;
                    continue;
                case 'r':
                    _DoesRefractionComp = true;
                    SetPropertyText(DoesRefractionComp, IPS_OK);
                    continue;
                case 'w':
                    //_WaitingAtHome = true;
                    SetPropertyText(WaitingAtHome, IPS_OK);
                    continue;
                case 'u':
                    //_IsHomePaused = true;
                    SetPropertyText(IsHomePaused, IPS_OK);
                    continue;
                case 'F':
                    _ParkFailed = true;
                    SetPropertyText(ParkFailed, IPS_OK);
                    continue;
                case 'h':
                    //_SlewingHome = true;
                    SetPropertyText(SlewingHome, IPS_OK);
                    continue;
                case '#':
                    break;
                default:
                    continue;
            }
            break;
        }
    }
    // Without a status the values above are only defaults, so leave the shown state alone.
    if (statusRead)
    {
        if(_DoesRefractionComp )
        {
            RefractSP[REFRACT_ON].setState(ISS_ON);
            RefractSP[REFRACT_OFF].setState(ISS_OFF);
            RefractSP.setState(IPS_OK);
            RefractSP.apply();
        }
        else
        {
            RefractSP[REFRACT_ON].setState(ISS_OFF);
            RefractSP[REFRACT_OFF].setState(ISS_ON);
            RefractSP.setState(IPS_OK);
            RefractSP.apply();
        }
        TrackModeSP[TRACK_SIDEREAL].setState(ISS_OFF);
        TrackModeSP[TRACK_LUNAR].setState(ISS_OFF);
        TrackModeSP[TRACK_SOLAR].setState(ISS_OFF);
        TrackModeSP[TRACK_KING].setState(ISS_OFF);
        TrackModeSP[_TrackingMode].setState(ISS_ON);
        TrackModeSP.setState(IPS_OK);
        TrackModeSP.apply();

        switch(_PierSide)
        {
            case INDI::Telescope::PIER_UNKNOWN:
                SetPropertyText(PierNone, IPS_OK);
                SetPropertyText(PierEast, IPS_BUSY);
                SetPropertyText(PierWest, IPS_BUSY);
                break;
            case INDI::Telescope::PIER_EAST:
                SetPropertyText(PierEast, IPS_OK);
                SetPropertyText(PierNone, IPS_BUSY);
                SetPropertyText(PierWest, IPS_BUSY);
                break;
            case INDI::Telescope::PIER_WEST:
                SetPropertyText(PierWest, IPS_OK);
                SetPropertyText(PierEast, IPS_BUSY);
                SetPropertyText(PierNone, IPS_BUSY);
                break;
        }


    }

    if (!statusRead)
    {
        // Without a status the flags above are only defaults; keep the current state.
    }
    else if (TrackState == SCOPE_SLEWING)
    {
        if (!_IsSlewCompleted)
            m_SlewSeen = true;
        else if (m_SlewSeen || std::chrono::steady_clock::now() - m_SlewRequested > SLEW_START_TIMEOUT)
        {
            TrackState = SCOPE_TRACKING;
            LOG_INFO("Slew is complete. Tracking...");
        }
    }
    else if (m_UnparkPending)
    {
        // The mount may still report parked for a moment after an unpark request.
        if (!_IsParked)
            m_UnparkPending = false;
        else if (std::chrono::steady_clock::now() - m_UnparkRequested > UNPARK_TIMEOUT)
        {
            m_UnparkPending = false;
            LOG_WARN("Mount is still parked after the unpark request.");
            SetParked(true);
        }
    }
    else if (TrackState == SCOPE_PARKING && !_IsParked)
    {
        // A mount that is not operational yet (no time and location received) ignores :hP# and
        // never reports 'P'. Report that instead of waiting forever.
        const char *reason = nullptr;
        if (_ParkFailed)
            reason = "Mount reports that parking failed.";
        else if (!_IsParkingInProgress && _IsSlewCompleted &&
                 std::chrono::steady_clock::now() - m_ParkRequested > PARK_START_TIMEOUT)
            reason = "Mount did not start parking. Check that it has received time and location, and has a park position.";

        if (reason)
        {
            LOGF_ERROR("%s", reason);
            TrackState = _IsTracking ? SCOPE_TRACKING : SCOPE_IDLE;
            ParkSP.reset();
            ParkSP[UNPARK].setState(ISS_ON);
            ParkSP.setState(IPS_ALERT);
            ParkSP.apply();
        }
    }
    else if (TrackState != SCOPE_PARKED && _IsParked)
    {
        SetParked(true);
    }
    else if (TrackState == SCOPE_PARKED && !_IsParked)
    {
        // Unparked outside INDI, e.g. by the hand controller or app. Motion commands would be refused otherwise.
        LOG_INFO("Mount reports unparked.");
        SetParked(false);
    }
    else
    {
        auto wasTracking = TrackStateSP[INDI_ENABLED].getState() == ISS_ON;
        if (wasTracking != _IsTracking)
            TrackState = _IsTracking ? SCOPE_TRACKING : SCOPE_IDLE;
    }


    if (getLX200RA(PortFD, &currentRA) < 0 || getLX200DEC(PortFD, &currentDEC) < 0)
    {
        EqNP.setState(IPS_ALERT);
        LOG_ERROR("Error reading Ra - Dec");
        EqNP.apply();
        return false;
    }

    if (HasPierSide())
    {
        char response[DRIVER_LEN] = {0};
        if (sendCommand(":Gm#", response))
        {
            if (response[0] == 'W')
                setPierSide(PIER_WEST);
            else if (response[0] == 'E')
                setPierSide(PIER_EAST);
            else
                setPierSide(PIER_UNKNOWN);
        }
    }

    NewRaDec(currentRA, currentDEC);

    return true;
}

bool LX200NYX101::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if (MeridianLimitNP.isNameMatch(name))
        {
            MeridianLimitNP.update(values, names, n);
            if (!isSimulation())
            {
                std::string command = ":SXE9," + std::to_string(MeridianLimitNP[0].getValue()) + "#";;
                sendCommand(command.c_str());
                command = ":SXEA," + std::to_string(MeridianLimitNP[0].getValue()) + "#";;
                sendCommand(command.c_str());
                if (MeridianLimitNP.getState() == IPS_OK)
                {
                    LOGF_INFO("Meridian!: ",  MeridianLimitNP[0].getValue());

                }
            }
            else
            {
                MeridianLimitNP.setState(IPS_OK);
            }

            MeridianLimitNP.apply();
            return true;
        }

        if (GuideRateNP.isNameMatch(name))
        {
            // One rate for both axes: take the element the client changed.
            double requested = values[0];
            for (int i = 0; i < n; i++)
            {
                auto element = GuideRateNP.findWidgetByName(names[i]);
                if (element && std::fabs(element->getValue() - values[i]) > 1e-6)
                {
                    requested = values[i];
                    break;
                }
            }

            const int index = nearestGuideRate(requested);
            if (isConnected() && !setGuideRate(index))
            {
                GuideRateNP.setState(IPS_ALERT);
                GuideRateNP.apply();
                return true;
            }

            if (std::fabs(GUIDE_RATES[index] - requested) > 1e-6)
                LOGF_INFO("NYX-101 supports guide rates 0.25, 0.50 and 1.00 only, using %.2f.", GUIDE_RATES[index]);
            if (std::fabs(GUIDE_RATES[index] - GuideRateNP[AXIS_RA].getValue()) > 1e-6)
                LOG_WARN("RA and DEC guide rate changed.");

            setGuideRateValue(index);
            return true;
        }

        if (ElevationLimitNP.isNameMatch(name))
        {
            if(ElevationLimitNP.update(values, names, n))
            {
                for(int i = 0; i < n; ++i)
                {
                    if(ElevationLimitNP[OVERHEAD].isNameMatch(names[i]))
                    {
                        std::string command = ":So" + std::to_string(static_cast<int>(ElevationLimitNP[OVERHEAD].getValue())) + "#";;
                        sendCommand(command.c_str());
                    }
                    else if(ElevationLimitNP[HORIZON].isNameMatch(names[i]))
                    {
                        std::string command = ":Sh" + std::to_string(static_cast<int>(ElevationLimitNP[HORIZON].getValue())) + "#";;
                        sendCommand(command.c_str());
                    }
                }
                ElevationLimitNP.apply();
                return true;
            }
        }
    }

    return LX200Generic::ISNewNumber(dev, name, values, names, n);
}

bool LX200NYX101::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if(FlipSP.isNameMatch(name))
        {
            // A flip must not override a park in progress. The park carries on.
            if (TrackState == SCOPE_PARKING)
            {
                LOG_WARN("Mount is parking. Abort parking before issuing any motion/sync commands.");
                FlipSP.setState(IPS_ALERT);
                FlipSP.apply();
                return false;
            }

            FlipSP.update(states, names, n);
            IPState state = IPS_OK;
            if (isConnected())
            {
                FlipSP[0].setState(ISS_OFF);
                sendCommand(":MN#");
            }
            FlipSP.setState(state);
            FlipSP.apply();
            return true;
        }
        else if(RebootSP.isNameMatch(name))
        {
            RebootSP.update(states, names, n);
            IPState state = IPS_OK;
            if (isConnected())
            {
                RebootSP[0].setState(ISS_OFF);
                sendCommand(":ERESET#");
            }
            RebootSP.setState(state);
            RebootSP.apply();
            return true;
        }
        else if(SafetyLimitSP.isNameMatch(name))
        {
            SafetyLimitSP.update(states, names, n);
            auto index = SafetyLimitSP.findOnSwitchIndex();
            switch(index)
            {
                case SET_SAFETY_LIMIT:
                    sendCommand(":Sc1#");
                    sendCommand(":Sc#");
                    break;
                case CLEAR_SAFETY_LIMIT:
                    sendCommand(":Sc0#");
                    sendCommand(":Sc#");
                    break;
            }
            SafetyLimitSP.apply();
            return true;
        }
        else if(RefractSP.isNameMatch(name))
        {
            RefractSP.update(states, names, n);
            auto index = RefractSP.findOnSwitchIndex();

            switch(index)
            {
                case REFRACT_ON:
                    sendCommand(":Tr#");
                    break;
                case REFRACT_OFF:
                    sendCommand(":Tn#");
                    break;
            }
            RefractSP.apply();
            return true;
        }
        else if(VerboseReportSP.isNameMatch(name))
        {
            VerboseReportSP.update(states, names, n);
            int index = VerboseReportSP.findOnSwitchIndex();
            VerboseReportSP[index].setState(ISS_OFF);

            if(index == 0)
                verboseReport = true;
            else
            {

                SetPropertyText(IsTracking, IPS_IDLE);
                SetPropertyText(IsSlewCompleted, IPS_IDLE);
                SetPropertyText(IsParked, IPS_IDLE);
                SetPropertyText(IsParkginInProgress, IPS_IDLE);
                SetPropertyText(IsAtHomePosition, IPS_IDLE);
                SetPropertyText(MountAltAz, IPS_IDLE);
                SetPropertyText(MountEquatorial, IPS_IDLE);
                SetPropertyText(PierNone, IPS_IDLE);
                SetPropertyText(PierEast, IPS_IDLE);
                SetPropertyText(PierWest, IPS_IDLE);
                SetPropertyText(DoesRefractionComp, IPS_IDLE);
                SetPropertyText(WaitingAtHome, IPS_IDLE);
                SetPropertyText(IsHomePaused, IPS_IDLE);
                SetPropertyText(ParkFailed, IPS_IDLE);
                SetPropertyText(SlewingHome, IPS_IDLE);
                verboseReport = false;
            }


            VerboseReportSP.setState(index == 0 ? IPS_OK : IPS_IDLE);
            VerboseReportSP.apply();
            return true;
        }
    }
    return LX200Generic::ISNewSwitch(dev, name, states, names, n);
}

#ifdef DEBUG_NYX
bool LX200NYX101::ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if (DebugCommandTP.isNameMatch(name))
        {
            DebugCommandTP.update(texts, names, n);
            for(int i = 0; i < n; i++)
            {
                if(DebugCommandTP[0].isNameMatch(names[i]))
                {
                    char status[DRIVER_LEN] = {0};
                    sendCommand(texts[i]);
                    i = n;
                }
            }
            return true;
        }
    }
    return LX200Generic::ISNewText(dev, name, texts, names, n);

}
#endif

bool LX200NYX101::Goto(double ra, double dec)
{
    if (!LX200Generic::Goto(ra, dec))
        return false;

    m_SlewRequested = std::chrono::steady_clock::now();
    m_SlewSeen = false;
    return true;
}

bool LX200NYX101::SetSlewRate(int index)
{
    double value = 0.0;
    switch(index)
    {
        case 0:
            value = 0.01;
            break;
        case 1:
            value = 0.03;
            break;
        case 2:
            value = 0.07;
            break;
        case 3:
            value = 0.27;
            break;
        case 4:
            value = 0.50;
            break;
        case 5:
            value = 0.65;
            break;
        case 6:
            value = 0.80;
            break;
        case 7:
            value = 1;
            break;
        case 8:
            value = 2.5;
            break;
        case 9:
            value = 5;
            break;
    };

    char decCommand[DRIVER_LEN] = {0};
    snprintf(decCommand, DRIVER_LEN, ":RE%f#", value);

    char raCommand[DRIVER_LEN] = {0};
    snprintf(raCommand, DRIVER_LEN, ":RA%f#", value);

    return sendCommand(decCommand) && sendCommand(raCommand);
}

bool LX200NYX101::setGuideRate(int rate)
{
    char command[DRIVER_LEN] = {0};
    snprintf(command, DRIVER_LEN, ":R%d#", rate);
    return sendCommand(command);
}

int LX200NYX101::nearestGuideRate(double rate)
{
    int index = 0;
    for (int i = 1; i < 3; i++)
        if (std::fabs(GUIDE_RATES[i] - rate) < std::fabs(GUIDE_RATES[index] - rate))
            index = i;
    return index;
}

void LX200NYX101::setGuideRateValue(int index)
{
    GuideRateNP[AXIS_RA].setValue(GUIDE_RATES[index]);
    GuideRateNP[AXIS_DE].setValue(GUIDE_RATES[index]);
    GuideRateNP.setState(IPS_OK);
    GuideRateNP.apply();
}

bool LX200NYX101::SetTrackMode(uint8_t mode)
{
    switch(mode)
    {
        case TRACK_SIDEREAL:
            return sendCommand(":TQ#");
            break;
        case TRACK_SOLAR:
            return sendCommand(":TS#");
            break;
        case TRACK_LUNAR:
            return sendCommand(":TL#");
            break;
        case TRACK_KING:
            return sendCommand(":TK#");
            break;
    }
    return false;
}

bool LX200NYX101::SetMountType(TelescopeMountType type)
{
    if (type == MOUNT_EQ_FORK)
    {
        LOG_ERROR("NYX-101 supports Alt-Az and German equatorial modes only.");
        return false;
    }

    if (!isConnected())
        return true;

    if (!sendCommand((type == MOUNT_EQ_GEM) ? ":SXEM,1#" : ":SXEM,3#"))
        return false;

    LOG_WARN("Restart mount in order to apply changes to Mount Type.");
    return true;
}

bool LX200NYX101::goToPark()
{
    LOG_INFO("Park requested.");
    return sendCommand(":hP#");
}

bool LX200NYX101::goToUnPark()
{
    // The mount answers 1, or 0 if it was not parked. Read the answer, otherwise it is left in the
    // buffer and prepended to the next reply.
    char response[DRIVER_LEN] = {0};
    if (!sendCommand(":hR#", response, -1, 1))
        return false;

    if (response[0] != '1')
        LOG_DEBUG("Mount answered 0 to unpark, it was not parked.");
    return true;
}

bool LX200NYX101::SetCurrentPark()
{
    // The mount answers 1 when it stored the current position as its park position, 0 when it refused.
    char response[DRIVER_LEN] = {0};
    if (!sendCommand(":hQ#", response, -1, 1))
    {
        LOG_ERROR("Failed to set the park position.");
        return false;
    }

    if (response[0] != '1')
    {
        LOG_ERROR("Mount refused the park position. It must be unparked and stopped, and needs time and location.");
        return false;
    }

    LOG_INFO("Current position is stored as the mount park position.");
    return true;
}

bool LX200NYX101::SetDefaultPark()
{
    LOG_WARN("The mount has no default park position. Move it to the park position and select Current.");
    return false;
}

bool LX200NYX101::Park()
{
    bool rc = goToPark();
    if (rc)
    {
        m_UnparkPending = false;
        m_ParkRequested = std::chrono::steady_clock::now();
        TrackState = SCOPE_PARKING;
    }

    return rc;
}

bool LX200NYX101::UnPark()
{
    bool rc = goToUnPark();
    if(rc)
    {
        // ReadScopeStatus() waits for the mount to confirm, instead of parking again on a stale 'P'.
        m_UnparkRequested = std::chrono::steady_clock::now();
        m_UnparkPending = true;
        SetParked(false);
    }

    return rc;
}

bool LX200NYX101::SetTrackEnabled(bool enabled)
{
    char response[DRIVER_LEN] = {0};
    bool rc = sendCommand(enabled ? ":Te#" : ":Td#", response, 4, 1);
    return rc && response[0] == '1';
}

bool LX200NYX101::setUTCOffset(double offset)
{
    int h {0}, m {0}, s {0};
    char command[DRIVER_LEN] = {0};
    offset *= -1;
    getSexComponents(offset, &h, &m, &s);

    snprintf(command, DRIVER_LEN, ":SG%c%02d:%02d#", offset >= 0 ? '+' : '-', std::abs(h), m);
    return setStandardProcedure(PortFD, command) == 0;
}

bool LX200NYX101::setLocalDate(uint8_t days, uint8_t months, uint16_t years)
{
    char command[DRIVER_LEN] = {0};
    snprintf(command, DRIVER_LEN, ":SC%02d/%02d/%02d#", months, days, years % 100);
    return setStandardProcedure(PortFD, command) == 0;
}

bool LX200NYX101::updateLocation(double latitude, double longitude, double elevation)
{
    INDI_UNUSED(elevation);
    int d{0}, m{0}, s{0};

    // JM 2021-04-10: MUST convert from INDI longitude to standard longitude.
    // DO NOT REMOVE
    if (longitude > 180)
        longitude = longitude - 360;

    char command[DRIVER_LEN] = {0};
    // Reverse as per Meade way
    longitude *= -1;
    getSexComponents(longitude, &d, &m, &s);
    snprintf(command, DRIVER_LEN, ":Sg%c%03d*%02d:%02d#", longitude >= 0 ? '+' : '-', std::abs(d), m, s);
    if (setStandardProcedure(PortFD, command) < 0)
    {
        LOG_ERROR("Error setting site longitude coordinates");
        return false;
    }

    getSexComponents(latitude, &d, &m, &s);
    snprintf(command, DRIVER_LEN, ":St%c%02d*%02d:%02d#", latitude >= 0 ? '+' : '-', std::abs(d), m, s);
    if (setStandardProcedure(PortFD, command) < 0)
    {
        LOG_ERROR("Error setting site latitude coordinates");
        return false;
    }

    return true;
}


bool LX200NYX101::sendCommand(const char * cmd, char * res, int cmd_len, int res_len)
{
    int nbytes_written = 0, nbytes_read = 0, rc = -1;

    tcflush(PortFD, TCIOFLUSH);

    if (cmd_len > 0)
    {
        char hex_cmd[DRIVER_LEN * 3] = {0};
        hexDump(hex_cmd, cmd, cmd_len);
        LOGF_DEBUG("CMD <%s>", hex_cmd);
        rc = tty_write(PortFD, cmd, cmd_len, &nbytes_written);
    }
    else
    {
        LOGF_DEBUG("CMD <%s>", cmd);
        rc = tty_write_string(PortFD, cmd, &nbytes_written);
    }

    if (rc != TTY_OK)
    {
        char errstr[MAXRBUF] = {0};
        tty_error_msg(rc, errstr, MAXRBUF);
        LOGF_ERROR("Serial write error: %s.", errstr);
        return false;
    }

    if (res == nullptr)
    {
        tcdrain(PortFD);
        return true;
    }

    if (res_len > 0)
        rc = tty_read(PortFD, res, res_len, DRIVER_TIMEOUT, &nbytes_read);
    else
        rc = tty_nread_section(PortFD, res, DRIVER_LEN, DRIVER_STOP_CHAR, DRIVER_TIMEOUT, &nbytes_read);

    if (rc != TTY_OK)
    {
        char errstr[MAXRBUF] = {0};
        tty_error_msg(rc, errstr, MAXRBUF);
        LOGF_ERROR("Serial read error: %s.", errstr);
        return false;
    }

    if (res_len > 0)
    {
        char hex_res[DRIVER_LEN * 3] = {0};
        hexDump(hex_res, res, res_len);
        LOGF_DEBUG("RES <%s>", hex_res);
    }
    else
    {
        LOGF_DEBUG("RES <%s>", res);
    }

    tcflush(PortFD, TCIOFLUSH);

    return true;
}

void LX200NYX101::hexDump(char * buf, const char * data, int size)
{
    for (int i = 0; i < size; i++)
        sprintf(buf + 3 * i, "%02X ", static_cast<uint8_t>(data[i]));

    if (size > 0)
        buf[3 * size - 1] = '\0';
}

// Homing
IPState LX200NYX101::ExecuteHomeAction(TelescopeHomeAction action)
{
    switch (action)
    {
        case HOME_GO:
            sendCommand(":hC#");
            return IPS_BUSY;

        case HOME_SET:
            sendCommand(":hF#");
            return IPS_OK;

        default:
            return IPS_ALERT;
    }

    return IPS_ALERT;
}

std::vector<std::string> LX200NYX101::split(const std::string &input, const std::string &regex)
{
    // passing -1 as the submatch index parameter performs splitting
    std::regex re(regex);
    std::sregex_token_iterator
    first{input.begin(), input.end(), re, -1},
          last;
    return {first, last};
}
