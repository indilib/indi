/*
    Regression tests for the timed guide pulses of the Paramount driver: when a West or East pulse ends, the driver
    must set TELESCOPE_TIMED_GUIDE_WE back to Idle and leave TELESCOPE_TIMED_GUIDE_NS alone. Guiders such as PHD2
    wait until the property of an axis leaves Busy before they send the next pulse on that axis, so a W/E property
    that stays Busy stops RA guiding after the first correction (#2573).

    The driver talks to a fake TheSky TCP server on a pseudo terminal. TheSky runs each JavaScript request and
    answers "OK#" followed by the status "|No error. Error = 0." (log of TheSky Professional 10.5.0 build 14166 in
    #2573). The driver reads up to '#', so from its second request on it reads the status of the previous answer
    followed by "OK#". The fake server sends exactly that.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include "fake_serial_device.h"
#include "indidevapi.h"
#include "indilogger.h"
#include "drivers/telescope/paramount.h"

namespace
{

const char *DEVICE_NAME = "Mock Paramount";

// A request starts with "/* Java Script */"; the requests sent for guiding end with the catch block that
// Paramount::sendTheSkyOKCommand() appends. Bytes are kept until a whole request has arrived.
size_t theSkyFramer(const std::string &received, size_t &start)
{
    const std::string head = "/* Java Script */";
    const std::string tail = "catch (err) {Out = err; }";
    start = received.find(head);
    if (start == std::string::npos)
    {
        start = 0;
        return 0;
    }
    size_t end = received.find(tail, start);
    return end == std::string::npos ? 0 : end + tail.size() - start;
}

std::string theSkyOK(const std::string &)
{
    return "|No error. Error = 0.OK#";
}

class ParamountUnderTest : public Paramount
{
    public:
        explicit ParamountUnderTest(int fd)
        {
            setDeviceName(DEVICE_NAME);
            initProperties();
            PortFD = fd;
        }

        // Send a timed guide pulse the way a client does it.
        bool pulse(const char *property, const char *direction, double milliseconds)
        {
            double values[1] = {milliseconds};
            char *names[1] = {const_cast<char *>(direction)};
            return ISNewNumber(DEVICE_NAME, property, values, names, 1);
        }

        IPState northSouthState() const
        {
            return GuideNSNP.getState();
        }

        IPState westEastState() const
        {
            return GuideWENP.getState();
        }
};

// Run the driver event loop, which fires the guide pulse timers.
void runEventLoop(int milliseconds)
{
    int neverSet = 0;
    IEDeferLoop(milliseconds, &neverSet);
}

}

TEST(ParamountGuideTest, westAndEastPulsesReturnToIdle)
{
    FakeSerialDevice theSky(theSkyOK, theSkyFramer);
    ASSERT_GE(theSky.driverFD(), 0);
    ParamountUnderTest driver(theSky.driverFD());

    ASSERT_TRUE(driver.pulse("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_E", 100));
    EXPECT_EQ(driver.westEastState(), IPS_BUSY);
    runEventLoop(500);
    EXPECT_EQ(driver.westEastState(), IPS_IDLE) << "TELESCOPE_TIMED_GUIDE_WE is still Busy after the East pulse ended";

    // The next RA pulse, which a guider only sends once the previous one is over.
    ASSERT_TRUE(driver.pulse("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_W", 100));
    EXPECT_EQ(driver.westEastState(), IPS_BUSY);
    runEventLoop(500);
    EXPECT_EQ(driver.westEastState(), IPS_IDLE) << "TELESCOPE_TIMED_GUIDE_WE is still Busy after the West pulse ended";

    std::vector<std::string> commands = theSky.commands();
    ASSERT_EQ(commands.size(), 2u);
    for (const auto &command : commands)
        EXPECT_NE(command.find("sky6DirectGuide.MoveTelescope("), std::string::npos) << command;
}

TEST(ParamountGuideTest, endOfWestEastPulseDoesNotEndNorthSouthPulse)
{
    FakeSerialDevice theSky(theSkyOK, theSkyFramer);
    ASSERT_GE(theSky.driverFD(), 0);
    ParamountUnderTest driver(theSky.driverFD());

    ASSERT_TRUE(driver.pulse("TELESCOPE_TIMED_GUIDE_NS", "TIMED_GUIDE_N", 1000));
    ASSERT_TRUE(driver.pulse("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_W", 100));
    runEventLoop(500);
    EXPECT_EQ(driver.westEastState(), IPS_IDLE);
    EXPECT_EQ(driver.northSouthState(), IPS_BUSY) << "the end of the West pulse ended the North pulse";

    runEventLoop(1000);
    EXPECT_EQ(driver.northSouthState(), IPS_IDLE);
}

// South and West pulses are passed on as negative durations. The pulse timer must still run for the length of the
// pulse: a guider sends the next pulse on an axis as soon as its property leaves Busy, while the mount still moves.
TEST(ParamountGuideTest, southAndWestPulsesLastTheirDuration)
{
    FakeSerialDevice theSky(theSkyOK, theSkyFramer);
    ASSERT_GE(theSky.driverFD(), 0);
    ParamountUnderTest driver(theSky.driverFD());

    ASSERT_TRUE(driver.pulse("TELESCOPE_TIMED_GUIDE_NS", "TIMED_GUIDE_S", 600));
    ASSERT_TRUE(driver.pulse("TELESCOPE_TIMED_GUIDE_WE", "TIMED_GUIDE_W", 600));
    runEventLoop(150);
    EXPECT_EQ(driver.northSouthState(), IPS_BUSY) << "the South pulse ended before its 600 ms were over";
    EXPECT_EQ(driver.westEastState(), IPS_BUSY) << "the West pulse ended before its 600 ms were over";

    runEventLoop(1000);
    EXPECT_EQ(driver.northSouthState(), IPS_IDLE);
    EXPECT_EQ(driver.westEastState(), IPS_IDLE);
}

int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi driver configuration.
    const std::string configFile = "/tmp/test_paramount_" + std::to_string(getpid()) + "_config.xml";
    setenv("INDICONFIG", configFile.c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    std::remove(configFile.c_str());
    std::remove((configFile + ".default").c_str());
    return rc;
}
