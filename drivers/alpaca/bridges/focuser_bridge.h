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

#pragma once

#include "device_bridge.h"
#include "basedevice.h"
#include "indiproperty.h"

#include <chrono>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#ifdef _USE_SYSTEM_JSONLIB
#include <nlohmann/json.hpp>
#else
#include <indijson.hpp>
#endif

/**
 * @brief Serves an INDI focuser as an ASCOM Alpaca focuser (IFocuserV3).
 *
 * It uses the standard properties of INDI::FocuserInterface: ABS_FOCUS_POSITION, REL_FOCUS_POSITION,
 * FOCUS_MOTION and FOCUS_ABORT_MOTION, and FOCUS_TEMPERATURE when the driver defines it.
 */
class FocuserBridge : public IDeviceBridge
{
    public:
        FocuserBridge(INDI::BaseDevice device, int deviceNumber);
        ~FocuserBridge() override;

        // IDeviceBridge implementation
        std::string getDeviceType() const override
        {
            return "focuser";
        }
        std::string getDeviceName() const override;
        int getDeviceNumber() const override
        {
            return m_DeviceNumber;
        }
        std::string getUniqueID() const override;

        void handleRequest(const std::string &method, const httplib::Request &req, httplib::Response &res) override;
        void updateProperty(INDI::Property property) override;

        // Common Alpaca API methods
        void handleConnected(const httplib::Request &req, httplib::Response &res) override;
        void handleName(const httplib::Request &req, httplib::Response &res) override;
        void handleDescription(const httplib::Request &req, httplib::Response &res) override;
        void handleDriverInfo(const httplib::Request &req, httplib::Response &res) override;
        void handleDriverVersion(const httplib::Request &req, httplib::Response &res) override;
        void handleInterfaceVersion(const httplib::Request &req, httplib::Response &res) override;

        // ASCOM Alpaca error numbers
        static constexpr int ERROR_NOT_IMPLEMENTED = 0x400;
        static constexpr int ERROR_INVALID_VALUE = 0x401;
        static constexpr int ERROR_NOT_CONNECTED = 0x407;
        static constexpr int ERROR_ACTION_NOT_IMPLEMENTED = 0x40C;
        static constexpr int ERROR_DRIVER = 0x500;

        // How long a move may go without the driver reporting it busy or done before IsMoving stops waiting for it
        static constexpr std::chrono::seconds MOVE_ACKNOWLEDGE_TIMEOUT {5};

    private:
        // IFocuserV3 properties
        void handleAbsolute(httplib::Response &res);
        void handleIsMoving(httplib::Response &res);
        void handleMaxIncrement(httplib::Response &res);
        void handleMaxStep(httplib::Response &res);
        void handlePosition(httplib::Response &res);
        void handleStepSize(httplib::Response &res);
        void handleTempComp(const httplib::Request &req, httplib::Response &res);
        void handleTempCompAvailable(httplib::Response &res);
        void handleTemperature(httplib::Response &res);

        // IFocuserV3 methods
        void handleHalt(httplib::Response &res);
        void handleMove(const httplib::Request &req, httplib::Response &res);

        // Common members that the bridge does not support
        void handleSupportedActions(httplib::Response &res);

        // True if the Alpaca client connected the device and the INDI device is connected.
        bool isConnected() const;
        // Reply NotConnected and return false if the device is not connected
        bool requireConnected(httplib::Response &res);
        bool isMoving();
        // Largest step position and largest single move, false if the focuser defines neither position property
        bool getMaxStep(int &maxStep);
        bool getMaxIncrement(int &maxIncrement);

        void sendNumber(const char *propertyName, const char *elementName, double value);
        void sendSwitch(const char *propertyName, const std::vector<std::pair<const char *, ISState>> &elements);

        // Alpaca replies. The device manager adds the transaction IDs.
        static void sendValue(httplib::Response &res, const nlohmann::json &value);
        static void sendSuccess(httplib::Response &res);
        static void sendError(httplib::Response &res, int errorNumber, const std::string &errorMessage);
        // An HTTP 400 reply, for a malformed request
        static void sendBadRequest(httplib::Response &res, const std::string &errorMessage);

        INDI::BaseDevice m_Device;
        int m_DeviceNumber;

        // Alpaca connection state. Setting Connected to false does not disconnect the INDI device, which may serve
        // other Alpaca devices (e.g. a mount with a focuser port) and other INDI clients.
        bool m_ClientConnected {false};

        // A move sent to the driver that it has not reported finished yet. The driver reports a move busy only after
        // it receives it, so the cached property state alone would make IsMoving false right after Move.
        bool m_MovePending {false};
        bool m_MoveSawBusy {false};
        std::string m_MoveProperty;
        double m_MoveTarget {0};
        std::chrono::steady_clock::time_point m_MoveRequested;

        std::mutex m_Mutex;
};
