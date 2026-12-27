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

#pragma once

#include "defaultdevice.h"
#include "indidustcapinterface.h"
#include "indilightboxinterface.h"

#include <chrono>
#include <string>

namespace Connection
{
class Serial;
}

/**
 * @brief Driver for the WandererCover V5 Basic.
 *
 * Serial protocol (WandererAstro, "Serial Protocol for WandererCover V5 Basic", firmware 20261020):
 * 19200 baud 8-N-1, ASCII numbers terminated by LF. Every command except the device ID setting is answered
 * with one full status line, open and close only when the movement is complete. The device never sends
 * anything on its own.
 */
class WandererCoverV5Basic : public INDI::DefaultDevice, public INDI::DustCapInterface, public INDI::LightBoxInterface
{
    public:
        WandererCoverV5Basic();
        virtual ~WandererCoverV5Basic() = default;

        virtual bool initProperties() override;
        virtual void ISGetProperties(const char *dev) override;
        virtual bool updateProperties() override;
        virtual bool ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n) override;
        virtual bool ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n) override;
        virtual bool ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n) override;
        virtual bool ISSnoopDevice(XMLEle *root) override;
        virtual void TimerHit() override;

        /** One status line of the device. */
        struct Status
        {
            int firmware {0};
            int pwm {0};
            double voltage {0};
            int brightness {0};
            int coverState {0};
            int modeFlag {0};
            int deviceID {0};
        };

        /**
         * @brief Parse a status line, e.g. "WandererCoverV5BA20261020A200A12.35A10A0A0A1A\r\n".
         * @return false if the line is not a complete V5 Basic status line or a field is out of range.
         */
        static bool parseStatus(const std::string &line, Status &status);

    protected:
        const char *getDefaultName() override;
        virtual bool saveConfigItems(FILE *fp) override;
        virtual bool Disconnect() override;

        // Dust cap
        virtual IPState ParkCap() override;
        virtual IPState UnParkCap() override;

        // Light box
        virtual bool SetLightBoxBrightness(uint16_t value) override;
        virtual bool EnableLightBox(bool enable) override;

        // Longest time a cover movement may take before it is reported as failed. The firmware stops the motor
        // after its own 10 s timeout and then replies.
        std::chrono::milliseconds m_MoveTimeout {std::chrono::seconds(30)};

        INDI::PropertyText FirmwareTP {1};
        INDI::PropertyNumber StatusNP {2};
        enum
        {
            STATUS_VOLTAGE,
            STATUS_DEVICE_ID
        };

    private:
        enum class Move
        {
            None,
            Opening,
            Closing
        };

        bool Handshake();
        IPState startMove(bool open);
        void checkMove();
        void poll();

        // Sends a command and reads its status reply.
        bool sendQuery(int command, Status &status, int timeoutSeconds);
        bool writeCommand(int command);
        bool readStatusLine(Status &status, int timeoutSeconds);
        bool sendBrightness(int value);
        void applyStatus(const Status &status);
        void setCoverState(int coverState, IPState state);
        void setLightState(int brightness);

        Connection::Serial *serialConnection {nullptr};
        int PortFD {-1};
        int m_TimerID {-1};

        Move m_Move {Move::None};
        std::chrono::steady_clock::time_point m_MoveStart;
        std::string m_RxBuffer;
        int m_FailedPolls {0};
        Status m_LastStatus;
        // Cover state of the last status line: 0 closed, 1 open, -1 unknown.
        int m_CoverState {-1};

        static constexpr const char *DEVICE_MODEL = "WandererCoverV5B";
        static constexpr int CMD_QUERY = 1500001;
        static constexpr int CMD_CLOSE = 1000;
        static constexpr int CMD_OPEN = 1001;
        static constexpr int CMD_LIGHT_OFF = 9999;
        static constexpr int MAX_LINE = 128;
        static constexpr int MOVE_CHECK_MS = 250;
        static constexpr int MAX_FAILED_POLLS = 3;
};
