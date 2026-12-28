/*
    Tests for custom tracking in the Celestron GPS driver, against a fake hand controller on a pseudo terminal.

    The fake hand controller is a CPC Deluxe (model 17) with a NexStar+ hand controller, firmware 5.35, aligned
    in Alt-Az. Commands and replies follow Celestron's NexStar Communication Protocol (v1.2): one-letter commands
    answered with "#"-terminated replies, "T<mode>" to set the track mode, and the 8-byte passthrough command
    "P <len> <dev> <id> <data...> <reply len>" for the motor controllers. Custom tracking uses the variable-rate
    passthrough commands 6 (positive) and 7 (negative) with the rate in quarter arcseconds per second.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/telescope/celestrongps.h"

namespace
{

const char *DEVICE_NAME = "Mock Celestron GPS";

// Length of a command from its first byte: passthrough commands are 8 bytes, "Kx" and "T<mode>" 2, set location
// and set time 9, the GoTo and sync commands 10 (16-bit) or 18 (precise), everything else one letter.
size_t celestronFramer(const std::string &received, size_t &start)
{
    start = 0;
    if (received.empty())
        return 0;

    size_t length = 1;
    switch (received[0])
    {
        case 'P':
            length = 8;
            break;
        case 'K':
        case 'T':
            length = 2;
            break;
        case 'W':
        case 'H':
        case 'I':
            length = 9;
            break;
        case 'R':
        case 'B':
        case 'S':
            length = 10;
            break;
        case 'r':
        case 'b':
        case 's':
            length = 18;
            break;
    }
    return received.size() >= length ? length : 0;
}

class FakeHandController
{
    public:
        // While true, "L" (GoTo in progress) answers 1.
        std::atomic<bool> slewing {false};
        // Track mode answered to "t", the last one set with "T": 0 off, 1 Alt-Az, 2 EQ-N, 3 EQ-S.
        std::atomic<char> trackingMode {1};
        // While true, the slew commands get no reply, so they fail when the driver's read times out (5 s).
        std::atomic<bool> ignoreSlews {false};
        // The variable-rate commands to this motor (0x10 RA/Az, 0x11 Dec/Alt) get no reply either.
        std::atomic<char> silentMotor {0};
        // Model answered to "m": 17 CPC Deluxe (fork), 20 AVX (German equatorial).
        std::atomic<char> model {17};
        // Az/Alt answered to "z".
        std::atomic<const char *> azAlt {"40000000,20000000#"};     // Az 90 degrees, Alt 45 degrees

        std::string reply(const std::string &command)
        {
            if (ignoreSlews && (command[0] == 'r' || command[0] == 'b'))
                return "";
            if (command[0] == 'P' && command[2] == silentMotor && (command[3] == 0x06 || command[3] == 0x07))
                return "";

            switch (command[0])
            {
                case 'K':
                    return command.substr(1, 1) + "#";
                case 'V':
                    return std::string("\x05\x23#", 3);        // version 5.35
                case 'v':
                    return std::string("\x11#", 2);            // NexStar
                case 'm':
                    return std::string(1, model) + "#";
                case 'J':
                    return std::string("\x01#", 2);            // aligned
                case 't':
                    return std::string(1, trackingMode) + "#";
                case 'T':
                    trackingMode = command[1];
                    return "#";
                case 'w':
                    return std::string(8, '\0') + "#";
                case 'h':
                case 'i':
                    return std::string("\x14\x00\x00\x0c\x14\x1a\x02\x00#", 9);
                case 'e':
                    return "40000000,10000000#";                // RA 6 h, Dec 22.5 degrees
                case 'z':
                    return azAlt.load();
                case 'L':
                    return slewing ? "1#" : "0#";
                case 'p':
                    return "W#";
                case 'P':
                    return passthroughReply(command);
                default:
                    return "#";
            }
        }

    private:
        // A passthrough reply is the requested number of bytes and "#".
        static std::string passthroughReply(const std::string &command)
        {
            const uint8_t device = command[2];
            const uint8_t id = command[3];
            const size_t length = static_cast<uint8_t>(command[7]);
            if (id == 0xfe && (device == 0x10 || device == 0x11))
                return std::string("\x07\x0b#", 3);            // motor controller version 7.11
            return std::string(length, '\0') + "#";             // no focuser, PEC not indexed, guide rate 0
        }
};

// Variable-rate passthrough command for one axis (0x10 RA/Az, 0x11 Dec/Alt), rate in arcsec/s.
std::string axisRate(uint8_t device, double rate)
{
    const uint16_t value = static_cast<uint16_t>(std::abs(rate) * 4 + 0.5);
    const char command[8] = {'P', 3, static_cast<char>(device), static_cast<char>(rate < 0 ? 0x07 : 0x06),
                             static_cast<char>(value >> 8), static_cast<char>(value & 0xff), 0, 0
                            };
    return std::string(command, 8);
}

// Fixed-rate passthrough command that stops one axis.
std::string axisStop(uint8_t device)
{
    const char command[8] = {'P', 2, static_cast<char>(device), 0x24, 0, 0, 0, 0};
    return std::string(command, 8);
}

// The mount's own solar (0xfffe) or lunar (0xfffd) rate on the RA motor, reversed in the south.
std::string mountRate(uint8_t code, bool south)
{
    const char command[8] = {'P', 3, 0x10, static_cast<char>(south ? 0x07 : 0x06), static_cast<char>(0xff),
                             static_cast<char>(code), 0, 0
                            };
    return std::string(command, 8);
}

std::string trackMode(char mode)
{
    return std::string("T") + mode;
}

class CelestronUnderTest : public CelestronGPS
{
    public:
        CelestronUnderTest()
        {
            setDeviceName(DEVICE_NAME);
            ISGetProperties(nullptr);
        }

        bool connectTo(const std::string &port)
        {
            std::vector<char> portText(port.begin(), port.end());
            portText.push_back('\0');
            char *texts[1] = {portText.data()};
            setText("DEVICE_PORT", "PORT", texts);
            // A failed connection must not scan the real serial ports.
            setSwitch("DEVICE_AUTO_SEARCH", "INDI_DISABLED");
            setSwitch("CONNECTION", "CONNECT");
            return isConnected();
        }

        void setSwitch(const char *property, const char *element)
        {
            ISState states[1] = {ISS_ON};
            char *names[1] = {const_cast<char *>(element)};
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        void setTrackRates(double ra, double de)
        {
            double values[2] = {ra, de};
            char *names[2] = {const_cast<char *>("TRACK_RATE_RA"), const_cast<char *>("TRACK_RATE_DE")};
            ISNewNumber(getDeviceName(), "TELESCOPE_TRACK_RATE", values, names, 2);
        }

        void gotoRaDec(double ra, double dec)
        {
            double values[2] = {ra, dec};
            char *names[2] = {const_cast<char *>("RA"), const_cast<char *>("DEC")};
            ISNewNumber(getDeviceName(), "EQUATORIAL_EOD_COORD", values, names, 2);
        }

        // Start a manual motion, or stop it with element = nullptr.
        void move(const char *property, const char *first, const char *second, const char *element)
        {
            ISState states[2] = {element == first ? ISS_ON : ISS_OFF, element == second ? ISS_ON : ISS_OFF};
            char *names[2] = {const_cast<char *>(first), const_cast<char *>(second)};
            ISNewSwitch(getDeviceName(), property, states, names, 2);
        }

        void moveNS(bool start)
        {
            static const char *north = "MOTION_NORTH";
            move("TELESCOPE_MOTION_NS", north, "MOTION_SOUTH", start ? north : nullptr);
        }

        void moveWE(bool start)
        {
            static const char *west = "MOTION_WEST";
            move("TELESCOPE_MOTION_WE", west, "MOTION_EAST", start ? west : nullptr);
        }

        // Turn tracking off, select Custom and set the rates, then turn tracking on.
        void startCustomTracking(double ra, double de)
        {
            setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
            setSwitch("TELESCOPE_TRACK_MODE", "TRACK_CUSTOM");
            setTrackRates(ra, de);
            setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
        }

        TelescopeStatus trackState() const
        {
            return TrackState;
        }

        int trackMode()
        {
            return TrackModeSP.findOnSwitchIndex();
        }

        bool offersCustomTracking()
        {
            return TrackModeSP.findWidgetByName("TRACK_CUSTOM") != nullptr;
        }

        double trackRate(int axis) const
        {
            return TrackRateNP[axis].getValue();
        }

        bool hasHorizontalCoords()
        {
            return getNumber("HORIZONTAL_COORD").isValid();
        }

        double horizontal(int element) const
        {
            return HorizontalCoordsNP[element].getValue();
        }

    private:
        void setText(const char *property, const char *element, char *texts[1])
        {
            char *names[1] = {const_cast<char *>(element)};
            ISNewText(getDeviceName(), property, texts, names, 1);
        }
};

class CelestronGPSTest : public ::testing::Test
{
    protected:
        FakeHandController handController;
        FakeSerialDevice device{[this](const std::string & command)
            {
                return handController.reply(command);
            }, celestronFramer};
        CelestronUnderTest driver;

        void SetUp() override
        {
            ASSERT_GE(device.driverFD(), 0);
            ASSERT_TRUE(driver.connectTo(ttyname(device.driverFD())));
            device.clear();
        }

        void TearDown() override
        {
            driver.setSwitch("CONNECTION", "DISCONNECT");
        }

        // Connect again with the hand controller in another track mode: 0 off, 1 Alt-Az, 2 EQ-N, 3 EQ-S.
        void reconnect(char trackingMode)
        {
            driver.setSwitch("CONNECTION", "DISCONNECT");
            handController.trackingMode = trackingMode;
            driver.setSwitch("CONNECTION", "CONNECT");
            ASSERT_TRUE(driver.isConnected());
            device.clear();
        }

        // The driver shows IDLE, and the next poll starts neither the custom rates nor the mount's own tracking.
        void expectIdleAfterPoll()
        {
            EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);
            device.clear();
            ASSERT_TRUE(driver.ReadScopeStatus());
            for (const auto &command : device.commands())
            {
                EXPECT_NE(command[0], 'T') << "the poll changed the mount's tracking";
                const bool axisRateCommand = command[0] == 'P' && (command[3] == 0x06 || command[3] == 0x07);
                EXPECT_FALSE(axisRateCommand) << "the poll sent an axis rate";
            }
            EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);
        }
};

}

TEST_F(CelestronGPSTest, offersCustomTrackingAndReadsAzAlt)
{
    EXPECT_TRUE(driver.offersCustomTracking());
    // Alt-Az: the axes stand still at the default rates.
    EXPECT_DOUBLE_EQ(driver.trackRate(AXIS_RA), 0);
    EXPECT_DOUBLE_EQ(driver.trackRate(AXIS_DE), 0);

    ASSERT_TRUE(driver.ReadScopeStatus());
    std::vector<std::string> commands = device.commands();
    EXPECT_NE(std::find(commands.begin(), commands.end(), "z"), commands.end()) << "HORIZONTAL_COORD was not read";
    EXPECT_NEAR(driver.horizontal(0), 90.0, 1e-6);
    EXPECT_NEAR(driver.horizontal(1), 45.0, 1e-6);
}

// The mount answers 0-360 degrees: F0000000 is 337.5, which is 22.5 degrees below the horizon.
TEST_F(CelestronGPSTest, altitudeBelowTheHorizonIsNegative)
{
    handController.azAlt = "40000000,F0000000#";
    ASSERT_TRUE(driver.ReadScopeStatus());
    EXPECT_NEAR(driver.horizontal(0), 90.0, 1e-6);
    EXPECT_NEAR(driver.horizontal(1), -22.5, 1e-6);
}

// On an equatorial mount the axis positions are not azimuth and altitude. With its tracking off, e.g. after parking, the
// mount does not report the track mode: a fork mount keeps the property, a German equatorial mount never has it.
TEST_F(CelestronGPSTest, horizontalCoordsAreNotOfferedOnEquatorialMounts)
{
    EXPECT_TRUE(driver.hasHorizontalCoords());
    for (char equatorial = 2; equatorial <= 3; equatorial++)
    {
        reconnect(equatorial);
        EXPECT_FALSE(driver.hasHorizontalCoords());
        ASSERT_TRUE(driver.ReadScopeStatus());
        const std::vector<std::string> commands = device.commands();
        EXPECT_EQ(std::find(commands.begin(), commands.end(), "z"), commands.end());
    }
    reconnect(0);
    EXPECT_TRUE(driver.hasHorizontalCoords());
    reconnect(1);
    EXPECT_TRUE(driver.hasHorizontalCoords());

    handController.model = 20;
    reconnect(0);
    EXPECT_FALSE(driver.hasHorizontalCoords());
}

TEST_F(CelestronGPSTest, customTrackingSwitchesMountTrackingOffAndSendsTheAxisRates)
{
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_CUSTOM");
    driver.setTrackRates(60, -30);
    // Choosing the mode and the rates while tracking is off sends nothing.
    EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(0)}));

    device.clear();
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(0), axisRate(0x10, 60), axisRate(0x11, -30)}));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);

    // A rate change while custom tracking sends only the rates.
    device.clear();
    driver.setTrackRates(120.25, -45);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisRate(0x10, 120.25), axisRate(0x11, -45)}));
}

TEST_F(CelestronGPSTest, siderealGivesTrackingBackToTheHandController)
{
    driver.startCustomTracking(60, 30);

    device.clear();
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_SIDEREAL");
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisRate(0x10, 0), axisRate(0x11, 0), trackMode(1)}));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);
}

TEST_F(CelestronGPSTest, abortStopsTheCustomRatesFirst)
{
    driver.startCustomTracking(60, 30);

    device.clear();
    driver.setSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    std::vector<std::string> commands = device.commands();
    ASSERT_GE(commands.size(), 2u);
    EXPECT_EQ(commands[0], axisRate(0x10, 0));
    EXPECT_EQ(commands[1], axisRate(0x11, 0));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);
}

// A GoTo with Custom selected stops the rates, and custom tracking resumes when the slew completes. The driver
// must then be tracking: it used to stay in SLEWING, so the GoTo never completed and later rates were not sent.
TEST_F(CelestronGPSTest, gotoResumesCustomTrackingWhenTheSlewCompletes)
{
    driver.startCustomTracking(60, 30);

    device.clear();
    handController.slewing = true;
    driver.gotoRaDec(6.1, 22.5);
    std::vector<std::string> commands = device.commands();
    ASSERT_GE(commands.size(), 3u);
    EXPECT_EQ(commands[0], axisRate(0x10, 0));
    EXPECT_EQ(commands[1], axisRate(0x11, 0));
    EXPECT_EQ(commands[2][0], 'r') << "the slew must follow the stopped rates";
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_SLEWING);

    // Still slewing: nothing is sent to the axes.
    device.clear();
    ASSERT_TRUE(driver.ReadScopeStatus());
    for (const auto &command : device.commands())
        EXPECT_NE(command[0], 'T');
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_SLEWING);

    device.clear();
    handController.slewing = false;
    ASSERT_TRUE(driver.ReadScopeStatus());
    commands = device.commands();
    auto modeOff = std::find(commands.begin(), commands.end(), trackMode(0));
    ASSERT_NE(modeOff, commands.end()) << "the mount's own tracking was not switched off";
    ASSERT_GE(commands.end() - modeOff, 3);
    EXPECT_EQ(*(modeOff + 1), axisRate(0x10, 60));
    EXPECT_EQ(*(modeOff + 2), axisRate(0x11, 30));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);

    // A later rate change reaches the mount.
    device.clear();
    driver.setTrackRates(90, 30);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisRate(0x10, 90), axisRate(0x11, 30)}));
}

// Aborting a GoTo that interrupted custom tracking leaves nothing tracking: the rates are stopped and the mount's own
// tracking is off. The driver must not report TRACKING, and tracking can be switched on again.
TEST_F(CelestronGPSTest, abortingAGotoThatInterruptedCustomTrackingEndsIdle)
{
    driver.startCustomTracking(60, 30);
    handController.slewing = true;
    driver.gotoRaDec(6.1, 22.5);
    ASSERT_EQ(driver.trackState(), INDI::Telescope::SCOPE_SLEWING);

    driver.setSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    handController.slewing = false;
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);

    // The next poll shows Track Off.
    ASSERT_TRUE(driver.ReadScopeStatus());
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_SIDEREAL");
    device.clear();
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(1)}));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);
}

// The state before the second GoTo is SLEWING. Restoring it on Abort would look like a completed slew at the next
// poll and start the custom rates.
TEST_F(CelestronGPSTest, abortingASecondGotoDoesNotRestartCustomTracking)
{
    driver.startCustomTracking(60, 30);
    handController.slewing = true;
    driver.gotoRaDec(6.1, 22.5);
    driver.gotoRaDec(6.2, 22.5);
    ASSERT_EQ(driver.trackState(), INDI::Telescope::SCOPE_SLEWING);

    driver.setSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    handController.slewing = false;
    expectIdleAfterPoll();
}

TEST_F(CelestronGPSTest, abortingAParkThatInterruptedCustomTrackingEndsIdle)
{
    driver.startCustomTracking(60, 30);
    handController.slewing = true;
    driver.setSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(driver.trackState(), INDI::Telescope::SCOPE_PARKING);

    driver.setSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);
}

// The custom rates are stopped before the slew command is sent. When that command fails, nothing tracks any more.
TEST_F(CelestronGPSTest, failedGotoThatInterruptedCustomTrackingEndsIdle)
{
    driver.startCustomTracking(60, 30);
    handController.ignoreSlews = true;
    driver.gotoRaDec(6.1, 22.5);
    expectIdleAfterPoll();
}

TEST_F(CelestronGPSTest, failedParkThatInterruptedCustomTrackingEndsIdle)
{
    driver.startCustomTracking(60, 30);
    handController.ignoreSlews = true;
    driver.setSwitch("TELESCOPE_PARK", "PARK");
    expectIdleAfterPoll();
}

// A failed GoTo leaves the mount's own tracking alone.
TEST_F(CelestronGPSTest, failedGotoKeepsTheMountTracking)
{
    ASSERT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);
    handController.ignoreSlews = true;
    driver.gotoRaDec(6.1, 22.5);
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);
}

// Without this the motors keep running with no client in control, and after reconnecting the driver shows IDLE.
TEST_F(CelestronGPSTest, disconnectStopsTheCustomRates)
{
    driver.startCustomTracking(1800, 900);

    device.clear();
    driver.setSwitch("CONNECTION", "DISCONNECT");
    EXPECT_FALSE(driver.isConnected());
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisRate(0x10, 0), axisRate(0x11, 0)}));

    driver.setSwitch("CONNECTION", "CONNECT");
    ASSERT_TRUE(driver.isConnected());
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);

    // Nothing to stop: disconnecting sends nothing.
    device.clear();
    driver.setSwitch("CONNECTION", "DISCONNECT");
    EXPECT_TRUE(device.commands().empty());
}

// A manual motion replaces the custom rate of its axis. Stopping it resumes that rate and leaves the other axis alone,
// which may still be moving by hand.
TEST_F(CelestronGPSTest, manualMotionResumesTheCustomRateOfItsAxis)
{
    driver.startCustomTracking(60, -30);
    driver.moveNS(true);
    driver.moveWE(true);

    device.clear();
    driver.moveNS(false);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisStop(0x11), axisRate(0x11, -30)}));

    device.clear();
    driver.moveWE(false);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisStop(0x10), axisRate(0x10, 60)}));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);

    // Without custom tracking a manual motion only stops.
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_SIDEREAL");
    driver.moveNS(true);
    device.clear();
    driver.moveNS(false);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisStop(0x11)}));
}

// In the south the RA motor turns the other way, also when its rate is resumed.
TEST_F(CelestronGPSTest, manualMotionResumesTheReversedRARateInTheSouth)
{
    driver.setSwitch("CONNECTION", "DISCONNECT");
    handController.trackingMode = 3;
    driver.setSwitch("CONNECTION", "CONNECT");
    ASSERT_TRUE(driver.isConnected());
    driver.startCustomTracking(60, 30);

    driver.moveWE(true);
    device.clear();
    driver.moveWE(false);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisStop(0x10), axisRate(0x10, -60)}));
}

// Otherwise the Dec/Alt motor keeps running with no client in control.
TEST_F(CelestronGPSTest, disconnectStopsTheSecondMotorWhenTheFirstDoesNotAnswer)
{
    driver.startCustomTracking(1800, 900);
    handController.silentMotor = 0x10;

    device.clear();
    driver.setSwitch("CONNECTION", "DISCONNECT");
    EXPECT_FALSE(driver.isConnected());
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisRate(0x10, 0), axisRate(0x11, 0)}));
}

// The mount tracks by itself and Custom is selected. The RA/Az motor starts, the Dec/Alt motor does not answer: both are
// stopped, and nothing tracks any more. As the Dec/Alt stop got no answer either, Abort sends the stops again.
TEST_F(CelestronGPSTest, failedStartOfCustomTrackingStopsBothMotors)
{
    driver.setTrackRates(60, 30);
    handController.silentMotor = 0x11;

    device.clear();
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_CUSTOM");
    std::vector<std::string> commands = device.commands();
    ASSERT_EQ(commands.size(), 5u);
    EXPECT_EQ(commands[0], trackMode(0));
    EXPECT_EQ(commands[1], axisRate(0x10, 60));
    EXPECT_EQ(commands[2], axisRate(0x11, 30));
    EXPECT_EQ(commands[3], axisRate(0x10, 0));
    EXPECT_EQ(commands[4], axisRate(0x11, 0));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);

    handController.silentMotor = 0;
    device.clear();
    driver.setSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    commands = device.commands();
    ASSERT_GE(commands.size(), 2u);
    EXPECT_EQ(commands[0], axisRate(0x10, 0));
    EXPECT_EQ(commands[1], axisRate(0x11, 0));
    expectIdleAfterPoll();
}

// A rate selected while tracking is off is sent when tracking is switched on, and again after a GoTo.
TEST_F(CelestronGPSTest, equatorialMountsGetTheSelectedRateWhenTrackingStarts)
{
    for (char equatorial = 2; equatorial <= 3; equatorial++)
    {
        const bool south = equatorial == 3;
        reconnect(equatorial);
        driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
        driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_LUNAR");
        device.clear();
        driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
        EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(equatorial), mountRate(0xfd, south)}));
        EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);

        handController.slewing = true;
        driver.gotoRaDec(6.1, 22.5);
        handController.slewing = false;
        device.clear();
        ASSERT_TRUE(driver.ReadScopeStatus());
        const std::vector<std::string> commands = device.commands();
        auto modeOn = std::find(commands.begin(), commands.end(), trackMode(equatorial));
        ASSERT_GE(commands.end() - modeOn, 2);
        EXPECT_EQ(*(modeOn + 1), mountRate(0xfd, south));

        driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
        driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_SOLAR");
        device.clear();
        driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
        EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(equatorial), mountRate(0xfe, south)}));

        // Sidereal is what the mount starts with: only the track mode is sent.
        driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
        driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_SIDEREAL");
        device.clear();
        driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
        EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(equatorial)}));
    }
}

// The Dec/Alt motor answers neither its custom rate nor the stop, so the driver keeps in mind that it may be running.
// It is IDLE: a manual motion only stops, it must not start a motor at the custom rate.
TEST_F(CelestronGPSTest, manualMotionAfterAFailedStartSendsNoCustomRate)
{
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_CUSTOM");
    driver.setTrackRates(600, 300);
    handController.silentMotor = 0x11;
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    ASSERT_EQ(driver.trackState(), INDI::Telescope::SCOPE_IDLE);

    handController.silentMotor = 0;
    driver.moveNS(true);
    device.clear();
    driver.moveNS(false);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisStop(0x11)}));

    // The mount's own tracking starts only after both motors were stopped, and a manual motion leaves it alone.
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_SIDEREAL");
    device.clear();
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisRate(0x10, 0), axisRate(0x11, 0), trackMode(1)}));
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);

    driver.moveWE(true);
    device.clear();
    driver.moveWE(false);
    EXPECT_EQ(device.commands(), std::vector<std::string>({axisStop(0x10)}));
}

// Connecting and loading the configuration must not move the mount. A configuration saved with Custom selected
// is loaded while the hand controller tracks by itself: no command may reach the motors, the mode stays Sidereal
// and the saved rates are kept for when Custom is selected.
TEST_F(CelestronGPSTest, loadingTheConfigurationDoesNotStartCustomTracking)
{
    driver.setSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_CUSTOM");
    driver.setTrackRates(360, -180);
    driver.setSwitch("CONFIG_PROCESS", "CONFIG_SAVE");
    driver.setTrackRates(0, 0);

    // On connect the hand controller reports its own tracking (Alt-Az), so Custom is not running.
    driver.setSwitch("CONNECTION", "DISCONNECT");
    handController.trackingMode = 1;
    driver.setSwitch("CONNECTION", "CONNECT");
    ASSERT_TRUE(driver.isConnected());
    EXPECT_EQ(driver.trackMode(), INDI::Telescope::TRACK_SIDEREAL);
    EXPECT_EQ(driver.trackState(), INDI::Telescope::SCOPE_TRACKING);

    device.clear();
    driver.setSwitch("CONFIG_PROCESS", "CONFIG_LOAD");
    for (const auto &command : device.commands())
    {
        EXPECT_NE(command[0], 'T') << "loading the configuration changed the mount's tracking";
        const bool axisRateCommand = command[0] == 'P' && (command[3] == 0x06 || command[3] == 0x07);
        EXPECT_FALSE(axisRateCommand) << "loading the configuration sent an axis rate";
    }
    EXPECT_EQ(driver.trackMode(), INDI::Telescope::TRACK_SIDEREAL);
    EXPECT_DOUBLE_EQ(driver.trackRate(AXIS_RA), 360);
    EXPECT_DOUBLE_EQ(driver.trackRate(AXIS_DE), -180);

    // Selecting Custom starts it with the loaded rates.
    device.clear();
    driver.setSwitch("TELESCOPE_TRACK_MODE", "TRACK_CUSTOM");
    EXPECT_EQ(device.commands(), std::vector<std::string>({trackMode(0), axisRate(0x10, 360), axisRate(0x11, -180)}));

    std::remove(getenv("INDICONFIG"));
}

int main(int argc, char **argv)
{
    // Never touch the user's real ~/.indi (park data is written to $HOME/.indi).
    char homeTemplate[] = "/tmp/test_celestron_gps_home_XXXXXX";
    const char *home = mkdtemp(homeTemplate);
    if (home)
        setenv("HOME", home, 1);
    // Never read or write the user's real ~/.indi driver configuration.
    const std::string configFile = "/tmp/test_celestron_gps_" + std::to_string(getpid()) + "_config.xml";
    setenv("INDICONFIG", configFile.c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    std::remove(configFile.c_str());
    std::remove((configFile + ".default").c_str());
    if (home)
    {
        const std::string parkData = std::string(home) + "/.indi/ParkData.xml";
        std::remove(parkData.c_str());
        std::remove((std::string(home) + "/.indi").c_str());
        std::remove(home);
    }
    return rc;
}
