/*
    The ATCS driver against a fake controller on a pseudo terminal.

    Connecting and loading a configuration must not move the mount, and a config
    load must not rewrite PEC or the slew/view rate when the controller already
    reports that value.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#if defined(__APPLE__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <util.h>
#elif defined(__FreeBSD__)
#include <libutil.h>
#else
#include <pty.h>
#endif
#include <string>
#include <sys/select.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "drivers/telescope/atcs_driver.h"

namespace
{

const char *DEVICE_NAME = "Mock ATCS";

struct AtclCommand
{
    std::string mnemonic;
    std::string param;
};

bool isMotion(const std::string &mnemonic)
{
    // GoTo, park (including mark-park), manual motion, and home.
    return mnemonic == "GTrn" || mnemonic == "CStr" || mnemonic == "CStd" || mnemonic == "GTop" || mnemonic == "AMpp" ||
           mnemonic == "KSpu" || mnemonic == "KSpd" || mnemonic == "KSpl" || mnemonic == "KSpr" || mnemonic == "AHsk" ||
           mnemonic == "AHds" || mnemonic == "AFhi" || mnemonic == "AFcn" || mnemonic == "AFlp" || mnemonic == "AFsp" ||
           mnemonic == "AFlz" || mnemonic == "ACrn";
}

std::string describe(const std::vector<AtclCommand> &commands)
{
    std::string text;
    for (const auto &command : commands)
    {
        text += " ";
        text += command.mnemonic;
        if (!command.param.empty())
        {
            text += "=";
            text += command.param;
        }
    }
    return text;
}

// Fake PrimeTCS-Ui. Reply shapes are taken from ATCL2_Client240605.xlsx, the
// PrimeTCS-Ui sheets named in atcl_commands.h, and from the session bytes in
// atcl_session.h. A getter answer is the data text ended by ';'. A setter answer
// is the single ack byte 0x8F. 0xB1 is enter. Firmware "4.00.103" and model
// "PrimeTCS-Ui" are the values that sheet reports for this controller.
// Getters used during connect and config load return data. Everything else is
// acknowledged.
class FakeATCS
{
    public:
        FakeATCS()
        {
            if (openpty(&m_Master, &m_Slave, nullptr, nullptr, nullptr) != 0)
                return;
            makeRaw(m_Master);
            makeRaw(m_Slave);
            m_Thread = std::thread(&FakeATCS::serve, this);
        }

        ~FakeATCS()
        {
            m_Stop = true;
            if (m_Thread.joinable())
                m_Thread.join();
            if (m_Slave >= 0)
                close(m_Slave);
            if (m_Master >= 0)
                close(m_Master);
        }

        std::string port() const
        {
            const char *name = (m_Slave >= 0) ? ttyname(m_Slave) : nullptr;
            return name != nullptr ? name : "";
        }

        void setPec(const std::string &enabled, const std::string &trained)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Pec = enabled;
            m_Trained = trained;
        }

        void setSlew(const std::string &slew, const std::string &viewIndex)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Slew = slew;
            m_View = viewIndex;
        }

        std::vector<AtclCommand> commands()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_Commands;
        }

        void clear()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Commands.clear();
        }

    private:
        static void makeRaw(int fd)
        {
            struct termios tio;
            tcgetattr(fd, &tio);
            cfmakeraw(&tio);
            tcsetattr(fd, TCSANOW, &tio);
        }

        void serve()
        {
            std::string received;
            while (!m_Stop)
            {
                fd_set readSet;
                FD_ZERO(&readSet);
                FD_SET(m_Master, &readSet);
                struct timeval timeout = {0, 20000};
                if (select(m_Master + 1, &readSet, nullptr, nullptr, &timeout) <= 0)
                    continue;

                char chunk[256];
                ssize_t n = read(m_Master, chunk, sizeof(chunk));
                if (n <= 0)
                    continue;
                received.append(chunk, n);

                while (true)
                {
                    const size_t bang = received.find('!');
                    const size_t semi = received.find(';');
                    if (bang == std::string::npos || semi == std::string::npos || bang > semi)
                    {
                        if (bang == std::string::npos && !received.empty() &&
                                static_cast<unsigned char>(received[0]) == 0xB1)
                        {
                            received.erase(0, 1);
                            const unsigned char ack = 0x8F;
                            if (write(m_Master, &ack, 1) < 0)
                                return;
                            continue;
                        }
                        if (bang == std::string::npos && received.size() > 64)
                            received.clear();
                        break;
                    }
                    const std::string body = received.substr(bang + 1, semi - bang - 1);
                    received.erase(0, semi + 1);
                    if (body.size() >= 4)
                        answer(body);
                }
            }
        }

        void answer(const std::string &body)
        {
            const std::string mnemonic = body.substr(0, 4);
            std::string param;
            char echo = 0;
            bool sequenced = false;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                sequenced = m_Sequenced;
            }
            if (sequenced && body.size() > 4 && std::isupper(static_cast<unsigned char>(body.back())))
            {
                echo = body.back();
                param = body.substr(4, body.size() - 5);
            }
            else if (body.size() > 4)
                param = body.substr(4);

            std::string data;
            bool isData = false;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back({mnemonic, param});
                if (mnemonic == "QEps")
                    m_Sequenced = true;
                else if (mnemonic == "MSpe")
                    m_Pec = param;
                else if (mnemonic == "KSsl")
                    m_Slew = "Yes";
                else if (mnemonic == "KCsl")
                    m_Slew = "No";
                else if (mnemonic == "KScv")
                    m_View = param;

                if (mnemonic == "QGps")
                    data = "No", isData = true;
                else if (mnemonic == "HGfv")
                    data = "4.00.103", isData = true;
                else if (mnemonic == "HGsm")
                    data = "PrimeTCS-Ui", isData = true;
                else if (mnemonic == "MGpe")
                    data = m_Pec, isData = true;
                else if (mnemonic == "MGpt")
                    data = m_Trained, isData = true;
                else if (mnemonic == "KGsl")
                    data = m_Slew, isData = true;
                else if (mnemonic == "KGcv")
                    data = m_View, isData = true;
                else if (mnemonic == "AGas")
                    data = "NotAligned", isData = true;
                else if (mnemonic == "RGtr")
                    data = "Drift", isData = true;
                else if (mnemonic == "AGak")
                    data = "No", isData = true;
                else if (mnemonic == "QGva")
                    data = "No", isData = true;
                else if (mnemonic == "QGct")
                    data = "Yes", isData = true;
                else if (mnemonic == "CGcf")
                    data = "Precise", isData = true;
                else if (mnemonic == "PGep")
                    data = "Now", isData = true;
            }

            if (isData)
            {
                std::string reply = data;
                if (echo != 0)
                    reply.push_back(echo);
                reply.push_back(';');
                if (write(m_Master, reply.data(), reply.size()) < 0)
                    return;
            }
            else
            {
                const unsigned char ack = 0x8F;
                if (write(m_Master, &ack, 1) < 0)
                    return;
            }
        }

        int m_Master {-1};
        int m_Slave {-1};
        std::thread m_Thread;
        std::atomic<bool> m_Stop {false};
        std::mutex m_Mutex;
        bool m_Sequenced {false};
        std::string m_Pec {"No"};
        std::string m_Trained {"No"};
        std::string m_Slew {"No"};
        std::string m_View {"3"};
        std::vector<AtclCommand> m_Commands;
};

class ATCSUnderTest : public ATCS
{
    public:
        ATCSUnderTest()
        {
            setDeviceName(DEVICE_NAME);
            ISGetProperties(nullptr);
        }

        bool connectTo(const std::string &port)
        {
            std::vector<char> portText(port.begin(), port.end());
            portText.push_back('\0');
            char portName[] = "PORT";
            char *texts[1] = {portText.data()};
            char *textNames[1] = {portName};
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, textNames, 1);

            ISState searchStates[2] = {ISS_OFF, ISS_ON};
            char enabled[] = "INDI_ENABLED";
            char disabled[] = "INDI_DISABLED";
            char *searchNames[2] = {enabled, disabled};
            ISNewSwitch(getDeviceName(), "DEVICE_AUTO_SEARCH", searchStates, searchNames, 2);

            ISState connectState[1] = {ISS_ON};
            char connect[] = "CONNECT";
            char *connectNames[1] = {connect};
            ISNewSwitch(getDeviceName(), "CONNECTION", connectState, connectNames, 1);
            return isConnected();
        }

        void loadConfiguration()
        {
            ISState states[1] = {ISS_ON};
            char load[] = "CONFIG_LOAD";
            char *names[1] = {load};
            ISNewSwitch(getDeviceName(), "CONFIG_PROCESS", states, names, 1);
        }

        int publishedSlewIndex() const
        {
            return SlewRateSP.findOnSwitchIndex();
        }

        bool publishedPecOn() const
        {
            return PECStateSP[PEC_ON].getState() == ISS_ON;
        }
};

std::string configFile()
{
    return "/tmp/test_atcs_driver_" + std::to_string(getpid()) + "_config.xml";
}

void writeSwitch(std::ostream &out, const char *name, const char *on, const std::vector<const char *> &elements)
{
    out << "<newSwitchVector device='" << DEVICE_NAME << "' name='" << name << "'>\n";
    for (const char *element : elements)
        out << "  <oneSwitch name='" << element << "'>" << (std::strcmp(element, on) == 0 ? "On" : "Off")
            << "</oneSwitch>\n";
    out << "</newSwitchVector>\n";
}

// A saved configuration like the one the driver writes itself.
void writeConfiguration(const std::string &port, bool pecOn, const char *slewOn)
{
    std::ofstream config(configFile());
    config << "<INDIDriver>\n";
    config << "<newTextVector device='" << DEVICE_NAME << "' name='DEVICE_PORT'>\n";
    config << "  <oneText name='PORT'>" << port << "</oneText>\n";
    config << "</newTextVector>\n";
    writeSwitch(config, "CONNECTION_MODE", "CONNECTION_SERIAL", {"CONNECTION_SERIAL", "CONNECTION_TCP"});
    writeSwitch(config, "DEVICE_BAUD_RATE", "115200",
    {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200", "230400"});
    writeSwitch(config, "DEVICE_AUTO_SEARCH", "INDI_DISABLED", {"INDI_ENABLED", "INDI_DISABLED"});
    writeSwitch(config, "PEC", pecOn ? "PEC ON" : "PEC OFF", {"PEC OFF", "PEC ON"});
    writeSwitch(config, "TELESCOPE_SLEW_RATE", slewOn, {"1x", "2x", "3x", "4x", "5x"});
    config << "</INDIDriver>\n";
}

std::vector<AtclCommand> matching(const std::vector<AtclCommand> &commands, const std::vector<std::string> &mnemonics)
{
    std::vector<AtclCommand> found;
    for (const auto &command : commands)
    {
        for (const auto &mnemonic : mnemonics)
        {
            if (command.mnemonic == mnemonic)
                found.push_back(command);
        }
    }
    return found;
}

std::vector<AtclCommand> motionCommands(const std::vector<AtclCommand> &commands)
{
    std::vector<AtclCommand> found;
    for (const auto &command : commands)
    {
        if (isMotion(command.mnemonic))
            found.push_back(command);
    }
    return found;
}

} // namespace

// The saved PEC playback and view rate are what the controller already reports.
TEST(ATCSDriverTest, connectAndConfigLoadDoNotMoveOrRewrite)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    mount.setPec("No", "No");
    mount.setSlew("No", "3");
    writeConfiguration(mount.port(), false, "3x");

    ATCSUnderTest driver;
    const bool connected = driver.connectTo(mount.port());
    const std::vector<AtclCommand> duringConnect = mount.commands();
    mount.clear();
    driver.loadConfiguration();
    const std::vector<AtclCommand> duringLoad = mount.commands();

    ASSERT_TRUE(connected);
    std::vector<AtclCommand> duringSession = duringConnect;
    duringSession.insert(duringSession.end(), duringLoad.begin(), duringLoad.end());
    const std::vector<AtclCommand> motion = motionCommands(duringSession);
    EXPECT_TRUE(motion.empty()) << "Motion command(s) during connect/config load:" << describe(motion);

    const std::vector<AtclCommand> reads = matching(duringLoad, {"MGpe", "KGsl", "KGcv"});
    EXPECT_GE(reads.size(), 3u) << "Config load did not read PEC and the slew/view rate:" << describe(duringLoad);

    const std::vector<AtclCommand> writes = matching(duringLoad, {"MSpe", "KSsl", "KCsl", "KScv"});
    EXPECT_TRUE(writes.empty()) << "Unchanged PEC or slew/view rate was rewritten:" << describe(writes);

    EXPECT_FALSE(driver.publishedPecOn());
    EXPECT_EQ(driver.publishedSlewIndex(), 2);
}

// A different saved value is still written. The skip is a compare, not "never write".
TEST(ATCSDriverTest, configLoadWritesPecAndSlewWhenTheyDiffer)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    mount.setPec("No", "Yes");
    mount.setSlew("No", "3");
    writeConfiguration(mount.port(), true, "1x");

    ATCSUnderTest driver;
    const bool connected = driver.connectTo(mount.port());
    mount.clear();
    driver.loadConfiguration();
    const std::vector<AtclCommand> duringLoad = mount.commands();

    ASSERT_TRUE(connected);
    const std::vector<AtclCommand> motion = motionCommands(duringLoad);
    EXPECT_TRUE(motion.empty()) << "Motion command(s) during config load:" << describe(motion);

    const std::vector<AtclCommand> pec = matching(duringLoad, {"MSpe"});
    ASSERT_EQ(pec.size(), 1u) << describe(duringLoad);
    EXPECT_EQ(pec[0].param, "Yes");

    const std::vector<AtclCommand> clearSlew = matching(duringLoad, {"KCsl"});
    const std::vector<AtclCommand> view = matching(duringLoad, {"KScv"});
    EXPECT_EQ(clearSlew.size(), 1u) << describe(duringLoad);
    ASSERT_EQ(view.size(), 1u) << describe(duringLoad);
    EXPECT_EQ(view[0].param, "1");

    EXPECT_TRUE(driver.publishedPecOn());
    EXPECT_EQ(driver.publishedSlewIndex(), 0);
}

int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi driver configuration.
    setenv("INDICONFIG", configFile().c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    std::remove(configFile().c_str());
    std::remove((configFile() + ".default").c_str());
    return rc;
}
