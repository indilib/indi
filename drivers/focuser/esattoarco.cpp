/*
    Primaluca Labs Essato-Arco Focuser+Rotator Driver

    Copyright (C) 2020 Piotr Zyziuk
    Copyright (C) 2020-2022 Jasem Mutlaq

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

    JM 2022.07.16: Major refactor to using json.h and update to Essato Arco
    Document protocol revision 3.3 (8th July 2022).
*/

#include "esattoarco.h"

#include "indicom.h"

#ifdef _USE_SYSTEM_JSONLIB
#include <nlohmann/json.hpp>
#else
#include <indijson.hpp>
#endif

#include <cmath>
#include <cstring>
#include <memory>
#include <algorithm>

#include <assert.h>
#include <termios.h>
#include <unistd.h>
#include <connectionplugins/connectionserial.h>
#include <sys/ioctl.h>

static std::unique_ptr<EsattoArco> esattoarco(new EsattoArco());

static const char *ENVIRONMENT_TAB  = "Environment";
static const char *ROTATOR_TAB = "Rotator";

// The way out of the lock after an incomplete calibration. An LP is also calibrated here, away from its sensor with
// "exec". A model with a sensor at each end only from the web interface: while locked, only the position tells its
// two ends apart, and the lock calls it invalid.
static const char *CALIBRATE_HINT = "Calibrate it from the ESATTO web interface. Restarting the driver lifts the lock, "
                                    "but does not correct the position.";
static const char *CALIBRATE_HINT_LP = "Calibrate it here or from the ESATTO web interface. Restarting the driver "
                                       "lifts the lock, but does not correct the position.";

static const char *calibrateHint(bool lowProfile)
{
    return lowProfile ? CALIBRATE_HINT_LP : CALIBRATE_HINT;
}

EsattoArco::EsattoArco() : RotatorInterface(this)
{
    setVersion(1, 4);

    // Focuser capabilities
    FI::SetCapability(FOCUSER_CAN_ABS_MOVE | FOCUSER_HAS_BACKLASH | FOCUSER_CAN_REL_MOVE | FOCUSER_CAN_ABORT);
    // Rotator capabilities
    RI::SetCapability(ROTATOR_CAN_ABORT | ROTATOR_CAN_SYNC | ROTATOR_CAN_REVERSE);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::initProperties()
{
    INDI::Focuser::initProperties();

    setConnectionParams();

    // Firmware information
    FirmwareTP[ESATTO_FIRMWARE_SN].fill("ESATTO_FIRMWARE_SN", "Esatto SN", "");
    FirmwareTP[ESATTO_FIRMWARE_VERSION].fill("ESATTO_FIRMWARE_VERSION", "Esatto Firmware", "");
    FirmwareTP[ARCO_FIRMWARE_SN].fill("ARCO_FIRMWARE_SN", "Arco SN", "");
    // The element name is a typo, but clients and scripts may use it: keep it.
    FirmwareTP[ARCO_FIRMWARE_VERSION].fill("VERARCO_FIRMWARE_VERSIONSION", "Arco Firmware", "");
    FirmwareTP.fill(getDeviceName(), "FOCUS_FIRMWARE", "Firmware", CONNECTION_TAB, IP_RO, 60, IPS_IDLE);

    //////////////////////////////////////////////////////
    /// Esatto Properties
    /////////////////////////////////////////////////////

    // Voltage Information
    VoltageNP[VOLTAGE_12V].fill("VOLTAGE_12V", "12v", "%.2f", 0, 100, 0., 0.);
    VoltageNP[VOLTAGE_USB].fill("VOLTAGE_USB", "USB", "%.2f", 0, 100, 0., 0.);
    VoltageNP.fill(getDeviceName(), "VOLTAGE_IN", "Voltage in", ENVIRONMENT_TAB, IP_RO, 0, IPS_IDLE);

    // Focuser temperature
    TemperatureNP[TEMPERATURE_MOTOR].fill("TEMPERATURE", "Motor (c)", "%.2f", -50, 70., 0., 0.);
    TemperatureNP[TEMPERATURE_EXTERNAL].fill("TEMPERATURE_ETX", "External (c)", "%.2f", -50, 70., 0., 0.);
    TemperatureNP.fill(getDeviceName(), "FOCUS_TEMPERATURE", "Temperature", ENVIRONMENT_TAB,
                       IP_RO, 0, IPS_IDLE);

    // Current Speed
    SpeedNP[0].fill("SPEED", "steps/s", "%.f", 0, 7000., 1, 0);
    SpeedNP.fill(getDeviceName(), "FOCUS_SPEED", "Motor Speed", MAIN_CONTROL_TAB, IP_RO, 0,
                 IPS_IDLE);

    // Backlash measurement
    BacklashMessageTP[0].fill("BACKLASH", "Backlash stage", "Press START to measure backlash.");
    BacklashMessageTP.fill(getDeviceName(), "BACKLASH_MESSAGE", "Backlash",
                           MAIN_CONTROL_TAB, IP_RO, 0, IPS_IDLE);

    // Backlash measurement stages
    BacklashMeasurementSP[BACKLASH_START].fill("BACKLASH_START", "Start", ISS_OFF);
    BacklashMeasurementSP[BACKLASH_NEXT].fill("BACKLASH_NEXT", "Next", ISS_OFF);
    BacklashMeasurementSP.fill(getDeviceName(), "FOCUS_BACKLASH", "Backlash",
                               MAIN_CONTROL_TAB,
                               IP_RW, ISR_ATMOST1, 0, IPS_IDLE);

    FocusCalibrationSP[0].fill("CALIBRATION_START", "Start", ISS_OFF);
    FocusCalibrationSP.fill(getDeviceName(), "FOCUS_CALIBRATION", "Calibrate", OPTIONS_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // Override the default Max. Position to make it Read-Only
    FocusMaxPosNP.fill(getDeviceName(), "FOCUS_MAX", "Max. Position", MAIN_CONTROL_TAB, IP_RO,
                       0, IPS_IDLE);

    //////////////////////////////////////////////////////
    /// Arco Properties
    /////////////////////////////////////////////////////
    INDI::RotatorInterface::initProperties(ROTATOR_TAB);

    setDriverInterface(getDriverInterface() | ROTATOR_INTERFACE);

    // Rotator Ticks
    RotatorAbsPosNP[0].fill("ROTATOR_ABSOLUTE_POSITION", "Ticks", "%.f", 0., 100000., 1000., 0.);
    RotatorAbsPosNP.fill(getDeviceName(), "ABS_ROTATOR_POSITION", "Goto", ROTATOR_TAB, IP_RW,
                         0, IPS_IDLE );
    // Rotator Calibration
    RotatorCalibrationSP[ARCO_CALIBRATION_START].fill("ARCO_CALIBRATION_START", "Start", ISS_OFF);
    RotatorCalibrationSP.fill(getDeviceName(), "ARCO_CALIBRATION", "Calibrate", ROTATOR_TAB,
                              IP_RW, ISR_ATMOST1, 0, IPS_IDLE);

    // Read reverse rotator config
    ReverseRotatorSP.load();

    //////////////////////////////////////////////////////
    // Defaults
    /////////////////////////////////////////////////////

    // Relative and absolute movement
    FocusRelPosNP[0].setMin(0.);
    FocusRelPosNP[0].setMax(50000.);
    FocusRelPosNP[0].setValue(0);
    FocusRelPosNP[0].setStep(1000);

    FocusAbsPosNP[0].setMin(0.);
    FocusAbsPosNP[0].setMax(200000.);
    FocusAbsPosNP[0].setValue(0);
    FocusAbsPosNP[0].setStep(1000);

    FocusMaxPosNP[0].setValue(2097152);
    PresetNP[0].setMax(FocusMaxPosNP[0].getValue());
    PresetNP[1].setMax(FocusMaxPosNP[0].getValue());
    PresetNP[2].setMax(FocusMaxPosNP[0].getValue());

    FocusBacklashNP[0].setMin(0);
    FocusBacklashNP[0].setMax(10000);
    FocusBacklashNP[0].setStep(1);
    FocusBacklashNP[0].setValue(0);

    addAuxControls();

    setDefaultPollingPeriod(500);

    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::updateProperties()
{
    if (isConnected() && updateMaxLimit() == false)
        LOGF_WARN("Check you have the latest %s firmware. Focuser requires calibration.", getDeviceName());

    if (isConnected())
    {
        if (getStartupValues())
            LOGF_INFO("Parameters updated, %s ready for use.", getDeviceName());
        else
            LOG_WARN("Failed to inquire parameters. Check logs.");

        //Focuser
        INDI::Focuser::updateProperties();

        defineProperty(SpeedNP);
        defineProperty(BacklashMessageTP);
        defineProperty(BacklashMeasurementSP);
        defineProperty(FocusCalibrationSP);
        defineProperty(FirmwareTP);

        if (updateTemperature())
            defineProperty(TemperatureNP);

        if (updateVoltageIn())
        {
            defineProperty(VoltageNP);
            if (VoltageNP[VOLTAGE_12V].getValue() < 11.0)
                LOG_WARN("Please check 12v DC power supply is connected. The Arco cannot rotate reliably on USB power.");
        }

        // Rotator
        INDI::RotatorInterface::updateProperties();
        defineProperty(RotatorAbsPosNP);
        defineProperty(RotatorCalibrationSP);
        defineProperty(&RotCalibrationMessageTP);
    }
    else
    {
        //Focuser
        INDI::Focuser::updateProperties();

        if (TemperatureNP.getState() == IPS_OK)
            deleteProperty(TemperatureNP);

        deleteProperty(FirmwareTP.getName());
        deleteProperty(VoltageNP.getName());
        deleteProperty(BacklashMessageTP);
        deleteProperty(BacklashMeasurementSP);
        deleteProperty(FocusCalibrationSP);
        deleteProperty(SpeedNP);

        // Rotator
        INDI::RotatorInterface::updateProperties();
        deleteProperty(RotatorAbsPosNP);
        deleteProperty(RotatorCalibrationSP);
        deleteProperty(RotCalibrationMessageTP.name);
    }

    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::Handshake()
{
    if (Ack())
    {
        LOGF_INFO("%s is online. Getting parameters...", getDeviceName());
        return true;
    }

    LOG_INFO("Error retrieving data from device, please ensure focuser is powered and the port is correct.");
    return false;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
const char *EsattoArco::getDefaultName()
{
    return "Esatto Arco";
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::updateTemperature()
{
    double temperature = 0;
    if (m_Esatto->getMotorTemp(temperature))
    {
        TemperatureNP[TEMPERATURE_MOTOR].setValue(temperature);
        TemperatureNP.setState(IPS_OK);
    }
    else
        TemperatureNP.setState(IPS_ALERT);

    TemperatureNP[TEMPERATURE_EXTERNAL].setValue(-273.15);
    if (m_Esatto->getExternalTemp(temperature) && temperature > -127)
    {
        TemperatureNP[TEMPERATURE_EXTERNAL].setValue(temperature);
    }

    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::updateMaxLimit()
{
    uint32_t maxLimit = 0;

    if (m_Esatto->getMaxPosition(maxLimit) && maxLimit > 0)
    {
        FocusMaxPosNP[0].setMax(maxLimit);
        if (FocusMaxPosNP[0].getValue() > maxLimit)
            FocusMaxPosNP[0].setValue(maxLimit);

        FocusAbsPosNP[0].setMin(0);
        FocusAbsPosNP[0].setMax(maxLimit);
        FocusAbsPosNP[0].setValue(0);
        FocusAbsPosNP[0].setStep((FocusAbsPosNP[0].getMax() - FocusAbsPosNP[0].getMin()) / 50.0);

        FocusRelPosNP[0].setMin(0.);
        FocusRelPosNP[0].setMax(FocusAbsPosNP[0].getStep());
        FocusRelPosNP[0].setValue(0);
        FocusRelPosNP[0].setStep(FocusAbsPosNP[0].getStep());

        PresetNP[0].setMax(maxLimit);
        PresetNP[0].setStep((FocusAbsPosNP[0].getMax() - FocusAbsPosNP[0].getMin()) / 50.0);
        PresetNP[1].setMax(maxLimit);
        PresetNP[1].setStep((FocusAbsPosNP[0].getMax() - FocusAbsPosNP[0].getMin()) / 50.0);
        PresetNP[2].setMax(maxLimit);
        PresetNP[2].setStep((FocusAbsPosNP[0].getMax() - FocusAbsPosNP[0].getMin()) / 50.0);


        FocusMaxPosNP.setState(IPS_OK);
        return true;
    }

    FocusMaxPosNP.setState(IPS_ALERT);
    return false;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::SetFocuserBacklash(int32_t steps)
{
    // A configuration load sends the backlash once for the switch and once for the value. The focuser keeps it
    // itself, so nothing is written when it already has it. Without a reading the value is sent as before.
    uint32_t current = 0;
    if (steps >= 0 && m_Esatto->getBacklash(current) && current == static_cast<uint32_t>(steps))
    {
        LOGF_DEBUG("The focuser backlash is already %u steps, nothing sent.", current);
        return true;
    }
    return m_Esatto->setBacklash(steps);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::updatePosition()
{
    uint32_t steps;
    // Update focuser position
    if (m_Esatto->getAbsolutePosition(steps))
        FocusAbsPosNP[0].setValue(steps);

    double arcoPosition = 0;
    // Update Arco steps position
    if (m_Arco->getAbsolutePosition(PrimalucaLabs::UNIT_STEPS, arcoPosition))
    {
        //Update Rotator Position
        RotatorAbsPosNP[0].setValue(arcoPosition);
    }

    // Update Arco degrees position
    if (m_Arco->getAbsolutePosition(PrimalucaLabs::UNIT_DEGREES, arcoPosition))
    {
        //Update Rotator Position
        const bool isReversed = ReverseRotatorSP[INDI_ENABLED].getState() == ISS_ON;
        if (isReversed)
            GotoRotatorNP[0].setValue(range360(360 - arcoPosition));
        else
            GotoRotatorNP[0].setValue(range360(arcoPosition));

    }

    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::updateVoltageIn()
{
    double voltage = 0;
    if (m_Esatto->getVoltage12v(voltage))
        VoltageNP[VOLTAGE_12V].setValue(voltage);

    VoltageNP.setState((voltage >= 11.0) ? IPS_OK : IPS_ALERT);
    if (m_Esatto->getVoltageUSB(voltage))
        VoltageNP[VOLTAGE_USB].setValue(voltage);
    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
void EsattoArco::updateSpeed()
{
    uint32_t speed = 0;
    if (m_Esatto->getCurrentSpeed(speed) && SpeedNP[0].getValue() != speed)
    {
        SpeedNP[0].setValue(speed);
        SpeedNP.apply();
    }
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::isZeroPositionValid()
{
    if (!m_ZeroInvalid)
        return true;

    // A calibration completed since, also one started from the web interface or the hand pad
    uint32_t count = 0;
    if (m_CalibrationCountKnown && m_Esatto->getCalibrationCount(count) && count > m_CalibrationCount)
    {
        m_ZeroInvalid = false;
        LOG_INFO("The focuser was calibrated, moves are possible again.");
    }
    return !m_ZeroInvalid;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::isCalibrationCompleted()
{
    // CAL_STATUS also returns to "stop" when the firmware gives up, e.g. 120 s without reaching the sensor
    uint32_t count = 0;
    return !m_CalibrationCountKnown || (m_Esatto->getCalibrationCount(count) && count > m_CalibrationCount);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::isFocusMoveFinished()
{
    if (m_Esatto->isBusy())
        return false;

    // The position stays put during the calibration, CAL_STATUS tells when it is done
    if (FocusCalibrationSP.getState() == IPS_BUSY)
        return m_FocusMoveTimer.elapsed() >= MOVE_START_GRACE_MS && !m_Esatto->isCalibrating();

    return FocusAbsPosNP[0].getValue() != m_FocusMoveStart || m_FocusMoveTimer.elapsed() >= MOVE_START_GRACE_MS;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::isRotatorMoveFinished()
{
    if (m_Arco->isBusy())
    {
        m_RotatorStopped = false;
        return false;
    }

    if (RotatorAbsPosNP[0].getValue() == m_RotatorMoveStart && m_RotatorMoveTimer.elapsed() < MOVE_START_GRACE_MS)
        return false;

    if (!m_RotatorStopped)
    {
        m_RotatorStopped = true;
        m_RotatorStopTimer.start();
    }

    if (m_RotatorTargetInSteps)
    {
        const double error = std::abs(RotatorAbsPosNP[0].getValue() - m_RotatorTarget);
        if (error <= ROTATOR_TARGET_TOLERANCE_STEPS)
            return true;

        if (m_RotatorStopTimer.elapsed() < ROTATOR_SETTLE_MS)
            return false;

        LOGF_WARN("Arco stopped %.f steps from the target position %.f.", error, m_RotatorTarget);
        return true;
    }

    const double error = std::abs(range180(GotoRotatorNP[0].getValue() - m_RotatorTarget));
    if (error <= ROTATOR_TARGET_TOLERANCE)
        return true;

    if (m_RotatorStopTimer.elapsed() < ROTATOR_SETTLE_MS)
        return false;

    LOGF_WARN("Arco stopped %.2f degrees from the target angle %.2f.", error, m_RotatorTarget);
    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        // Set backlash
        if (BacklashMeasurementSP.isNameMatch(name))
        {
            BacklashMeasurementSP.setState(IPS_BUSY);
            BacklashMeasurementSP.update(states, names, n);

            auto current_switch = BacklashMeasurementSP.findOnSwitchIndex();
            if (current_switch < 0)
            {
                BacklashMeasurementSP.setState(IPS_IDLE);
                BacklashMeasurementSP.apply();
                return true;
            }

            BacklashMeasurementSP[current_switch].setState(ISS_ON);
            BacklashMeasurementSP.apply();

            if (current_switch == BACKLASH_START)
            {
                if (bStage == BacklashIdle || bStage == BacklashComplete )
                {
                    // Start the backlash measurement process
                    LOG_INFO("Start Backlash measurement.");
                    BacklashMeasurementSP.setState(IPS_BUSY);
                    BacklashMeasurementSP.apply();

                    BacklashMessageTP[0].setText("Drive the focuser in any direction until focus changes.");
                    BacklashMessageTP.apply();

                    // Set next step
                    bStage = BacklashMinimum;
                }
                else
                {
                    LOG_INFO("Already started backlash measure. Proceed to next step.");
                    BacklashMessageTP[0].setText("Already started. Proceed to NEXT.");
                    BacklashMessageTP.apply();
                }
            }
            else if (current_switch == BACKLASH_NEXT)
            {
                if (bStage == BacklashMinimum)
                {
                    FocusBacklashNP[0].setValue(static_cast<int32_t>(FocusAbsPosNP[0].getValue()));

                    BacklashMessageTP[0].setText( "Drive the focuser in the opposite direction, then press NEXT to finish.");
                    BacklashMessageTP.apply();
                    bStage = BacklashMaximum;
                }
                else if (bStage == BacklashMaximum)
                {
                    FocusBacklashNP[0].setValue(std::abs(FocusBacklashNP[0].getValue() - FocusAbsPosNP[0].getValue()));

                    // Set Esatto backlash
                    SetFocuserBacklash(FocusBacklashNP[0].getValue());
                    FocusBacklashNP.apply();

                    SetFocuserBacklashEnabled(true);

                    BacklashMessageTP[0].setText("Backlash Measure Completed.");
                    BacklashMessageTP.apply();

                    bStage = BacklashComplete;

                    LOG_INFO("Backlash measurement completed");
                    BacklashMeasurementSP.setState(IPS_OK);
                    BacklashMeasurementSP.apply();
                    BacklashMeasurementSP[current_switch].setState(ISS_OFF);
                    BacklashMeasurementSP.apply();
                }
                else
                {
                    BacklashMessageTP[0].setText("Backlash not in progress.");
                    BacklashMessageTP.apply();
                }

            }
            return true;
        }
        // Focuser Calibration
        else if (FocusCalibrationSP.isNameMatch(name))
        {
            FocusCalibrationSP.reset();

            if (!isConnected())
            {
                LOG_ERROR("Connect the focuser before calibrating it.");
                FocusCalibrationSP.setState(IPS_ALERT);
                FocusCalibrationSP.apply();
                return true;
            }

            // Starting it again while it runs leaves the zero position off
            if (FocusCalibrationSP.getState() == IPS_BUSY)
            {
                LOG_ERROR("The focuser is calibrating. Wait until it is done.");
                FocusCalibrationSP.apply();
                return true;
            }

            // Like the web interface: at the active sensor with the focuser fully in, or away from the sensor with
            // "exec", which on an LP moves in to the sensor first. Away from the sensor the other models calibrate
            // the whole travel, which was never tried, so they still have to be moved in by hand.
            bool atSensor = false;
            if (FocusAbsPosNP.getState() == IPS_BUSY)
            {
                LOG_ERROR("Wait until the focuser stopped, then calibrate.");
                FocusCalibrationSP.setState(IPS_ALERT);
            }
            else if (m_Esatto->isCalibrating())
            {
                LOG_ERROR("The focuser reports a running calibration. Wait until it is done.");
                FocusCalibrationSP.setState(IPS_ALERT);
            }
            // Locked, a model with a sensor at each end could be at the outer one: only the position tells, and it is
            // not valid. There the web interface sends another request, never seen on a device.
            else if (!m_LowProfile && !isZeroPositionValid())
            {
                LOGF_ERROR("Moves are locked after an incomplete calibration, and on this model the driver cannot "
                           "tell at which end the focuser is. %s", calibrateHint(false));
                FocusCalibrationSP.setState(IPS_ALERT);
            }
            else if (!m_Esatto->isHallSensorDetected(atSensor) || (!atSensor && !m_LowProfile))
            {
                // After an incomplete calibration the focuser cannot be moved to its sensor from here
                if (isZeroPositionValid())
                    LOG_ERROR("Move the focuser fully in until its sensor is active, then calibrate.");
                else
                    LOGF_ERROR("The focuser is not at its sensor, and moves are locked after an incomplete calibration. %s",
                               calibrateHint(m_LowProfile));
                FocusCalibrationSP.setState(IPS_ALERT);
            }
            // The web interface asks whether the focuser is in or out when its sensor is active and sends another
            // request for a focuser fully out. Only the one for a focuser fully in has been seen on a device.
            else if (atSensor && FocusMaxPosNP[0].getValue() > 0 &&
                     FocusAbsPosNP[0].getValue() > FocusMaxPosNP[0].getValue() / 2)
            {
                if (isZeroPositionValid())
                    LOG_ERROR("The focuser is not fully in. Move it fully in until its sensor is active, then calibrate.");
                else
                    LOGF_ERROR("The focuser is not fully in, and moves are locked after an incomplete calibration. %s",
                               calibrateHint(m_LowProfile));
                FocusCalibrationSP.setState(IPS_ALERT);
            }
            else
            {
                m_CalibrationCountKnown = m_Esatto->getCalibrationCount(m_CalibrationCount);
                if (atSensor ? m_Esatto->calibrate() : m_Esatto->calibrateToSensor())
                {
                    LOG_INFO(atSensor ? "Calibrating the focuser. Please wait." :
                             "The focuser moves in to its sensor and calibrates there. Please wait.");
                    m_FocusMoveStart = FocusAbsPosNP[0].getValue();
                    m_FocusMoveTimer.start();
                    FocusCalibrationSP.setState(IPS_BUSY);
                    FocusAbsPosNP.setState(IPS_BUSY);
                    FocusAbsPosNP.apply();
                }
                else
                    FocusCalibrationSP.setState(IPS_ALERT);
            }

            FocusCalibrationSP.apply();
            return true;
        }
        // Rotator Calibration
        else if (RotatorCalibrationSP.isNameMatch(name))
        {
            LOG_WARN("The Arco calibration makes a full rotation. Make sure the cables can follow it.");
            if(m_Arco->calibrate())
            {
                LOG_INFO("Calibrating Arco. Please wait.");
                m_RotatorMoveTimer.start();
                RotatorAbsPosNP.setState(IPS_BUSY);
                GotoRotatorNP.setState(IPS_BUSY);
                RotatorCalibrationSP.setState(IPS_BUSY);
                RotatorCalibrationSP.apply();
                GotoRotatorNP.apply();
                RotatorAbsPosNP.apply();
            }
            else
            {
                RotatorCalibrationSP.reset();
                RotatorCalibrationSP.setState(IPS_ALERT);
                RotatorCalibrationSP.apply();
            }
            return true;
        }
        else if (strstr(name, "ROTATOR"))
        {
            if (INDI::RotatorInterface::processSwitch(dev, name, states, names, n))
                return true;
        }
    }
    return INDI::Focuser::ISNewSwitch(dev, name, states, names, n);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev == nullptr || strcmp(dev, getDeviceName()) != 0)
        return INDI::Focuser::ISNewNumber(dev, name, values, names, n);

    else if (RotatorAbsPosNP.isNameMatch(name))
    {
        if (m_Arco->moveAbsolutePoition(PrimalucaLabs::UNIT_STEPS, values[0]))
        {
            m_RotatorMoveStart = RotatorAbsPosNP[0].getValue();
            m_RotatorMoveTimer.start();
            m_RotatorTarget = values[0];
            m_RotatorTargetInSteps = true;
            m_RotatorStopped = false;
            RotatorAbsPosNP.setState(IPS_BUSY);
        }
        else
            RotatorAbsPosNP.setState(IPS_ALERT);
        GotoRotatorNP.setState(RotatorAbsPosNP.getState());
        RotatorAbsPosNP.apply();
        GotoRotatorNP.apply();
        if (RotatorAbsPosNP.getState() == IPS_BUSY)
            LOGF_INFO("Rotator moving to %.f steps...", values[0]);
        return true;
    }
    else if (strstr(name, "ROTATOR"))
    {
        if (INDI::RotatorInterface::processNumber(dev, name, values, names, n))
            return true;
    }

    return INDI::Focuser::ISNewNumber(dev, name, values, names, n);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
IPState EsattoArco::MoveAbsFocuser(uint32_t targetTicks)
{
    // A move during the calibration leaves the zero position off
    if (FocusCalibrationSP.getState() == IPS_BUSY)
    {
        LOG_ERROR("The focuser is calibrating. Wait until it is done.");
        return IPS_ALERT;
    }

    // Also one started elsewhere, or one that still runs in the firmware after an abort
    if (m_Esatto->isCalibrating())
    {
        LOG_ERROR("The focuser reports a running calibration. Wait until it is done.");
        return IPS_ALERT;
    }

    // A move after an aborted calibration ran 60 s against the inner end of an ESATTO 2", its position counting up
    if (!isZeroPositionValid())
    {
        LOGF_ERROR("The position is not valid after an incomplete calibration. %s", calibrateHint(m_LowProfile));
        return IPS_ALERT;
    }

    // Nothing to send for a move to where the focuser stands. The last poll is not where it ends while it moves, or
    // brakes after an abort: only skip for a motor at rest whose position, read again, is the target.
    uint32_t position = 0;
    if (targetTicks == FocusAbsPosNP[0].getValue() && FocusAbsPosNP.getState() != IPS_BUSY && !m_Esatto->isBusy()
            && m_Esatto->getAbsolutePosition(position) && position == targetTicks)
        return IPS_OK;

    if (m_Esatto->goAbsolutePosition(targetTicks))
    {
        m_FocusMoveStart = FocusAbsPosNP[0].getValue();
        m_FocusMoveTimer.start();
        return IPS_BUSY;
    }
    return IPS_ALERT;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
IPState EsattoArco::MoveRelFocuser(FocusDirection dir, uint32_t ticks)
{
    int reversed = (FocusReverseSP.findOnSwitchIndex() == INDI_ENABLED) ? -1 : 1;
    int relativeTicks =  ((dir == FOCUS_INWARD) ? -ticks : ticks) * reversed;
    double newPosition = FocusAbsPosNP[0].getValue() + relativeTicks;

    return MoveAbsFocuser(newPosition);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::AbortFocuser()
{
    // MOT_STOP stops the motor, but the firmware keeps the calibration running (about 1 min at the sensor, about
    // 2 min with "exec") and does not count the travel of the aborted calibration: the zero position is off afterwards.
    if (FocusCalibrationSP.getState() == IPS_BUSY)
    {
        m_ZeroInvalid = true;
        FocusCalibrationSP.setState(IPS_ALERT);
        FocusCalibrationSP.apply();
        LOGF_WARN("Focuser calibration aborted. Its zero position is no longer valid, moves are locked. %s",
                  calibrateHint(m_LowProfile));
    }

    return m_Esatto->stop();
}

/************************************************************************************************************
 *
*************************************************************************************************************/
void EsattoArco::TimerHit()
{
    if (!isConnected())
    {
        SetTimer(getCurrentPollingPeriod());
        return;
    }

    auto currentFocusPosition = FocusAbsPosNP[0].getValue();
    auto currentRotatorPosition = RotatorAbsPosNP[0].getValue();
    if (updatePosition())
    {
        if (FocusAbsPosNP.getState() == IPS_BUSY)
            updateSpeed();

        const bool focusFinished = (FocusAbsPosNP.getState() == IPS_BUSY || FocusCalibrationSP.getState() == IPS_BUSY)
                                   && isFocusMoveFinished();

        const bool rotatorMoved = std::abs(currentRotatorPosition - RotatorAbsPosNP[0].getValue()) > 0;
        bool rotatorFinished = false;
        if (GotoRotatorNP.getState() == IPS_BUSY)
        {
            // The position stays 0 during the whole calibration, CAL_STATUS tells when it is done
            if (RotatorCalibrationSP.getState() == IPS_BUSY)
                rotatorFinished = m_RotatorMoveTimer.elapsed() >= MOVE_START_GRACE_MS && !m_Arco->isCalibrating()
                                  && !m_Arco->isBusy();
            else
                rotatorFinished = isRotatorMoveFinished();
        }

        // The positions were read while the motor was still braking, report the final ones
        if (focusFinished || rotatorFinished)
            updatePosition();

        // Focuser State Machine
        if (focusFinished)
        {
            FocusAbsPosNP.setState(IPS_OK);
            FocusRelPosNP.setState(IPS_OK);
            FocusAbsPosNP.apply();
            FocusRelPosNP.apply();

            if (FocusCalibrationSP.getState() == IPS_BUSY)
            {
                if (isCalibrationCompleted())
                {
                    m_ZeroInvalid = false;
                    FocusCalibrationSP.setState(IPS_OK);
                    LOG_INFO("Focuser calibration complete.");
                }
                else
                {
                    m_ZeroInvalid = true;
                    FocusCalibrationSP.setState(IPS_ALERT);
                    LOGF_ERROR("The focuser calibration did not complete. Its zero position may be off, moves are "
                               "locked. %s", calibrateHint(m_LowProfile));
                }
                FocusCalibrationSP.apply();
            }
        }
        else if (std::abs(currentFocusPosition - FocusAbsPosNP[0].getValue()) > 0)
            FocusAbsPosNP.apply();

        // Rotator State Machine
        if (rotatorMoved || rotatorFinished)
        {
            // Rotator was busy and now stopped?
            if (rotatorFinished)
            {
                // Check if we were calibrating
                if(RotatorCalibrationSP.getState() == IPS_BUSY)
                {
                    RotatorCalibrationSP.setState(IPS_IDLE);
                    RotatorCalibrationSP.apply();
                    LOG_INFO("Arco calibration complete.");
                    if(m_Arco->sync(PrimalucaLabs::UNIT_STEPS, 0))
                        LOG_INFO("Arco position synced to zero.");
                }
                GotoRotatorNP.setState(IPS_OK);
                RotatorAbsPosNP.setState(IPS_OK);
                GotoRotatorNP.apply();
                RotatorAbsPosNP.apply();
            }
            else
            {
                GotoRotatorNP.apply();
                RotatorAbsPosNP.apply();
            }
        }
    }

    if (m_TemperatureCounter++ == TEMPERATURE_FREQUENCY)
    {
        auto currentExternal = TemperatureNP[TEMPERATURE_EXTERNAL].getValue();
        auto currentMotor = TemperatureNP[TEMPERATURE_MOTOR].getValue();
        if (updateTemperature())
        {
            if (std::abs(currentExternal - TemperatureNP[TEMPERATURE_EXTERNAL].getValue()) >= 0.1 ||
                    std::abs(currentMotor - TemperatureNP[TEMPERATURE_MOTOR].getValue()) >= 0.1)
                TemperatureNP.apply();
        }

        auto current12V = VoltageNP[VOLTAGE_12V].getValue();
        auto currentUSB = VoltageNP[VOLTAGE_USB].getValue();
        if (updateVoltageIn())
        {
            if (std::abs(current12V - VoltageNP[VOLTAGE_12V].getValue()) >= 0.1 ||
                    std::abs(currentUSB - VoltageNP[VOLTAGE_USB].getValue()) >= 0.1)
            {
                VoltageNP.apply();
                if (VoltageNP[VOLTAGE_12V].getValue() < 11.0)
                    LOG_WARN("Please check 12v DC power supply is connected.");
            }
        }

        m_TemperatureCounter = 0;   // Reset the counter
    }

    SetTimer(getCurrentPollingPeriod());
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::getStartupValues()
{
    updatePosition();

    uint32_t backlash = 0;
    if (m_Esatto->getBacklash(backlash))
        FocusBacklashNP[0].setValue(backlash);

    json info;
    if (m_Arco->getMotorInfo(info))
    {
        int calMax, calMin;
        try
        {
            info["get"]["MOT2"]["CAL_MAXPOS"].get_to(calMax);
            info["get"]["MOT2"]["CAL_MINPOS"].get_to(calMin);
        }
        catch (json::exception &e)
        {
            // output exception information
            LOGF_ERROR("Failed to parse info: %s Exception: %s id: %d", info.dump().c_str(),
                       e.what(), e.id);
            return false;
        }
        RotatorAbsPosNP[0].setMin(calMin);
        RotatorAbsPosNP[0].setMax(calMax);
        RotatorAbsPosNP[0].setStep(std::abs(calMax - calMin) / 50.0);
    }
    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::Ack()
{
    std::string serial, firmware;

    if(initCommandSet() == false)
    {
        LOG_ERROR("Failed setting attributes on serial port and init command sets");
        return false;
    }

    // Connecting writes nothing the focuser already has: only enable a disabled Arco
    if (!m_Arco->isEnabled())
    {
        if (m_Arco->setEnabled(true) && !m_Arco->isEnabled())
        {
            LOG_ERROR("Failed to enable ARCO rotator. Please check it is powered and connected.");
            return false;
        }

        LOG_WARN("The Arco was disabled and is enabled now. It has to be calibrated before use.");
    }

    bool rc1 = m_Esatto->getSerialNumber(serial);
    bool rc2 = m_Esatto->getFirmwareVersion(firmware);

    if (rc1 && rc2)
    {
        FirmwareTP[ESATTO_FIRMWARE_SN].setText(serial);
        FirmwareTP[ESATTO_FIRMWARE_VERSION].setText(firmware);
        LOGF_INFO("Esatto SN: %s Firmware version: %s", FirmwareTP[ESATTO_FIRMWARE_SN].getText(),
                  FirmwareTP[ESATTO_FIRMWARE_VERSION].getText());
    }
    else
        return false;

    m_LowProfile = m_Esatto->isLowProfile();

    rc1 = m_Arco->getSerialNumber(serial);
    rc2 = m_Arco->getFirmwareVersion(firmware);

    if (rc1 && rc2)
    {
        FirmwareTP[ARCO_FIRMWARE_SN].setText(serial);
        FirmwareTP[ARCO_FIRMWARE_VERSION].setText(firmware);
        LOGF_INFO("Arco SN: %s Firmware version: %s", FirmwareTP[ARCO_FIRMWARE_SN].getText(),
                  FirmwareTP[ARCO_FIRMWARE_VERSION].getText());
    }
    else
        return false;

    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
void EsattoArco::setConnectionParams()
{
    serialConnection->setDefaultBaudRate(serialConnection->B_115200);
    serialConnection->setWordSize(8);
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::initCommandSet()
{
    struct termios tty_setting;
    if (tcgetattr(PortFD, &tty_setting) == -1)
    {
        LOG_ERROR("setTTYFlags: failed getting tty attributes.");
        return false;
    }
    tty_setting.c_lflag |= ICANON;
    if (tcsetattr(PortFD, TCSANOW, &tty_setting))
    {
        LOG_ERROR("setTTYFlags: failed setting attributes on serial port.");
        return false;
    }

    m_Esatto.reset(new PrimalucaLabs::Esatto(getDeviceName(), PortFD));
    m_Arco.reset(new PrimalucaLabs::Arco(getDeviceName(), PortFD));
    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::saveConfigItems(FILE *fp)
{
    Focuser::saveConfigItems(fp);
    RI::saveConfigItems(fp);
    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
IPState EsattoArco::MoveRotator(double angle)
{
    // Rotator move 0 to +180 degrees CCW
    // Rotator move 0 to -180 degrees CW
    // This is from looking at rotator from behind.
    const bool isReversed = ReverseRotatorSP[INDI_ENABLED].getState() == ISS_ON;
    double newAngle = 0;
    if (isReversed)
        newAngle = ( angle > 180 ? 360 - angle : angle * -1);
    else
        newAngle = ( angle > 180 ? angle - 360 : angle);

    if (m_Arco->moveAbsolutePoition(PrimalucaLabs::UNIT_DEGREES, newAngle))
    {
        m_RotatorMoveStart = RotatorAbsPosNP[0].getValue();
        m_RotatorMoveTimer.start();
        m_RotatorTarget = range360(angle);
        m_RotatorTargetInSteps = false;
        m_RotatorStopped = false;
        return IPS_BUSY;
    }
    return IPS_ALERT;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::AbortRotator()
{
    auto rc = m_Arco->stop();
    if (rc && RotatorAbsPosNP.getState() != IPS_IDLE)
    {
        RotatorAbsPosNP.setState(IPS_IDLE);
        GotoRotatorNP.setState(IPS_IDLE);
        RotatorAbsPosNP.apply();
        GotoRotatorNP.apply();
    }

    return rc;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool  EsattoArco::ReverseRotator(bool enabled)
{
    // Do not use Primaluca native reverse since it has some bugs
    //return m_Arco->reverse(enabled);
    INDI_UNUSED(enabled);
    GotoRotatorNP[0].setValue(range360(360 - GotoRotatorNP[0].getValue()));
    return true;
}

/************************************************************************************************************
 *
*************************************************************************************************************/
bool EsattoArco::SyncRotator(double angle)
{
    const bool isReversed = ReverseRotatorSP[INDI_ENABLED].getState() == ISS_ON;
    double newAngle = 0;
    if (isReversed)
        newAngle = ( angle > 180 ? 360 - angle : angle * -1);
    else
        newAngle = ( angle > 180 ? angle - 360 : angle);
    return m_Arco->sync(PrimalucaLabs::UNIT_DEGREES, newAngle);
}
