/*
    Regression tests for parking and unparking a ZWO AM5, against a fake mount on a pseudo terminal.

    Without a custom park position the driver parks by going home (":hC#"). The mount is then not latched as
    parked: it refuses ":Spu#", and the driver has to ask for its park state (":Gps#") to tell that from a mount
    that stays parked.

    With one, it parks with ":hP#" and follows the park with ":Gps#".

    From the debug log of an AM5N with firmware 1.7.7 on USB, at home after ":hC#": the model and version, ":Spu#"
    refused with "0" and no '#' after it, and ":Gps#" answered with just "#". That this means "not parked", and that
    the mount answers it too while a custom park starts or is interrupted, is assumed. The other replies follow what
    lx200am5.cpp decodes.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/telescope/lx200am5.h"

namespace
{

struct FakeAM5
{
    // Reply to ":Gps#", before the '#': 0 not parked, 1 parking, 2 parked, 3 park error. 0 can be left out.
    std::atomic<char> parkState {'0'};
    std::atomic<bool> emptyWhenNotParked {true};
    std::atomic<bool> slewing {false};
    // Reply to ":Spu#".
    std::atomic<char> unparkStatus {'0'};

    FakeSerialDevice device
    {
        [this](const std::string & command)
        {
            return reply(command);
        }
    };

    std::string reply(const std::string &command)
    {
        static const std::map<std::string, std::string> replies
        {
            {":GVP#", "AM5N#"}, {":GV#", "1.7.7#"}, {":GAT#", "0#"}, {":Gm#", "N#"},
            {":GR#", "08:08:09#"}, {":GD#", "-90*00:00#"}, {":GT#", "0#"}, {":Ggr#", "0.50#"}, {":GBu#", "1#"},
            {":GRl#", "1440#"}, {":GTa#", "00+00#"}, {":GLC#", "1#"}, {":GLH#", "88#"}, {":GLL#", "00#"},
            {":Gt#", "+51*28#"}, {":Gg#", "+000*00#"}, {":GG#", "+00:00#"}, {":GL#", "21:30:00#"}, {":GC#", "01/01/26#"},
        };
        if (command == ":GU#")
            return slewing ? "nGM000000000#" : "nNGM000000000#";
        // Tracking off, and the current position set as the park position.
        if (command == ":Td#" || command == ":Sp01#")
            return "1";
        if (command == ":Gps#")
            return parkState == '0' && emptyWhenNotParked ? "#" : std::string(1, parkState) + "#";
        if (command == ":Spu#")
        {
            if (unparkStatus == '1')
                parkState = '0';
            return std::string(1, unparkStatus);
        }
        const auto known = replies.find(command);
        return known == replies.end() ? "" : known->second;
    }
};

class AM5UnderTest : public LX200AM5
{
    public:
        AM5UnderTest()
        {
            setDeviceName("ZWO AM5");
            // As at a client's first getProperties; this also runs initProperties().
            ISGetProperties(nullptr);
        }

        void sendSwitch(const char *property, const char *element)
        {
            ISState states[] = { ISS_ON };
            char *names[] = { const_cast<char *>(element) };
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        bool connectTo(const char *port)
        {
            sendSwitch("DEVICE_AUTO_SEARCH", "INDI_DISABLED");
            char *texts[] = { const_cast<char *>(port) };
            char *names[] = { const_cast<char *>("PORT") };
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, names, 1);
            sendSwitch("CONNECTION", "CONNECT");
            return isConnected();
        }

        void poll()
        {
            ReadScopeStatus();
        }

        std::string park()
        {
            const std::string on = ParkSP[PARK].getState() == ISS_ON ? "Park" :
                                   ParkSP[UNPARK].getState() == ISS_ON ? "UnPark" : "none";
            return on + "/" + pstateStr(ParkSP.getState());
        }
};

class AM5 : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            // Whether the mount is parked is saved, and loaded on connect.
            unlink((std::string(getenv("HOME")) + "/.indi/ParkData.xml").c_str());
            const char *port = ttyname(mount.device.driverFD());
            ASSERT_NE(port, nullptr);
            ASSERT_TRUE(driver.connectTo(port));
            mount.device.clear();
        }

        FakeAM5 mount;
        AM5UnderTest driver;
};

// Parked at home.
class AM5Unpark : public AM5
{
    protected:
        void SetUp() override
        {
            ASSERT_NO_FATAL_FAILURE(AM5::SetUp());
            // Parks by going home. The command has no reply, and the next one flushes the port: on a pseudo terminal
            // that would drop it unless the mount has read it.
            driver.sendSwitch("TELESCOPE_PARK", "PARK");
            ASSERT_EQ(mount.device.waitForCommands(1), (std::vector<std::string> {":hC#"}));
            // The mount reports the end of the slew at the next poll.
            driver.poll();
            ASSERT_EQ(driver.park(), "Park/Ok");
            mount.device.clear();
        }
};

// Told to park at a custom position.
class AM5CustomPark : public AM5
{
    protected:
        void SetUp() override
        {
            ASSERT_NO_FATAL_FAILURE(AM5::SetUp());
            driver.sendSwitch("TELESCOPE_PARK_OPTION", "PARK_CURRENT");
            mount.device.clear();
            driver.sendSwitch("TELESCOPE_PARK", "PARK");
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (!parkSent() && std::chrono::steady_clock::now() < deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            ASSERT_TRUE(parkSent());
            ASSERT_EQ(driver.park(), "Park/Busy");
        }

        bool parkSent()
        {
            const auto commands = mount.device.commands();
            return !commands.empty() && commands.back() == ":hP#";
        }

        // Longer than the driver lets the mount stand still.
        void standStill()
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(5200));
        }
};

// The empty reply was not taken for "not parked", and the mount could not be unparked.
TEST_F(AM5Unpark, emptyParkStateIsNotParked)
{
    driver.sendSwitch("TELESCOPE_PARK", "UNPARK");
    EXPECT_EQ(driver.park(), "UnPark/Ok");
    EXPECT_FALSE(driver.isParked());
    EXPECT_EQ(mount.device.commands(), (std::vector<std::string> {":Spu#", ":Gps#"}));
}

TEST_F(AM5Unpark, parkState0IsNotParked)
{
    mount.emptyWhenNotParked = false;
    driver.sendSwitch("TELESCOPE_PARK", "UNPARK");
    EXPECT_EQ(driver.park(), "UnPark/Ok");
    EXPECT_FALSE(driver.isParked());
}

TEST_F(AM5Unpark, mountLatchedAsParkedIsReleased)
{
    mount.parkState = '2';
    mount.unparkStatus = '1';
    driver.sendSwitch("TELESCOPE_PARK", "UNPARK");
    EXPECT_EQ(driver.park(), "UnPark/Ok");
    EXPECT_EQ(mount.device.commands(), (std::vector<std::string> {":Spu#"}));
}

// A mount that says it is still parked must not be reported as unparked.
TEST_F(AM5Unpark, mountThatStaysParkedIsReportedAsParked)
{
    mount.parkState = '2';
    driver.sendSwitch("TELESCOPE_PARK", "UNPARK");
    EXPECT_EQ(driver.park(), "Park/Alert");
    EXPECT_TRUE(driver.isParked());
    EXPECT_EQ(mount.device.commands(), (std::vector<std::string> {":Spu#", ":Gps#"}));
}

// The empty reply was taken for a park error while the mount was on its way.
TEST_F(AM5CustomPark, emptyParkStateBeforeParking)
{
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    mount.slewing = true;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    mount.parkState = '1';
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    mount.slewing = false;
    mount.parkState = '2';
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Ok");
    EXPECT_TRUE(driver.isParked());
}

// A mount that stopped on its way was waited for forever.
TEST_F(AM5CustomPark, interrupted)
{
    mount.slewing = true;
    driver.poll();
    mount.slewing = false;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    standStill();
    // Moving again: the wait starts over when it stops.
    mount.slewing = true;
    driver.poll();
    mount.slewing = false;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    standStill();
    driver.poll();
    EXPECT_EQ(driver.park(), "UnPark/Alert");
    EXPECT_FALSE(driver.isParked());
}

TEST_F(AM5CustomPark, neverStarts)
{
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    standStill();
    driver.poll();
    EXPECT_EQ(driver.park(), "UnPark/Alert");
    EXPECT_FALSE(driver.isParked());
}

}

// libindidriver has a main() of its own, which would run the driver event loop instead of the tests.
int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi: driver configuration and park data.
    char home[] = "/tmp/test_lx200_am5_XXXXXX";
    if (mkdtemp(home) == nullptr)
        return 1;
    setenv("HOME", home, 1);
    setenv("INDICONFIG", (std::string(home) + "/config.xml").c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off, INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    const std::string cleanup = "rm -rf '" + std::string(home) + "'";
    return system(cleanup.c_str()) == 0 ? rc : 1;
}
