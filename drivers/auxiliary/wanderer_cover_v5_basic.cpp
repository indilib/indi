/*******************************************************************************
  Copyright(c) 2026 cfuture81. All rights reserved.

  WandererCover V5 Basic - motorized flat panel / dust cover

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

#include "wanderer_cover_v5_basic.h"

#include "connectionplugins/connectionserial.h"
#include "indicom.h"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <termios.h>
#include <vector>

static std::unique_ptr<WandererCoverV5Basic> wanderercoverv5basic(new WandererCoverV5Basic());

namespace
{
// Parses a whole field as an integer, e.g. "200". Rejects empty fields and trailing characters.
bool parseInt(const std::string &field, int &value)
{
    if (field.empty())
        return false;
    char *end = nullptr;
    errno = 0;
    long parsed = std::strtol(field.c_str(), &end, 10);
    if (errno != 0 || end == nullptr || *end != '\0')
        return false;
    value = static_cast<int>(parsed);
    return true;
}

bool parseDouble(const std::string &field, double &value)
{
    if (field.empty())
        return false;
    char *end = nullptr;
    errno = 0;
    value = std::strtod(field.c_str(), &end);
    return errno == 0 && end != nullptr && *end == '\0';
}

// The status line without line end and control characters, for the log.
std::string printable(const std::string &line)
{
    std::string result;
    for (char c : line)
        if (c >= 0x20 && c < 0x7f)
            result += c;
    return result;
}
}

WandererCoverV5Basic::WandererCoverV5Basic() : DustCapInterface(this), LightBoxInterface(this)
{
    setVersion(1, 0);
}

const char *WandererCoverV5Basic::getDefaultName()
{
    return "WandererCover V5 Basic";
}

bool WandererCoverV5Basic::initProperties()
{
    INDI::DefaultDevice::initProperties();
    DI::initProperties(MAIN_CONTROL_TAB);
    LI::initProperties(MAIN_CONTROL_TAB, CAN_DIM);

    setDriverInterface(AUX_INTERFACE | LIGHTBOX_INTERFACE | DUSTCAP_INTERFACE);

    // No simulation mode, so no addAuxControls().
    addDebugControl();
    addConfigurationControl();
    addPollPeriodControl();

    LightIntensityNP[0].setMinMax(0, 255);
    LightIntensityNP[0].setStep(1);
    LightIntensityNP[0].setValue(100);

    FirmwareTP[0].fill("FIRMWARE_VERSION", "Firmware Version", "Unknown");
    FirmwareTP.fill(getDeviceName(), "FIRMWARE_INFO", "Firmware", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

    StatusNP[STATUS_VOLTAGE].fill("VOLTAGE", "Voltage (V)", "%.2f", 0, 30, 0, 0);
    StatusNP[STATUS_DEVICE_ID].fill("DEVICE_ID", "Device ID", "%.0f", 1, 10, 1, 1);
    StatusNP.fill(getDeviceName(), "STATUS", "Status", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

    setDefaultPollingPeriod(2000);

    serialConnection = new Connection::Serial(this);
    serialConnection->setDefaultBaudRate(Connection::Serial::B_19200);
    serialConnection->registerHandshake([&]()
    {
        return Handshake();
    });
    registerConnection(serialConnection);

    return true;
}

void WandererCoverV5Basic::ISGetProperties(const char *dev)
{
    INDI::DefaultDevice::ISGetProperties(dev);
    LI::ISGetProperties(dev);
}

bool WandererCoverV5Basic::updateProperties()
{
    INDI::DefaultDevice::updateProperties();
    DI::updateProperties();
    LI::updateProperties();

    if (isConnected())
    {
        defineProperty(FirmwareTP);
        defineProperty(StatusNP);

        // The handshake read the first status line; publish it now that the properties exist.
        m_CoverState = -1;
        setCoverState(m_LastStatus.coverState, IPS_OK);
        applyStatus(m_LastStatus);
        LightSP.setState(IPS_OK);
        LightSP.apply();

        if (m_TimerID >= 0)
            RemoveTimer(m_TimerID);
        m_TimerID = SetTimer(getCurrentPollingPeriod());
    }
    else
    {
        deleteProperty(FirmwareTP);
        deleteProperty(StatusNP);
    }

    return true;
}

bool WandererCoverV5Basic::Handshake()
{
    PortFD = serialConnection->getPortFD();
    m_Move = Move::None;
    m_RxBuffer.clear();
    m_FailedPolls = 0;

    tcflush(PortFD, TCIOFLUSH);

    Status status;
    if (!sendQuery(CMD_QUERY, status, 2))
    {
        LOG_ERROR("No WandererCover V5 Basic status reply. Check the port and the baud rate (19200).");
        return false;
    }

    m_LastStatus = status;
    FirmwareTP[0].setText(std::to_string(status.firmware));
    LOGF_INFO("Connected to WandererCover V5 Basic, firmware %d, device ID %d, cover %s.", status.firmware,
              status.deviceID, status.coverState == 1 ? "open" : "closed");
    return true;
}

bool WandererCoverV5Basic::Disconnect()
{
    m_Move = Move::None;
    if (m_TimerID >= 0)
    {
        RemoveTimer(m_TimerID);
        m_TimerID = -1;
    }
    return INDI::DefaultDevice::Disconnect();
}

bool WandererCoverV5Basic::parseStatus(const std::string &line, Status &status)
{
    std::string text = line;
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();

    const std::string prefix = std::string(DEVICE_MODEL) + "A";
    if (text.compare(0, prefix.size(), prefix) != 0)
        return false;

    // Fields are terminated by 'A', including the last one.
    std::vector<std::string> fields;
    size_t start = prefix.size();
    while (start < text.size())
    {
        size_t end = text.find('A', start);
        if (end == std::string::npos)
            end = text.size();
        fields.push_back(text.substr(start, end - start));
        start = end + 1;
    }

    if (fields.size() < 7)
        return false;

    Status parsed;
    if (!parseInt(fields[0], parsed.firmware) || !parseInt(fields[1], parsed.pwm) || !parseDouble(fields[2], parsed.voltage)
            || !parseInt(fields[3], parsed.brightness) || !parseInt(fields[4], parsed.coverState)
            || !parseInt(fields[5], parsed.modeFlag) || !parseInt(fields[6], parsed.deviceID))
        return false;

    if (parsed.brightness < 0 || parsed.brightness > 255 || (parsed.coverState != 0 && parsed.coverState != 1)
            || parsed.deviceID < 1 || parsed.deviceID > 10)
        return false;

    status = parsed;
    return true;
}

bool WandererCoverV5Basic::writeCommand(int command)
{
    // The device sends nothing on its own, so anything still in the input buffer is a leftover.
    tcflush(PortFD, TCIFLUSH);

    std::string text = std::to_string(command) + "\n";
    LOGF_DEBUG("CMD <%d>", command);

    int nbytes = 0;
    int rc = tty_write_string(PortFD, text.c_str(), &nbytes);
    if (rc != TTY_OK)
    {
        char errorMessage[MAXRBUF];
        tty_error_msg(rc, errorMessage, MAXRBUF);
        LOGF_ERROR("Serial write error: %s", errorMessage);
        return false;
    }
    return true;
}

bool WandererCoverV5Basic::readStatusLine(Status &status, int timeoutSeconds)
{
    char buffer[MAX_LINE + 1] = {0};
    int nbytes = 0;
    int rc = tty_nread_section(PortFD, buffer, MAX_LINE, '\n', timeoutSeconds, &nbytes);
    if (rc != TTY_OK)
    {
        char errorMessage[MAXRBUF];
        tty_error_msg(rc, errorMessage, MAXRBUF);
        LOGF_DEBUG("Read error: %s (%d bytes <%s>)", errorMessage, nbytes, printable(std::string(buffer, nbytes)).c_str());
        if (rc == TTY_OVERFLOW)
            tcflush(PortFD, TCIFLUSH);
        return false;
    }

    std::string line(buffer, nbytes);
    LOGF_DEBUG("RES <%s>", printable(line).c_str());
    if (!parseStatus(line, status))
    {
        LOGF_DEBUG("Not a WandererCover V5 Basic status line: <%s>", printable(line).c_str());
        return false;
    }
    return true;
}

bool WandererCoverV5Basic::sendQuery(int command, Status &status, int timeoutSeconds)
{
    return writeCommand(command) && readStatusLine(status, timeoutSeconds);
}

void WandererCoverV5Basic::applyStatus(const Status &status)
{
    m_LastStatus = status;

    StatusNP[STATUS_VOLTAGE].setValue(status.voltage);
    StatusNP[STATUS_DEVICE_ID].setValue(status.deviceID);
    StatusNP.setState(IPS_OK);
    StatusNP.apply();

    if (m_Move == Move::None)
        setCoverState(status.coverState, IPS_OK);
    setLightState(status.brightness);
}

void WandererCoverV5Basic::setCoverState(int coverState, IPState state)
{
    bool closed = coverState == 0;
    bool changed = coverState != m_CoverState || ParkCapSP.getState() != state
                   || (ParkCapSP[CAP_PARK].getState() == ISS_ON) != closed;
    m_CoverState = coverState;
    if (!changed)
        return;

    ParkCapSP.reset();
    ParkCapSP[CAP_PARK].setState(closed ? ISS_ON : ISS_OFF);
    ParkCapSP[CAP_UNPARK].setState(closed ? ISS_OFF : ISS_ON);
    ParkCapSP.setState(state);
    ParkCapSP.apply();
}

void WandererCoverV5Basic::setLightState(int brightness)
{
    bool on = brightness > 0;

    // Keep the brightness setting while the light is off, it is sent again when the light is switched on.
    if (on && static_cast<int>(LightIntensityNP[0].getValue()) != brightness)
    {
        LightIntensityNP[0].setValue(brightness);
        LightIntensityNP.setState(IPS_OK);
        LightIntensityNP.apply();
    }

    if ((LightSP[FLAT_LIGHT_ON].getState() == ISS_ON) != on)
    {
        LightSP.reset();
        LightSP[FLAT_LIGHT_ON].setState(on ? ISS_ON : ISS_OFF);
        LightSP[FLAT_LIGHT_OFF].setState(on ? ISS_OFF : ISS_ON);
        LightSP.setState(IPS_OK);
        LightSP.apply();
    }
}

IPState WandererCoverV5Basic::ParkCap()
{
    return startMove(false);
}

IPState WandererCoverV5Basic::UnParkCap()
{
    return startMove(true);
}

IPState WandererCoverV5Basic::startMove(bool open)
{
    if (!writeCommand(open ? CMD_OPEN : CMD_CLOSE))
        return IPS_ALERT;

    m_Move = open ? Move::Opening : Move::Closing;
    m_MoveStart = std::chrono::steady_clock::now();
    m_RxBuffer.clear();
    LOG_INFO(open ? "Opening the cover..." : "Closing the cover...");

    // The firmware switches the light off when the cover moves.
    setLightState(0);

    // The device replies only when the movement is complete; check for that reply often.
    if (m_TimerID >= 0)
        RemoveTimer(m_TimerID);
    m_TimerID = SetTimer(MOVE_CHECK_MS);

    return IPS_BUSY;
}

void WandererCoverV5Basic::checkMove()
{
    char buffer[MAX_LINE + 1] = {0};
    int nbytes = 0;
    // Read what has arrived without waiting; the rest of a partial line is read on the next check.
    int rc = tty_nread_section_expanded(PortFD, buffer, MAX_LINE, '\n', 0, 0, &nbytes);
    if (nbytes > 0)
        m_RxBuffer.append(buffer, nbytes);

    bool opening = m_Move == Move::Opening;

    if (rc == TTY_OK)
    {
        std::string line = m_RxBuffer;
        m_RxBuffer.clear();
        LOGF_DEBUG("RES <%s>", printable(line).c_str());

        Status status;
        if (!parseStatus(line, status))
        {
            LOGF_WARN("Ignoring an unexpected reply while the cover moves: <%s>", printable(line).c_str());
            return;
        }

        // Light and voltage first; the cover state is set below, with the result of the movement.
        applyStatus(status);
        m_Move = Move::None;

        int expected = opening ? 1 : 0;
        if (status.coverState != expected)
        {
            LOGF_ERROR("The cover reports %s after the %s command.", status.coverState == 1 ? "open" : "closed",
                       opening ? "open" : "close");
            setCoverState(status.coverState, IPS_ALERT);
            return;
        }

        setCoverState(status.coverState, IPS_OK);
        LOG_INFO(opening ? "Cover open." : "Cover closed.");
        return;
    }

    if (rc == TTY_TIME_OUT && m_RxBuffer.size() <= MAX_LINE)
    {
        auto elapsed = std::chrono::steady_clock::now() - m_MoveStart;
        if (elapsed < m_MoveTimeout)
            return;

        LOGF_ERROR("The cover did not report the end of the movement within %d s.",
                   static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(m_MoveTimeout).count()));
    }
    else if (rc == TTY_TIME_OUT || rc == TTY_OVERFLOW)
    {
        LOGF_ERROR("Unexpected data while the cover moves: <%s>", printable(m_RxBuffer).c_str());
    }
    else
    {
        char errorMessage[MAXRBUF];
        tty_error_msg(rc, errorMessage, MAXRBUF);
        LOGF_ERROR("Serial read error while the cover moves: %s", errorMessage);
    }

    m_Move = Move::None;
    m_RxBuffer.clear();
    tcflush(PortFD, TCIFLUSH);
    m_CoverState = -1;
    ParkCapSP.setState(IPS_ALERT);
    ParkCapSP.apply();
}

void WandererCoverV5Basic::poll()
{
    Status status;
    if (sendQuery(CMD_QUERY, status, 1))
    {
        if (m_FailedPolls >= MAX_FAILED_POLLS)
            LOG_INFO("Status replies are back.");
        m_FailedPolls = 0;
        applyStatus(status);
        return;
    }

    if (++m_FailedPolls == MAX_FAILED_POLLS)
    {
        LOGF_ERROR("No status reply from the WandererCover for %d polls.", MAX_FAILED_POLLS);
        StatusNP.setState(IPS_ALERT);
        StatusNP.apply();
    }
}

void WandererCoverV5Basic::TimerHit()
{
    m_TimerID = -1;
    if (!isConnected())
        return;

    // A movement in progress: only wait for its reply, the device takes no other command until then.
    if (m_Move != Move::None)
        checkMove();
    else
        poll();

    m_TimerID = SetTimer(m_Move != Move::None ? MOVE_CHECK_MS : getCurrentPollingPeriod());
}

bool WandererCoverV5Basic::sendBrightness(int value)
{
    Status status;
    if (!sendQuery(value, status, 2))
    {
        LOG_ERROR("No status reply to the brightness command.");
        return false;
    }

    applyStatus(status);
    if (status.brightness != value)
    {
        LOGF_ERROR("The panel reports brightness %d instead of %d.", status.brightness, value);
        return false;
    }
    return true;
}

bool WandererCoverV5Basic::EnableLightBox(bool enable)
{
    if (m_Move != Move::None)
    {
        LOG_ERROR("The cover is moving. Switch the light when the movement is complete.");
        return false;
    }

    if (!enable)
    {
        Status status;
        if (!sendQuery(CMD_LIGHT_OFF, status, 2))
        {
            LOG_ERROR("No status reply to the light off command.");
            return false;
        }
        applyStatus(status);
        if (status.brightness != 0)
        {
            LOGF_ERROR("The panel still reports brightness %d.", status.brightness);
            return false;
        }
        return true;
    }

    if (m_CoverState != 0)
    {
        LOG_ERROR("Close the cover first. The WandererCover V5 Basic keeps the light off while the cover is open.");
        return false;
    }

    int value = static_cast<int>(LightIntensityNP[0].getValue());
    if (value < 1 || value > 255)
    {
        LOG_ERROR("Set a brightness between 1 and 255 first.");
        return false;
    }
    return sendBrightness(value);
}

bool WandererCoverV5Basic::SetLightBoxBrightness(uint16_t value)
{
    if (value > 255)
    {
        LOGF_ERROR("Brightness %d is out of range (0 to 255).", value);
        return false;
    }

    // Light off: keep the value, it is sent when the light is switched on.
    if (LightSP[FLAT_LIGHT_ON].getState() != ISS_ON)
        return true;

    if (value == 0)
        return EnableLightBox(false);

    if (m_Move != Move::None)
    {
        LOG_ERROR("The cover is moving. Set the brightness when the movement is complete.");
        return false;
    }

    return sendBrightness(value);
}

bool WandererCoverV5Basic::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if (LI::processNumber(dev, name, values, names, n))
            return true;
    }
    return INDI::DefaultDevice::ISNewNumber(dev, name, values, names, n);
}

bool WandererCoverV5Basic::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        // The device takes no command until a movement is complete. Keep reporting the running movement.
        if (ParkCapSP.isNameMatch(name) && m_Move != Move::None)
        {
            LOG_ERROR("The cover is still moving. Wait until the movement is complete.");
            ParkCapSP.apply();
            return true;
        }
        if (DI::processSwitch(dev, name, states, names, n))
            return true;
        if (LI::processSwitch(dev, name, states, names, n))
            return true;
    }
    return INDI::DefaultDevice::ISNewSwitch(dev, name, states, names, n);
}

bool WandererCoverV5Basic::ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        if (LI::processText(dev, name, texts, names, n))
            return true;
    }
    return INDI::DefaultDevice::ISNewText(dev, name, texts, names, n);
}

bool WandererCoverV5Basic::ISSnoopDevice(XMLEle *root)
{
    LI::snoop(root);
    return INDI::DefaultDevice::ISSnoopDevice(root);
}

bool WandererCoverV5Basic::saveConfigItems(FILE *fp)
{
    INDI::DefaultDevice::saveConfigItems(fp);
    return LI::saveConfigItems(fp);
}
