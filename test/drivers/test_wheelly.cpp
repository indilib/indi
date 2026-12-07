/*
    Regression tests for the Wheelly filter wheel driver.

    The events the wheel sends unasked must not flood the client. The firmware reports a drift at rest, a lost
    magnet and a motor driver set up again; the driver turned every one into a log message. A firmware that sent
    the drift event 30-100 times a second, from a wheel resting on the alarm threshold, froze Ekos after some
    16,000 messages. Each kind now reaches the log at most once a minute.

    A verdict is said with the error it was judged on. The firmware judges a filter change on the mean of several
    readings and sends that error with the verdict; the driver said instead the error of the status line read
    afterwards, one reading a sensor step off, and near the good tolerance the message contradicted the verdict.

    The driver talks to a fake Wheelly on a pseudo terminal. Its replies and events are those of the Wheelly
    firmware, protocol 2, as the protocol header (wheelly_protocol.h) defines them, copied from the firmware
    itself compiled for a PC; the drift event is the one the real wheel sent, with its offset.

    SPDX-FileCopyrightText: 2026 Matteo Beretta
    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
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
#include <string>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "wheelly.h"

namespace
{

const char *DEVICE_NAME = "Mock Wheelly";

// Fake Wheelly answering the commands the driver sends while connecting and polling, and sending events unasked.
class FakeWheelly
{
    public:
        FakeWheelly()
        {
            char name[128] = {0};
            if (openpty(&m_Master, &m_Slave, name, nullptr, nullptr) != 0)
                return;
            makeRaw(m_Master);
            makeRaw(m_Slave);
            m_PortName = name;
            m_Thread = std::thread(&FakeWheelly::serve, this);
        }

        ~FakeWheelly()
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

        // An event, unasked, as the firmware sends it at any moment. Queued: it reaches the driver before the
        // reply to any command received after it.
        void sendEvent(const std::string &event)
        {
            queue(event + "\n");
        }

        // What the wheel answers to "status" from now on.
        void setStatus(const std::string &status)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Status = status;
        }

        // The commands received since the last call.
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

        void serve()
        {
            std::string buffer;
            while (!m_Stop)
            {
                flush();
                fd_set readSet;
                FD_ZERO(&readSet);
                FD_SET(m_Master, &readSet);
                struct timeval timeout = {0, 5000};
                if (select(m_Master + 1, &readSet, nullptr, nullptr, &timeout) <= 0)
                    continue;

                char chunk[256];
                ssize_t n = read(m_Master, chunk, sizeof(chunk));
                if (n <= 0)
                    continue;
                buffer.append(chunk, n);

                size_t end;
                while ((end = buffer.find('\n')) != std::string::npos)
                {
                    std::string command = buffer.substr(0, end);
                    buffer.erase(0, end + 1);
                    if (!command.empty() && command.back() == '\r')
                        command.pop_back();
                    if (!command.empty())
                        reply(command);
                }
            }
        }

        void reply(const std::string &command)
        {
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back(command);
                if (command == "status" && !m_Status.empty())
                {
                    queue(m_Status + "\n");
                    return;
                }
            }

            // Replies of the Wheelly firmware, protocol 2, to the commands without arguments the driver sends while
            // connecting and polling. Anything else (a command with arguments) is acknowledged with a bare "ok".
            static const std::map<std::string, std::string> replies =
            {
                {"version", "ok name=wheelly fw=0.1.2 proto=2 serial=0123456789AB slots=5"},
                {"status", "ok pos=1 angle=0.00 target=0.00 err=0.00 motion=idle retries=0 legs=0 boosts=0 outcome=none agc=128 mag=810 md=1 ml=1 mh=0 dir=+"},
                {"angles", "ok a1=0.00 a2=72.00 a3=144.00 a4=216.00 a5=288.00"},
                {"tolerance", "ok good=0.30 warn=0.80 retries=3"},
                {"motor", "ok ma=350 speed=300 accel=1200 ceiling=12146"},
                {"hold", "ok ma=0"},
                {"direction", "ok direction=shortest ceiling=12146"},
                {"settle", "ok ms=300 ceiling=12146"},
                {"led", "ok state=off enabled=yes mode=pulse"},
                {"names", "ok n1=Lum n2=Red n3=Green n4=Blue n5=Ha"},
                {"slots", "ok slots=5"},
            };
            auto it = replies.find(command);
            queue((it == replies.end() ? std::string("ok") : it->second) + "\n");
        }

        void queue(const std::string &text)
        {
            std::lock_guard<std::mutex> lock(m_OutMutex);
            m_Out += text;
        }

        // Writes whole lines of the queue while the driver's side has room for them. A pseudo terminal holds about
        // a kilobyte of input: written at once, a flood of events would block (blocking descriptor) or be dropped
        // when the driver is not reading (macOS discards input beyond that), and the test would depend on timing.
        void flush()
        {
            std::lock_guard<std::mutex> lock(m_OutMutex);
            while (!m_Out.empty())
            {
                int waiting = 0;
                if (ioctl(m_Slave, FIONREAD, &waiting) != 0 || waiting > MAX_WAITING)
                    return;
                size_t end = m_Out.find('\n');
                size_t length = end == std::string::npos ? m_Out.size() : end + 1;
                ssize_t n = write(m_Master, m_Out.data(), length);
                if (n <= 0)
                    return;
                m_Out.erase(0, n);
            }
        }

        static constexpr int MAX_WAITING = 256;

        int m_Master {-1};
        int m_Slave {-1};
        std::string m_PortName;
        std::thread m_Thread;
        std::atomic<bool> m_Stop {false};
        std::mutex m_Mutex;
        std::mutex m_OutMutex;
        std::string m_Out;
        std::vector<std::string> m_Commands;
        std::string m_Status;
};

class WheellyUnderTest : public Wheelly
{
    public:
        WheellyUnderTest()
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

            ISState connection[2] = {ISS_ON, ISS_OFF};
            char connect[] = "CONNECT", disconnect[] = "DISCONNECT";
            char *connectionNames[2] = {connect, disconnect};
            ISNewSwitch(getDeviceName(), "CONNECTION", connection, connectionNames, 2);
            return isConnected();
        }

        // A filter change, as a client asks for it.
        void selectSlot(int slot)
        {
            double value = slot;
            char element[] = "FILTER_SLOT_VALUE";
            char *names[1] = {element};
            ISNewNumber(getDeviceName(), "FILTER_SLOT", &value, names, 1);
        }

        // One poll, as the polling timer runs it: the events waiting on the port are read first.
        void poll()
        {
            TimerHit();
        }
};

// Captures what the driver publishes on stdout and returns the texts of its log messages.
class PublishedMessages
{
    public:
        PublishedMessages()
        {
            fflush(stdout);
            m_File = tmpfile();
            m_SavedStdout = dup(STDOUT_FILENO);
            dup2(fileno(m_File), STDOUT_FILENO);
        }

        ~PublishedMessages()
        {
            restore();
            if (m_File)
                fclose(m_File);
        }

        std::vector<std::string> messages()
        {
            restore();
            std::string text;
            rewind(m_File);
            char chunk[4096];
            size_t n;
            while ((n = fread(chunk, 1, sizeof(chunk), m_File)) > 0)
                text.append(chunk, n);

            std::vector<std::string> found;
            std::regex message("<message[^>]*message=['\"]([^'\"]*)['\"]");
            for (auto it = std::sregex_iterator(text.begin(), text.end(), message); it != std::sregex_iterator(); ++it)
                found.push_back((*it)[1]);
            return found;
        }

    private:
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

size_t countContaining(const std::vector<std::string> &messages, const std::string &text)
{
    size_t n = 0;
    for (const auto &m : messages)
        if (m.find(text) != std::string::npos)
            n++;
    return n;
}

const char *DRIFT_TEXT = "on its own while at rest";
const char *MAGNET_TEXT = "no longer detects the magnet";
const char *DRIVER_RESET_TEXT = "the 12 V dropped and came back";

}

// The event that froze Ekos: a wheel resting on the alarm threshold, its drift event sent at every sample. One
// warning reaches the client, and the driver goes on answering.
TEST(WheellyTest, floodOfDriftEventsIsLoggedOnce)
{
    FakeWheelly wheel;
    ASSERT_FALSE(wheel.portName().empty());
    WheellyUnderTest driver;
    ASSERT_TRUE(driver.connectTo(wheel.portName()));
    driver.poll();
    wheel.takeCommands();

    PublishedMessages published;
    for (int i = 0; i < 100; i++)
        wheel.sendEvent(i % 2 ? "! drift pos=0 err=-0.83" : "! drift pos=0 err=-0.92");
    driver.poll();
    driver.poll();
    std::vector<std::string> commands = wheel.takeCommands();
    std::vector<std::string> messages = published.messages();

    EXPECT_EQ(countContaining(messages, DRIFT_TEXT), 1U) << "Every drift event reached the client";
    EXPECT_TRUE(driver.isConnected());
    // Control: the polls went on, the events were read and not left to block the line.
    EXPECT_EQ(commands, (std::vector<std::string> {"status", "status"}));
}

// The limit is per kind: a flood of one kind does not hide the first event of another.
TEST(WheellyTest, eachKindOfEventIsLimitedOnItsOwn)
{
    FakeWheelly wheel;
    ASSERT_FALSE(wheel.portName().empty());
    WheellyUnderTest driver;
    ASSERT_TRUE(driver.connectTo(wheel.portName()));
    driver.poll();

    PublishedMessages published;
    for (int i = 0; i < 50; i++)
    {
        wheel.sendEvent("! drift pos=0 err=-0.83");
        wheel.sendEvent("! driver reason=reset");
    }
    wheel.sendEvent("! sensor md=0");
    driver.poll();
    std::vector<std::string> messages = published.messages();

    EXPECT_EQ(countContaining(messages, DRIFT_TEXT), 1U);
    EXPECT_EQ(countContaining(messages, DRIVER_RESET_TEXT), 1U) << "Every motor driver reset reached the client";
    EXPECT_EQ(countContaining(messages, MAGNET_TEXT), 1U) << "The lost magnet was hidden by the other events";
}

// Two filter changes as the reference wheel ended them, with a good tolerance of 0.30: the verdict's mean inside
// it while the next reading was outside, and the other way round. Each message must say the verdict's error.
TEST(WheellyTest, verdictIsSaidWithItsOwnError)
{
    FakeWheelly wheel;
    ASSERT_FALSE(wheel.portName().empty());
    WheellyUnderTest driver;
    ASSERT_TRUE(driver.connectTo(wheel.portName()));
    driver.poll();

    PublishedMessages published;
    driver.selectSlot(3);
    wheel.sendEvent("! arrived pos=3 err=0.27 retries=0");
    wheel.setStatus("ok pos=3 angle=144.34 target=144.00 err=0.34 motion=idle retries=0 legs=1 boosts=0 "
                    "outcome=arrived agc=128 mag=810 md=1 ml=1 mh=0 dir=+");
    driver.poll();

    driver.selectSlot(4);
    wheel.sendEvent("! warning pos=4 err=0.31 retries=0");
    wheel.setStatus("ok pos=4 angle=216.22 target=216.00 err=0.22 motion=idle retries=0 legs=1 boosts=0 "
                    "outcome=warning agc=128 mag=810 md=1 ml=1 mh=0 dir=+");
    driver.poll();
    std::vector<std::string> messages = published.messages();

    EXPECT_EQ(countContaining(messages, "Slot 3 reached, residual error 0.27 deg"), 1U)
            << "The arrival was said with the next reading's error";
    EXPECT_EQ(countContaining(messages, "Slot 4 reached but off by 0.31 deg"), 1U)
            << "The warning was said with the next reading's error";
    // Control: both changes ended, and nothing else was said about them.
    EXPECT_EQ(countContaining(messages, "0.34"), 0U);
    EXPECT_EQ(countContaining(messages, "0.22"), 0U);
}

int main(int argc, char **argv)
{
    // Never touch the user's real ~/.indi.
    char homeTemplate[] = "/tmp/test_wheelly_home_XXXXXX";
    const char *home = mkdtemp(homeTemplate);
    if (home)
        setenv("HOME", home, 1);
    // Never read or write the user's real driver configuration.
    const std::string configFile = "/tmp/test_wheelly_" + std::to_string(getpid()) + "_config.xml";
    setenv("INDICONFIG", configFile.c_str(), 1);
    // The driver looks for the /dev/serial/by-id/ link of its port: an empty folder, not the machine's devices.
    if (home)
        setenv("WHEELLY_SERIAL_BY_ID", home, 1);
    // Warnings must reach stdout: they are what the tests count.
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR | INDI::Logger::DBG_WARNING | INDI::Logger::DBG_SESSION,
                                          INDI::Logger::DBG_ERROR | INDI::Logger::DBG_WARNING | INDI::Logger::DBG_SESSION);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    std::remove(configFile.c_str());
    std::remove((configFile + ".default").c_str());
    if (home)
    {
        std::remove((std::string(home) + "/.indi").c_str());
        std::remove(home);
    }
    return rc;
}
