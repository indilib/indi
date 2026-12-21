/*
    Regression test for "Set current position as park" in the SynScan driver: SetCurrentPark() reads the
    mount's position with "z" and must store that azimuth and altitude as the park position.

    The hand controller answers "z" with the azimuth and the altitude as two 32-bit hexadecimal fractions of
    a turn, "AAAAAAAA,BBBBBBBB#" (Sky-Watcher SynScan serial protocol, "Get precise AZM-ALT"). The driver
    reads the same answer in ReadScopeStatus().

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <unistd.h>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/telescope/synscandriver.h"

namespace
{

const char *DEVICE_NAME = "Mock SynScan";

// SynScan commands are a single character, sent without a terminator.
size_t synscanFramer(const std::string &received, size_t &start)
{
    start = 0;
    return received.empty() ? 0 : 1;
}

// Azimuth 0x40000000 / 2^32 of a turn = 90 degrees, altitude 0x20000000 / 2^32 = 45 degrees.
std::string synscanReply(const std::string &command)
{
    if (command == "z")
        return "40000000,20000000#";
    return "#";
}

class SynscanUnderTest : public SynscanDriver
{
    public:
        explicit SynscanUnderTest(int fd)
        {
            setDeviceName(DEVICE_NAME);
            initProperties();
            PortFD = fd;
        }

        bool setCurrentPark()
        {
            return SetCurrentPark();
        }
};

}

TEST(SynscanParkTest, currentParkStoresTheMountPosition)
{
    FakeSerialDevice mount(synscanReply, synscanFramer);
    ASSERT_GE(mount.driverFD(), 0);
    SynscanUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.setCurrentPark());

    EXPECT_NEAR(driver.GetAxis1Park(), 90.0, 1e-6);
    EXPECT_NEAR(driver.GetAxis2Park(), 45.0, 1e-6);

    auto commands = mount.commands();
    ASSERT_EQ(commands.size(), 1u);
    EXPECT_EQ(commands[0], "z");
}

// libindidriver has a main() of its own, which would run the driver event loop instead of the tests.
int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi driver configuration.
    const std::string configFile = "/tmp/test_synscan_park_" + std::to_string(getpid()) + "_config.xml";
    setenv("INDICONFIG", configFile.c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    std::remove(configFile.c_str());
    std::remove((configFile + ".default").c_str());
    return rc;
}
