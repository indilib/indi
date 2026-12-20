/*
    CheapoCAA Rotator
    https://github.com/hcomet/CheapCAA

    Copyright (C) 2026 Stephen Hillier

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

#include "cheapocaa.h"
#include "basedevice.h"
#include "defaultdevice.h"
#include "indiapi.h"
#include "indicom.h"
#include "connectionplugins/connectiontcp.h"
#include "indilogger.h"

#include <memory>
#include <termios.h>
#include <cstring>
#include <sys/ioctl.h>
#include <math.h>

#ifdef _USE_SYSTEM_JSONLIB
#include <nlohmann/json.hpp>
#else
#include <indijson.hpp>
#endif

using json = nlohmann::json;

// CheapoCAA API Commands
#define CCAA_CMD_FW "FW"     // firmware version - string
#define CCAA_CMD_RSTA "RSTA" // Rotator status (1 = enabled, 0 = disabled)
#define CCAA_CMD_RHOM "RHOM" // Home rotator
#define CCAA_CMD_RHMG "RHMG" // Is rotator homing
#define CCAA_CMD_RMVG "RMVG" // Is rotator moving
#define CCAA_CMD_RHMT "RHMT" // Rotator Home Type, 0 = Zero, 1 = Offset, 2 = Determine Offset
#define CCAA_CMD_RHMD "RHMD" // Rotator Home Direction, 0 = Same as rotator, 1 = Opposite.
#define CCAA_CMD_RHOS "RHOS" // Rotator Home Offset
#define CCAA_CMD_RHOP "RHOP" // Rotator Home On Power Up, 0 = disabled, 1 = enabled.
#define CCAA_CMD_RWP "RWP"   // Wrap position to prevent wire wrapping
#define CCAA_CMD_RACZ "RACZ" // Rotator Active Zone in Degrees.
#define CCAA_CMD_RCUR "RCUR" // Driver Run current
#define CCAA_CMD_HCUR "HCUR" // Driver Hold Current
#define CCAA_CMD_RGTP "RGTP" // Goto position
#define CCAA_CMD_RPOS "RPOS" // rotator position
#define CCAA_CMD_RABM "RABM" // Abort movement
#define CCAA_CMD_RR "RR"     // Reverse rotator direction 0 = Normal, 1 = reversed
#define CCAA_CMD_BKLS "BKLS"   // Backlash setting
#define CCAA_CMD_RSPD "RSPD"   // Rotator speed
#define CCAA_CMD_RACC "RACC"   // Rotator acceleration
#define CCAA_CMD_RABP "RABP"   // Rotator absolute position
#define CCAA_CMD_MTP "MTP"      // Motor temperature

#define CCAA_GET_COMMAND "{\"GET\":\"%s\"}"
#define CCAA_SET_COMMAND "{\"SET\":{\"%s\":\"%s\"}}"
#define CCAA_RESPONSE_LENGTH 512
#define CCAA_COMMAND_LENGTH 512
#define CCAA_DEFAULT_POLLING_PERIOD 2000 // in msec, 2 seconds 
#define CCAA_DEFAULT_HOST "cheapocaa.local" // default host for connection tab
#define CCAA_DEFAULT_PORT 58000 // default TCP port for connection tab
#define CCAA_TEMP_UPDATE 15000 // Retrieve motor temperature from device every 15000 ms.
#define CCAA_TEMP_WARN_LIMIT 70.0F // Temperatures > than this get a warning.
#define CCAA_MAX_API_ERROR_COUNT 3 // Maximum errors before reconnect

// We declare an auto pointer to CheapoCAA.
static std::unique_ptr<CheapoCAA> cheapocaa(new CheapoCAA());

CheapoCAA::CheapoCAA()
{
    setVersion(1, 0);
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::initProperties()
{
    setRotatorConnection(CONNECTION_TCP);

    INDI::Rotator::initProperties();

    tcpConnection->setDefaultHost(CCAA_DEFAULT_HOST);
    tcpConnection->setDefaultPort(CCAA_DEFAULT_PORT);

    SetCapability(ROTATOR_CAN_HOME |
                  ROTATOR_CAN_ABORT |
                  ROTATOR_CAN_REVERSE |
                  ROTATOR_CAN_SYNC |
                  ROTATOR_HAS_BACKLASH );

    addAuxControls();

    // Speed
    RotatorSpeedSP[0].fill("SPEED_SLOW", "Slow", ISS_OFF);
    RotatorSpeedSP[1].fill("SPEED_MEDIUM", "Medium", ISS_ON);
    RotatorSpeedSP[2].fill("SPEED_FAST", "Fast", ISS_OFF);
    RotatorSpeedSP.fill(getDeviceName(), "ROTATOR_SPEED", "Speed", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);
    
    // Acceleration
    RotatorAccelerationSP[0].fill("ACCELERATION_LOW", "Low", ISS_OFF);
    RotatorAccelerationSP[1].fill("ACCELERATION_MEDIUM", "Medium", ISS_ON);
    RotatorAccelerationSP[2].fill("ACCELERATION_HIGH", "High", ISS_OFF);
    RotatorAccelerationSP.fill(getDeviceName(), "ROTATOR_ACCELERATION", "Acceleration", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // Motor Temperature
    MotorTemperatureNP[0].fill("TEMPERATURE", "Temperature (C)", "%4.1f", -127., 120., 0., 0.);
    MotorTemperatureNP.fill(getDeviceName(), "MOTOR_TEMPERATURE", "Motor", MAIN_CONTROL_TAB, IP_RO, 0, IPS_IDLE);

    // Firmware version 
    FWversionTP[0].fill("FIRMWARE", "Firmware Version", nullptr);
    FWversionTP.fill(getDeviceName(), "FW_VERSION", "Device", CONNECTION_TAB, IP_RO, 0, IPS_IDLE);

    // Refresh
    RefreshSP[0].fill("REFRESH", "Refresh", ISS_OFF);
    RefreshSP.fill(getDeviceName(),  "REFRESH_SETTINGS", "Settings", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 0, IPS_IDLE);
    
    // Homing Type
    HomingTypeSP[0].fill("HOME_TO_ZERO", "Home to Zero", ISS_OFF);
    HomingTypeSP[1].fill("HOME_TO_OFFSET", "Home to Offset", ISS_OFF);
    HomingTypeSP[2].fill("HOME_AND_SET_OFFSET", "Home Set Offset", ISS_OFF);
    HomingTypeSP.fill(getDeviceName(), "Homing_TYPE", "Homing Type", OPTIONS_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // Homing Direction
    HomingDirectionSP[0].fill("SAME_AS_ROTATOR", "Same", ISS_OFF);
    HomingDirectionSP[1].fill("OPPOSITE_TO_ROTATOR", "Opposite", ISS_ON);
    HomingDirectionSP.fill(getDeviceName(), "HOMING_DIRECTION", "Homing Direction", OPTIONS_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // Homing Offset
    HomingOffsetNP[0].fill("OFFSET", "Offset (steps)", "%.f", 0, 1e6, 100, 0);
    HomingOffsetNP.fill(getDeviceName(), "HOMING_OFFSET", "Homing Offset", OPTIONS_TAB, IP_RO, 0, IPS_IDLE);

    // Home on Power Up
    HomeOnPowerUpSP[INDI_ENABLED].fill("ENABLED", "Enabled", ISS_ON);
    HomeOnPowerUpSP[INDI_DISABLED].fill("DISABLED", "Disabled", ISS_OFF);
    HomeOnPowerUpSP.fill(getDeviceName(), "Home_ON_POWER_UP", "Home on Power Up", OPTIONS_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // Absolute Position
    AbsolutePositionNP[0].fill("POSITION", "Position (degrees)", "%4.2f", 0, 360, 10, 0);
    AbsolutePositionNP.fill(getDeviceName(), "ABSOLUTE_POSITION", "Absolute Position", OPTIONS_TAB, IP_RO, 0, IPS_IDLE);

    // Wrap Prevention
    WrapPreventionNP[0].fill("POSITION", "Wrap Position (degrees)", "%3.2f", 0., 360., 5., 0);
    WrapPreventionNP[1].fill("ACTIVE_ZONE", "Active Zone (degrees)", "%3.2f", 180., 440., 5, 0);
    WrapPreventionNP.fill(getDeviceName(), "WRAP_LIMITS", "Wrap Limits", OPTIONS_TAB, IP_RW, 0, IPS_IDLE);
    
    // Driver Current
    DriverCurrentNP[0].fill("RUN_CURRENT", "Run Current (%)", "%.f", 0, 100, 5, 0);
    DriverCurrentNP[1].fill("HOLD_CURRENT", "Hold Current (%)", "%.f", 0, 100, 5, 0);
    DriverCurrentNP.fill(getDeviceName(), "DRIVER", "Driver", OPTIONS_TAB, IP_RW, 0, IPS_IDLE);

    setDefaultPollingPeriod(CCAA_DEFAULT_POLLING_PERIOD);
    return true;
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::updateProperties()
{
    INDI::Rotator::updateProperties();

    if (isConnected())
    {
        defineProperty(RotatorSpeedSP);
        defineProperty(RotatorAccelerationSP);
        defineProperty(MotorTemperatureNP);
        defineProperty(FWversionTP);
        defineProperty(RefreshSP);
        defineProperty(HomingTypeSP);
        defineProperty(HomingDirectionSP);
        defineProperty(HomingOffsetNP);
        defineProperty(HomeOnPowerUpSP);
        defineProperty(AbsolutePositionNP);
        defineProperty(WrapPreventionNP);
        defineProperty(DriverCurrentNP);

        rotatorReady( true ); // Force check if Homing or Moving
        refreshSettings = true;
        readSettings();
        timerIndex = SetTimer(getCurrentPollingPeriod());
    }
    else
    {
        deleteProperty(RotatorSpeedSP);
        deleteProperty(RotatorAccelerationSP);
        deleteProperty(MotorTemperatureNP);
        deleteProperty(FWversionTP);
        deleteProperty(RefreshSP);
        deleteProperty(HomingTypeSP);
        deleteProperty(HomingDirectionSP);
        deleteProperty(HomingOffsetNP);
        deleteProperty(HomeOnPowerUpSP);
        deleteProperty(AbsolutePositionNP);
        deleteProperty(WrapPreventionNP);
        deleteProperty(DriverCurrentNP);
    }

    return true;
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
const char * CheapoCAA::getDefaultName()
{
    return "CheapoCAA";
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
IPState CheapoCAA::MoveRotator(double degrees)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return IPS_ALERT;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};

        snprintf(buffer, CCAA_COMMAND_LENGTH, "%lf", degrees);
        if (!sendSetCommand(CCAA_CMD_RGTP, buffer))
        {
            LOG_ERROR("Failed to send Move command to CheapoCAA.");
            return IPS_ALERT;
        }
        rotatorMoving = true;

        LOGF_DEBUG("Move Rotator: %lf", degrees);
        return IPS_BUSY;
    }
}

IPState CheapoCAA::HomeRotator()
{
    LOG_DEBUG("Home Rotator");
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return IPS_ALERT;
    }
    else
    {
        if (!sendSetCommand(CCAA_CMD_RHOM, "NULL"))
        {
            LOG_ERROR("Failed to send Home command to CheapoCAA.");
            return IPS_ALERT;
        }
        rotatorHoming = true;
        LOG_WARN("Rotator is now Homing. Wire wrap prevention is disabled.");
        return IPS_BUSY;
    }
}


/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::rotatorReady( bool update )
{
    if (update) // Force a check and update flags
    {
        char resp[CCAA_RESPONSE_LENGTH] = {'\0'};

        // Check if homing
        if (sendGetCommand(CCAA_CMD_RHMG, resp))
        {
            int homingResponse;

            if (sscanf(resp, "%d", &homingResponse) == 1)
            {
                if (homingResponse == 1)
                {
                    LOG_DEBUG("Rotator is homing.");
                    if (!rotatorHoming)
                    {
                        LOG_INFO("Rotator is currently homing.");
                    }
                    rotatorHoming = true;
                    HomeRotatorSP[0].setState(ISS_ON);
                    HomeRotatorSP.setState(IPS_BUSY);
                    HomeRotatorSP.apply();

                    return false;  // Rotator NOT ready
                }
                else
                {
                    LOG_DEBUG("Rotator not homing.");
                    rotatorHoming = false;
                    HomeRotatorSP[0].setState(ISS_OFF);
                    HomeRotatorSP.setState(IPS_OK);
                    HomeRotatorSP.apply();
                }
            }
            else 
            {
                LOG_ERROR("Invalid response from Homing query.");
            }
        }

        // Check if moving
        memset(resp, '\0', sizeof(resp));
        
        if (sendGetCommand(CCAA_CMD_RMVG, resp))
        {
            int movingResponse;

            if (sscanf(resp, "%d", &movingResponse) == 1)
            {
                bool moving = (movingResponse == 1);
                if ((moving) && (!rotatorMoving))
                {
                    LOG_INFO("Rotator is currently moving.");
                }
                rotatorMoving = moving;
            }
            else {
                LOG_ERROR("Invalid response from Moving query.");
            }
        }
    }

    return !(rotatorHoming || rotatorMoving);
}

bool CheapoCAA::AbortRotator()
{
    LOG_DEBUG("ABORT Rotator");
    if (!sendSetCommand(CCAA_CMD_RABM, "NULL"))
    {
        LOG_ERROR("Failed to send Abort command to CheapoCAA.");
        return false;
    }
    LOG_WARN("Rotator performing an emergency stop.");
    rotatorAborted = true;
    return true;
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::ReverseRotator(bool enabled)
{
    LOGF_DEBUG("Reverse Rotator: %s", enabled ? "Enabled" : "Disabled");
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        if (!sendSetCommand(CCAA_CMD_RR, enabled ? "1" : "0"))
        {
            LOG_ERROR("Failed to send ReverseRotator command to CheapoCAA.");
            return false;
        }
    }
    return true;
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::SetRotatorBacklashEnabled(bool enabled)
{
    LOGF_DEBUG("Backlash Enabled: %s", enabled ? "Enabled" : "Disabled");
    backlashEnabledCCAA = enabled;
    return true;
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::SetRotatorBacklash(int32_t steps)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        LOGF_DEBUG("Backlash: %d steps.", steps);
    
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", steps);
        if (!sendSetCommand(CCAA_CMD_BKLS, buffer))
        {
            LOG_ERROR("Failed to send Backlash command to CheapoCAA.");
            return false;
        }
        if (steps == 0)
        {
            SetRotatorBacklashEnabled(false);
        }
        refreshSettings = true;
        return true;
    }
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::SyncRotator(double degrees)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%lf", degrees);
        if (!sendSetCommand(CCAA_CMD_RPOS, buffer))
        {
            LOG_ERROR("Failed to send Move command to CheapoCAA.");
            return false;
        }
        refreshSettings = true;
        return true;
    }
}

bool CheapoCAA::setRotatorSpeed(unsigned int rate)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", rate);
        if (!sendSetCommand(CCAA_CMD_RSPD, buffer))
        {
            LOG_ERROR("Failed to set rotator speed on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator Speed to %d", rate);
        return true;
    }
}

bool CheapoCAA::setRotatorAcceleration(unsigned int rate)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", rate);
        if (!sendSetCommand(CCAA_CMD_RACC, buffer))
        {
            LOG_ERROR("Failed to set rotator acceleration on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator Acceleration to %d", rate);
        return true;
    }
}

bool CheapoCAA::setHomeType(unsigned int type)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", type);
        if (!sendSetCommand(CCAA_CMD_RHMT, buffer))
        {
            LOG_ERROR("Failed to set rotator homing type on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator homing type to %d", type);
        return true;
    }
}

bool CheapoCAA::setHomeDirection(unsigned int direction)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", direction);
        if (!sendSetCommand(CCAA_CMD_RHMD, buffer))
        {
            LOG_ERROR("Failed to set rotator home direction on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator home direction to %d", direction);
        return true;
    }
}

bool CheapoCAA::setHomeOnPowerUp(unsigned int enable)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        // INDI_ENABLED = 0 while CheapoCAA Enable = 1 so reverse it for sending the command
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", (int)(enable == INDI_ENABLED));
        if (!sendSetCommand(CCAA_CMD_RHOP, buffer))
        {
            LOG_ERROR("Failed to set rotator home on power up on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator home on power up to %d", enable);
        return true;
    }
}

bool CheapoCAA::setWrapProtection(float wrapPosition, float activeZone)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%4.2f", wrapPosition);
        if (!sendSetCommand(CCAA_CMD_RWP, buffer))
        {
            LOG_ERROR("Failed to set rotator wrap position on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator wrap position to %4.2f", wrapPosition);

        memset(buffer, '\0', CCAA_COMMAND_LENGTH);
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%4.2f", activeZone);
        if (!sendSetCommand(CCAA_CMD_RACZ, buffer))
        {
            LOG_ERROR("Failed to set rotator active zone on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set Rotator active zone to %4.2f", activeZone);

        return true;
    }
}


bool CheapoCAA::setDriverCurrents(unsigned int runCurrent, unsigned int holdCurrent)
{
    if (!rotatorReady())
    {
        LOGF_WARN("Command not allowed while rotator is %s.", (rotatorHoming) ? "homing":"moving");
        return false;
    }
    else
    {
        char buffer[CCAA_COMMAND_LENGTH] = {'\0'};
        
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", runCurrent);
        if (!sendSetCommand(CCAA_CMD_RCUR, buffer))
        {
            LOG_ERROR("Failed to set driver run current on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set driver run current to %d", runCurrent);

        memset(buffer, '\0', CCAA_COMMAND_LENGTH);
        snprintf(buffer, CCAA_COMMAND_LENGTH, "%d", holdCurrent);
        if (!sendSetCommand(CCAA_CMD_HCUR, buffer))
        {
            LOG_ERROR("Failed to set driver hold current on CheapoCAA.");
            return false;
        }
        LOGF_DEBUG("Set driver hold current to %d", holdCurrent);

        return true;
    }
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev && !strcmp(dev, getDeviceName()))
    {
        if (RotatorSpeedSP.isNameMatch(name))
        {
            RotatorSpeedSP.update(states, names, n);
            RotatorSpeedSP.setState(IPS_BUSY);
            RotatorSpeedSP.apply();
            refreshSettings = setRotatorSpeed(RotatorSpeedSP.findOnSwitchIndex());
            return refreshSettings && readSettings();
        }

        if (RotatorAccelerationSP.isNameMatch(name))
        {
            RotatorAccelerationSP.update(states, names, n);
            RotatorAccelerationSP.setState(IPS_BUSY);
            RotatorAccelerationSP.apply();
            refreshSettings = setRotatorAcceleration(RotatorAccelerationSP.findOnSwitchIndex());
            return refreshSettings && readSettings();
        }

        if (HomingTypeSP.isNameMatch(name))
        {
            HomingTypeSP.update(states, names, n);
            HomingTypeSP.setState(IPS_BUSY);
            HomingTypeSP.apply();
            refreshSettings = setHomeType(HomingTypeSP.findOnSwitchIndex());
            return refreshSettings && readSettings();
        }

        if (HomingDirectionSP.isNameMatch(name))
        {
            HomingDirectionSP.update(states, names, n);
            HomingDirectionSP.setState(IPS_BUSY);
            HomingDirectionSP.apply();
            refreshSettings = setHomeDirection(HomingDirectionSP.findOnSwitchIndex());
            return refreshSettings && readSettings();
        }

        if (HomeOnPowerUpSP.isNameMatch(name))
        {
            HomeOnPowerUpSP.update(states, names, n);
            HomeOnPowerUpSP.setState(IPS_BUSY);
            HomeOnPowerUpSP.apply();
            refreshSettings = setHomeOnPowerUp(HomeOnPowerUpSP.findOnSwitchIndex());
            return refreshSettings && readSettings();
        }

        if (RefreshSP.isNameMatch(name))
        {
            RefreshSP.update(states, names, n);
            RefreshSP.setState(IPS_BUSY);
            RefreshSP.apply();
            refreshSettings = true;
            return refreshSettings && readSettings();
        }
    }

    return INDI::Rotator::ISNewSwitch(dev, name, states, names, n);
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev && !strcmp(dev, getDeviceName()))
    {
        // CheapCAA has built in Wire Wrap Prevention so INDI Rotator Limit should be set to Zero
        // Provide info if not set to zero and pass through
        if (RotatorLimitsNP.isNameMatch(name))
        {
            if (values[0] != 0)
            {
                LOG_INFO("Rotator Limits are handled by the CheapoCAA device. Use Limit settings in Options tab.");
            }
        }

        // Wrap protection
       if (WrapPreventionNP.isNameMatch(name))
        {
            WrapPreventionNP.update(values, names, n);
            WrapPreventionNP.setState(IPS_BUSY);
            WrapPreventionNP.apply();
            refreshSettings = setWrapProtection( values[0], values[1]);
            return  refreshSettings && readSettings();
        }

        // Driver Current
       if (DriverCurrentNP.isNameMatch(name))
        {
            DriverCurrentNP.update(values, names, n);
            DriverCurrentNP.setState(IPS_BUSY);
            DriverCurrentNP.apply();
            refreshSettings = setDriverCurrents( values[0], values[1]);
            return  refreshSettings && readSettings();
        }
    }

    return INDI::Rotator::ISNewNumber(dev, name, values, names, n);
}

/////////////////////////////////////////////////////////////////////////////
///
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::readSettings()
{
    char resp[CCAA_RESPONSE_LENGTH] = {'\0'};

    // Check motor temperature if it has been updated on the device (every 15 sec)
    // or on forced refresh
    motorTempLastChecked = motorTempLastChecked + getCurrentPollingPeriod();
    if ((refreshSettings) || (motorTempLastChecked >= CCAA_TEMP_UPDATE))
    {
        motorTempLastChecked = 0;
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_MTP, resp))
        {
            float mTemperature;
            if (sscanf(resp, "%f", &mTemperature) == 1)
            {
                MotorTemperatureNP[0].setValue(mTemperature);
                MotorTemperatureNP.setState(IPS_OK);
                MotorTemperatureNP.apply();
                if (mTemperature > CCAA_TEMP_WARN_LIMIT)
                {
                    LOGF_WARN("Motor temperature %3.2f C is greater than %3.2f C.", mTemperature, CCAA_TEMP_WARN_LIMIT);
                }
            }
        }
    }

    // Check if Homing and update
    if (rotatorHoming)
    {
        // Check if still homing
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RHMG, resp))
        {
            std::string responseStr(resp, strlen(resp));
            if (responseStr == "1")
            {
                LOG_DEBUG("Rotator is still homing.");
                // Still homing
                refreshSettings = false;
                return true;
            }
            else
            {
                LOGF_INFO("Rotator homing %s.", (rotatorAborted) ? "aborted":"completed");
                rotatorAborted = false;
                rotatorHoming = false;
                refreshSettings = true;
                HomeRotatorSP[0].setState(ISS_OFF);
                HomeRotatorSP.setState(IPS_OK);
                HomeRotatorSP.apply();
            }
        }
    }
 
    // Check if Moving and update
    if (rotatorMoving)
    {
        memset(resp, '\0', sizeof(resp));
        // Check if still moving
        if (sendGetCommand(CCAA_CMD_RMVG, resp))
        {
            std::string responseStr(resp, strlen(resp));
            if (responseStr == "1")
            {
                LOG_DEBUG("Rotator is still moving.");
                // Still moving Update position
                memset(resp, '\0', sizeof(resp));
                if (sendGetCommand(CCAA_CMD_RPOS, resp))
                {
                    double position;
                    if (sscanf(resp, "%lf", &position) == 1)
                    {
                        GotoRotatorNP[0].setValue(position);
                        GotoRotatorNP.apply();
                    }
                }
                refreshSettings = false;
                return true;
            }
            else
            {
                LOGF_DEBUG("Rotator movement %s.", (rotatorAborted) ? "aborted":"completed");
                rotatorAborted = false;
                rotatorMoving = false;
                refreshSettings = true;
            }
        }
    }

    // Only refresh settings when needed to reduce query impact on rotator
    if (refreshSettings)
    {
        // Rotator Position
        char resp[CCAA_RESPONSE_LENGTH] = {'\0'};

        refreshSettings = false;

        // Current position
        if (sendGetCommand(CCAA_CMD_RPOS, resp))
        {
            double position;
            if (sscanf(resp, "%lf", &position) == 1)
            {
                GotoRotatorNP[0].setValue(position);
                GotoRotatorNP.setState(IPS_OK);
                GotoRotatorNP.apply();
            }
        }

        // Current Absolute position
        if (sendGetCommand(CCAA_CMD_RABP, resp))
        {
            double position;
            if (sscanf(resp, "%lf", &position) == 1)
            {
                AbsolutePositionNP[0].setValue(position);
                AbsolutePositionNP.setState(IPS_OK);
                AbsolutePositionNP.apply();
            }
        }


        // Reverse rotation
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RR, resp))
        {
            unsigned int enabled;
            if (sscanf(resp, "%d", &enabled) == 1)
            {
                ReverseRotatorSP.reset();
                ReverseRotatorSP[(int)(enabled == INDI_ENABLED)].setState(ISS_ON);
                ReverseRotatorSP.setState(IPS_OK);
                ReverseRotatorSP.apply();
            }
        }

        // Backlash settings
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_BKLS, resp))
        {
            unsigned int steps;
            if (sscanf(resp, "%d", &steps) == 1)
            {
                if ((!backlashEnabledCCAA) && (steps != 0))
                {
                    SetRotatorBacklashEnabled(true);
                }
                RotatorBacklashNP[0].setValue(steps);
                RotatorBacklashNP.setState(IPS_OK);
                RotatorBacklashNP.apply();
            }
        }
        
        RotatorBacklashSP.reset();
        RotatorBacklashSP[(int)(!backlashEnabledCCAA)].setState(ISS_ON);
        RotatorBacklashSP.setState(IPS_OK);
        RotatorBacklashSP.apply(); 

        // Speed
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RSPD, resp))
        {
            unsigned int rate;
            if (sscanf(resp, "%d", &rate) == 1)
            {
                RotatorSpeedSP.reset();
                RotatorSpeedSP[rate].setState(ISS_ON);
                RotatorSpeedSP.setState(IPS_OK);
                RotatorSpeedSP.apply();
            }
        }

        // Acceleration
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RACC, resp))
        {
            unsigned int rate;
            if (sscanf(resp, "%d", &rate) == 1)
            {
                RotatorAccelerationSP.reset();
                RotatorAccelerationSP[rate].setState(ISS_ON);
                RotatorAccelerationSP.setState(IPS_OK);
                RotatorAccelerationSP.apply();  
            }
        }

        

        // Homing Type
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RHMT, resp))
        {
            unsigned int type;
            if (sscanf(resp, "%d", &type) == 1)
            {
                HomingTypeSP.reset();
                HomingTypeSP[type].setState(ISS_ON);
                HomingTypeSP.setState(IPS_OK);
                HomingTypeSP.apply();
            }
        }

        // Homing Direction
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RHMD, resp))
        {
            unsigned int direction;
            if (sscanf(resp, "%d", &direction) == 1)
            {
                HomingDirectionSP.reset();
                HomingDirectionSP[direction].setState(ISS_ON);
                HomingDirectionSP.setState(IPS_OK);
                HomingDirectionSP.apply();
            }
        }

        // Home on power up
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RHOP, resp))
        {
            unsigned int enable;
            if (sscanf(resp, "%d", &enable) == 1)
            {
                HomeOnPowerUpSP.reset();
                HomeOnPowerUpSP[(int)(enable == INDI_ENABLED)].setState(ISS_ON);
                HomeOnPowerUpSP.setState(IPS_OK);
                HomeOnPowerUpSP.apply();
            }
        }

        // Homing Offset
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RHOS, resp))
        {
            long offset;
            if (sscanf(resp, "%ld", &offset) == 1)
            {
                HomingOffsetNP[0].setValue(offset);
                HomingOffsetNP.setState(IPS_OK);
                HomingOffsetNP.apply();
            }
        }

        // Wrap Protection
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RWP, resp))
        {
            float position;
            if (sscanf(resp, "%f", &position) == 1)
            {
                WrapPreventionNP[0].setValue(position);
            }
        }

        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RACZ, resp))
        {
            float zone;
            if (sscanf(resp, "%f", &zone) == 1)
            {
                WrapPreventionNP[1].setValue(zone);
                WrapPreventionNP.setState(IPS_OK);
                WrapPreventionNP.apply();
            }
        }

        // Driver Current
        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_RCUR, resp))
        {
            unsigned int current;
            if (sscanf(resp, "%d", &current) == 1)
            {
                DriverCurrentNP[0].setValue(current);
            }
        }

        memset(resp, '\0', sizeof(resp));
        if (sendGetCommand(CCAA_CMD_HCUR, resp))
        {
            unsigned int current;
            if (sscanf(resp, "%d", &current) == 1)
            {
                DriverCurrentNP[1].setValue(current);
                DriverCurrentNP.setState(IPS_OK);
                DriverCurrentNP.apply();
            }
        }

        // Refresh
        if (RefreshSP.getState() != IPS_OK)
        {
            RefreshSP.reset();
            RefreshSP[0].setState(ISS_OFF);
            RefreshSP.setState(IPS_OK);
            RefreshSP.apply();
        }
    }

    return true;
}

void CheapoCAA::TimerHit()
{
    // Check if a reconnect is needed.
    if ((reconnectToCheapoCAA) || (apiTcpErrorCount > CCAA_MAX_API_ERROR_COUNT))
    {
        if (!Disconnect())
            LOG_INFO("Disconnect failed");
        setConnected(false, IPS_IDLE);
        updateProperties();
        LOG_INFO("Waiting 10 seconds before attempting to reconnect.");
        RemoveTimer(timerIndex);

        int i = 1;
        do
        {
            sleep(10);
            if (!Connect())
            {
                i++;
                if (i <= 5)
                    LOGF_INFO("Could not reconnect waiting 10 seconds before attempt %d of 5.", i);
                else
                {
                    LOGF_ERROR("Could not reconnect after %d attempts", i - 1);
                    setConnected(false, IPS_OK);
                }
            }
            else
            {
                i = 0;
                setConnected(true, IPS_OK);
            }
        }
        while ((i != 0) && (i <= 5));

        reconnectToCheapoCAA = false;
        apiTcpErrorCount = 0;
        updateProperties();
        return;
    }
    
    if (!isConnected())
    {
        return;
    }

    // Get temperatures etc.
    readSettings();
    timerIndex = SetTimer(getCurrentPollingPeriod());
}

/////////////////////////////////////////////////////////////////////////////
/// Save configuration items
/////////////////////////////////////////////////////////////////////////////
bool CheapoCAA::saveConfigItems(FILE *fp)
{
    // Configuration settings are saved on the device and pulled from the device

    INDI::Rotator::saveConfigItems(fp);
    return true;

}

/////////////////////////////////////////////////////////////////////////////
/// Send Command
/////////////////////////////////////////////////////////////////////////////

bool CheapoCAA::sendCommand(const char *cmd, char *resp)
{
    int nbytes_written = 0, nbytes_read = 0, rc = -1;
    char errstr[MAXRBUF];

    LOGF_DEBUG("CMD: [%s]", cmd);
    tcflush(PortFD, TCIOFLUSH);
    if ((rc = tty_write_string(PortFD, cmd, &nbytes_written)) != TTY_OK)
    {
        tty_error_msg(rc, errstr, MAXRBUF);
        LOGF_ERROR("Error writing command %s: %s.", cmd, errstr);
        if (rc == TTY_WRITE_ERROR) // Write error - set reconnect immediately
        {
            reconnectToCheapoCAA = true;
        }
        apiTcpErrorCount += 1;
        return false;
    }

    if (resp)
    {
        if ((rc = tty_nread_section(PortFD, resp, CCAA_RESPONSE_LENGTH, '\n', CCAA_READ_TIMEOUT, &nbytes_read)) != TTY_OK)
        {
            tty_error_msg(rc, errstr, MAXRBUF);
            LOGF_ERROR("Error reading response for command [%s]: %s.", cmd, errstr);
            apiTcpErrorCount += 1;
            return false;
        }

        if (nbytes_read < 2)
        {
            LOGF_ERROR("Invalid response [%s] for command [%s].", resp, cmd);
            return false;
        }
    }

    apiTcpErrorCount = 0;
    return true;
}

bool CheapoCAA::sendGetCommand(const char *cmd, char *resp)
{
    char getResponse[CCAA_RESPONSE_LENGTH] = {};
    char getCommand[CCAA_COMMAND_LENGTH] = {};

    snprintf(getCommand, CCAA_COMMAND_LENGTH, CCAA_GET_COMMAND, cmd);

    if (!this->sendCommand(getCommand, getResponse))
        return false;
    else
    {
        std::string getResponseST(getResponse, strlen(getResponse));
        try
        {
            json jsonResponse = json::parse(getResponseST);

            try
            {
                std::string jsonValue;
                jsonResponse[cmd].get_to(jsonValue);
                strcpy(resp, jsonValue.c_str());
            }
            catch (const std::exception &e)
            {
                try
                {
                    int errorCode;
                    jsonResponse["RESULT"].get_to(errorCode);
                    LOGF_DEBUG("GET command %s not supported.", cmd);
                    return false;
                }
                catch(const std::exception& e)
                {
                    LOGF_ERROR("Error parsing GET %s response for value: %s Error: %s", cmd, getResponse, e.what());
                    return false;
                }
                
            }
        }
        catch (json::exception &e)
        {
            // output exception information
            LOGF_ERROR("Error parsing GET %s response %s Error: %s", cmd, getResponseST.c_str(), e.what());
            return false;
        }
    }
    return true;
}

bool CheapoCAA::sendSetCommand(const char *cmd, const char *value)
{
    char setResponse[CCAA_RESPONSE_LENGTH] = {};
    char setCommand[CCAA_COMMAND_LENGTH] = {};
    int result = -1;

    snprintf(setCommand, CCAA_COMMAND_LENGTH, CCAA_SET_COMMAND, cmd, value);

    if (this->sendCommand(setCommand, setResponse))
    {
        std::string setResponseST(setResponse, strlen(setResponse));
        try
        {
            json jsonResponse = json::parse(setResponseST);

            try
            {
                jsonResponse["RESULT"].get_to(result);
            }
            catch (const std::exception &e)
            {
                LOGF_ERROR("Error parsing SET %s response for RESULT: %s Error: %s", cmd, setResponse, e.what());
                return false;
            }
        }
        catch (json::exception &e)
        {
            // output exception information
            LOGF_ERROR("Error parsing SET %s response %s Error: %s", cmd, setResponse, e.what());
            return false;
        }
    }
    return (result == 0);
}

bool CheapoCAA::Handshake()
{
    if (getActiveConnection() != tcpConnection)
    {
        LOG_ERROR("CheapoDC is not connected.");
        return false;
    }

    int tries = 2;
    do
    {
        if (Ack())
        {
            //LOG_INFO("CheapoCAA is online. Getting device parameters...");
            return true;
        }
        LOG_ERROR("Error retrieving data from CheapoCAA, retrying...");
    } while (--tries > 0);

    LOG_ERROR("Error retrieving data from CheapoCAA, please ensure controller is powered and the port is correct.");

    return false;
}

bool CheapoCAA::Ack()
{
    unsigned int status = 0;
    char resp[CCAA_RESPONSE_LENGTH] = {};

    // Get firmware version
    memset(resp, '\0', sizeof(resp));

    if (!this->sendGetCommand(CCAA_CMD_FW, resp))
        return false;

    FWversionTP[0].setText(resp);
    FWversionTP.setState(IPS_OK);
    FWversionTP.apply();

    if (!sscanf(resp, "%d.%d.%d", &fwMajorVersion, &fwMinorVersion, &fwPatchVersion))
    {
        LOGF_ERROR("Parsing Firmware Version: Response (%s) for Command (%s) not valid.", resp, CCAA_CMD_FW);
        return false;
    }

    // Confirm CheapoCAA status. Must be enabled = 1
    memset(resp, '\0', sizeof(resp));

    if (!this->sendGetCommand(CCAA_CMD_RSTA, resp))
        return false;

    if (!sscanf(resp, "%d", &status))
    {
        LOGF_ERROR("Parsing Rotator Status: Response (%s) for Command (%s) not valid.", resp, CCAA_CMD_RSTA);
        return false;
    }

    if (status == 0)
    {
        LOG_ERROR("Rotator Status: Returned a status of Rotator Disabled. Check device for intialization errors.");
        return false;
    }

    return true;
}