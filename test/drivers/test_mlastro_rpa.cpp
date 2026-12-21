/*
    Tests for the MLAstro RPA driver:
    - Jog (PAC_JOG_AZ / PAC_JOG_ALT): the driver switches the device to jog mode (JoRe:0), holds the move command
      (e.g. MAzR:1), repeats it while the switch is on, releases it (MAzR:0) when the switch goes off and then puts
      the device back into relative mode (JoRe:1) for the corrections. An abort or a limit ends the jog, and a
      relative move is refused while a jog runs.
    - Sync and Home are not saved in the configuration, and a sync or home found in a configuration saved by an
      older version is not sent to the device when the configuration loads: it would reset the position reference
      at every connect.
    - The device ignores its soft limits in jog mode (its "Soft Limit" error rejects the target of a relative
      move; a real RPA jogged to 15.7° with limits of +-9°), so the driver stops a jog that is about to cross one.
    - The device's only position command (SetH:1) makes the current position 0, 0: the driver offers it as Set Home
      and defines no PAC_SYNC.

    The driver talks to a fake RPA on a pseudo terminal that answers each line. The handshake reply and the
    telemetry are copied from a debug log of a real RPA (firmware 1.17.2; the telemetry line was truncated in the
    log after "AzSB:100"). The jog commands, the error replies and the 500 ms jog watchdog follow MLAstro's serial
    protocol document, as the jog was not seen on the device.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <map>
#include <mutex>
#if defined(__APPLE__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <util.h>
#elif defined(__FreeBSD__)
#include <libutil.h>
#else
#include <pty.h>
#endif
#include <regex>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "drivers/auxiliary/mlastro_rpa.h"

namespace
{

const char *DEVICE_NAME = "Mock MLAstro RPA";

// From a debug log of a real RPA, firmware 1.17.2.
const char *HANDSHAKE_REPLY = "ok,firmware 1.17.2,SN:EC:C9:FF:F0:C3:C0";
// The position "Mpos:+0.00000,-0.75000" is replaced by the fake's own.
const char *TELEMETRY = "<READY|Mpos:+0.00000,-0.75000|>Scal:1,WSta:0,WQu:0,WRs:-1000,APrd:1,SLvl:3,Home:1,JoRe:1,"
                        "ReDe:2,ReAM:15,ReAS:0,AzED:0,AzEM:0,AzES:0.00,AzDi:0,AlED:0,AlEM:0,AlES:0.00,AlDi:0,"
                        "AzPH:0.00000,AzL1:-9.0,AzL2:9.0,AzRD:0,AzIR:800,AzIH:200,AzSB:100";

class FakeRPA
{
    public:
        FakeRPA()
        {
            char name[128] = {0};
            if (openpty(&m_Master, &m_Slave, name, nullptr, nullptr) != 0)
                return;
            makeRaw(m_Master);
            makeRaw(m_Slave);
            m_PortName = name;
            m_Thread = std::thread(&FakeRPA::run, this);
        }

        ~FakeRPA()
        {
            m_Stop = true;
            if (m_Thread.joinable())
                m_Thread.join();
            if (m_Slave >= 0)
                close(m_Slave);
            if (m_Master >= 0)
                close(m_Master);
        }

        const std::string &portName() const
        {
            return m_PortName;
        }

        // Answer a command with this reply instead of "ok", e.g. "error: Soft Limit".
        void setReply(const std::string &command, const std::string &reply)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Replies[command] = reply;
        }

        // Position reported in the telemetry, in degrees.
        void setPosition(double az, double alt)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_AZ = az;
            m_ALT = alt;
        }

        // Home status in the telemetry ("Home:1" when a home reference is set).
        void setHomed(bool homed)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Homed = homed;
        }

        // Commands received since the last call, without the status queries ('?'). The driver waits for the reply
        // to each command, so every command it sent is already here.
        std::vector<std::string> takeCommands()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            std::vector<std::string> commands;
            commands.swap(m_Commands);
            return commands;
        }

    private:
        static void makeRaw(int fd)
        {
            struct termios tio;
            tcgetattr(fd, &tio);
            cfmakeraw(&tio);
            tcsetattr(fd, TCSANOW, &tio);
        }

        void run()
        {
            std::string line;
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
                for (ssize_t i = 0; i < n; i++)
                {
                    if (chunk[i] == '\n')
                    {
                        if (!line.empty() && line.back() == '\r')
                            line.pop_back();
                        answer(line);
                        line.clear();
                    }
                    else
                        line += chunk[i];
                }
            }
        }

        void answer(const std::string &command)
        {
            std::string reply = "ok";
            if (command == "[MLAstroRPA-TC]")
                reply = HANDSHAKE_REPLY;
            else if (command == "?")
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                char position[64];
                snprintf(position, sizeof(position), "Mpos:%+.5f,%+.5f", m_AZ, m_ALT);
                reply = std::regex_replace(TELEMETRY, std::regex("Mpos:[^|]*"), position);
                reply = std::regex_replace(reply, std::regex("Home:[01]"), m_Homed ? "Home:1" : "Home:0");
            }
            else
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back(command);
                auto it = m_Replies.find(command);
                if (it != m_Replies.end())
                    reply = it->second;
            }
            reply += "\r\n";
            if (write(m_Master, reply.data(), reply.size()) < 0)
                return;
        }

        int m_Master {-1};
        int m_Slave {-1};
        std::string m_PortName;
        std::thread m_Thread;
        std::atomic<bool> m_Stop {false};
        std::mutex m_Mutex;
        std::vector<std::string> m_Commands;
        std::map<std::string, std::string> m_Replies;
        double m_AZ {0}, m_ALT {-0.75};
        bool m_Homed {true};
};

class RPAUnderTest : public MLAstroRPA
{
    public:
        RPAUnderTest()
        {
            setDeviceName(DEVICE_NAME);
            // As at a client's first getProperties; this also runs initProperties().
            ISGetProperties(nullptr);
        }

        // Connect the way a client does it: port, then CONNECT. Auto search is switched off so a failed connection
        // doesn't scan the real serial ports of the machine running the test.
        bool connectTo(const std::string &port)
        {
            ISState autoSearch[2] = {ISS_OFF, ISS_ON};
            char enabled[] = "INDI_ENABLED", disabled[] = "INDI_DISABLED";
            char *autoSearchNames[2] = {enabled, disabled};
            ISNewSwitch(getDeviceName(), "DEVICE_AUTO_SEARCH", autoSearch, autoSearchNames, 2);

            std::string portText = port;
            char portName[] = "PORT";
            char *texts[1] = {&portText[0]};
            char *textNames[1] = {portName};
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, textNames, 1);

            return pressSwitch("CONNECTION", "CONNECT", "DISCONNECT") && isConnected();
        }

        // Turn one jog switch on ("JOG_LEFT", "JOG_RIGHT", "JOG_UP", "JOG_DOWN"), or with on == nullptr both off.
        bool requestJog(const char *property, const char *on, const char *first, const char *second)
        {
            std::string firstName = first, secondName = second;
            ISState states[2] = {on && firstName == on ? ISS_ON : ISS_OFF, on && secondName == on ? ISS_ON : ISS_OFF};
            char *names[2] = {&firstName[0], &secondName[0]};
            return ISNewSwitch(getDeviceName(), property, states, names, 2);
        }

        bool requestJogAZ(const char *on)
        {
            return requestJog("PAC_JOG_AZ", on, "JOG_LEFT", "JOG_RIGHT");
        }

        bool requestJogALT(const char *on)
        {
            return requestJog("PAC_JOG_ALT", on, "JOG_UP", "JOG_DOWN");
        }

        bool requestMove(double azDegrees, double altDegrees)
        {
            double values[2] = {azDegrees, altDegrees};
            char az[] = "MANUAL_AZ_STEP", alt[] = "MANUAL_ALT_STEP";
            char *names[2] = {az, alt};
            return ISNewNumber(getDeviceName(), "PAC_MANUAL_ADJUSTMENT", values, names, 2);
        }

        bool requestSync(double azDegrees, double altDegrees)
        {
            double values[2] = {azDegrees, altDegrees};
            char az[] = "SYNC_AZ", alt[] = "SYNC_ALT";
            char *names[2] = {az, alt};
            return ISNewNumber(getDeviceName(), "PAC_SYNC", values, names, 2);
        }

        bool requestSetHome()
        {
            return pressSwitch("PAC_HOME", "HOME_SET");
        }

        bool requestReturnHome()
        {
            return pressSwitch("PAC_HOME", "HOME_GO");
        }

        bool requestAbort()
        {
            return pressSwitch("PAC_ABORT_MOTION", "ABORT");
        }

        // Save and load the configuration, as a client's CONFIG_PROCESS does.
        bool save()
        {
            return saveConfig(true);
        }

        bool load()
        {
            return loadConfig(true);
        }

        // One poll, as the polling timer runs it.
        void poll()
        {
            TimerHit();
        }

        // One run of the jog timer, which needs the driver's event loop.
        void resend()
        {
            resendJog();
        }

    private:
        bool pressSwitch(const char *property, const char *on, const char *off = nullptr)
        {
            std::string onName = on, offName = off ? off : "";
            ISState states[2] = {ISS_ON, ISS_OFF};
            char *names[2] = {&onName[0], &offName[0]};
            return ISNewSwitch(getDeviceName(), property, states, names, off ? 2 : 1);
        }
};

// Captures what the driver publishes on stdout.
class Published
{
    public:
        Published()
        {
            fflush(stdout);
            m_File = tmpfile();
            m_SavedStdout = dup(STDOUT_FILENO);
            dup2(fileno(m_File), STDOUT_FILENO);
        }

        ~Published()
        {
            restore();
            if (m_File)
                fclose(m_File);
        }

        // States of the updates of a property, e.g. ("setSwitchVector", "PAC_JOG_AZ").
        std::vector<std::string> states(const std::string &vector, const std::string &property)
        {
            std::string text = read();
            std::vector<std::string> states;
            std::regex update("<" + vector + "[^>]*name=['\"]" + property + "['\"][^>]*state=['\"](\\w+)['\"]");
            for (auto it = std::sregex_iterator(text.begin(), text.end(), update); it != std::sregex_iterator(); ++it)
                states.push_back((*it)[1]);
            return states;
        }

        // Group (tab) a property is defined in, e.g. ("defSwitchVector", "PAC_JOG_AZ").
        std::string group(const std::string &vector, const std::string &property)
        {
            std::string text = read();
            std::smatch match;
            std::regex definition("<" + vector + "[^>]*name=['\"]" + property + "['\"][^>]*group=['\"]([^'\"]*)['\"]");
            return std::regex_search(text, match, definition) ? std::string(match[1]) : "";
        }

        // Properties in the order they were defined, with their groups.
        std::vector<std::pair<std::string, std::string>> definitions()
        {
            std::string text = read();
            std::vector<std::pair<std::string, std::string>> definitions;
            std::regex definition("<def\\w+Vector[^>]*name=['\"]([^'\"]*)['\"][^>]*group=['\"]([^'\"]*)['\"]");
            for (auto it = std::sregex_iterator(text.begin(), text.end(), definition); it != std::sregex_iterator(); ++it)
                definitions.emplace_back((*it)[1], (*it)[2]);
            return definitions;
        }

    private:
        std::string read()
        {
            restore();
            std::string text;
            rewind(m_File);
            char chunk[4096];
            size_t n;
            while ((n = fread(chunk, 1, sizeof(chunk), m_File)) > 0)
                text.append(chunk, n);
            return text;
        }

        void restore()
        {
            if (m_SavedStdout < 0)
                return;
            fflush(stdout);
            dup2(m_SavedStdout, STDOUT_FILENO);
            close(m_SavedStdout);
            m_SavedStdout = -1;
        }

        FILE *m_File {nullptr};
        int m_SavedStdout {-1};
};

std::string configFile()
{
    return getenv("INDICONFIG");
}

void removeConfig()
{
    std::remove(configFile().c_str());
    std::remove((configFile() + ".default").c_str());
}

std::string readConfig()
{
    std::ifstream file(configFile());
    std::stringstream text;
    text << file.rdbuf();
    return text.str();
}

using Commands = std::vector<std::string>;

}

// A jog switches to jog mode and holds the move command, repeats it while the switch stays on, and releases it when
// the switch goes off; then the device goes back to relative mode.
TEST(MLAstroRPATest, jogHoldsRepeatsAndReleasesTheMove)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    EXPECT_EQ(rpa.takeCommands(), (Commands {"JoRe:1"})) << "The handshake did not select relative mode";

    Published published;
    driver.requestJogAZ("JOG_RIGHT");
    Commands started = rpa.takeCommands();
    driver.resend();
    driver.resend();
    Commands repeated = rpa.takeCommands();
    driver.requestJogAZ(nullptr);
    Commands stopped = rpa.takeCommands();
    driver.resend();
    Commands afterStop = rpa.takeCommands();
    std::vector<std::string> jogStates = published.states("setSwitchVector", "PAC_JOG_AZ");

    EXPECT_EQ(started, (Commands {"JoRe:0", "MAzR:1"}));
    EXPECT_EQ(repeated, (Commands {"MAzR:1", "MAzR:1"}));
    EXPECT_EQ(stopped, (Commands {"MAzR:0", "JoRe:1"}));
    EXPECT_TRUE(afterStop.empty()) << "A stopped jog was resent";
    EXPECT_EQ(jogStates, (std::vector<std::string> {"Busy", "Idle"}));
}

// Reversing releases the held direction before the other one starts, and both axes can jog at once.
TEST(MLAstroRPATest, jogReversesAndRunsBothAxes)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    rpa.takeCommands();

    driver.requestJogALT("JOG_UP");
    driver.requestJogALT("JOG_DOWN");
    driver.requestJogAZ("JOG_LEFT");
    Commands started = rpa.takeCommands();
    driver.resend();
    Commands repeated = rpa.takeCommands();
    driver.requestJogALT(nullptr);
    Commands altStopped = rpa.takeCommands();
    driver.requestJogAZ(nullptr);
    Commands azStopped = rpa.takeCommands();

    EXPECT_EQ(started, (Commands {"JoRe:0", "MAlU:1", "MAlU:0", "MAlD:1", "MAzL:1"}));
    EXPECT_EQ(repeated, (Commands {"MAzL:1", "MAlD:1"}));
    EXPECT_EQ(altStopped, (Commands {"MAlD:0"})) << "Relative mode came back while azimuth still jogs";
    EXPECT_EQ(azStopped, (Commands {"MAzL:0", "JoRe:1"}));
}

// Abort stops the device, ends the jog (switch off, no more resends) and restores relative mode.
TEST(MLAstroRPATest, abortEndsTheJog)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    driver.requestJogALT("JOG_UP");
    rpa.takeCommands();

    Published published;
    driver.requestAbort();
    Commands aborted = rpa.takeCommands();
    driver.resend();
    Commands afterAbort = rpa.takeCommands();
    std::vector<std::string> jogStates = published.states("setSwitchVector", "PAC_JOG_ALT");

    EXPECT_EQ(aborted, (Commands {"STOP:1", "JoRe:1"}));
    EXPECT_TRUE(afterAbort.empty()) << "The jog was resent after the abort";
    ASSERT_FALSE(jogStates.empty()) << "The jog switch was not reset";
    EXPECT_EQ(jogStates.back(), "Idle");
}

// A limit reached during a jog (the device answers the repeated move with an error) ends that jog with an alert.
TEST(MLAstroRPATest, limitDuringJogEndsItWithAlert)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    driver.requestJogAZ("JOG_RIGHT");
    rpa.takeCommands();

    Published published;
    rpa.setReply("MAzR:1", "error: Soft Limit");
    driver.resend();
    Commands atLimit = rpa.takeCommands();
    driver.resend();
    Commands afterLimit = rpa.takeCommands();
    std::vector<std::string> jogStates = published.states("setSwitchVector", "PAC_JOG_AZ");

    EXPECT_EQ(atLimit, (Commands {"MAzR:1", "MAzR:0", "JoRe:1"}));
    EXPECT_TRUE(afterLimit.empty());
    ASSERT_FALSE(jogStates.empty());
    EXPECT_EQ(jogStates.back(), "Alert");
}

// A jog the device refuses at once ends with an alert and leaves the device in relative mode.
TEST(MLAstroRPATest, refusedJogLeavesRelativeMode)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    rpa.takeCommands();

    Published published;
    rpa.setReply("MAlD:1", "error: Soft Limit");
    driver.requestJogALT("JOG_DOWN");
    Commands commands = rpa.takeCommands();
    std::vector<std::string> jogStates = published.states("setSwitchVector", "PAC_JOG_ALT");

    EXPECT_EQ(commands, (Commands {"JoRe:0", "MAlD:1", "JoRe:1"}));
    ASSERT_FALSE(jogStates.empty());
    EXPECT_EQ(jogStates.back(), "Alert");
}

// In jog mode a move command starts a jog instead of a move by an angle: relative moves are refused while jogging,
// and a jog is refused while a relative move runs.
TEST(MLAstroRPATest, jogAndRelativeMovesExcludeEachOther)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    driver.requestJogAZ("JOG_RIGHT");
    rpa.takeCommands();

    Published whileJogging;
    driver.requestMove(1.0, 0);
    Commands moveCommands = rpa.takeCommands();
    std::vector<std::string> moveStates = whileJogging.states("setNumberVector", "PAC_MANUAL_ADJUSTMENT");

    driver.requestJogAZ(nullptr);
    driver.requestMove(1.0, 0);
    rpa.takeCommands();
    Published whileMoving;
    driver.requestJogALT("JOG_UP");
    Commands jogCommands = rpa.takeCommands();
    std::vector<std::string> jogStates = whileMoving.states("setSwitchVector", "PAC_JOG_ALT");

    EXPECT_TRUE(moveCommands.empty()) << "A relative move was sent during a jog: " << ::testing::PrintToString(moveCommands);
    ASSERT_FALSE(moveStates.empty());
    EXPECT_EQ(moveStates.back(), "Alert");
    EXPECT_TRUE(jogCommands.empty()) << "A jog was sent during a relative move: " << ::testing::PrintToString(jogCommands);
    ASSERT_FALSE(jogStates.empty());
    EXPECT_EQ(jogStates.back(), "Alert");
}

// The device does not stop a jog at its soft limits (AzL1/AzL2, here -9 and 9 degrees): the driver reads the position
// at each resend and stops the axis when, at its measured speed, it would cross a limit within half a second.
TEST(MLAstroRPATest, jogStopsBeforeSoftLimit)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    rpa.setPosition(0, 0);
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    driver.requestJogAZ("JOG_RIGHT");
    rpa.takeCommands();

    Published published;
    // At up to 4 degrees/s, far from the limit, the jog goes on.
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    rpa.setPosition(1, 0);
    driver.resend();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    rpa.setPosition(1.5, 0);
    driver.resend();
    Commands farFromLimit = rpa.takeCommands();
    // Near the limit: stop.
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    rpa.setPosition(8.8, 0);
    driver.resend();
    Commands nearLimit = rpa.takeCommands();
    std::vector<std::string> jogStates = published.states("setSwitchVector", "PAC_JOG_AZ");

    EXPECT_EQ(farFromLimit, (Commands {"MAzR:1", "MAzR:1"}));
    EXPECT_EQ(nearLimit, (Commands {"MAzR:0", "JoRe:1"})) << "The jog was not stopped before the soft limit";
    ASSERT_FALSE(jogStates.empty());
    EXPECT_EQ(jogStates.back(), "Alert");
}

// The device brakes over speed^2 / (2 * deceleration) after a release: a real RPA at 4.6 degrees/s, with AzDec 5000
// steps/s^2 and 3200 steps/degree, coasted 7 degrees. The jog stops early enough for that, here 6 degrees before the
// limit, where the speed alone would let it run on.
TEST(MLAstroRPATest, jogStopsEarlyEnoughToBrake)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    rpa.setPosition(0, 0);
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    driver.requestJogAZ("JOG_RIGHT");
    rpa.takeCommands();

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    rpa.setPosition(1, 0);
    driver.resend();
    Commands first = rpa.takeCommands();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    rpa.setPosition(3, 0);
    driver.resend();
    Commands second = rpa.takeCommands();

    EXPECT_EQ(first, (Commands {"MAzR:1"}));
    EXPECT_EQ(second, (Commands {"MAzR:0", "JoRe:1"})) << "The jog would coast past the soft limit";
}

// Beyond a soft limit, a jog back towards the allowed range goes on.
TEST(MLAstroRPATest, jogBackFromBeyondSoftLimitRuns)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    rpa.setPosition(15.7, 0);
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    driver.requestJogAZ("JOG_LEFT");
    rpa.takeCommands();

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    rpa.setPosition(14.7, 0);
    driver.resend();
    Commands commands = rpa.takeCommands();

    EXPECT_EQ(commands, (Commands {"MAzL:1"}));
}

// The PAC properties are split as in the telescope class: main controls in Main Control, moving the axes in Motion
// Control and the axis settings in Options.
TEST(MLAstroRPATest, propertiesAreGroupedByTab)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;

    Published published;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));

    EXPECT_EQ(published.group("defNumberVector", "PAC_POSITION"), "Main Control");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_ABORT_MOTION"), "Main Control");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_HOME"), "Main Control");
    EXPECT_EQ(published.group("defNumberVector", "PAC_MANUAL_ADJUSTMENT"), "Motion Control");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_JOG_AZ"), "Motion Control");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_JOG_ALT"), "Motion Control");
    EXPECT_EQ(published.group("defNumberVector", "PAC_SPEED"), "Motion Control");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_AZ_REVERSE"), "Options");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_ALT_REVERSE"), "Options");
    EXPECT_EQ(published.group("defSwitchVector", "PAC_BACKLASH_ENABLED"), "Options");
    EXPECT_EQ(published.group("defNumberVector", "PAC_BACKLASH_STEPS"), "Options");
}

// Clients order the tabs, and the properties in a tab, by when they first see them. The telescope class puts Motion
// Control right after Main Control and Options; the driver's status comes before the PAC controls on Main Control.
TEST(MLAstroRPATest, tabsComeInOrder)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;

    Published published;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    std::vector<std::pair<std::string, std::string>> definitions = published.definitions();

    std::vector<std::string> groups, mainControl;
    for (const auto &definition : definitions)
    {
        if (std::find(groups.begin(), groups.end(), definition.second) == groups.end())
            groups.push_back(definition.second);
        if (definition.second == "Main Control")
            mainControl.push_back(definition.first);
    }

    std::vector<std::string> expectedGroups {"Main Control", "Options", "Motion Control", "Correction",
            "Motor Config", "Network", "Info"};
    std::vector<std::string> expectedMainControl {"RPA_STATUS", "RPA_WIFI", "PAC_ABORT_MOTION", "PAC_POSITION", "PAC_HOME"};
    EXPECT_EQ(groups, expectedGroups);
    EXPECT_EQ(mainControl, expectedMainControl);
}

// The device's only position command, SetH:1, makes the current position 0, 0: it is Set Home, and the driver has
// no PAC_SYNC that would pretend to sync to any position.
TEST(MLAstroRPATest, setHomeInsteadOfSync)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;

    Published published;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    rpa.takeCommands();
    bool synced = driver.requestSync(0, 30);
    Commands afterSync = rpa.takeCommands();
    driver.requestSetHome();
    Commands afterSetHome = rpa.takeCommands();
    std::vector<std::string> syncDefined = published.states("defNumberVector", "PAC_SYNC");
    std::vector<std::string> homeDefined = published.states("defSwitchVector", "PAC_HOME");

    EXPECT_TRUE(syncDefined.empty()) << "PAC_SYNC is defined";
    EXPECT_FALSE(synced);
    EXPECT_TRUE(afterSync.empty()) << "A sync sent " << ::testing::PrintToString(afterSync);
    EXPECT_FALSE(homeDefined.empty()) << "PAC_HOME is not defined";
    EXPECT_EQ(afterSetHome, (Commands {"SetH:1"}));
}

// The home status comes from the device ("Home:" in the telemetry) and is shown by PAC_HOME, as in the telescope
// class, not by a light of its own: Return Home runs when the device has a home reference and is refused without one.
TEST(MLAstroRPATest, returnHomeFollowsTheDeviceHomeStatus)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    rpa.setHomed(false);
    RPAUnderTest driver;

    Published published;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    rpa.takeCommands();
    driver.requestReturnHome();
    Commands notHomed = rpa.takeCommands();
    std::vector<std::string> refused = published.states("setSwitchVector", "PAC_HOME");
    std::vector<std::string> homedLight = published.states("defLightVector", "RPA_HOMED");

    rpa.setHomed(true);
    driver.poll();
    Published afterSetHome;
    driver.requestReturnHome();
    Commands homed = rpa.takeCommands();
    std::vector<std::string> returning = afterSetHome.states("setSwitchVector", "PAC_HOME");

    EXPECT_TRUE(homedLight.empty()) << "RPA_HOMED is defined";
    EXPECT_TRUE(notHomed.empty()) << "Return Home without a home sent " << ::testing::PrintToString(notHomed);
    ASSERT_FALSE(refused.empty());
    EXPECT_EQ(refused.back(), "Alert");
    EXPECT_EQ(homed, (Commands {"RetH:1"}));
    ASSERT_FALSE(returning.empty());
    EXPECT_EQ(returning.back(), "Busy");
}

// Sync and Home are not written to the configuration.
TEST(MLAstroRPATest, syncAndHomeAreNotSaved)
{
    removeConfig();
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));

    driver.requestSetHome();
    ASSERT_TRUE(driver.save());
    std::string config = readConfig();
    removeConfig();

    EXPECT_NE(config.find("PAC_SPEED"), std::string::npos) << "No configuration was written";
    EXPECT_EQ(config.find("PAC_SYNC"), std::string::npos) << "Sync was saved";
    EXPECT_EQ(config.find("PAC_HOME"), std::string::npos) << "Home was saved";
    EXPECT_EQ(config.find("PAC_JOG"), std::string::npos) << "Jog was saved";
}

// A configuration saved by an older version holds the last sync and home; loading it sends neither to the device.
TEST(MLAstroRPATest, savedSyncAndHomeAreNotReplayed)
{
    FakeRPA rpa;
    ASSERT_FALSE(rpa.portName().empty());
    RPAUnderTest driver;
    ASSERT_TRUE(driver.connectTo(rpa.portName()));
    rpa.takeCommands();

    // Written after the connect, which saves the configuration with the new port.
    {
        std::ofstream file(configFile());
        file << "<INDIDriver>\n"
             << "<newNumberVector device='" << DEVICE_NAME << "' name='PAC_SYNC'>\n"
             << "  <oneNumber name='SYNC_AZ'>\n0\n  </oneNumber>\n"
             << "  <oneNumber name='SYNC_ALT'>\n30\n  </oneNumber>\n"
             << "</newNumberVector>\n"
             << "<newSwitchVector device='" << DEVICE_NAME << "' name='PAC_HOME'>\n"
             << "  <oneSwitch name='HOME_SET'>\nOn\n  </oneSwitch>\n"
             << "  <oneSwitch name='HOME_GO'>\nOff\n  </oneSwitch>\n"
             << "  <oneSwitch name='HOME_RESET'>\nOff\n  </oneSwitch>\n"
             << "</newSwitchVector>\n"
             << "</INDIDriver>\n";
    }
    bool loaded = driver.load();
    Commands commands = rpa.takeCommands();
    removeConfig();

    EXPECT_TRUE(loaded);
    EXPECT_TRUE(commands.empty()) << "Loading the configuration sent " << ::testing::PrintToString(commands);
}

int main(int argc, char **argv)
{
    // Never touch the user's real ~/.indi.
    char homeTemplate[] = "/tmp/test_mlastro_rpa_home_XXXXXX";
    const char *home = mkdtemp(homeTemplate);
    if (home)
        setenv("HOME", home, 1);
    // Never read or write the user's real driver configuration.
    const std::string config = "/tmp/test_mlastro_rpa_" + std::to_string(getpid()) + "_config.xml";
    setenv("INDICONFIG", config.c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    removeConfig();
    if (home)
    {
        std::remove((std::string(home) + "/.indi").c_str());
        std::remove(home);
    }
    return rc;
}
