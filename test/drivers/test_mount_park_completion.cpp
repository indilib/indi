/*
    Regression tests for the end of a park: a mount may be reported as parked only once it stands at its park
    position, because that tells domes and roofs that it is safe to close. Before the fixes these drivers reported
    it at the first status poll after the park command (ESP32go, HC8406), after an abort (MX-HD), or when a guide
    pulse could have stopped an axis on its way (SynScan, MX-HD).

    The drivers talk to a fake mount on a pseudo terminal. Sources of its replies:
    - ESP32go: command.rl and mount.cpp of https://github.com/jordisese/esp32go. ":D#" returns "|#" while an axis
      slews and "#" otherwise. ":GU#" has 'P' from the moment the park command arrives, and 'S' while slewing.
    - HC8406: the command list at the top of ioptronHC8406.cpp. There is no command to ask for slewing or parked.
    - MX-HD: what mxhd_telescope.cpp decodes: "@ST#" returns three bytes, bit 6 of the last one is set while slewing.
    - SynScan: Sky-Watcher SynScan serial protocol: "L" returns "1#" during a goto, "P" commands move an axis.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/telescope/ioptronHC8406.h"
#include "drivers/telescope/lx200_esp32go.h"
#include "drivers/telescope/mxhd_telescope.h"
#include "drivers/telescope/parkmonitor.h"
#include "drivers/telescope/synscandriver.h"

namespace
{

// Client requests and the park state, common to the drivers under test.
template <typename Driver>
class UnderTest : public Driver
{
    public:
        explicit UnderTest(int fd)
        {
            this->setDeviceName("Mock Mount");
            // As at a client's first getProperties; this also runs initProperties().
            this->ISGetProperties(nullptr);
            this->PortFD = fd;
            this->setConnected(true);
            this->TrackState = INDI::Telescope::SCOPE_TRACKING;
        }

        void sendSwitch(const char *property, const char *element)
        {
            ISState states[] = { ISS_ON };
            char *names[] = { const_cast<char *>(element) };
            this->ISNewSwitch(this->getDeviceName(), property, states, names, 1);
        }

        void sendPulse(double ms)
        {
            double values[] = { ms, 0 };
            char *names[] = { const_cast<char *>("TIMED_GUIDE_N"), const_cast<char *>("TIMED_GUIDE_S") };
            this->ISNewNumber(this->getDeviceName(), "TELESCOPE_TIMED_GUIDE_NS", values, names, 2);
        }

        void poll()
        {
            this->ReadScopeStatus();
        }

        std::string park()
        {
            const std::string on = this->ParkSP[INDI::Telescope::PARK].getState() == ISS_ON ? "Park" :
                                   this->ParkSP[INDI::Telescope::UNPARK].getState() == ISS_ON ? "UnPark" : "none";
            return on + "/" + pstateStr(this->ParkSP.getState());
        }
};

int count(const std::vector<std::string> &commands, const std::string &command)
{
    return std::count(commands.begin(), commands.end(), command);
}

// ------------------------------------------------------------------------------------------------ ESP32go

class Esp32goUnderTest : public UnderTest<LX200_esp32go>
{
    public:
        using UnderTest::UnderTest;

        void readBasicData()
        {
            getBasicData();
        }
};

struct FakeEsp32go
{
    std::atomic<bool> parked {false}, slewing {false};
    // Old PicGoto boards don't know ":cA#".
    bool picgoto {false};
    FakeSerialDevice device
    {
        [this](const std::string & command)
        {
            return reply(command);
        },
        // The driver asks for the mount type with a single ACK character.
        [](const std::string & received, size_t &start) -> size_t
        {
            start = 0;
            return !received.empty() && received[0] == '\x06' ? 1 : FakeSerialDevice::lx200Framer(received, start);
        }
    };

    std::string reply(const std::string &command)
    {
        if (command == "\x06")
            return "P";
        else if (command == ":hP#")
            parked = slewing = true;
        else if (command == ":Q#")
            parked = slewing = false;
        else if (command == ":D#")
            return slewing ? "|#" : "#";
        else if (command == ":GU#")
            return std::string(parked ? "tP" : "Tp") + (slewing ? "S" : "s") + "E1#";
        else if (command == ":GR#")
            return "10:20:30#";
        else if (command == ":GD#")
            return "+45*10:20#";
        else if (command == ":cA#" && !picgoto)
        {
            std::string config;
            for (int i = 0; i < 26; i++)
                config += "0\n";
            return config + "#";
        }
        else if (command == ":cA#")
            return "0";
        else if (command == ":GVN#")
            return "06:30:00#";
        else if (command[1] == 'G' || command[1] == 'F')
            return "0#";
        return "";
    }
};

TEST(ESP32goPark, isParkedOnlyWhenTheSlewHasEnded)
{
    FakeEsp32go mount;
    Esp32goUnderTest driver(mount.device.driverFD());
    driver.readBasicData();

    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(driver.park(), "Park/Busy");
    // Polled at once, as when the timer fires right after the request: the mount may not have read the command yet.
    for (int i = 0; i < 3; i++)
    {
        driver.poll();
        EXPECT_EQ(driver.park(), "Park/Busy");
    }
    ASSERT_TRUE(mount.parked);

    mount.slewing = false;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Ok");
}

TEST(ESP32goPark, picGotoBoardThatCannotParkIsNotReportedAsParked)
{
    FakeEsp32go mount;
    mount.picgoto = true;
    Esp32goUnderTest driver(mount.device.driverFD());
    driver.readBasicData();

    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    EXPECT_NE(driver.park(), "Park/Ok");
    EXPECT_FALSE(driver.isParked());
    EXPECT_EQ(count(mount.device.commands(), ":hP#"), 0);
}

// ------------------------------------------------------------------------------------------------- HC8406

class HC8406UnderTest : public UnderTest<ioptronHC8406>
{
    public:
        explicit HC8406UnderTest(int fd) : UnderTest(fd)
        {
            // The real settle time is several seconds.
            m_ParkMonitor = ParkMonitor(0.2);
        }

        void closePort()
        {
            PortFD = -1;
        }
};

TEST(HC8406Park, isParkedOnlyWhenTheMountHasStopped)
{
    std::atomic<int> degrees {10};
    std::atomic<int> parkCommands {0};
    FakeSerialDevice mount([&](const std::string & command) -> std::string
    {
        char declination[16];
        snprintf(declination, sizeof(declination), "+%02d*00:00#", degrees.load());
        if (command == ":KA#")
            parkCommands++;
        return command == ":GR#" ? "10:20:30#" : command == ":GD#" ? declination : "";
    });
    HC8406UnderTest driver(mount.driverFD());

    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(driver.park(), "Park/Busy");

    // Under way for longer than the settle time.
    for (int i = 0; i < 8; i++)
    {
        degrees += 5;
        driver.poll();
        EXPECT_EQ(driver.park(), "Park/Busy");
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }

    // Stopped: parked, but not at the first unchanged position.
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    for (int i = 0; i < 100 && driver.park() != "Park/Ok"; i++)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        driver.poll();
    }
    EXPECT_EQ(driver.park(), "Park/Ok");
    EXPECT_EQ(parkCommands, 1);
}

// Park() returned the error code of the failed write, which counts as success.
TEST(HC8406Park, failedCommandIsNotReportedAsParked)
{
    FakeSerialDevice mount([](const std::string &)
    {
        return "";
    });
    HC8406UnderTest driver(mount.driverFD());
    driver.closePort();

    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    EXPECT_NE(driver.park(), "Park/Ok");
    EXPECT_NE(driver.park(), "Park/Busy");
}

TEST(ParkMonitorTest, tellsAStoppedMountFromAMovingOne)
{
    ParkMonitor monitor(5);
    // Slewing at 0.5 deg/s in RA only, at the pole, where RA hardly changes the direction on the sky.
    for (int t = 0; t <= 20; t++)
        EXPECT_FALSE(monitor.hasStopped(10 + t * 0.5 / 15, 90, t));

    // Standing still with tracking off: RA increases at the sidereal rate, here across 24 h.
    monitor.reset();
    for (int t = 0; t <= 20; t++)
        EXPECT_EQ(monitor.hasStopped(std::fmod(23.999 + t / 3600.0, 24), 90, 100 + t), t >= 5) << t;

    // Moving again starts over.
    EXPECT_FALSE(monitor.hasStopped(1, 80, 121));
    EXPECT_FALSE(monitor.hasStopped(1, 80, 125));
    EXPECT_TRUE(monitor.hasStopped(1, 80, 126));
}

// -------------------------------------------------------------------------------------------------- MX-HD

class MXHDUnderTest : public UnderTest<MXHDTelescope>
{
    public:
        MXHDUnderTest() : UnderTest(-1)
        {
            setConnected(false);
        }

        // The driver sets up its serial port in Connect().
        bool connectTo(const char *port)
        {
            sendSwitch("DEVICE_AUTO_SEARCH", "INDI_DISABLED");
            char *texts[] = { const_cast<char *>(port) };
            char *names[] = { const_cast<char *>("PORT") };
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, names, 1);
            sendSwitch("CONNECTION", "CONNECT");
            return isConnected();
        }
};

struct FakeMXHD
{
    std::atomic<bool> slewing {false};
    FakeSerialDevice device
    {
        [this](const std::string & command) -> std::string
        {
            if (command == "@Hm#" || command == "@OG#")
                slewing = true;
            if (command == ":Q#")
            {
                slewing = false;
                return "#";
            }
            if (command == "@ST#")
                return std::string({0, 120, static_cast<char>(slewing ? 0x40 : 0)});
            return command == ":GR#" ? "10:20:30#" : command == ":GD#" ? "+45*10:20#" : "";
        },
        // Commands start with ':' or '@' and end with '#'.
        [](const std::string & received, size_t &start) -> size_t
        {
            start = std::min(received.find_first_of(":@"), received.size());
            const size_t end = received.find('#', start);
            return end == std::string::npos ? 0 : end - start + 1;
        }
    };
};

class MXHDPark : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            const char *port = ttyname(mount.device.driverFD());
            ASSERT_NE(port, nullptr);
            ASSERT_TRUE(driver.connectTo(port));
            mount.device.clear();
        }

        void startPark()
        {
            driver.sendSwitch("TELESCOPE_PARK", "PARK");
            driver.poll();
            ASSERT_EQ(driver.park(), "Park/Busy");
            ASSERT_EQ(count(mount.device.commands(), "@Hm#"), 1);
        }

        FakeMXHD mount;
        MXHDUnderTest driver;
};

TEST_F(MXHDPark, completes)
{
    startPark();
    mount.slewing = false;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Ok");
}

TEST_F(MXHDPark, abortedParkIsNotReportedAsParked)
{
    startPark();
    driver.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    ASSERT_FALSE(mount.slewing);
    for (int i = 0; i < 3; i++)
        driver.poll();
    EXPECT_NE(driver.park(), "Park/Ok");
    EXPECT_FALSE(driver.isParked());
}

TEST_F(MXHDPark, homingAndGuidingAreRefusedWhileParking)
{
    startPark();
    driver.sendSwitch("TELESCOPE_HOME", "FIND_HOME");
    driver.sendPulse(20);
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    driver.poll();
    EXPECT_EQ(count(mount.device.commands(), "@OG#"), 0);
    EXPECT_EQ(count(mount.device.commands(), "@mN#"), 0);
    EXPECT_EQ(count(mount.device.commands(), ":Q#"), 0);
    EXPECT_EQ(driver.park(), "Park/Busy");
}

TEST_F(MXHDPark, runningGuidePulseEndsBeforeThePark)
{
    driver.sendPulse(100);
    startPark();
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    driver.poll();
    const auto commands = mount.device.commands();
    const auto park = std::find(commands.begin(), commands.end(), "@Hm#");
    EXPECT_EQ(std::count(commands.begin(), park, ":Q#"), 1);
    EXPECT_EQ(std::count(park, commands.end(), ":Q#"), 0);
    EXPECT_EQ(driver.park(), "Park/Busy");
}

// ------------------------------------------------------------------------------------------------ SynScan

class SynscanUnderTest : public UnderTest<SynscanDriver>
{
    public:
        using UnderTest::UnderTest;

        bool guiding()
        {
            return GuideNSNP.getState() == IPS_BUSY;
        }
};

struct FakeSynscan
{
    std::atomic<bool> slewing {false};
    FakeSerialDevice device
    {
        [this](const std::string & command) -> std::string
        {
            if (command[0] == 'r' || command[0] == 'b')
                slewing = true;
            if (command == "L")
                return slewing ? "1#" : "0#";
            if (command == "t")
                return std::string("\2#");
            if (command == "p")
                return "W#";
            if (command == "e" || command == "z")
                return "40000000,20000000#";
            return "#";
        },
        // 'P' is followed by 7 bytes, "r" and "b" by two hexadecimal numbers, 'T' by the mode.
        [](const std::string & received, size_t &start) -> size_t
        {
            start = 0;
            if (received.empty())
                return 0;
            const size_t length = received[0] == 'P' ? 8 : received[0] == 'r' || received[0] == 'b' ? 18 : received[0] == 'T' ? 2 : 1;
            return received.size() < length ? 0 : length;
        }
    };

    // "P" commands that move or stop an axis: index of each in the received commands.
    std::vector<size_t> axisCommands()
    {
        std::vector<size_t> found;
        const auto commands = device.commands();
        for (size_t i = 0; i < commands.size(); i++)
            if (commands[i][0] == 'P')
                found.push_back(i);
        return found;
    }

    size_t gotoCommand()
    {
        const auto commands = device.commands();
        for (size_t i = 0; i < commands.size(); i++)
            if (commands[i][0] == 'r' || commands[i][0] == 'b')
                return i;
        return commands.size();
    }
};

TEST(SynscanParkCompletion, guidePulseIsRefusedWhileParking)
{
    FakeSynscan mount;
    SynscanUnderTest driver(mount.device.driverFD());
    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(driver.park(), "Park/Busy");
    ASSERT_TRUE(mount.slewing);

    driver.sendPulse(20);
    EXPECT_TRUE(mount.axisCommands().empty());
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");

    mount.slewing = false;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Ok");
}

TEST(SynscanParkCompletion, runningGuidePulseEndsBeforeThePark)
{
    FakeSynscan mount;
    SynscanUnderTest driver(mount.device.driverFD());
    driver.sendPulse(60000);
    ASSERT_TRUE(driver.guiding());
    ASSERT_EQ(mount.axisCommands().size(), 1u);

    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(driver.park(), "Park/Busy");
    EXPECT_FALSE(driver.guiding());
    // Start and stop of the pulse, both before the goto to the park position.
    const auto axis = mount.axisCommands();
    ASSERT_EQ(axis.size(), 2u);
    EXPECT_LT(axis[1], mount.gotoCommand());
}

}

// libindidriver has a main() of its own, which would run the driver event loop instead of the tests.
int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi: driver configuration and park data.
    char home[] = "/tmp/test_mount_park_completion_XXXXXX";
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
