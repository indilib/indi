/*
    Tests of INDI::Telescope while the mount is on its way to the park position: no request may replace the
    park or leave the mount reported as parked anywhere but at the park position. Roof and dome drivers and
    scripts close the roof once TELESCOPE_PARK is Ok.

    The mount under test behaves like the LX200 drivers: its Abort() doesn't touch TrackState, and it takes a
    mount that stopped in the parking state for a parked one.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "inditelescope.h"

char _me[] = "MockParkingMount";
char *me = _me;

namespace
{

class MockParkingMount : public INDI::Telescope
{
    public:
        MockParkingMount()
        {
            setDeviceName(getDefaultName());
            SetTelescopeCapability(TELESCOPE_CAN_PARK | TELESCOPE_CAN_SYNC | TELESCOPE_CAN_GOTO | TELESCOPE_CAN_ABORT |
                                   TELESCOPE_CAN_FLIP | TELESCOPE_HAS_TRACK_MODE | TELESCOPE_CAN_CONTROL_TRACK |
                                   TELESCOPE_CAN_HOME_FIND | TELESCOPE_CAN_HOME_SET | TELESCOPE_CAN_HOME_GO, 4);
            initProperties();
            AddTrackMode("TRACK_SIDEREAL", "Sidereal", true);
            AddTrackMode("TRACK_LUNAR", "Lunar");
            TrackState = SCOPE_TRACKING;
        }

        const char *getDefaultName() override
        {
            return "Mock Parking Mount";
        }

        // One status poll of the mount: any motion under way has ended.
        void pollStopped()
        {
            m_Moving = false;
            poll();
        }

        // One status poll of the mount as it is.
        void poll()
        {
            if (m_Moving)
                return;
            if (TrackState == SCOPE_PARKING)
                SetParked(true);
            else if (TrackState == SCOPE_SLEWING)
                TrackState = SCOPE_TRACKING;
        }

        void sendSwitch(const char *property, const char *element, ISState state = ISS_ON)
        {
            ISState states[] = { state };
            char *names[] = { const_cast<char *>(element) };
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        void sendCoords(const char *action)
        {
            sendSwitch("ON_COORD_SET", action);
            double values[] = { 8, 20 };
            char *names[] = { const_cast<char *>("RA"), const_cast<char *>("DEC") };
            ISNewNumber(getDeviceName(), "EQUATORIAL_EOD_COORD", values, names, 2);
        }

        std::string park()
        {
            const std::string on = ParkSP[PARK].getState() == ISS_ON ? "Park" :
                                   ParkSP[UNPARK].getState() == ISS_ON ? "UnPark" : "none";
            return on + "/" + pstateStr(ParkSP.getState());
        }

        IPState homeState() const
        {
            return HomeSP.getState();
        }

        void setHomeState(IPState state)
        {
            HomeSP.setState(state);
        }

        bool manualMotionIdle() const
        {
            return MovementNSSP.getState() == IPS_IDLE && MovementNSSP.findOnSwitchIndex() < 0 &&
                   MovementWESP.getState() == IPS_IDLE && MovementWESP.findOnSwitchIndex() < 0;
        }

        TelescopeStatus trackState() const
        {
            return TrackState;
        }

        void setTrackState(TelescopeStatus state)
        {
            TrackState = state;
        }

        // Commands that reached the mount.
        std::vector<std::string> sent;
        bool abortWorks { true };
        bool parkWorks { true };

    protected:
        bool Goto(double, double) override
        {
            return move("goto", SCOPE_SLEWING);
        }
        bool Flip(double, double) override
        {
            return move("flip", SCOPE_SLEWING);
        }
        bool Park() override
        {
            return parkWorks && move("park", SCOPE_PARKING);
        }
        bool UnPark() override
        {
            sent.push_back("unpark");
            SetParked(false);
            return true;
        }
        bool Sync(double, double) override
        {
            sent.push_back("sync");
            return true;
        }
        bool Abort() override
        {
            sent.push_back("abort");
            m_Moving = m_Moving && !abortWorks;
            return abortWorks;
        }
        bool MoveNS(INDI_DIR_NS, TelescopeMotionCommand command) override
        {
            sent.push_back(command == MOTION_START ? "ns start" : "ns stop");
            return true;
        }
        bool MoveWE(INDI_DIR_WE, TelescopeMotionCommand command) override
        {
            sent.push_back(command == MOTION_START ? "we start" : "we stop");
            return true;
        }
        bool SetTrackEnabled(bool enabled) override
        {
            sent.push_back(enabled ? "track on" : "track off");
            return true;
        }
        bool SetTrackMode(uint8_t) override
        {
            sent.push_back("track mode");
            return true;
        }
        IPState ExecuteHomeAction(TelescopeHomeAction) override
        {
            sent.push_back("home");
            m_Moving = true;
            TrackState = SCOPE_SLEWING;
            return IPS_BUSY;
        }
        bool ReadScopeStatus() override
        {
            return true;
        }

    private:
        bool move(const char *command, TelescopeStatus state)
        {
            sent.push_back(command);
            m_Moving = true;
            TrackState = state;
            return true;
        }

        bool m_Moving { false };
};

using Commands = std::vector<std::string>;

class TelescopeParking : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            mount.sendSwitch("TELESCOPE_PARK", "PARK");
            ASSERT_EQ(mount.sent, Commands({"park"}));
            ASSERT_EQ(mount.park(), "Park/Busy");
            mount.sent.clear();
        }

        // Nothing reached the mount, the park is still reported as under way, and it completes.
        void expectParkUndisturbed()
        {
            EXPECT_EQ(mount.sent, Commands());
            EXPECT_EQ(mount.park(), "Park/Busy");
            EXPECT_EQ(mount.trackState(), INDI::Telescope::SCOPE_PARKING);
            mount.pollStopped();
            EXPECT_EQ(mount.park(), "Park/Ok");
        }

        // The park was cancelled: the stopped mount must never be reported as parked.
        void expectParkCancelled()
        {
            EXPECT_EQ(mount.sent, Commands({"abort"}));
            EXPECT_EQ(mount.park(), "none/Alert");
            EXPECT_EQ(mount.trackState(), INDI::Telescope::SCOPE_TRACKING);
            mount.poll();
            mount.poll();
            EXPECT_EQ(mount.park(), "none/Alert");
        }

        MockParkingMount mount;
};

TEST_F(TelescopeParking, gotoIsRefused)
{
    mount.sendCoords("TRACK");
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, flipIsRefused)
{
    mount.sendCoords("FLIP");
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, syncIsRefused)
{
    mount.sendCoords("SYNC");
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, manualMotionIsRefused)
{
    mount.sendSwitch("TELESCOPE_MOTION_NS", "MOTION_NORTH");
    mount.sendSwitch("TELESCOPE_MOTION_WE", "MOTION_WEST");
    EXPECT_TRUE(mount.manualMotionIdle());
    expectParkUndisturbed();
}

// EQMod stops the axis and leaves the parking state on a stop, e.g. when a key is released after the park began.
TEST_F(TelescopeParking, lateMotionStopDoesNotReachTheMount)
{
    mount.sendSwitch("TELESCOPE_MOTION_NS", "MOTION_NORTH", ISS_OFF);
    mount.sendSwitch("TELESCOPE_MOTION_WE", "MOTION_WEST", ISS_OFF);
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, homingIsRefused)
{
    const std::vector<const char *> actions = { "FIND", "SET", "GO" };
    for (const char *action : actions)
    {
        mount.sendSwitch("TELESCOPE_HOME", action);
        EXPECT_EQ(mount.homeState(), IPS_IDLE) << action;
    }
    expectParkUndisturbed();
}

// LX200 ZEQ25 parks by homing: TELESCOPE_HOME is busy during the park, which completes once it is Ok.
TEST_F(TelescopeParking, homingRequestLeavesTheHomeStateOfAParkByHoming)
{
    mount.setHomeState(IPS_BUSY);
    mount.sendSwitch("TELESCOPE_HOME", "GO");
    EXPECT_EQ(mount.homeState(), IPS_BUSY);
    mount.sendSwitch("TELESCOPE_HOME", "GO", ISS_OFF);
    EXPECT_EQ(mount.homeState(), IPS_BUSY);
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, cancellingHomingDoesNotStopThePark)
{
    mount.sendSwitch("TELESCOPE_HOME", "GO", ISS_OFF);
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, trackingChangesAreRefused)
{
    mount.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    mount.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    mount.sendSwitch("TELESCOPE_TRACK_MODE", "TRACK_LUNAR");
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, secondParkRequestIsIgnored)
{
    mount.sendSwitch("TELESCOPE_PARK", "PARK");
    expectParkUndisturbed();
}

TEST_F(TelescopeParking, unparkRequestCancels)
{
    mount.sendSwitch("TELESCOPE_PARK", "UNPARK");
    expectParkCancelled();
}

TEST_F(TelescopeParking, abortCancels)
{
    mount.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    expectParkCancelled();
}

// https://github.com/indilib/indi/issues/2598, with the abort that made the mount look parked.
// Neither Park nor UnPark is selected after an aborted park, so there is no earlier selection to go back to.
TEST_F(TelescopeParking, failedParkAfterAnAbortIsReported)
{
    mount.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    mount.parkWorks = false;
    mount.sendSwitch("TELESCOPE_PARK", "PARK");
    EXPECT_EQ(mount.park(), "none/Alert");
}

TEST_F(TelescopeParking, gotoThenAbortIsNotParked)
{
    mount.sendCoords("TRACK");
    mount.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    expectParkCancelled();
}

TEST_F(TelescopeParking, failedAbortKeepsParking)
{
    mount.abortWorks = false;
    mount.sendSwitch("TELESCOPE_PARK", "UNPARK");
    EXPECT_EQ(mount.sent, Commands({"abort"}));
    EXPECT_EQ(mount.park(), "Park/Busy");
    EXPECT_EQ(mount.trackState(), INDI::Telescope::SCOPE_PARKING);
}

TEST_F(TelescopeParking, motionWorksAgainAfterAbort)
{
    mount.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    mount.sent.clear();
    mount.sendCoords("TRACK");
    EXPECT_EQ(mount.sent, Commands({"goto"}));
}

// The unpark remembers the parked state. Aborting a homing right after it must not bring that state back.
TEST_F(TelescopeParking, abortedHomingAfterUnparkIsNotParked)
{
    mount.pollStopped();
    mount.sendSwitch("TELESCOPE_PARK", "UNPARK");
    mount.sendSwitch("TELESCOPE_HOME", "GO");
    mount.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    EXPECT_EQ(mount.trackState(), INDI::Telescope::SCOPE_IDLE);

    mount.sent.clear();
    mount.sendSwitch("TELESCOPE_PARK", "PARK");
    EXPECT_EQ(mount.sent, Commands({"park"}));
}

}

int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi: neither the configuration nor the park data.
    char home[] = "/tmp/test_telescope_parking_XXXXXX";
    if (mkdtemp(home) == nullptr)
        return 1;
    const std::string configFile = std::string(home) + "/config.xml";
    setenv("HOME", home, 1);
    setenv("INDICONFIG", configFile.c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    const std::string cleanup = "rm -rf '" + std::string(home) + "'";
    return system(cleanup.c_str()) == 0 ? rc : 1;
}
