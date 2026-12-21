/*******************************************************************************
  Copyright(c) 2026 Konstantin Baranov. All rights reserved.

  Sunobserver eADC (electronic atmospheric dispersion corrector)

  Protocol: Sunobserver eADC user manual V2.0 and V3.0, "Serial port commands".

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

#include "sunobserver_eadc.h"

#include "connectionplugins/connectionserial.h"
#include "indicom.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <termios.h>

static std::unique_ptr<SunobserverEADC> eadc(new SunobserverEADC());

SunobserverEADC::SunobserverEADC()
{
    setVersion(1, 0);
}

const char *SunobserverEADC::getDefaultName()
{
    return "Sunobserver eADC";
}

bool SunobserverEADC::initProperties()
{
    INDI::DefaultDevice::initProperties();

    setDriverInterface(AUX_INTERFACE);

    CompensationNP[0].fill("COMPENSATION", "Coefficient", "%.0f", 1, 999, 1, 0);
    CompensationNP.fill(getDeviceName(), "ADC_COMPENSATION", "Compensation", MAIN_CONTROL_TAB, IP_RW, 60, IPS_IDLE);

    TiltNP[0].fill("TILT", "Degrees", "%.0f", -89, 89, 1, 0);
    TiltNP.fill(getDeviceName(), "ADC_TILT", "Tilt", MAIN_CONTROL_TAB, IP_RW, 60, IPS_IDLE);

    ModeSP[MODE_0].fill("MODE_0", "Mode 0", ISS_OFF);
    ModeSP[MODE_1].fill("MODE_1", "Mode 1", ISS_OFF);
    ModeSP.fill(getDeviceName(), "ADC_MODE", "Mode", MAIN_CONTROL_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    AltitudeNP[0].fill("ALTITUDE", "Degrees", "%.2f", 0, 90, 0, 0);
    AltitudeNP.fill(getDeviceName(), "ALTITUDE", "Altitude", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

    TemperatureNP[0].fill("TEMPERATURE", "Celsius", "%.2f", -50, 100, 0, 0);
    TemperatureNP.fill(getDeviceName(), "TEMPERATURE", "Temperature", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

    RebootSP[0].fill("REBOOT", "Reboot Device", ISS_OFF);
    RebootSP.fill(getDeviceName(), "REBOOT_DEVICE", "Device", MAIN_CONTROL_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    addDebugControl();
    addConfigurationControl();
    addPollPeriodControl();
    setDefaultPollingPeriod(2000);

    serialConnection = new Connection::Serial(this);
    serialConnection->setDefaultBaudRate(Connection::Serial::B_9600);
    serialConnection->registerHandshake([&]()
    {
        PortFD = serialConnection->getPortFD();
        m_PortLost = false;
        m_FailedPolls = 0;
        if (!readStatus(m_Status))
        {
            LOG_ERROR("No valid status reply from the eADC.");
            return false;
        }
        return true;
    });
    registerConnection(serialConnection);

    return true;
}

bool SunobserverEADC::updateProperties()
{
    INDI::DefaultDevice::updateProperties();

    if (isConnected())
    {
        defineProperty(CompensationNP);
        defineProperty(TiltNP);
        defineProperty(ModeSP);
        defineProperty(AltitudeNP);
        defineProperty(TemperatureNP);
        defineProperty(RebootSP);

        publishStatus(m_Status, true);
        SetTimer(getCurrentPollingPeriod());
    }
    else
    {
        deleteProperty(CompensationNP);
        deleteProperty(TiltNP);
        deleteProperty(ModeSP);
        deleteProperty(AltitudeNP);
        deleteProperty(TemperatureNP);
        deleteProperty(RebootSP);
    }

    return true;
}

bool SunobserverEADC::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if (CompensationNP.isNameMatch(name))
        {
            int value = static_cast<int>(std::lround(values[0]));
            CompensationNP.setState(setCompensation(value) ? IPS_OK : IPS_ALERT);
            CompensationNP.apply();
            return true;
        }

        if (TiltNP.isNameMatch(name))
        {
            int value = static_cast<int>(std::lround(values[0]));
            TiltNP.setState(setTilt(value) ? IPS_OK : IPS_ALERT);
            TiltNP.apply();
            return true;
        }
    }

    return INDI::DefaultDevice::ISNewNumber(dev, name, values, names, n);
}

bool SunobserverEADC::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if (ModeSP.isNameMatch(name))
        {
            ModeSP.update(states, names, n);
            int mode = ModeSP.findOnSwitchIndex();
            bool done = mode == m_Status.mode || setMode(mode);
            ModeSP.reset();
            ModeSP[m_Status.mode == 1 ? MODE_1 : MODE_0].setState(ISS_ON);
            ModeSP.setState(done ? IPS_OK : IPS_ALERT);
            ModeSP.apply();
            return true;
        }

        if (RebootSP.isNameMatch(name))
        {
            RebootSP.reset();
            RebootSP.setState(reboot() ? IPS_OK : IPS_ALERT);
            RebootSP.apply();
            return true;
        }
    }

    return INDI::DefaultDevice::ISNewSwitch(dev, name, states, names, n);
}

void SunobserverEADC::TimerHit()
{
    if (!isConnected())
        return;

    // Polling would keep postponing the save of a changed setting, and with it the restart after a mode change.
    if (!settingsSaveInProgress())
        pollStatus();
    if (isConnected())
        SetTimer(getCurrentPollingPeriod());
}

bool SunobserverEADC::parseStatus(const uint8_t *frame, size_t length, Status &status)
{
    // The data bytes may take any value, ':', '#' and '*' included, so only the length frames the reply.
    if (length != STATUS_LENGTH || frame[0] != ':' || frame[9] != '*' || frame[7] > 1)
        return false;

    // Temperature is taken as signed, although the device reports 0 for any temperature below freezing.
    status.temperature = static_cast<int16_t>((frame[1] << 8) | frame[2]) / 100.0;
    status.altitude = static_cast<int16_t>((frame[3] << 8) | frame[4]) / 100.0;
    status.compensation = (frame[5] << 8) | frame[6];
    status.mode = frame[7];
    // Tilt is sent with an offset of 90: 90 is no tilt, 100 is 10 degrees clockwise, 80 is 10 degrees counterclockwise.
    status.tilt = frame[8] - 90;
    return true;
}

bool SunobserverEADC::sendCommand(const char *command, char *reply, size_t replyLength)
{
    int nbytes = 0;
    char errorMessage[MAXRBUF];

    LOGF_DEBUG("CMD <%s>", command);

    tcflush(PortFD, TCIOFLUSH);
    int rc = tty_write_string(PortFD, command, &nbytes);
    if (rc != TTY_OK)
    {
        tty_error_msg(rc, errorMessage, MAXRBUF);
        LOGF_DEBUG("Error writing %s: %s", command, errorMessage);
        m_PortLost = true;
        return false;
    }

    if (replyLength == 0)
        return true;

    rc = tty_read(PortFD, reply, static_cast<int>(replyLength), REPLY_TIMEOUT, &nbytes);

    char hex[3 * STATUS_LENGTH + 1] = {0};
    int shown = std::min(nbytes, static_cast<int>(STATUS_LENGTH));
    for (int i = 0; i < shown; i++)
        snprintf(hex + 3 * i, 4, "%02X ", static_cast<uint8_t>(reply[i]));
    if (shown > 0)
        hex[3 * shown - 1] = '\0';
    LOGF_DEBUG("RES <%s>", hex);

    // Unlike a timeout, a read or write error means that the port itself is gone, e.g. the USB cable was unplugged.
    // A read error is also an end of file, which leaves errno at 0, so tty_error_msg() would say "Success".
    if (rc == TTY_READ_ERROR)
    {
        LOGF_DEBUG("Error reading the reply to %s: the serial port failed.", command);
        m_PortLost = true;
        return false;
    }
    if (rc != TTY_OK)
    {
        tty_error_msg(rc, errorMessage, MAXRBUF);
        LOGF_DEBUG("Error reading the reply to %s: %s", command, errorMessage);
        return false;
    }

    return true;
}

bool SunobserverEADC::sendEchoCommand(const char *command)
{
    size_t length = strlen(command);
    char reply[16] = {0};
    if (length >= sizeof(reply) || !sendCommand(command, reply, length))
        return false;

    std::string expected(command, length - 1);
    expected += '*';
    if (expected != std::string(reply, length))
    {
        LOGF_ERROR("Unexpected reply to %s.", command);
        return false;
    }

    m_LastChange = std::chrono::steady_clock::now();
    return true;
}

bool SunobserverEADC::readStatus(Status &status)
{
    uint8_t frame[STATUS_LENGTH] = {0};
    if (!sendCommand(":GetAl#", reinterpret_cast<char *>(frame), STATUS_LENGTH))
        return false;

    if (!parseStatus(frame, STATUS_LENGTH, status))
    {
        LOG_DEBUG("Invalid status reply.");
        return false;
    }
    return true;
}

void SunobserverEADC::publishStatus(const Status &status, bool force)
{
    if (status.compensation != m_Status.compensation || status.tilt != m_Status.tilt || status.mode != m_Status.mode)
        m_LastChange = std::chrono::steady_clock::now();
    m_Status = status;

    if (force || CompensationNP[0].getValue() != status.compensation)
    {
        CompensationNP[0].setValue(status.compensation);
        CompensationNP.setState(IPS_OK);
        CompensationNP.apply();
    }

    if (force || TiltNP[0].getValue() != status.tilt)
    {
        TiltNP[0].setValue(status.tilt);
        TiltNP.setState(IPS_OK);
        TiltNP.apply();
    }

    if (force || ModeSP.findOnSwitchIndex() != status.mode)
    {
        ModeSP.reset();
        ModeSP[status.mode == 1 ? MODE_1 : MODE_0].setState(ISS_ON);
        ModeSP.setState(IPS_OK);
        ModeSP.apply();
    }

    if (force || AltitudeNP[0].getValue() != status.altitude || AltitudeNP.getState() != IPS_OK)
    {
        AltitudeNP[0].setValue(status.altitude);
        AltitudeNP.setState(IPS_OK);
        AltitudeNP.apply();
    }

    if (force || TemperatureNP[0].getValue() != status.temperature || TemperatureNP.getState() != IPS_OK)
    {
        TemperatureNP[0].setValue(status.temperature);
        TemperatureNP.setState(IPS_OK);
        TemperatureNP.apply();
    }
}

void SunobserverEADC::pollStatus()
{
    Status status;
    if (readStatus(status))
    {
        if (m_FailedPolls >= MAX_FAILED_POLLS)
            LOG_INFO("Communication with the eADC restored.");
        m_FailedPolls = 0;
        publishStatus(status);
        return;
    }

    if (m_PortLost)
    {
        LOG_ERROR("The eADC is disconnected. Plug it in again and connect.");
        Disconnect();
        setConnected(false, IPS_ALERT);
        updateProperties();
        return;
    }

    if (++m_FailedPolls == MAX_FAILED_POLLS)
    {
        LOG_ERROR("The eADC does not answer.");
        AltitudeNP.setState(IPS_ALERT);
        AltitudeNP.apply();
        TemperatureNP.setState(IPS_ALERT);
        TemperatureNP.apply();
    }
}

bool SunobserverEADC::setCompensation(int value)
{
    if (value < 1 || value > 999)
    {
        LOGF_ERROR("Compensation %d is out of range 1 to 999.", value);
        return false;
    }
    if (value == m_Status.compensation)
        return true;
    if (value > MAX_SERIAL_COMPENSATION)
    {
        LOGF_ERROR("Compensation above %d can only be set with the knob of the eADC: it keeps only the lowest 8 bits "
                   "of a compensation sent over serial.", MAX_SERIAL_COMPENSATION);
        return false;
    }

    char command[16];
    snprintf(command, sizeof(command), ":Co%03d#", value);
    if (!sendEchoCommand(command))
        return false;

    m_Status.compensation = value;
    CompensationNP[0].setValue(value);
    return true;
}

bool SunobserverEADC::setTilt(int value)
{
    if (value < -89 || value > 89)
    {
        LOGF_ERROR("Tilt %d is out of range -89 to 89.", value);
        return false;
    }
    if (value == m_Status.tilt)
        return true;

    char command[16];
    snprintf(command, sizeof(command), ":Ti%c%02d#", value < 0 ? '-' : '+', std::abs(value));
    if (!sendEchoCommand(command))
        return false;

    m_Status.tilt = value;
    TiltNP[0].setValue(value);
    return true;
}

bool SunobserverEADC::setMode(int mode)
{
    if (mode != 0 && mode != 1)
        return false;

    char command[16];
    snprintf(command, sizeof(command), ":Mode%d#", mode);
    if (!sendEchoCommand(command))
        return false;

    LOGF_INFO("Mode %d set. The eADC restarts in a few seconds and initializes for about a minute.", mode);
    m_Status.mode = mode;
    return true;
}

bool SunobserverEADC::reboot()
{
    if (settingsSaveInProgress())
    {
        LOG_WARN("The eADC has not saved its last setting yet. Try again in a few seconds.");
        return false;
    }

    if (!sendCommand(":Reset#", nullptr, 0))
        return false;

    LOG_INFO("The eADC restarts and initializes for about a minute.");
    return true;
}

bool SunobserverEADC::settingsSaveInProgress() const
{
    return std::chrono::steady_clock::now() - m_LastChange < m_SaveDelay;
}
