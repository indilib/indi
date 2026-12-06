/*******************************************************************************
  Copyright(c) 2026 Jasem Mutlaq. All rights reserved.

  INDI Alpaca Focuser Bridge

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

#include "focuser_bridge.h"
#include "device_manager.h"
#include "indilogger.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>

using json = nlohmann::json;

// Members of the ASCOM Alpaca IFocuserV3 interface: https://ascom-standards.org/newdocs/focuser.html

FocuserBridge::FocuserBridge(INDI::BaseDevice device, int deviceNumber)
    : m_Device(device), m_DeviceNumber(deviceNumber)
{
    DEBUGFDEVICE(m_Device.getDeviceName(), INDI::Logger::DBG_SESSION, "Created focuser bridge for device %s with number %d",
                 device.getDeviceName(), deviceNumber);
}

FocuserBridge::~FocuserBridge()
{
    DEBUGFDEVICE(m_Device.getDeviceName(), INDI::Logger::DBG_SESSION, "Destroyed focuser bridge for device %s",
                 m_Device.getDeviceName());
}

std::string FocuserBridge::getDeviceName() const
{
    return m_Device.getDeviceName();
}

std::string FocuserBridge::getUniqueID() const
{
    // The device may also be served as another Alpaca device type, such as a mount with a focuser port
    return "INDI_" + std::string(m_Device.getDeviceName()) + "_Focuser";
}

void FocuserBridge::handleRequest(const std::string &method, const httplib::Request &req, httplib::Response &res)
{
    DEBUGFDEVICE(m_Device.getDeviceName(), INDI::Logger::DBG_DEBUG, "Handling focuser request: %s %s", req.method.c_str(),
                 method.c_str());

    std::lock_guard<std::mutex> lock(m_Mutex);

    const bool isGet = req.method == "GET";
    const bool isPut = req.method == "PUT";

    // Members that can be read and written
    if (method == "connected" && (isGet || isPut))
        handleConnected(req, res);
    else if (method == "tempcomp" && (isGet || isPut))
        handleTempComp(req, res);
    // Read-only members
    else if (isGet && method == "name")
        handleName(req, res);
    else if (isGet && method == "description")
        handleDescription(req, res);
    else if (isGet && method == "driverinfo")
        handleDriverInfo(req, res);
    else if (isGet && method == "driverversion")
        handleDriverVersion(req, res);
    else if (isGet && method == "interfaceversion")
        handleInterfaceVersion(req, res);
    else if (isGet && method == "supportedactions")
        handleSupportedActions(res);
    else if (isGet && method == "absolute")
        handleAbsolute(res);
    else if (isGet && method == "ismoving")
        handleIsMoving(res);
    else if (isGet && method == "maxincrement")
        handleMaxIncrement(res);
    else if (isGet && method == "maxstep")
        handleMaxStep(res);
    else if (isGet && method == "position")
        handlePosition(res);
    else if (isGet && method == "stepsize")
        handleStepSize(res);
    else if (isGet && method == "tempcompavailable")
        handleTempCompAvailable(res);
    else if (isGet && method == "temperature")
        handleTemperature(res);
    // Methods
    else if (isPut && method == "halt")
        handleHalt(res);
    else if (isPut && method == "move")
        handleMove(req, res);
    else if (isPut && method == "action")
        sendError(res, ERROR_ACTION_NOT_IMPLEMENTED, "No actions are supported");
    else if (isPut && (method == "commandblind" || method == "commandbool" || method == "commandstring"))
        sendError(res, ERROR_NOT_IMPLEMENTED, "Raw commands are not supported");
    else
        sendBadRequest(res, "Unknown focuser member or HTTP method: " + req.method + " " + method);
}

void FocuserBridge::updateProperty(INDI::Property property)
{
    std::lock_guard<std::mutex> lock(m_Mutex);

    if (!m_MovePending || !property.isNameMatch(m_MoveProperty))
        return;

    // The driver reports a move busy once it starts it, then ok or alert when it is done. A move that ends at once,
    // such as one to the current position, may be reported ok without busy, at the target.
    const IPState state = property.getState();
    if (state == IPS_BUSY)
    {
        m_MoveSawBusy = true;
        return;
    }

    INDI::PropertyNumber number(property);
    bool atTarget = false;
    if (number.isValid() && number.count() > 0)
        atTarget = std::lround(number[0].getValue()) == std::lround(m_MoveTarget);

    if (state == IPS_ALERT)
    {
        DEBUGFDEVICE(m_Device.getDeviceName(), INDI::Logger::DBG_WARNING, "Focuser move %s %g failed", m_MoveProperty.c_str(),
                     m_MoveTarget);
        m_MovePending = false;
    }
    else if (m_MoveSawBusy || (state == IPS_OK && atTarget))
        m_MovePending = false;
}

// Common members

void FocuserBridge::handleConnected(const httplib::Request &req, httplib::Response &res)
{
    if (req.method == "GET")
    {
        sendValue(res, isConnected());
        return;
    }

    std::map<std::string, std::string> formData;
    DeviceManager::parseFormUrlEncodedBody(req.body, formData);
    auto connectedIt = formData.find("Connected");
    if (connectedIt == formData.end())
    {
        sendBadRequest(res, "Missing Connected parameter");
        return;
    }

    std::string value = connectedIt->second;
    for (auto &c : value)
        c = std::tolower(static_cast<unsigned char>(c));
    if (value != "true" && value != "false")
    {
        sendBadRequest(res, "Connected must be True or False");
        return;
    }

    const bool connect = (value == "true");

    // Connect the INDI device if it is not yet. Disconnecting it is left to INDI clients: the device may also serve
    // another Alpaca device, such as the mount of a mount with a focuser port, or other INDI clients.
    if (connect && !m_Device.isConnected())
    {
        if (!m_Device.getSwitch("CONNECTION").isValid())
        {
            sendError(res, ERROR_DRIVER, "The INDI device has no CONNECTION property");
            return;
        }
        sendSwitch("CONNECTION", {{"CONNECT", ISS_ON}, {"DISCONNECT", ISS_OFF}});
    }

    m_ClientConnected = connect;
    sendSuccess(res);
}

void FocuserBridge::handleName(const httplib::Request &req, httplib::Response &res)
{
    INDI_UNUSED(req);
    sendValue(res, std::string(m_Device.getDeviceName()));
}

void FocuserBridge::handleDescription(const httplib::Request &req, httplib::Response &res)
{
    INDI_UNUSED(req);
    sendValue(res, "INDI Focuser: " + std::string(m_Device.getDeviceName()));
}

void FocuserBridge::handleDriverInfo(const httplib::Request &req, httplib::Response &res)
{
    INDI_UNUSED(req);
    sendValue(res, "INDI Alpaca Focuser Bridge");
}

void FocuserBridge::handleDriverVersion(const httplib::Request &req, httplib::Response &res)
{
    INDI_UNUSED(req);
    sendValue(res, "1.0");
}

void FocuserBridge::handleInterfaceVersion(const httplib::Request &req, httplib::Response &res)
{
    INDI_UNUSED(req);
    sendValue(res, 3);
}

void FocuserBridge::handleSupportedActions(httplib::Response &res)
{
    sendValue(res, json::array());
}

// IFocuserV3 properties

void FocuserBridge::handleAbsolute(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    sendValue(res, m_Device.getNumber("ABS_FOCUS_POSITION").isValid());
}

void FocuserBridge::handleIsMoving(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    sendValue(res, isMoving());
}

void FocuserBridge::handleMaxIncrement(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    int maxIncrement = 0;
    if (!getMaxIncrement(maxIncrement))
    {
        sendError(res, ERROR_NOT_IMPLEMENTED, "The focuser can not move by steps");
        return;
    }
    sendValue(res, maxIncrement);
}

void FocuserBridge::handleMaxStep(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    int maxStep = 0;
    if (!getMaxStep(maxStep))
    {
        sendError(res, ERROR_NOT_IMPLEMENTED, "The focuser can not move by steps");
        return;
    }
    sendValue(res, maxStep);
}

void FocuserBridge::handlePosition(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    auto absolute = m_Device.getNumber("ABS_FOCUS_POSITION");
    if (!absolute.isValid())
    {
        // IFocuserV3: Position throws PropertyNotImplemented on a relative focuser
        sendError(res, ERROR_NOT_IMPLEMENTED, "The focuser has no absolute position");
        return;
    }
    sendValue(res, static_cast<int>(std::lround(absolute[0].getValue())));
}

void FocuserBridge::handleStepSize(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    // INDI has no standard property for the step size in microns
    sendError(res, ERROR_NOT_IMPLEMENTED, "The step size is not known");
}

void FocuserBridge::handleTempComp(const httplib::Request &req, httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    // INDI has no standard temperature compensation property, so it is never available here. IFocuserV3: TempComp
    // reads False and setting it throws PropertyNotImplemented when TempCompAvailable is False.
    if (req.method == "GET")
        sendValue(res, false);
    else
        sendError(res, ERROR_NOT_IMPLEMENTED, "Temperature compensation is not available");
}

void FocuserBridge::handleTempCompAvailable(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    sendValue(res, false);
}

void FocuserBridge::handleTemperature(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    // FOCUS_TEMPERATURE is not part of the focuser interface but is what focuser drivers define. Most name its
    // element TEMPERATURE; otherwise take the first one.
    auto temperature = m_Device.getNumber("FOCUS_TEMPERATURE");
    if (!temperature.isValid() || temperature.count() == 0)
    {
        sendError(res, ERROR_NOT_IMPLEMENTED, "The focuser has no temperature sensor");
        return;
    }
    auto element = temperature.findWidgetByName("TEMPERATURE");
    sendValue(res, element ? element->getValue() : temperature[0].getValue());
}

// IFocuserV3 methods

void FocuserBridge::handleHalt(httplib::Response &res)
{
    if (!requireConnected(res))
        return;
    if (!m_Device.getSwitch("FOCUS_ABORT_MOTION").isValid())
    {
        sendError(res, ERROR_NOT_IMPLEMENTED, "The focuser can not abort a move");
        return;
    }
    sendSwitch("FOCUS_ABORT_MOTION", {{"ABORT", ISS_ON}});
    m_MovePending = false;
    sendSuccess(res);
}

void FocuserBridge::handleMove(const httplib::Request &req, httplib::Response &res)
{
    std::map<std::string, std::string> formData;
    DeviceManager::parseFormUrlEncodedBody(req.body, formData);
    auto positionIt = formData.find("Position");
    if (positionIt == formData.end())
    {
        sendBadRequest(res, "Missing Position parameter");
        return;
    }

    // Position is an Int32
    long long position = 0;
    {
        const char *text = positionIt->second.c_str();
        char *end = nullptr;
        errno = 0;
        position = std::strtoll(text, &end, 10);
        if (end == text || *end != '\0' || errno != 0 || position < std::numeric_limits<int32_t>::min()
                || position > std::numeric_limits<int32_t>::max())
        {
            sendBadRequest(res, "Position must be an integer: " + positionIt->second);
            return;
        }
    }

    if (!requireConnected(res))
        return;

    auto absolute = m_Device.getNumber("ABS_FOCUS_POSITION");
    if (absolute.isValid())
    {
        // Absolute focuser: Position is the target step position
        if (position < absolute[0].getMin() || position > absolute[0].getMax())
        {
            sendError(res, ERROR_INVALID_VALUE, "Position " + std::to_string(position) + " is outside " +
                      std::to_string(std::lround(absolute[0].getMin())) + " to " + std::to_string(std::lround(absolute[0].getMax())));
            return;
        }

        sendNumber("ABS_FOCUS_POSITION", absolute[0].getName(), position);
        m_MoveProperty = "ABS_FOCUS_POSITION";
        m_MoveTarget = position;
    }
    else
    {
        // Relative focuser: Position is the signed number of steps, positive outward
        auto relative = m_Device.getNumber("REL_FOCUS_POSITION");
        if (!relative.isValid())
        {
            sendError(res, ERROR_NOT_IMPLEMENTED, "The focuser can not move by steps");
            return;
        }

        if (position == 0)
        {
            sendSuccess(res);
            return;
        }

        const long long steps = std::llabs(position);
        if (steps < relative[0].getMin() || steps > relative[0].getMax())
        {
            sendError(res, ERROR_INVALID_VALUE, "A move of " + std::to_string(steps) + " steps is outside " +
                      std::to_string(std::lround(relative[0].getMin())) + " to " + std::to_string(std::lround(relative[0].getMax())));
            return;
        }

        // The direction must be set first. On a focuser that can move by steps, FOCUS_MOTION only sets the direction.
        if (!m_Device.getSwitch("FOCUS_MOTION").isValid())
        {
            sendError(res, ERROR_DRIVER, "The focuser has no FOCUS_MOTION property to set the direction");
            return;
        }
        const bool inward = position < 0;
        sendSwitch("FOCUS_MOTION", {{"FOCUS_INWARD", inward ? ISS_ON : ISS_OFF}, {"FOCUS_OUTWARD", inward ? ISS_OFF : ISS_ON}});
        sendNumber("REL_FOCUS_POSITION", relative[0].getName(), steps);
        m_MoveProperty = "REL_FOCUS_POSITION";
        m_MoveTarget = steps;
    }

    m_MovePending = true;
    m_MoveSawBusy = false;
    m_MoveRequested = std::chrono::steady_clock::now();
    sendSuccess(res);
}

// Helpers

bool FocuserBridge::isConnected() const
{
    return m_ClientConnected && m_Device.isConnected();
}

bool FocuserBridge::requireConnected(httplib::Response &res)
{
    if (isConnected())
        return true;
    sendError(res, ERROR_NOT_CONNECTED, "The focuser is not connected");
    return false;
}

bool FocuserBridge::isMoving()
{
    if (m_MovePending)
    {
        if (m_MoveSawBusy || std::chrono::steady_clock::now() - m_MoveRequested < MOVE_ACKNOWLEDGE_TIMEOUT)
            return true;

        DEBUGFDEVICE(m_Device.getDeviceName(), INDI::Logger::DBG_WARNING,
                     "The driver did not report focuser move %s %g busy or done, assuming it is not moving",
                     m_MoveProperty.c_str(), m_MoveTarget);
        m_MovePending = false;
    }

    // A move started by this or another client
    static const char *const movingProperties[] = {"ABS_FOCUS_POSITION", "REL_FOCUS_POSITION", "FOCUS_TIMER"};
    for (const char *name : movingProperties)
    {
        auto property = m_Device.getNumber(name);
        if (property.isValid() && property.getState() == IPS_BUSY)
            return true;
    }
    auto motion = m_Device.getSwitch("FOCUS_MOTION");
    return motion.isValid() && motion.getState() == IPS_BUSY;
}

bool FocuserBridge::getMaxStep(int &maxStep)
{
    auto absolute = m_Device.getNumber("ABS_FOCUS_POSITION");
    if (absolute.isValid())
    {
        maxStep = static_cast<int>(std::lround(absolute[0].getMax()));
        return true;
    }
    auto relative = m_Device.getNumber("REL_FOCUS_POSITION");
    if (relative.isValid())
    {
        maxStep = static_cast<int>(std::lround(relative[0].getMax()));
        return true;
    }
    return false;
}

bool FocuserBridge::getMaxIncrement(int &maxIncrement)
{
    int maxStep = 0;
    if (!getMaxStep(maxStep))
        return false;
    maxIncrement = maxStep;
    auto relative = m_Device.getNumber("REL_FOCUS_POSITION");
    if (relative.isValid())
        maxIncrement = std::min(maxIncrement, static_cast<int>(std::lround(relative[0].getMax())));
    return true;
}

void FocuserBridge::sendNumber(const char *propertyName, const char *elementName, double value)
{
    // A new property, so the cached one keeps the driver's values until the driver updates them
    INDI::PropertyNumber number {1};
    number.setDeviceName(m_Device.getDeviceName());
    number.setName(propertyName);
    number[0].setName(elementName);
    number[0].setValue(value);
    DeviceManager::getInstance()->sendNewNumber(number);
}

void FocuserBridge::sendSwitch(const char *propertyName, const std::vector<std::pair<const char *, ISState>> &elements)
{
    INDI::PropertySwitch property {elements.size()};
    property.setDeviceName(m_Device.getDeviceName());
    property.setName(propertyName);
    // The rule decides which elements are sent: only the one that is on for a one-of-many switch
    auto cached = m_Device.getSwitch(propertyName);
    if (cached.isValid())
        property.setRule(cached.getRule());
    for (size_t i = 0; i < elements.size(); i++)
    {
        property[i].setName(elements[i].first);
        property[i].setState(elements[i].second);
    }
    DeviceManager::getInstance()->sendNewSwitch(property);
}

void FocuserBridge::sendValue(httplib::Response &res, const json &value)
{
    json response =
    {
        {"Value", value},
        {"ErrorNumber", 0},
        {"ErrorMessage", ""}
    };
    res.set_content(response.dump(), "application/json");
}

void FocuserBridge::sendSuccess(httplib::Response &res)
{
    json response =
    {
        {"ErrorNumber", 0},
        {"ErrorMessage", ""}
    };
    res.set_content(response.dump(), "application/json");
}

void FocuserBridge::sendError(httplib::Response &res, int errorNumber, const std::string &errorMessage)
{
    json response =
    {
        {"ErrorNumber", errorNumber},
        {"ErrorMessage", errorMessage}
    };
    res.set_content(response.dump(), "application/json");
}

void FocuserBridge::sendBadRequest(httplib::Response &res, const std::string &errorMessage)
{
    sendError(res, ERROR_INVALID_VALUE, errorMessage);
    res.status = 400;
}
