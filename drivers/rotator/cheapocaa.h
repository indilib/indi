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

#pragma once

#include "indipropertynumber.h"
#include "indipropertyswitch.h"
#include "indirotator.h"

class CheapoCAA : public INDI::Rotator
{
    public:
        CheapoCAA();
        virtual ~CheapoCAA() = default;

        const char *getDefaultName() override;

        bool initProperties() override;
        bool updateProperties() override;
        bool ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n) override;
        bool ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n) override;

    protected:
        // Rotator specific functions
        IPState MoveRotator(double degrees) override;
        IPState HomeRotator() override;
        bool SyncRotator(double degrees) override;
        bool AbortRotator() override;
        bool ReverseRotator(bool enabled) override;
        bool SetRotatorBacklash(int32_t steps) override;
        bool SetRotatorBacklashEnabled(bool enabled) override;

        // Device specific functions
        bool Handshake() override;
        void TimerHit() override;
        bool saveConfigItems(FILE *fp) override;

    private:
        typedef enum
        {
            CONNECTION_NONE = 1 << 0,
            CONNECTION_SERIAL = 1 << 1,
            CONNECTION_TCP = 1 << 2
        } CDCConnection;

        bool sendCommand(const char *cmd, char *response);
        bool sendGetCommand(const char *cmd, char *resp);
        bool sendSetCommand(const char *cmd, const char *value);
        bool Ack();
        bool readSettings();
        bool setRotatorSpeed(unsigned int rate);
        bool setRotatorAcceleration(unsigned int rate);
        bool setWrapProtection(float wrapPoint, float activeZone);
        bool setDriverCurrents(unsigned int runCurrent, unsigned int holdCurrent);
        bool setHomeType(unsigned int type);
        bool setHomeDirection(unsigned int direction);
        bool setHomeOnPowerUp(unsigned int enable);
        bool rotatorReady( bool update = false);
        
        int fwMajorVersion = 0;
        int fwMinorVersion = 0;
        int fwPatchVersion = 0;
        int timerIndex = -1;
        bool rotatorHoming = false;
        bool rotatorMoving = false;
        bool rotatorAborted = false;
        bool backlashEnabledCCAA = false; // Fake switch since CheapoCAA is enabled if backlash > 0.
        bool refreshSettings = false;
        unsigned int motorTempLastChecked = 0;
        bool reconnectToCheapoCAA = false;
        int apiTcpErrorCount = 0;

        // CheapoDC Timeouts
        static const uint8_t CCAA_READ_TIMEOUT = 5; // 5 seconds
 
        // Properties
        INDI::PropertyText FWversionTP{1};
        INDI::PropertySwitch RotatorSpeedSP { 3 };
        INDI::PropertySwitch RotatorAccelerationSP { 3 };
        INDI::PropertyNumber MotorTemperatureNP{1};
        INDI::PropertySwitch RefreshSP { 1 };
        INDI::PropertyNumber DriverCurrentNP {2};
        INDI::PropertySwitch HomingDirectionSP { 2 };
        INDI::PropertySwitch HomingTypeSP { 3 };
        INDI::PropertyNumber AbsolutePositionNP {1};
        INDI::PropertyNumber HomingOffsetNP {1};
        INDI::PropertySwitch HomeOnPowerUpSP {2};
        INDI::PropertyNumber WrapPreventionNP { 2 };

};