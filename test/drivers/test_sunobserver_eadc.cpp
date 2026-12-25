/*
    Tests for the Sunobserver eADC driver against a fake eADC on a pseudo terminal.

    The fake device's replies follow the "Serial port commands" section of the eADC user manual V2.0/V3.0: setting
    commands are echoed with '#' replaced by '*', :Reset# has no reply and :GetAl# returns the 10-byte status frame.

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/auxiliary/sunobserver_eadc.h"

namespace
{

const char *DEVICE_NAME = "Mock eADC";
const std::chrono::milliseconds SAVE_DELAY {300};

class FakeEADC
{
    public:
        // Status frame from the manual's example: 34.25 C, altitude 0.13, compensation 55, mode 0, no tilt.
        FakeEADC() : FakeEADC(std::string("\x3A\x0D\x61\x00\x0D\x00\x37\x00\x5A\x2A", 10)) {}

        explicit FakeEADC(const std::string &status) : m_Status(status), m_Device([this](const std::string & command)
        {
            return reply(command);
        }) {}

        std::string port()
        {
            const char *name = ttyname(m_Device.driverFD());
            return name ? name : "";
        }

        std::vector<std::string> commands()
        {
            return m_Device.commands();
        }

        // For a command without a reply, which the driver does not wait for.
        std::vector<std::string> waitForCommands(size_t count)
        {
            return m_Device.waitForCommands(count);
        }

        void clear()
        {
            m_Device.clear();
        }

        void hangUp()
        {
            m_Device.hangUp();
        }

        void setCompensation(int value)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Status[5] = static_cast<char>(value >> 8);
            m_Status[6] = static_cast<char>(value & 0xFF);
        }

        void setSilent(bool silent)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Silent = silent;
        }

        void setBadEcho(bool badEcho)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_BadEcho = badEcho;
        }

        // A mode change lost because the device restarted before it saved the mode.
        void setKeepsMode(bool keepsMode)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_KeepsMode = keepsMode;
        }

    private:
        std::string reply(const std::string &command)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (m_Silent)
                return "";
            if (command == ":GetAl#")
                return m_Status;
            if (command == ":Reset#")
                return "";
            if (m_BadEcho)
                return ":Co999*";
            if (command.rfind(":Mode", 0) == 0 && !m_KeepsMode)
                m_Status[7] = command[5] - '0';
            return command.substr(0, command.size() - 1) + "*";
        }

        std::mutex m_Mutex;
        std::string m_Status;
        bool m_Silent {false};
        bool m_BadEcho {false};
        bool m_KeepsMode {false};
        FakeSerialDevice m_Device;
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

class EADCUnderTest : public SunobserverEADC
{
    public:
        EADCUnderTest()
        {
            setDeviceName(DEVICE_NAME);
            ISGetProperties(nullptr);
            m_SaveDelay = SAVE_DELAY;
        }

        using SunobserverEADC::TimerHit;
        using SunobserverEADC::saveConfig;

        bool connectTo(const std::string &port)
        {
            std::vector<char> portText(port.begin(), port.end());
            portText.push_back('\0');
            char portName[] = "PORT";
            char *texts[1] = {portText.data()};
            char *textNames[1] = {portName};
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, textNames, 1);

            ISState searchStates[2] = {ISS_OFF, ISS_ON};
            char enabled[] = "INDI_ENABLED", disabled[] = "INDI_DISABLED";
            char *searchNames[2] = {enabled, disabled};
            ISNewSwitch(getDeviceName(), "DEVICE_AUTO_SEARCH", searchStates, searchNames, 2);

            return setSwitch("CONNECTION", "CONNECT") && isConnected();
        }

        void disconnectNow()
        {
            setSwitch("CONNECTION", "DISCONNECT");
        }

        void loadConfiguration()
        {
            setSwitch("CONFIG_PROCESS", "CONFIG_LOAD");
        }

        bool setSwitch(const char *property, const char *element)
        {
            ISState states[1] = {ISS_ON};
            std::vector<char> name(element, element + strlen(element) + 1);
            char *names[1] = {name.data()};
            return ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        void setNumber(const char *property, const char *element, double value)
        {
            double values[1] = {value};
            std::vector<char> name(element, element + strlen(element) + 1);
            char *names[1] = {name.data()};
            ISNewNumber(getDeviceName(), property, values, names, 1);
        }

        double number(const char *property)
        {
            return getNumber(property)[0].getValue();
        }

        IPState state(const char *property)
        {
            auto p = getProperty(property);
            return p.getState();
        }
};

std::string configFile()
{
    return "/tmp/test_sunobserver_eadc_" + std::to_string(getpid()) + "_config.xml";
}

SunobserverEADC::Status parse(const std::string &frame, bool *ok = nullptr)
{
    SunobserverEADC::Status status;
    bool parsed = SunobserverEADC::parseStatus(reinterpret_cast<const uint8_t *>(frame.data()), frame.size(), status);
    if (ok)
        *ok = parsed;
    return status;
}

const std::vector<std::string> ONLY_STATUS_QUERIES {":GetAl#"};

std::vector<std::string> withoutStatusQueries(const std::vector<std::string> &commands)
{
    std::vector<std::string> result;
    for (const auto &command : commands)
        if (command != ":GetAl#")
            result.push_back(command);
    return result;
}

}

TEST(SunobserverEADCTest, parsesManualExample)
{
    bool ok = false;
    auto status = parse(std::string("\x3A\x0D\x61\x00\x0D\x00\x37\x00\x5A\x2A", 10), &ok);

    ASSERT_TRUE(ok);
    EXPECT_DOUBLE_EQ(status.temperature, 34.25);
    EXPECT_DOUBLE_EQ(status.altitude, 0.13);
    EXPECT_EQ(status.compensation, 55);
    EXPECT_EQ(status.mode, 0);
    EXPECT_EQ(status.tilt, 0);
}

TEST(SunobserverEADCTest, parsesRealDeviceStatus)
{
    auto status = parse(std::string("\x3A\x08\x9F\x00\x25\x02\xBC\x00\x72\x2A", 10));

    EXPECT_DOUBLE_EQ(status.temperature, 22.07);
    EXPECT_DOUBLE_EQ(status.altitude, 0.37);
    EXPECT_EQ(status.compensation, 700);
    EXPECT_EQ(status.mode, 0);
    EXPECT_EQ(status.tilt, 24);
}

TEST(SunobserverEADCTest, parsesTiltBothWays)
{
    // Tilt bytes of a real eADC after :Ti-05#, :Ti+05#, :Ti-89#, :Ti+89# and at the ends of its knob.
    const std::vector<std::pair<char, int>> tilts {{85, -5}, {95, 5}, {1, -89}, {char(179), 89}, {0, -90}, {char(180), 90}};
    for (const auto &tilt : tilts)
    {
        std::string frame("\x3A\x09\x2B\x06\x4B\x01\xE4\x00\x5A\x2A", 10);
        frame[8] = tilt.first;
        EXPECT_EQ(parse(frame).tilt, tilt.second) << "tilt byte " << int(uint8_t(tilt.first));
    }
}

TEST(SunobserverEADCTest, parsesNegativeTemperature)
{
    auto status = parse(std::string("\x3A\xFF\x38\x21\xC5\x03\xE7\x01\x5A\x2A", 10));

    EXPECT_DOUBLE_EQ(status.temperature, -2.0);
    EXPECT_DOUBLE_EQ(status.altitude, 86.45);
    EXPECT_EQ(status.compensation, 999);
    EXPECT_EQ(status.mode, 1);
}

TEST(SunobserverEADCTest, rejectsMalformedStatus)
{
    bool ok = true;
    parse(std::string("\x23\x0D\x61\x00\x0D\x00\x37\x00\x5A\x2A", 10), &ok);
    EXPECT_FALSE(ok) << "wrong start";
    parse(std::string("\x3A\x0D\x61\x00\x0D\x00\x37\x00\x5A\x23", 10), &ok);
    EXPECT_FALSE(ok) << "wrong end";
    parse(std::string("\x3A\x0D\x61\x00\x0D\x00\x37\x02\x5A\x2A", 10), &ok);
    EXPECT_FALSE(ok) << "mode 2";
    parse(std::string("\x3A\x0D\x61\x00\x0D\x00\x37\x00\x2A", 9), &ok);
    EXPECT_FALSE(ok) << "short frame";
}

TEST(SunobserverEADCTest, statusWithFrameCharactersInData)
{
    // Temperature 0x2A3A (108.10), altitude 0x0023 (0.35), compensation 0x002A (42): data bytes '*', ':' and '#'.
    FakeEADC device(std::string("\x3A\x2A\x3A\x00\x23\x00\x2A\x00\x5A\x2A", 10));
    double temperature = 0, altitude = 0, compensation = 0;
    bool connected;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        connected = driver.connectTo(device.port());
        driver.TimerHit();
        temperature = driver.number("TEMPERATURE");
        altitude = driver.number("ALTITUDE");
        compensation = driver.number("ADC_COMPENSATION");
    }

    ASSERT_TRUE(connected);
    EXPECT_DOUBLE_EQ(temperature, 108.10);
    EXPECT_DOUBLE_EQ(altitude, 0.35);
    EXPECT_DOUBLE_EQ(compensation, 42);
}

TEST(SunobserverEADCTest, connectPollAndConfigLoadOnlyQueryStatus)
{
    FakeEADC device;
    bool connected;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        connected = driver.connectTo(device.port());
        driver.loadConfiguration();
        driver.TimerHit();
        driver.TimerHit();
    }

    ASSERT_TRUE(connected);
    EXPECT_EQ(withoutStatusQueries(device.commands()), std::vector<std::string> {});
    EXPECT_FALSE(device.commands().empty());
}

TEST(SunobserverEADCTest, silentPortDoesNotConnect)
{
    FakeEADC device;
    device.setSilent(true);
    bool connected;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        connected = driver.connectTo(device.port());
    }

    EXPECT_FALSE(connected);
}

TEST(SunobserverEADCTest, noPollWhileSettingIsSaved)
{
    // A real eADC postpones saving a change, and the restart after a mode change, while it receives status queries.
    FakeEADC device;
    std::vector<std::string> afterWrite, afterKnob;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 25);
        device.clear();
        driver.TimerHit();
        afterWrite = device.commands();

        // A knob change, seen at a poll after the save delay of the write.
        std::this_thread::sleep_for(SAVE_DELAY);
        device.setCompensation(30);
        driver.TimerHit();
        device.clear();
        driver.TimerHit();
        afterKnob = device.commands();
    }

    EXPECT_EQ(afterWrite, std::vector<std::string> {}) << "Polled while the eADC saves a write";
    EXPECT_EQ(afterKnob, std::vector<std::string> {}) << "Polled while the eADC saves a knob change";
}

TEST(SunobserverEADCTest, unpluggedDeviceDisconnects)
{
    FakeEADC device;
    bool connected;
    IPState state;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        device.hangUp();
        driver.TimerHit();
        connected = driver.isConnected();
        state = driver.state("CONNECTION");
    }

    EXPECT_FALSE(connected);
    EXPECT_EQ(state, IPS_ALERT);
}

TEST(SunobserverEADCTest, silentDeviceStaysConnected)
{
    FakeEADC device;
    bool connected;
    IPState state;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        device.setSilent(true);
        for (int i = 0; i < 3; i++)
            driver.TimerHit();
        connected = driver.isConnected();
        state = driver.state("TEMPERATURE");
    }

    EXPECT_TRUE(connected);
    EXPECT_EQ(state, IPS_ALERT);
}

TEST(SunobserverEADCTest, sendsSettingCommands)
{
    FakeEADC device;
    double compensation = 0, tilt = 0;
    IPState compensationState, tiltState;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 25);
        driver.setNumber("ADC_TILT", "TILT", -5);
        driver.setNumber("ADC_TILT", "TILT", 89);
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 255);
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 1);
        compensation = driver.number("ADC_COMPENSATION");
        tilt = driver.number("ADC_TILT");
        compensationState = driver.state("ADC_COMPENSATION");
        tiltState = driver.state("ADC_TILT");
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()),
              (std::vector<std::string> {":Co025#", ":Ti-05#", ":Ti+89#", ":Co255#", ":Co001#"}));
    EXPECT_DOUBLE_EQ(compensation, 1);
    EXPECT_DOUBLE_EQ(tilt, 89);
    EXPECT_EQ(compensationState, IPS_OK);
    EXPECT_EQ(tiltState, IPS_OK);
}

TEST(SunobserverEADCTest, unchangedValuesAreNotSent)
{
    FakeEADC device;
    IPState compensationState, tiltState, modeState;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 55);
        driver.setNumber("ADC_TILT", "TILT", 0);
        driver.setSwitch("ADC_MODE", "MODE_0");
        compensationState = driver.state("ADC_COMPENSATION");
        tiltState = driver.state("ADC_TILT");
        modeState = driver.state("ADC_MODE");
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()), std::vector<std::string> {});
    EXPECT_EQ(compensationState, IPS_OK);
    EXPECT_EQ(tiltState, IPS_OK);
    EXPECT_EQ(modeState, IPS_OK);
}

TEST(SunobserverEADCTest, outOfRangeValuesAreNotSent)
{
    FakeEADC device;
    IPState compensationState, tiltState;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 1000);
        compensationState = driver.state("ADC_COMPENSATION");
        driver.setNumber("ADC_TILT", "TILT", -90);
        tiltState = driver.state("ADC_TILT");
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()), std::vector<std::string> {});
    EXPECT_EQ(compensationState, IPS_ALERT);
    EXPECT_EQ(tiltState, IPS_ALERT);
}

TEST(SunobserverEADCTest, compensationAboveByteIsNotSent)
{
    // A real eADC echoes :Co300# but stores 44: it keeps only the lowest 8 bits of the value.
    FakeEADC device;
    IPState state;
    double compensation = 0;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 300);
        state = driver.state("ADC_COMPENSATION");
        compensation = driver.number("ADC_COMPENSATION");
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()), std::vector<std::string> {});
    EXPECT_EQ(state, IPS_ALERT);
    EXPECT_DOUBLE_EQ(compensation, 55);
}

TEST(SunobserverEADCTest, knobCompensationAboveByteIsKept)
{
    // Compensation 484, set with the knob of a real eADC.
    FakeEADC device(std::string("\x3A\x08\xFF\x02\xDC\x01\xE4\x00\x72\x2A", 10));
    IPState state;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 484);
        state = driver.state("ADC_COMPENSATION");
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()), std::vector<std::string> {});
    EXPECT_EQ(state, IPS_OK);
}

TEST(SunobserverEADCTest, wrongEchoSetsAlert)
{
    FakeEADC device;
    IPState state;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        device.setBadEcho(true);
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 25);
        state = driver.state("ADC_COMPENSATION");
    }

    EXPECT_EQ(state, IPS_ALERT);
}

TEST(SunobserverEADCTest, modeChangeSendsMode)
{
    FakeEADC device;
    IPState state;
    bool mode1 = false;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setSwitch("ADC_MODE", "MODE_1");
        state = driver.state("ADC_MODE");
        std::this_thread::sleep_for(SAVE_DELAY);
        driver.TimerHit();
        mode1 = driver.getSwitch("ADC_MODE")[1].getState() == ISS_ON;
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()), std::vector<std::string> {":Mode1#"});
    EXPECT_EQ(state, IPS_OK);
    EXPECT_TRUE(mode1);
}

TEST(SunobserverEADCTest, lostModeChangeShowsDeviceMode)
{
    FakeEADC device;
    device.setKeepsMode(true);
    bool mode0 = false;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setSwitch("ADC_MODE", "MODE_1");
        std::this_thread::sleep_for(SAVE_DELAY);
        driver.TimerHit();
        mode0 = driver.getSwitch("ADC_MODE")[0].getState() == ISS_ON;
    }

    EXPECT_TRUE(mode0);
}

TEST(SunobserverEADCTest, rebootRefusedWhileSettingIsSaved)
{
    FakeEADC device;
    IPState afterCompensation, afterMode;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 25);
        driver.setSwitch("REBOOT_DEVICE", "REBOOT");
        afterCompensation = driver.state("REBOOT_DEVICE");
        driver.setSwitch("ADC_MODE", "MODE_1");
        driver.setSwitch("REBOOT_DEVICE", "REBOOT");
        afterMode = driver.state("REBOOT_DEVICE");
    }

    EXPECT_EQ(withoutStatusQueries(device.commands()), (std::vector<std::string> {":Co025#", ":Mode1#"}));
    EXPECT_EQ(afterCompensation, IPS_ALERT);
    EXPECT_EQ(afterMode, IPS_ALERT);
}

TEST(SunobserverEADCTest, rebootSendsReset)
{
    FakeEADC device;
    IPState state;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(device.port()));
        driver.setSwitch("REBOOT_DEVICE", "REBOOT");
        state = driver.state("REBOOT_DEVICE");
    }

    EXPECT_EQ(withoutStatusQueries(device.waitForCommands(2)), std::vector<std::string> {":Reset#"});
    EXPECT_EQ(state, IPS_OK);
}

TEST(SunobserverEADCTest, savedConfigurationDoesNotWriteOnReconnect)
{
    // A pseudo terminal stays exclusive after the first connection, so the reconnect uses a second fake device.
    FakeEADC first, second;
    bool reconnected;
    {
        QuietStdout quiet;
        EADCUnderTest driver;
        ASSERT_TRUE(driver.connectTo(first.port()));
        driver.setNumber("ADC_COMPENSATION", "COMPENSATION", 25);
        driver.setNumber("ADC_TILT", "TILT", 10);
        driver.saveConfig(true);
        driver.disconnectNow();
        reconnected = driver.connectTo(second.port());
        driver.loadConfiguration();
        driver.TimerHit();
    }

    ASSERT_TRUE(reconnected);
    EXPECT_EQ(withoutStatusQueries(second.commands()), std::vector<std::string> {});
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
