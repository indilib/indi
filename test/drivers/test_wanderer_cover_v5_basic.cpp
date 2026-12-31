/*
    Tests for the WandererCover V5 Basic driver against a fake cover on a pseudo terminal.

    The fake device follows WandererAstro's "Serial Protocol for WandererCover V5 Basic" (firmware 20261020):
    every command ends with LF; the query 1500001, a brightness 1-255 and the light off command 9999 are answered
    with one status line at once, open (1001) and close (1000) only when the movement is complete (about 8 s on
    the real device). The status line is "WandererCoverV5BA<fw>A<PWM>A<voltage>A<brightness>A<cover>A<mode>A<id>A".
    The firmware date 20261101 and the reply time of a movement come from a real V5 Basic's driver log.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "drivers/auxiliary/wanderer_cover_v5_basic.h"
#include "fake_serial_device.h"

namespace
{
const char *DEVICE_NAME = "Mock WandererCover V5 Basic";

// Commands end with LF.
size_t lineFramer(const std::string &received, size_t &start)
{
    start = 0;
    size_t end = received.find('\n');
    return end == std::string::npos ? 0 : end + 1;
}

// A WandererCover V5 Basic. Movements can be held until the test releases them.
class FakeCoverV5
{
    public:
        FakeCoverV5() : device([this](const std::string & command)
        {
            return reply(command);
        }, lineFramer) {}

        ~FakeCoverV5()
        {
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Shutdown = true;
            }
            m_Release.notify_all();
        }

        std::string status() const
        {
            return "WandererCoverV5BA20261101A200A12.35A" + std::to_string(brightness.load()) + "A" +
                   std::to_string(coverState.load()) + "A0A1A\r\n";
        }

        void releaseMove()
        {
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Released = true;
            }
            m_Release.notify_all();
        }

        std::atomic<int> coverState {0};
        std::atomic<int> brightness {0};
        // Hold open/close replies until releaseMove().
        std::atomic<bool> holdMoves {false};
        // Never answer open/close.
        std::atomic<bool> silentMoves {false};
        // Answer the next query twice, as a late reply would leave a second status line in the input buffer.
        std::atomic<bool> duplicateNextQuery {false};

        // Declared last: destroyed first, so its thread stops before the state above goes away.
        FakeSerialDevice device;

    private:
        std::string reply(const std::string &command)
        {
            int value = std::atoi(command.c_str());
            if (value == 1500001)
            {
                std::string line = status();
                return duplicateNextQuery.exchange(false) ? line + line : line;
            }
            if (value == 1000 || value == 1001)
            {
                // Opening or closing turns the LED off.
                brightness = 0;
                if (silentMoves)
                    return "";
                if (holdMoves)
                {
                    std::unique_lock<std::mutex> lock(m_Mutex);
                    m_Release.wait_for(lock, std::chrono::seconds(5), [this]()
                    {
                        return m_Released || m_Shutdown;
                    });
                    m_Released = false;
                }
                coverState = value == 1001 ? 1 : 0;
                return status();
            }
            if (value == 9999)
            {
                brightness = 0;
                return status();
            }
            if (value >= 1 && value <= 255)
            {
                // While the cover is open, brightness is forced to 0.
                brightness = coverState == 1 ? 0 : value;
                return status();
            }
            return "";
        }

        std::mutex m_Mutex;
        std::condition_variable m_Release;
        bool m_Released {false};
        bool m_Shutdown {false};
};

// Keeps the driver's XML output out of the test log.
class QuietStdout
{
    public:
        QuietStdout()
        {
            fflush(stdout);
            m_Saved = dup(STDOUT_FILENO);
            FILE *null = fopen("/dev/null", "w");
            if (null)
            {
                dup2(fileno(null), STDOUT_FILENO);
                fclose(null);
            }
        }
        ~QuietStdout()
        {
            fflush(stdout);
            if (m_Saved >= 0)
            {
                dup2(m_Saved, STDOUT_FILENO);
                close(m_Saved);
            }
        }
    private:
        int m_Saved {-1};
};

// Driver calls run with stdout redirected; gtest's own output stays visible.
class CoverUnderTest : public WandererCoverV5Basic
{
    public:
        CoverUnderTest()
        {
            QuietStdout quiet;
            setDeviceName(DEVICE_NAME);
            INDI::DefaultDevice::ISGetProperties(nullptr);
        }

        ~CoverUnderTest()
        {
            QuietStdout quiet;
            if (isConnected())
                sendSwitch("CONNECTION", "DISCONNECT");
        }

        bool connectTo(const std::string &port)
        {
            QuietStdout quiet;
            std::vector<char> portText(port.begin(), port.end());
            portText.push_back('\0');
            char portName[] = "PORT";
            char *texts[1] = {portText.data()};
            char *textNames[1] = {portName};
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, textNames, 1);

            // Never scan the system's real serial ports if the connection fails.
            sendSwitch("DEVICE_AUTO_SEARCH", "INDI_DISABLED");
            sendSwitch("CONNECTION", "CONNECT");
            return isConnected();
        }

        void sendSwitch(const char *property, const char *element)
        {
            QuietStdout quiet;
            ISState states[1] = {ISS_ON};
            std::vector<char> name(element, element + strlen(element) + 1);
            char *names[1] = {name.data()};
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        void setBrightness(double value)
        {
            QuietStdout quiet;
            double values[1] = {value};
            char name[] = "FLAT_LIGHT_INTENSITY_VALUE";
            char *names[1] = {name};
            ISNewNumber(getDeviceName(), "FLAT_LIGHT_INTENSITY", values, names, 1);
        }

        void poll()
        {
            QuietStdout quiet;
            TimerHit();
        }

        // Runs the driver's timer until the cover stops being busy or the timeout ends.
        void waitWhileMoving(std::chrono::milliseconds timeout = std::chrono::seconds(3))
        {
            auto end = std::chrono::steady_clock::now() + timeout;
            while (ParkCapSP.getState() == IPS_BUSY && std::chrono::steady_clock::now() < end)
            {
                poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        }

        std::string cover() const
        {
            std::string on = ParkCapSP[CAP_PARK].getState() == ISS_ON ? "Park" :
                             ParkCapSP[CAP_UNPARK].getState() == ISS_ON ? "Unpark" : "None";
            return on + "/" + pstateStr(ParkCapSP.getState());
        }

        std::string light() const
        {
            std::string on = LightSP[FLAT_LIGHT_ON].getState() == ISS_ON ? "On" : "Off";
            return on + "/" + pstateStr(LightSP.getState());
        }

        int intensity() const
        {
            return static_cast<int>(LightIntensityNP[0].getValue());
        }

        std::string firmware() const
        {
            return FirmwareTP[0].getText();
        }

        void setMoveTimeout(std::chrono::milliseconds timeout)
        {
            m_MoveTimeout = timeout;
        }
};

std::string configFile()
{
    return "/tmp/test_wanderer_cover_v5_basic_" + std::to_string(getpid()) + "_config.xml";
}

class CoverTest : public ::testing::Test
{
    protected:
        void connect()
        {
            const char *port = ttyname(fake.device.driverFD());
            ASSERT_NE(port, nullptr);
            ASSERT_TRUE(driver.connectTo(port));
        }

        FakeCoverV5 fake;
        CoverUnderTest driver;
};

// A device on the port that is not a V5 Basic.
class OtherDevice
{
    public:
        explicit OtherDevice(std::string reply) : m_Reply(std::move(reply)), device([this](const std::string &)
        {
            return m_Reply;
        }, lineFramer) {}

        std::string m_Reply;
        FakeSerialDevice device;
};

bool connectsTo(const std::string &reply)
{
    OtherDevice other(reply);
    const char *port = ttyname(other.device.driverFD());
    if (port == nullptr)
        return false;
    CoverUnderTest driver;
    return driver.connectTo(port);
}
}

TEST(WandererCoverV5BasicStatus, parsesTheProtocolExample)
{
    WandererCoverV5Basic::Status status;
    ASSERT_TRUE(WandererCoverV5Basic::parseStatus("WandererCoverV5BA20261020A200A12.35A10A0A0A1A\r\n", status));
    EXPECT_EQ(status.firmware, 20261020);
    EXPECT_EQ(status.pwm, 200);
    EXPECT_DOUBLE_EQ(status.voltage, 12.35);
    EXPECT_EQ(status.brightness, 10);
    EXPECT_EQ(status.coverState, 0);
    EXPECT_EQ(status.modeFlag, 0);
    EXPECT_EQ(status.deviceID, 1);
}

TEST(WandererCoverV5BasicStatus, rejectsIncompleteOrForeignLines)
{
    WandererCoverV5Basic::Status status;
    // A field missing.
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("WandererCoverV5BA20261020A200A12.35A10A0A0A\r\n", status));
    // Another model.
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("WandererCoverV4A20250506A20.00A270.00A20.00A12.10A0A0A0A\r\n",
                 status));
    // The beginning of a line cut off.
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("20261020A200A12.35A10A0A0A1A\r\n", status));
    // Out of range: brightness, cover state, device ID.
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("WandererCoverV5BA20261020A200A12.35A256A0A0A1A\r\n", status));
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("WandererCoverV5BA20261020A200A12.35A10A2A0A1A\r\n", status));
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("WandererCoverV5BA20261020A200A12.35A10A0A0A11A\r\n", status));
    // Not a number.
    EXPECT_FALSE(WandererCoverV5Basic::parseStatus("WandererCoverV5BA2026x020A200A12.35A10A0A0A1A\r\n", status));
}

TEST(WandererCoverV5BasicHandshake, rejectsOtherDevices)
{
    // WandererCover V3 reply to 1500001: name, firmware, cover state, steps.
    EXPECT_FALSE(connectsTo("WandererCoverV3A20240101A0A2222A\r\n"));
    // WandererCover V4-EC status line.
    EXPECT_FALSE(connectsTo("WandererCoverV4A20250506A20.00A270.00A20.00A12.10A0A0A0A\r\n"));
    // No reply.
    EXPECT_FALSE(connectsTo(""));
}

TEST_F(CoverTest, connectOnlyQueriesTheStatus)
{
    connect();
    EXPECT_EQ(fake.device.commands(), std::vector<std::string>({"1500001\n"}));
    EXPECT_EQ(driver.firmware(), "20261101");
    EXPECT_EQ(driver.cover(), "Park/Ok");
    EXPECT_EQ(driver.light(), "Off/Ok");
}

TEST_F(CoverTest, connectReportsAnOpenCover)
{
    fake.coverState = 1;
    connect();
    EXPECT_EQ(driver.cover(), "Unpark/Ok");
}

TEST_F(CoverTest, loadingTheConfigurationSwitchesNothing)
{
    connect();
    // The brightness is saved in the configuration when it is set.
    driver.setBrightness(200);
    driver.sendSwitch("CONNECTION", "DISCONNECT");
    fake.device.clear();

    CoverUnderTest second;
    const char *port = ttyname(fake.device.driverFD());
    ASSERT_NE(port, nullptr);
    ASSERT_TRUE(second.connectTo(port));
    second.sendSwitch("CONFIG_PROCESS", "CONFIG_LOAD");

    EXPECT_EQ(fake.device.commands(), std::vector<std::string>({"1500001\n"}));
    EXPECT_EQ(second.intensity(), 200);
    EXPECT_EQ(second.light(), "Off/Ok");
    EXPECT_EQ(fake.brightness, 0);
}

TEST_F(CoverTest, unparkIsBusyUntilTheCoverReportsTheEnd)
{
    fake.holdMoves = true;
    connect();
    fake.device.clear();

    driver.sendSwitch("CAP_PARK", "UNPARK");
    EXPECT_EQ(driver.cover(), "Unpark/Busy");
    ASSERT_EQ(fake.device.waitForCommands(1), std::vector<std::string>({"1001\n"}));

    for (int i = 0; i < 10; i++)
    {
        driver.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(driver.cover(), "Unpark/Busy");
    // Nothing is sent while the cover moves, not even a status query.
    EXPECT_EQ(fake.device.commands(), std::vector<std::string>({"1001\n"}));

    fake.releaseMove();
    driver.waitWhileMoving();
    EXPECT_EQ(driver.cover(), "Unpark/Ok");
    EXPECT_EQ(fake.device.commands(), std::vector<std::string>({"1001\n"}));
}

TEST_F(CoverTest, aStatusLineLeftInTheInputBufferDoesNotEndTheMove)
{
    // The WandererCover V3 driver, used for the V5 so far, read only the first field of each reply: the rest stayed
    // in the input buffer and the next park "ended" 1 ms after the close command while the cover still moved.
    // Here a late second status line waits in the input buffer when the movement starts.
    connect();
    fake.duplicateNextQuery = true;
    driver.poll();
    fake.holdMoves = true;
    fake.device.clear();

    driver.sendSwitch("CAP_PARK", "UNPARK");
    for (int i = 0; i < 10; i++)
    {
        driver.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(driver.cover(), "Unpark/Busy");

    fake.releaseMove();
    driver.waitWhileMoving();
    EXPECT_EQ(driver.cover(), "Unpark/Ok");
}

TEST_F(CoverTest, parkAfterLightChangesWaitsForTheCover)
{
    connect();
    driver.setBrightness(150);
    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_ON");
    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_OFF");
    driver.sendSwitch("CAP_PARK", "UNPARK");
    driver.waitWhileMoving();
    ASSERT_EQ(driver.cover(), "Unpark/Ok");

    fake.holdMoves = true;
    driver.sendSwitch("CAP_PARK", "PARK");
    for (int i = 0; i < 10; i++)
    {
        driver.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_EQ(driver.cover(), "Park/Busy");

    fake.releaseMove();
    driver.waitWhileMoving();
    EXPECT_EQ(driver.cover(), "Park/Ok");
}

TEST_F(CoverTest, brightnessIsSentWhenTheLightIsSwitchedOn)
{
    connect();
    fake.device.clear();

    // Light off: the value is kept, nothing is sent.
    driver.setBrightness(120);
    EXPECT_TRUE(fake.device.commands().empty());

    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_ON");
    EXPECT_EQ(driver.light(), "On/Ok");
    EXPECT_EQ(fake.brightness, 120);

    driver.setBrightness(30);
    EXPECT_EQ(fake.brightness, 30);
    EXPECT_EQ(driver.intensity(), 30);

    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_OFF");
    EXPECT_EQ(driver.light(), "Off/Ok");
    EXPECT_EQ(fake.brightness, 0);
    // The setting is kept for the next time the light is switched on.
    EXPECT_EQ(driver.intensity(), 30);

    EXPECT_EQ(fake.device.commands(), std::vector<std::string>({"120\n", "30\n", "9999\n"}));
}

TEST_F(CoverTest, lightStaysOffWhileTheCoverIsOpen)
{
    fake.coverState = 1;
    connect();
    fake.device.clear();

    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_ON");
    EXPECT_EQ(driver.light(), "Off/Alert");
    EXPECT_TRUE(fake.device.commands().empty());
}

TEST_F(CoverTest, movingTheCoverSwitchesTheLightOff)
{
    connect();
    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_ON");
    ASSERT_EQ(driver.light(), "On/Ok");

    fake.holdMoves = true;
    driver.sendSwitch("CAP_PARK", "UNPARK");
    EXPECT_EQ(driver.light(), "Off/Ok");

    fake.releaseMove();
    driver.waitWhileMoving();
    EXPECT_EQ(driver.light(), "Off/Ok");
    EXPECT_EQ(fake.brightness, 0);
}

TEST_F(CoverTest, commandsAreRefusedWhileTheCoverMoves)
{
    fake.holdMoves = true;
    connect();
    driver.sendSwitch("CAP_PARK", "UNPARK");
    ASSERT_EQ(fake.device.waitForCommands(2).size(), 2u);
    fake.device.clear();

    driver.sendSwitch("FLAT_LIGHT_CONTROL", "FLAT_LIGHT_ON");
    driver.sendSwitch("CAP_PARK", "PARK");
    EXPECT_EQ(driver.light(), "Off/Alert");
    // The running movement stays reported as it is.
    EXPECT_EQ(driver.cover(), "Unpark/Busy");
    EXPECT_TRUE(fake.device.commands().empty());

    fake.releaseMove();
    driver.waitWhileMoving();
    EXPECT_EQ(driver.cover(), "Unpark/Ok");
}

TEST_F(CoverTest, aMovementWithoutReplyFails)
{
    fake.silentMoves = true;
    connect();
    driver.setMoveTimeout(std::chrono::milliseconds(300));

    driver.sendSwitch("CAP_PARK", "UNPARK");
    ASSERT_EQ(driver.cover(), "Unpark/Busy");
    driver.waitWhileMoving();
    EXPECT_EQ(driver.cover(), "Unpark/Alert");

    // The next poll reads the cover state again.
    fake.device.clear();
    driver.poll();
    EXPECT_EQ(fake.device.commands(), std::vector<std::string>({"1500001\n"}));
    EXPECT_EQ(driver.cover(), "Park/Ok");
}

int main(int argc, char **argv)
{
    setenv("INDICONFIG", configFile().c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    std::remove(configFile().c_str());
    std::remove((configFile() + ".default").c_str());
    return rc;
}
