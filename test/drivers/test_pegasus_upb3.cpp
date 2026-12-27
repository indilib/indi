/*
    Regression tests for the Pegasus Ultimate Powerbox v3 driver:
    - Cycle Power: only the ports that are on are switched off and on again, each at the power level it had, and a
      failure is reported.
    - Power consumption: a reply that lacks a value is refused.

    The driver talks to a fake UPBv3 on a pseudo terminal. Sources of its replies:
    - DOC: Pegasus "Command List for UPBv3" (https://pegasusastro.com/command-list-for-upbv3/). PA reports the PWM duty
      cycle (0-100 %) of the power and dew ports and 0 or 1 for the buck, boost and relay outputs. P[1-6]:n takes
      0-100 % and is answered with the command. PC is answered with four values, which the page does not name.
      P# is answered with UPBv3_ followed by a unique id and the revision.
    - DRIVER: the four values of PC are the average amps, amp hours, watt hours and uptime.
    - ASSUMED: replies end with CR LF, and a rejected command is answered with ERR.

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <unistd.h>
#include <vector>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/power/pegasus_upb3.h"

namespace
{

const char *DEVICE_NAME = "Mock UPB3";

class FakeUPB3
{
    public:
        FakeUPB3() : m_Serial([this](const std::string & command)
        {
            return answer(command);
        }, lineFramer) {}

        std::string portName() const
        {
            const char *name = ttyname(m_Serial.driverFD());
            return name ? name : "";
        }

        void setPorts(const std::array<int, 6> &levels)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Ports = levels;
        }

        std::array<int, 6> ports()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_Ports;
        }

        // Replies to PA with this text instead of the port levels.
        void setStatusReply(const std::string &reply)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_StatusReply = reply;
        }

        // Replies to PC with this text.
        void setPowerReply(const std::string &reply)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_PowerReply = reply;
        }

        // The device answers this command with ERR and does not carry it out.
        void reject(const std::string &command)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Rejected = command;
        }

        void clear()
        {
            m_Serial.clear();
        }

        // The commands that switch a 12 V port, in order.
        std::vector<std::string> portCommands()
        {
            std::vector<std::string> result;
            for (const auto &line : m_Serial.commands())
            {
                const std::string command = line.substr(0, line.size() - 1);
                if (isPortCommand(command))
                    result.push_back(command);
            }
            return result;
        }

    private:
        static size_t lineFramer(const std::string &received, size_t &start)
        {
            start = 0;
            const size_t end = received.find('\n');
            return end == std::string::npos ? 0 : end + 1;
        }

        static bool isPortCommand(const std::string &command)
        {
            return command.size() > 3 && command[0] == 'P' && command[1] >= '1' && command[1] <= '6' && command[2] == ':';
        }

        std::string answer(const std::string &line)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            const std::string command = line.substr(0, line.size() - 1);
            std::string reply;
            if (command == m_Rejected)
                reply = "ERR";
            else if (command == "P#")
                reply = "UPBv3_35AC34FC_A";
            else if (command == "PV")
                reply = "PV:1.4";
            else if (command == "PA")
            {
                reply = "PA";
                for (const int level : m_Ports)
                    reply += ":" + std::to_string(level);
                reply += ":0:0:0:0:0:0";
                if (!m_StatusReply.empty())
                    reply = m_StatusReply;
            }
            else if (command == "PC" && !m_PowerReply.empty())
                reply = m_PowerReply;
            else
            {
                if (isPortCommand(command))
                    m_Ports[command[1] - '1'] = std::stoi(command.substr(3));
                reply = command;
            }
            return reply + "\r\n";
        }

        std::mutex m_Mutex;
        std::array<int, 6> m_Ports {{0, 0, 0, 0, 0, 0}};
        std::string m_StatusReply;
        std::string m_PowerReply;
        std::string m_Rejected;
        // Last member: its thread uses the ones above.
        FakeSerialDevice m_Serial;
};

class UPB3UnderTest : public PegasusUPB3
{
    public:
        UPB3UnderTest()
        {
            setDeviceName(DEVICE_NAME);
            // As at a client's first getProperties; this also runs initProperties().
            ISGetProperties(nullptr);
        }

        // Auto search is switched off so a failed connection doesn't scan the real serial ports.
        bool connectTo(const std::string &port)
        {
            setSwitch("DEVICE_AUTO_SEARCH", "INDI_DISABLED");
            std::string element = "PORT", text = port;
            char *names[1] = {&element[0]};
            char *texts[1] = {&text[0]};
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, names, 1);
            setSwitch("CONNECTION", "CONNECT");
            return isConnected();
        }

        IPState cyclePower()
        {
            setSwitch("POWER_CYCLE", "POWER_CYCLE_Toggle");
            return PowerCycleAllSP.getState();
        }

        // One polling cycle, as when the driver's timer fires.
        void poll()
        {
            TimerHit();
        }

        // Average amps, amp hours and watt hours, as published to the clients.
        std::vector<double> powerConsumption()
        {
            auto property = getNumber("POWER_CONSUMPTION");
            return {property[0].getValue(), property[1].getValue(), property[2].getValue()};
        }

    private:
        void setSwitch(const char *property, const char *element)
        {
            std::string name = element;
            char *names[1] = {&name[0]};
            ISState states[1] = {ISS_ON};
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }
};

using Commands = std::vector<std::string>;
using Ports = std::array<int, 6>;

class PegasusUPB3Test : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            ASSERT_TRUE(driver.connectTo(device.portName()));
            // Connecting must not switch any port.
            ASSERT_EQ(device.portCommands(), Commands());
            device.clear();
        }

        FakeUPB3 device;
        UPB3UnderTest driver;
};

}

// The reported problem: ports that are off must never be switched on.
TEST_F(PegasusUPB3Test, cyclePowerLeavesPortsThatAreOffAlone)
{
    device.setPorts({{100, 0, 100, 0, 0, 100}});
    EXPECT_EQ(driver.cyclePower(), IPS_OK);
    EXPECT_EQ(device.portCommands(), (Commands {"P1:0", "P3:0", "P6:0", "P1:100", "P3:100", "P6:100"}));
    EXPECT_EQ(device.ports(), (Ports {{100, 0, 100, 0, 0, 100}}));
}

TEST_F(PegasusUPB3Test, cyclePowerRestoresPowerLevels)
{
    device.setPorts({{34, 100, 0, 1, 0, 0}});
    EXPECT_EQ(driver.cyclePower(), IPS_OK);
    EXPECT_EQ(device.portCommands(), (Commands {"P1:0", "P2:0", "P4:0", "P1:34", "P2:100", "P4:1"}));
    EXPECT_EQ(device.ports(), (Ports {{34, 100, 0, 1, 0, 0}}));
}

TEST_F(PegasusUPB3Test, cyclePowerWithAllPortsOffSendsNothing)
{
    EXPECT_EQ(driver.cyclePower(), IPS_OK);
    EXPECT_EQ(device.portCommands(), Commands());
}

// Without a valid report of the port levels nothing is switched, not even off.
TEST_F(PegasusUPB3Test, cyclePowerSendsNothingWithoutValidPortLevels)
{
    device.setPorts({{100, 100, 100, 100, 100, 100}});
    const std::vector<std::string> replies =
    {
        "ERR",
        "PA:100:100:100",
        "PA:100:1x0:0:0:0:0:0:0:0:0:0:0",
        "PA:100::0:0:0:0:0:0:0:0:0:0",
        "PA:100:101:0:0:0:0:0:0:0:0:0:0",
        "PA:100:-1:0:0:0:0:0:0:0:0:0:0",
        "UA:1:1:1:1:1:1:1:1:0:0:0:0",
    };
    for (const auto &reply : replies)
    {
        device.setStatusReply(reply);
        EXPECT_EQ(driver.cyclePower(), IPS_ALERT) << reply;
        EXPECT_EQ(device.portCommands(), Commands()) << reply;
        device.clear();
    }
}

// A port that does not come back is reported, and the other ports are still switched on again.
TEST_F(PegasusUPB3Test, cyclePowerReportsPortThatStaysOff)
{
    device.setPorts({{100, 100, 0, 0, 0, 0}});
    device.reject("P1:100");
    EXPECT_EQ(driver.cyclePower(), IPS_ALERT);
    EXPECT_EQ(device.portCommands(), (Commands {"P1:0", "P2:0", "P1:100", "P2:100"}));
    EXPECT_EQ(device.ports(), (Ports {{0, 100, 0, 0, 0, 0}}));
}

// The port may have switched off although its reply was bad, so it is switched on again as well.
TEST_F(PegasusUPB3Test, cyclePowerRestoresPortWhoseOffCommandFailed)
{
    device.setPorts({{100, 50, 0, 0, 0, 0}});
    device.reject("P2:0");
    EXPECT_EQ(driver.cyclePower(), IPS_ALERT);
    EXPECT_EQ(device.portCommands(), (Commands {"P1:0", "P2:0", "P1:100", "P2:50"}));
    EXPECT_EQ(device.ports(), (Ports {{100, 50, 0, 0, 0, 0}}));
}

// The watt hours are the fourth field, so a reply without them must be refused, not read past its end.
TEST_F(PegasusUPB3Test, powerDataWithoutWattHoursIsRefused)
{
    device.setPowerReply("PC:1.5:2.5:3.5:1000");
    driver.poll();
    EXPECT_EQ(driver.powerConsumption(), (std::vector<double> {1.5, 2.5, 3.5}));

    device.setPowerReply("PC:4.5:5.5");
    driver.poll();
    EXPECT_EQ(driver.powerConsumption(), (std::vector<double> {1.5, 2.5, 3.5}));
}

// The uptime is optional: a reply that ends with the watt hours is complete.
TEST_F(PegasusUPB3Test, powerDataWithoutUptimeIsAccepted)
{
    device.setPowerReply("PC:1.5:2.5:3.5");
    driver.poll();
    EXPECT_EQ(driver.powerConsumption(), (std::vector<double> {1.5, 2.5, 3.5}));
}

int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi configuration.
    char homeTemplate[] = "/tmp/test_pegasus_upb3_XXXXXX";
    const char *home = mkdtemp(homeTemplate);
    if (home == nullptr)
        return 1;
    const std::string configFile = std::string(home) + "/config.xml";
    setenv("HOME", home, 1);
    setenv("INDICONFIG", configFile.c_str(), 1);

    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);

    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();

    const std::string cleanup = "rm -rf '" + std::string(home) + "'";
    if (std::system(cleanup.c_str()) != 0)
        rc = rc ? rc : 1;
    return rc;
}
