/*******************************************************************************
  Copyright(c) 2026 Konstantin Baranov. All rights reserved.

  Sunobserver eADC (electronic atmospheric dispersion corrector)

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

#include <chrono>
#include <cstddef>
#include <cstdint>

namespace Connection
{
class Serial;
}

class SunobserverEADC : public INDI::DefaultDevice
{
    public:
        struct Status
        {
            double temperature {0};
            double altitude {0};
            int compensation {0};
            int mode {0};
            int tilt {0};
        };

        static constexpr size_t STATUS_LENGTH {10};

        SunobserverEADC();

        const char *getDefaultName() override;
        bool initProperties() override;
        bool updateProperties() override;
        bool ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n) override;
        bool ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n) override;

        static bool parseStatus(const uint8_t *frame, size_t length, Status &status);

    protected:
        void TimerHit() override;

        // The device saves a changed setting 4 s after the last serial command or knob turn; any command, a status query
        // included, postpones the save. A restart before the save loses the change.
        std::chrono::milliseconds m_SaveDelay {std::chrono::seconds(5)};

    private:
        bool sendCommand(const char *command, char *reply, size_t replyLength);
        bool sendEchoCommand(const char *command);
        bool readStatus(Status &status);
        void publishStatus(const Status &status, bool force = false);
        void pollStatus();

        bool setCompensation(int value);
        bool setTilt(int value);
        bool setMode(int mode);
        bool reboot();

        bool settingsSaveInProgress() const;

        INDI::PropertyNumber CompensationNP {1};
        INDI::PropertyNumber TiltNP {1};
        INDI::PropertySwitch ModeSP {2};
        INDI::PropertyNumber AltitudeNP {1};
        INDI::PropertyNumber TemperatureNP {1};
        INDI::PropertySwitch RebootSP {1};

        Connection::Serial *serialConnection {nullptr};
        int PortFD {-1};

        Status m_Status;
        int m_FailedPolls {0};
        bool m_PortLost {false};
        std::chrono::steady_clock::time_point m_LastChange;

        static constexpr int MAX_SERIAL_COMPENSATION {255};
        static constexpr int MAX_FAILED_POLLS {3};
        static constexpr int REPLY_TIMEOUT {1};

        enum
        {
            MODE_0,
            MODE_1
        };
};
