/*******************************************************************************
 Copyright(c) 2026 Jasem Mutlaq. All rights reserved.

 This library is free software; you can redistribute it and/or
 modify it under the terms of the GNU Library General Public
 License version 2 as published by the Free Software Foundation.

 This library is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 Library General Public License for more details.

 You should have received a copy of the GNU Library General Public License
 along with this library; see the file COPYING.LIB.  If not, write to
 the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 Boston, MA 02110-1301, USA.
*******************************************************************************/

// Regression tests for the serial connection plugin configuration handling:
// - Baud rates are loaded by name, so configurations saved before the slower baud rates were
//   added (different switch order) still select the right baud rate.
// - Saving a single property whose saved layout differs from the current one rewrites it with
//   the current layout instead of dropping the new switches.

#include <gtest/gtest.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <memory>
#include <string>
#include <unistd.h>

#ifdef __linux__
#include <pty.h>
#endif

#include "defaultdevice.h"
#include "indidriver.h"
#include "indilogger.h"
#include "connectionplugins/connectionserial.h"
#include "connectionplugins/connectiontcp.h"

namespace
{

const char *DEVICE_NAME = "MockSerialDevice";

class SerialDevice : public INDI::DefaultDevice
{
    public:
        explicit SerialDevice(Connection::Serial::BaudRate defaultBaudRate) : m_DefaultBaudRate(defaultBaudRate)
        {
            setDeviceName(DEVICE_NAME);
        }

        const char *getDefaultName() override
        {
            return DEVICE_NAME;
        }

        bool initProperties() override
        {
            INDI::DefaultDevice::initProperties();
            serialConnection = new Connection::Serial(this);
            serialConnection->setDefaultBaudRate(m_DefaultBaudRate);
            registerConnection(serialConnection);
            return true;
        }

        using INDI::DefaultDevice::saveConfig;

        Connection::Serial *serialConnection {nullptr};

    private:
        Connection::Serial::BaudRate m_DefaultBaudRate;
};

class SerialConfigTest : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            // Use a configuration file private to this process, never the user's ~/.indi
            m_ConfigFile = "/tmp/test_connection_serial_" + std::to_string(getpid()) + "_config.xml";
            setenv("INDICONFIG", m_ConfigFile.c_str(), 1);
            removeConfig();
        }

        void TearDown() override
        {
            removeConfig();
        }

        void removeConfig()
        {
            std::remove(m_ConfigFile.c_str());
            // Saving the whole configuration also writes a default configuration copy
            std::remove((m_ConfigFile + ".default").c_str());
        }

        // Configuration as saved before 1200, 2400 and 4800 baud were added.
        void writeOldLayoutConfig(const std::string &onBaudRate)
        {
            std::ofstream out(m_ConfigFile);
            out << "<INDIDriver>\n";
            out << "<newSwitchVector device='" << DEVICE_NAME << "' name='CONNECTION_MODE'>\n";
            out << "  <oneSwitch name='CONNECTION_SERIAL'>On</oneSwitch>\n";
            out << "</newSwitchVector>\n";
            out << "<newTextVector device='" << DEVICE_NAME << "' name='DEVICE_PORT'>\n";
            out << "  <oneText name='PORT'>/dev/null</oneText>\n";
            out << "</newTextVector>\n";
            out << "<newSwitchVector device='" << DEVICE_NAME << "' name='DEVICE_BAUD_RATE'>\n";
            for (const char *rate : {"9600", "19200", "38400", "57600", "115200", "230400"})
                out << "  <oneSwitch name='" << rate << "'>" << (onBaudRate == rate ? "On" : "Off") << "</oneSwitch>\n";
            out << "</newSwitchVector>\n";
            out << "</INDIDriver>\n";
        }

        std::unique_ptr<SerialDevice> startDevice(Connection::Serial::BaudRate defaultBaudRate)
        {
            auto device = std::make_unique<SerialDevice>(defaultBaudRate);
            device->initProperties();
            device->ISGetProperties(nullptr);
            return device;
        }

        std::string savedBaudRate() const
        {
            char name[MAXINDINAME] = {0};
            if (IUGetConfigOnSwitchName(DEVICE_NAME, "DEVICE_BAUD_RATE", name, MAXINDINAME) != 0)
                return "";
            return name;
        }

        std::string m_ConfigFile;
};

TEST_F(SerialConfigTest, DefaultBaudRateWithoutConfig)
{
    auto device = startDevice(Connection::Serial::B_4800);
    EXPECT_EQ(device->serialConnection->baud(), 4800u);
}

TEST_F(SerialConfigTest, OldLayoutConfigLoadsBaudRateByName)
{
    // Index 4 in the old layout is 115200, but 19200 in the new one.
    writeOldLayoutConfig("115200");
    auto device = startDevice(Connection::Serial::B_9600);
    EXPECT_EQ(device->serialConnection->baud(), 115200u);
}

TEST_F(SerialConfigTest, OldLayoutConfigOverridesDriverDefault)
{
    writeOldLayoutConfig("57600");
    auto device = startDevice(Connection::Serial::B_115200);
    EXPECT_EQ(device->serialConnection->baud(), 57600u);
}

TEST_F(SerialConfigTest, SavingNewBaudRateOverOldLayoutConfig)
{
    writeOldLayoutConfig("57600");
    auto device = startDevice(Connection::Serial::B_9600);

    const char *names[] = {"4800"};
    ISState states[] = {ISS_ON};
    ASSERT_TRUE(device->ISNewSwitch(DEVICE_NAME, "DEVICE_BAUD_RATE", states, const_cast<char **>(names), 1));
    ASSERT_EQ(device->serialConnection->baud(), 4800u);

    // Single-property save, as done by the plugin after a successful handshake.
    ASSERT_TRUE(device->saveConfig(true, "DEVICE_BAUD_RATE"));
    EXPECT_EQ(savedBaudRate(), "4800");

    // Other saved properties must survive the rewrite.
    char port[MAXINDINAME] = {0};
    ASSERT_EQ(IUGetConfigText(DEVICE_NAME, "DEVICE_PORT", "PORT", port, MAXINDINAME), 0);
    EXPECT_STREQ(port, "/dev/null");

    // A restarted driver picks up the new baud rate.
    device.reset();
    auto restarted = startDevice(Connection::Serial::B_9600);
    EXPECT_EQ(restarted->serialConnection->baud(), 4800u);
}

TEST_F(SerialConfigTest, SavingOverCurrentLayoutConfig)
{
    auto device = startDevice(Connection::Serial::B_9600);
    ASSERT_TRUE(device->saveConfig(true));
    ASSERT_EQ(savedBaudRate(), "9600");

    const char *names[] = {"2400"};
    ISState states[] = {ISS_ON};
    ASSERT_TRUE(device->ISNewSwitch(DEVICE_NAME, "DEVICE_BAUD_RATE", states, const_cast<char **>(names), 1));
    ASSERT_TRUE(device->saveConfig(true, "DEVICE_BAUD_RATE"));
    EXPECT_EQ(savedBaudRate(), "2400");
}

#ifdef __linux__
// Lifecycle tests on a pty, Linux only: other platforms do not enforce TIOCEXCL
// on a pty the same way, and openpty() lives in different headers and libraries.
//
// A pty whose master stays open keeps the slave tty allocated. Exclusive mode
// set by tty_connect() then survives close() unless it is cleared first.
// A connection-mode change while connected is refused, so the serial fd stays
// with the driver. Disconnect() must not close a descriptor number it has
// already released.

const char *LIFECYCLE_DEVICE = "SerialLifecycleDevice";

class LifecycleDevice : public INDI::DefaultDevice
{
    public:
        LifecycleDevice()
        {
            setDeviceName(LIFECYCLE_DEVICE);
        }

        const char *getDefaultName() override
        {
            return LIFECYCLE_DEVICE;
        }

        bool initProperties() override
        {
            INDI::DefaultDevice::initProperties();
            serial = new Connection::Serial(this);
            registerConnection(serial);
            tcp = new Connection::TCP(this);
            registerConnection(tcp);
            return true;
        }

        using INDI::DefaultDevice::loadConfig;
        using INDI::DefaultDevice::getActiveConnection;

        Connection::Serial *serial {nullptr};
        Connection::TCP *tcp {nullptr};
};

class HeldPty
{
    public:
        HeldPty()
        {
            char name[128] = {0};
            if (openpty(&m_Master, &m_Slave, name, nullptr, nullptr) != 0)
            {
                m_Master = -1;
                m_Slave = -1;
                return;
            }
            m_Name = name;
        }

        ~HeldPty()
        {
            if (m_Slave >= 0)
                close(m_Slave);
            if (m_Master >= 0)
                close(m_Master);
        }

        HeldPty(const HeldPty &) = delete;
        HeldPty &operator=(const HeldPty &) = delete;

        bool ok() const
        {
            return m_Master >= 0 && !m_Name.empty();
        }

        const char *name() const
        {
            return m_Name.c_str();
        }

    private:
        int m_Master {-1};
        int m_Slave {-1};
        std::string m_Name;
};

class SerialLifecycleTest : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            m_ConfigFile = "/tmp/test_serial_lifecycle_" + std::to_string(getpid()) + "_config.xml";
            setenv("INDICONFIG", m_ConfigFile.c_str(), 1);
            removeConfig();

            std::ofstream out(m_ConfigFile);
            out << "<INDIDriver>\n";
            out << "<newSwitchVector device='" << LIFECYCLE_DEVICE << "' name='DEVICE_AUTO_SEARCH'>\n";
            out << "  <oneSwitch name='INDI_ENABLED'>Off</oneSwitch>\n";
            out << "  <oneSwitch name='INDI_DISABLED'>On</oneSwitch>\n";
            out << "</newSwitchVector>\n";
            out << "<newSwitchVector device='" << LIFECYCLE_DEVICE << "' name='CONNECTION_MODE'>\n";
            out << "  <oneSwitch name='CONNECTION_SERIAL'>On</oneSwitch>\n";
            out << "  <oneSwitch name='CONNECTION_TCP'>Off</oneSwitch>\n";
            out << "</newSwitchVector>\n";
            out << "</INDIDriver>\n";
        }

        void TearDown() override
        {
            removeConfig();
        }

        void removeConfig()
        {
            std::remove(m_ConfigFile.c_str());
            std::remove((m_ConfigFile + ".default").c_str());
        }

        std::unique_ptr<LifecycleDevice> start(const char *port)
        {
            auto device = std::make_unique<LifecycleDevice>();
            // ISGetProperties calls initProperties once. Calling it here as well
            // would register a second serial plugin and leave this pointer on the
            // one that does not connect.
            device->ISGetProperties(nullptr);

            char portText[128] = {0};
            snprintf(portText, sizeof(portText), "%s", port);
            char *texts[] = {portText};
            char *names[] = {const_cast<char *>("PORT")};
            // ISNewText returns false after applying a text with no update callback.
            device->ISNewText(LIFECYCLE_DEVICE, "DEVICE_PORT", texts, names, 1);
            EXPECT_STREQ(device->serial->port(), port);

            const char *searchNames[] = {"INDI_DISABLED"};
            ISState searchStates[] = {ISS_ON};
            EXPECT_TRUE(device->ISNewSwitch(LIFECYCLE_DEVICE, "DEVICE_AUTO_SEARCH", searchStates,
                                            const_cast<char **>(searchNames), 1));
            EXPECT_EQ(device->getSwitch("DEVICE_AUTO_SEARCH").findOnSwitchName(), "INDI_DISABLED");
            EXPECT_NE(device->tcp, nullptr);
            return device;
        }

        // Client connect / disconnect. ISNewSwitch returns true when the property is
        // accepted, including when the port open itself fails, so the result is the
        // connection state afterwards.
        bool connectDevice(LifecycleDevice &device)
        {
            const char *names[] = {"CONNECT"};
            ISState states[] = {ISS_ON};
            if (!device.ISNewSwitch(LIFECYCLE_DEVICE, "CONNECTION", states, const_cast<char **>(names), 1))
                return false;
            return device.isConnected();
        }

        bool disconnectDevice(LifecycleDevice &device)
        {
            const char *names[] = {"DISCONNECT"};
            ISState states[] = {ISS_ON};
            if (!device.ISNewSwitch(LIFECYCLE_DEVICE, "CONNECTION", states, const_cast<char **>(names), 1))
                return false;
            return !device.isConnected();
        }

        // Point the active mode at TCP while disconnected. This calls
        // Serial::Deactivated() and does not call Disconnect() itself. A connected
        // device refuses the change and leaves the serial port open.
        bool switchToTcp(LifecycleDevice &device)
        {
            const char *modeNames[] = {"CONNECTION_TCP"};
            ISState modeStates[] = {ISS_ON};
            EXPECT_TRUE(device.ISNewSwitch(LIFECYCLE_DEVICE, "CONNECTION_MODE", modeStates,
                                           const_cast<char **>(modeNames), 1));
            return device.getSwitch("CONNECTION_MODE").findOnSwitchName() == "CONNECTION_TCP";
        }

        std::string m_ConfigFile;
};

TEST_F(SerialLifecycleTest, ReopenAfterDisconnectWhileSlaveHeld)
{
    HeldPty pty;
    ASSERT_TRUE(pty.ok()) << strerror(errno);

    auto device = start(pty.name());
    ASSERT_STREQ(device->serial->port(), pty.name());
    ASSERT_EQ(device->getSwitch("DEVICE_AUTO_SEARCH").findOnSwitchName(), "INDI_DISABLED");
    ASSERT_TRUE(connectDevice(*device));
    ASSERT_GT(device->serial->getPortFD(), 0);

    ASSERT_TRUE(disconnectDevice(*device));
    EXPECT_EQ(device->serial->getPortFD(), -1);

    EXPECT_TRUE(connectDevice(*device)) << strerror(errno);
    EXPECT_GT(device->serial->getPortFD(), 0);
    disconnectDevice(*device);
}

TEST_F(SerialLifecycleTest, ModeChangeWhileConnectedIsRefused)
{
    HeldPty pty;
    ASSERT_TRUE(pty.ok()) << strerror(errno);

    auto device = start(pty.name());
    ASSERT_STREQ(device->serial->port(), pty.name());
    ASSERT_TRUE(connectDevice(*device));
    const int fd = device->serial->getPortFD();
    ASSERT_GT(fd, 0);
    ASSERT_NE(fcntl(fd, F_GETFD), -1);
    ASSERT_EQ(device->getActiveConnection(), device->serial);

    // A config load that re-sends the mode already in use must not drop the port.
    ASSERT_TRUE(device->loadConfig(true, "CONNECTION_MODE"));
    EXPECT_EQ(device->getSwitch("CONNECTION_MODE").findOnSwitchName(), "CONNECTION_SERIAL");
    EXPECT_EQ(device->getSwitch("CONNECTION_MODE").getState(), IPS_OK);
    EXPECT_TRUE(device->isConnected());
    EXPECT_EQ(device->serial->getPortFD(), fd);
    EXPECT_NE(fcntl(fd, F_GETFD), -1);
    EXPECT_EQ(device->getActiveConnection(), device->serial);

    const char *modeNames[] = {"CONNECTION_TCP"};
    ISState modeStates[] = {ISS_ON};
    EXPECT_TRUE(device->ISNewSwitch(LIFECYCLE_DEVICE, "CONNECTION_MODE", modeStates,
                                    const_cast<char **>(modeNames), 1));

    auto mode = device->getSwitch("CONNECTION_MODE");
    EXPECT_EQ(mode.findOnSwitchName(), "CONNECTION_SERIAL");
    EXPECT_EQ(mode.getState(), IPS_ALERT);
    EXPECT_TRUE(device->isConnected());
    EXPECT_EQ(device->getActiveConnection(), device->serial);
    EXPECT_EQ(device->serial->getPortFD(), fd);
    EXPECT_NE(fcntl(fd, F_GETFD), -1);

    ASSERT_TRUE(disconnectDevice(*device));
    EXPECT_EQ(device->serial->getPortFD(), -1);
    EXPECT_EQ(fcntl(fd, F_GETFD), -1);

    // Exclusive mode was cleared on disconnect, so the port reopens while the master is held.
    EXPECT_TRUE(connectDevice(*device)) << strerror(errno);
    EXPECT_GT(device->serial->getPortFD(), 0);
    disconnectDevice(*device);
}

TEST_F(SerialLifecycleTest, DisconnectThenDeactivateDoesNotCloseReusedFd)
{
    HeldPty pty;
    ASSERT_TRUE(pty.ok()) << strerror(errno);

    auto device = start(pty.name());
    ASSERT_STREQ(device->serial->port(), pty.name());
    ASSERT_TRUE(connectDevice(*device));
    const int fd = device->serial->getPortFD();
    ASSERT_GT(fd, 0);

    ASSERT_TRUE(disconnectDevice(*device));
    ASSERT_EQ(device->serial->getPortFD(), -1);
    ASSERT_EQ(fcntl(fd, F_GETFD), -1);

    // Occupy the descriptor number Disconnect() just released.
    const int saved = open("/dev/null", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(saved, 0);
    if (saved != fd)
    {
        ASSERT_EQ(dup2(saved, fd), fd);
        ASSERT_EQ(close(saved), 0);
    }

    ASSERT_TRUE(switchToTcp(*device));

    EXPECT_NE(fcntl(fd, F_GETFD), -1) << strerror(errno);
    EXPECT_EQ(close(fd), 0);
}
#endif // __linux__

}

int main(int argc, char **argv)
{
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
