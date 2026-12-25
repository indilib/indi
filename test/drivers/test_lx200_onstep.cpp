/*
    Regression tests for the LX200 OnStep driver: every goto must be answered with an EQUATORIAL_EOD_COORD
    update, also a goto that OnStep completes before the next status poll without changing the reported
    position (e.g. a goto to the position the mount is already at). Clients mark the property busy when they
    send a goto and wait for the driver's answer, so a goto without an answer leaves them waiting forever.

    The driver talks to a fake OnStep controller on a pseudo terminal. Its replies are copied from a log
    of a real OnStep 4.24 controller.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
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
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "drivers/telescope/lx200_OnStep.h"

namespace
{

// OnStep :GU# status strings. 'N' = not slewing, 'n' = not tracking, 'p' = not parked.
const char *STATUS_TRACKING = "Npa/ET160";
const char *STATUS_SLEWING  = "pa/ET160";

// Fake OnStep controller answering the commands the driver sends during a goto and a status poll.
class FakeOnStep
{
    public:
        FakeOnStep()
        {
            if (openpty(&m_Master, &m_Slave, nullptr, nullptr, nullptr) != 0)
                return;
            makeRaw(m_Master);
            makeRaw(m_Slave);
            m_Thread = std::thread(&FakeOnStep::serve, this);
        }

        ~FakeOnStep()
        {
            m_Stop = true;
            if (m_Thread.joinable())
                m_Thread.join();
            if (m_Slave >= 0)
                close(m_Slave);
            if (m_Master >= 0)
                close(m_Master);
        }

        int driverFD() const
        {
            return m_Slave;
        }

        void setStatus(const std::string &status, const std::string &ra, const std::string &dec)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Status = status;
            m_RA     = ra;
            m_DEC    = dec;
        }

        int gotos()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_Gotos;
        }

        int homeRequests()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_HomeRequests;
        }

        // Waits (at most 1 s) until n home requests have arrived. The driver sends :hC# without waiting for a reply
        // and flushes the line before its next command; on a pseudo terminal that flush can drop :hC# before this
        // fake has read it, while on a real mount the next poll comes long after the bytes went out.
        bool waitForHomeRequests(int n)
        {
            for (int i = 0; i < 200; i++)
            {
                if (homeRequests() >= n)
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return false;
        }

        // The rate commands (:R0# to :R9#) received, in order.
        std::vector<std::string> rateCommands()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_RateCommands;
        }

        // Leave the next n :GU# requests unanswered, as a real controller sometimes does right after :MS#.
        void dropStatusReplies(int n)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_DropStatusReplies = n;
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
                buffer.append(chunk, n);

                size_t end;
                while ((end = buffer.find('#')) != std::string::npos)
                {
                    // Commands start at the first ':' (RA/DEC arguments contain ':' too)
                    size_t start = buffer.find(':');
                    std::string command = (start != std::string::npos && start < end) ? buffer.substr(start, end - start + 1) : "";
                    buffer.erase(0, end + 1);
                    if (!command.empty())
                        reply(command);
                }
            }
        }

        void reply(const std::string &command)
        {
            std::string answer;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                if (command == ":GU#" && m_DropStatusReplies > 0)
                    m_DropStatusReplies--;
                else if (command == ":GU#")
                    answer = m_Status + "#";
                else if (command == ":GR#")
                    answer = m_RA + "#";
                else if (command == ":GD#")
                    answer = m_DEC + "#";
                else if (command.rfind(":Sr", 0) == 0 || command.rfind(":Sd", 0) == 0)
                    answer = "1";
                else if (command == ":MS#")
                {
                    // Goto accepted
                    answer = "0";
                    m_Gotos++;
                }
                else if (command == ":Q#")
                    answer = "";
                else if (std::regex_match(command, std::regex(":R[0-9]#")))
                {
                    // Set the move rate: OnStep sends no reply
                    m_RateCommands.push_back(command);
                }
                else if (command == ":hC#")
                {
                    // Move to home: OnStep sends no reply
                    m_HomeRequests++;
                }
                else if (command == ":GX90#")
                    answer = "0.50#";
                else if (command == ":GX96#")
                    answer = "E#";
                else if (command == ":Go#")
                    answer = "80*#";
                else if (command == ":Gh#")
                    answer = "+5*#";
                else if (command == ":A?#")
                    answer = "900#";
                else
                    answer = "0#";
            }
            if (!answer.empty() && write(m_Master, answer.data(), answer.size()) < 0)
                return;
        }

        int m_Master {-1};
        int m_Slave {-1};
        std::thread m_Thread;
        std::atomic<bool> m_Stop {false};
        std::mutex m_Mutex;
        std::string m_Status {STATUS_TRACKING};
        std::string m_RA {"17:57:13"};
        std::string m_DEC {"+51*29:19"};
        int m_Gotos {0};
        int m_HomeRequests {0};
        std::vector<std::string> m_RateCommands;
        int m_DropStatusReplies {0};
};

class OnStepUnderTest : public LX200_OnStep
{
    public:
        explicit OnStepUnderTest(int fd)
        {
            setDeviceName("Mock OnStep");
            initProperties();
            PortFD = fd;
        }

        bool poll()
        {
            return ReadScopeStatus();
        }

        // Send a goto the way a client does it.
        bool requestGoto(double ra, double dec)
        {
            double values[2] = {ra, dec};
            char ra_name[] = "RA", dec_name[] = "DEC";
            char *names[2] = {ra_name, dec_name};
            return ISNewNumber(getDeviceName(), "EQUATORIAL_EOD_COORD", values, names, 2);
        }

        // Send a park request the way a client does it.
        bool requestPark()
        {
            ISState states[2] = {ISS_ON, ISS_OFF};
            char park_name[] = "PARK", unpark_name[] = "UNPARK";
            char *names[2] = {park_name, unpark_name};
            return ISNewSwitch(getDeviceName(), "TELESCOPE_PARK", states, names, 2);
        }

        bool parked()
        {
            return isParked();
        }

        void setParkTimeoutSeconds(int seconds)
        {
            m_ParkTimeoutSeconds = seconds;
        }

        // Send "Go Home" the way a client does it.
        bool requestHome()
        {
            ISState states[1] = {ISS_ON};
            char go_name[] = "GO";
            char *names[1] = {go_name};
            return ISNewSwitch(getDeviceName(), "TELESCOPE_HOME", states, names, 1);
        }

        // Press Abort the way a client does it.
        bool requestAbort()
        {
            ISState states[1] = {ISS_ON};
            char abort_name[] = "ABORT";
            char *names[1] = {abort_name};
            return ISNewSwitch(getDeviceName(), "TELESCOPE_ABORT_MOTION", states, names, 1);
        }

        // Choose a slew rate (element "0" to "9") the way a client does it.
        bool requestSlewRate(const std::string &rate)
        {
            ISState states[1] = {ISS_ON};
            std::vector<char> rateName(rate.begin(), rate.end());
            rateName.push_back('\0');
            char *names[1] = {rateName.data()};
            return ISNewSwitch(getDeviceName(), "TELESCOPE_SLEW_RATE", states, names, 1);
        }

        int slewRateIndex()
        {
            return SlewRateSP.findOnSwitchIndex();
        }

        void setHomeTimeoutSeconds(int seconds)
        {
            m_HomeTimeoutSeconds = seconds;
        }
};

// Captures what the driver publishes on stdout and returns the states of the EQUATORIAL_EOD_COORD updates.
class PublishedStates
{
    public:
        PublishedStates()
        {
            fflush(stdout);
            m_File = tmpfile();
            m_SavedStdout = dup(STDOUT_FILENO);
            dup2(fileno(m_File), STDOUT_FILENO);
        }

        ~PublishedStates()
        {
            restore();
            if (m_File)
                fclose(m_File);
        }

        std::vector<std::string> eqStates()
        {
            return states("setNumberVector", "EQUATORIAL_EOD_COORD");
        }

        std::vector<std::string> parkStates()
        {
            return states("setSwitchVector", "TELESCOPE_PARK");
        }

        std::vector<std::string> homeStates()
        {
            return states("setSwitchVector", "TELESCOPE_HOME");
        }

    private:
        std::vector<std::string> states(const std::string &vector, const std::string &property)
        {
            restore();
            std::string text;
            rewind(m_File);
            char chunk[4096];
            size_t n;
            while ((n = fread(chunk, 1, sizeof(chunk), m_File)) > 0)
                text.append(chunk, n);

            std::vector<std::string> states;
            std::regex update("<" + vector + "[^>]*name=['\"]" + property + "['\"][^>]*state=['\"](\\w+)['\"]");
            for (auto it = std::sregex_iterator(text.begin(), text.end(), update); it != std::sregex_iterator(); ++it)
                states.push_back((*it)[1]);
            return states;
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

const double ELTANIN_RA  = 17.0 + 57.0 / 60 + 13.0 / 3600;
const double ELTANIN_DEC = 51.0 + 29.0 / 60 + 19.0 / 3600;

}

// The mount already sits on the target and keeps tracking: OnStep never reports a slew and the position doesn't
// change. The driver must still answer the goto, first busy, then the tracking state after the next poll.
TEST(LX200OnStepTest, gotoToCurrentPositionIsAnswered)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestGoto(ELTANIN_RA, ELTANIN_DEC));
    ASSERT_TRUE(driver.poll());
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = published.eqStates();

    EXPECT_EQ(mount.gotos(), 1);
    ASSERT_FALSE(states.empty()) << "The goto was never answered";
    EXPECT_EQ(states.front(), "Busy");
    EXPECT_EQ(states.back(), "Ok");
}

// Same, with the reported position 1" off the target before and after the goto (OnStep doesn't move for it).
TEST(LX200OnStepTest, gotoWithoutPositionChangeIsAnswered)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_TRACKING, "17:57:13", "+51*29:18");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestGoto(ELTANIN_RA, ELTANIN_DEC));
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = published.eqStates();

    ASSERT_FALSE(states.empty()) << "The goto was never answered";
    EXPECT_EQ(states.front(), "Busy");
    EXPECT_EQ(states.back(), "Ok");
}

// A real slew: busy while OnStep reports slewing, tracking only once it reports the slew done.
TEST(LX200OnStepTest, realSlewStaysBusyUntilOnStepReportsTracking)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_TRACKING, "17:31:01", "+52*17:02");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestGoto(ELTANIN_RA, ELTANIN_DEC));
    mount.setStatus(STATUS_SLEWING, "17:44:07", "+51*53:10");
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_SLEWING, "17:57:10", "+51*29:40");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> whileSlewing = published.eqStates();

    ASSERT_FALSE(whileSlewing.empty());
    for (const auto &state : whileSlewing)
        EXPECT_EQ(state, "Busy");

    PublishedStates afterSlew;
    mount.setStatus(STATUS_TRACKING, "17:57:13", "+51*29:19");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = afterSlew.eqStates();

    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.back(), "Ok");
}

// The controller doesn't answer the first status poll after the goto (seen on a WD-20EP 50 ms after :MS#). The
// driver must skip that poll instead of failing it: a failed poll puts EQUATORIAL_EOD_COORD into Alert, clients
// then abort and resend the goto, which OnStep refuses with "Goto in progress".
TEST(LX200OnStepTest, missedStatusReplyDuringGotoIsNotAnError)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_TRACKING, "17:31:01", "+52*17:02");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestGoto(ELTANIN_RA, ELTANIN_DEC));
    mount.setStatus(STATUS_SLEWING, "17:44:07", "+51*53:10");
    mount.dropStatusReplies(1);
    EXPECT_TRUE(driver.poll()) << "A missed :GU# reply failed the status poll";
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_TRACKING, "17:57:13", "+51*29:19");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = published.eqStates();

    ASSERT_FALSE(states.empty());
    for (const auto &state : states)
        EXPECT_NE(state, "Alert");
    EXPECT_EQ(states.front(), "Busy");
    EXPECT_EQ(states.back(), "Ok");
    EXPECT_EQ(mount.gotos(), 1);
}

// OnStep :GU# while parking ('I' = park in progress), parked ('P') and after a failed park ('F').
const char *STATUS_IDLE         = "nNpa/ET160";
const char *STATUS_PARKING      = "nIa/ET160";
const char *STATUS_PARKED       = "nNPa/ET160";
const char *STATUS_PARK_FAILED  = "nNFa/ET160";

// The park must stay busy until OnStep reports the mount parked. A client that waits for the park (e.g. a scheduler
// before it disconnects) must not see it done while the mount still moves, also not on an early poll that doesn't
// show the park yet.
TEST(LX200OnStepTest, parkStaysBusyUntilOnStepReportsParked)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestPark());
    mount.setStatus(STATUS_IDLE, "02:34:50", "+61*34:42");
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_PARKING, "03:10:12", "+75*02:44");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> whileParking = published.parkStates();
    bool parkedEarly = driver.parked();

    ASSERT_FALSE(whileParking.empty());
    for (const auto &state : whileParking)
        EXPECT_EQ(state, "Busy") << "The park was reported done before OnStep reported the mount parked";
    EXPECT_FALSE(parkedEarly);

    PublishedStates afterPark;
    mount.setStatus(STATUS_PARKED, "06:01:00", "+89*59:59");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = afterPark.parkStates();

    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.back(), "Ok");
    EXPECT_TRUE(driver.parked());
}

// A park that OnStep reports as failed ends with an error, not as parked.
TEST(LX200OnStepTest, failedParkIsReported)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestPark());
    mount.setStatus(STATUS_PARKING, "03:10:12", "+75*02:44");
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_PARK_FAILED, "04:00:00", "+80*00:00");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = published.parkStates();

    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.back(), "Alert");
    EXPECT_FALSE(driver.parked());
}

// A controller that never reports the mount parked (no 'P') nor a failed park ('F') must not leave the park running
// forever: after the park timeout it ends with an error.
TEST(LX200OnStepTest, parkWithoutParkedStatusTimesOut)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    OnStepUnderTest driver(mount.driverFD());
    driver.setParkTimeoutSeconds(1);

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestPark());
    mount.setStatus(STATUS_PARKING, "03:10:12", "+75*02:44");
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_IDLE, "06:01:00", "+89*59:59");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> beforeTimeout = published.parkStates();

    PublishedStates afterTimeout;
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = afterTimeout.parkStates();

    ASSERT_FALSE(beforeTimeout.empty());
    for (const auto &state : beforeTimeout)
        EXPECT_EQ(state, "Busy") << "The park ended before the timeout";
    ASSERT_FALSE(states.empty()) << "The park was never ended";
    EXPECT_EQ(states.back(), "Alert");
    EXPECT_FALSE(driver.parked());
}

// A lost connection must still be reported: a single missed :GU# answer is skipped, but after
// MAX_MISSED_STATUS_REPLIES in a row the poll fails (the base class then sets EQUATORIAL_EOD_COORD to Alert), and
// the first answer afterwards ends the error.
TEST(LX200OnStepTest, lostConnectionFailsPollAfterThreeMissedReplies)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    mount.dropStatusReplies(5);
    std::vector<bool> results;
    for (int i = 0; i < 5; i++)
        results.push_back(driver.poll());
    EXPECT_EQ(results, (std::vector<bool> {true, true, false, false, false}));

    // The connection is back: polls succeed again, and a single missed answer is skipped again
    EXPECT_TRUE(driver.poll());
    mount.dropStatusReplies(1);
    EXPECT_TRUE(driver.poll());
    EXPECT_TRUE(driver.poll());
}

// OnStep :GU# of a mount that is idle with no error ('0') and with the meridian limit error ('7' = ERR_MERIDIAN).
// Both seen on a WD-20EP: a goto with tracking off ends "nN...0", a goto that OnStep stopped at its meridian limit
// ends "nN...7", and OnStep then keeps the error and accepts gotos without moving.
const char *STATUS_MERIDIAN_LIMIT = "nNpa/ET167";

// A goto that OnStep stops at a limit must be reported as failed (Alert), not as an idle mount: a client waiting
// for the goto to end (e.g. Ekos Align waiting for tracking) would otherwise wait forever.
TEST(LX200OnStepTest, gotoStoppedAtLimitIsReported)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_TRACKING, "03:48:37", "+24*14:05");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());
    ASSERT_TRUE(driver.requestGoto(3.0 + 48.0 / 60 + 37.0 / 3600, 24.0 + 14.0 / 60 + 5.0 / 3600));
    mount.setStatus(STATUS_SLEWING, "04:20:00", "+40*00:00");
    ASSERT_TRUE(driver.poll());

    PublishedStates atStop;
    mount.setStatus(STATUS_MERIDIAN_LIMIT, "03:49:10", "+24*29:00");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = atStop.eqStates();

    ASSERT_FALSE(states.empty()) << "The end of the goto was never published";
    EXPECT_EQ(states.front(), "Alert") << "The goto stopped at the limit was not reported as failed";

    // The mount stays idle afterwards
    PublishedStates afterStop;
    mount.setStatus(STATUS_MERIDIAN_LIMIT, "03:49:14", "+24*29:00");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> later = afterStop.eqStates();
    ASSERT_FALSE(later.empty());
    EXPECT_EQ(later.back(), "Idle");
}

// While the limit error is set, OnStep accepts a goto (":MS#" answers "0") but doesn't move. That goto must fail too.
TEST(LX200OnStepTest, gotoNotStartedAtLimitIsReported)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_MERIDIAN_LIMIT, "03:49:10", "+24*29:00");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestGoto(3.0 + 48.0 / 60 + 37.0 / 3600, 24.0 + 14.0 / 60 + 5.0 / 3600));
    mount.setStatus(STATUS_MERIDIAN_LIMIT, "03:49:14", "+24*29:00");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = published.eqStates();

    EXPECT_EQ(mount.gotos(), 1);
    ASSERT_FALSE(states.empty()) << "The goto was never answered";
    EXPECT_EQ(states.front(), "Busy");
    EXPECT_EQ(states.back(), "Alert") << "The goto that OnStep didn't start was not reported as failed";
}

// Controls: a goto that ends idle without an error (tracking switched off before it) and an idle mount polled with
// the limit error but without a goto are not errors.
TEST(LX200OnStepTest, idleWithoutGotoErrorIsNotAnError)
{
    {
        FakeOnStep mount;
        ASSERT_GE(mount.driverFD(), 0);
        mount.setStatus(STATUS_IDLE, "17:31:01", "+52*17:02");
        OnStepUnderTest driver(mount.driverFD());

        ASSERT_TRUE(driver.poll());
        PublishedStates published;
        ASSERT_TRUE(driver.requestGoto(ELTANIN_RA, ELTANIN_DEC));
        mount.setStatus(STATUS_SLEWING, "17:44:07", "+51*53:10");
        ASSERT_TRUE(driver.poll());
        mount.setStatus(STATUS_IDLE, "17:57:13", "+51*29:19");
        ASSERT_TRUE(driver.poll());
        std::vector<std::string> states = published.eqStates();

        ASSERT_FALSE(states.empty());
        for (const auto &state : states)
            EXPECT_NE(state, "Alert") << "A goto that ended idle without an error was reported as failed";
        EXPECT_EQ(states.back(), "Idle");
    }
    {
        FakeOnStep mount;
        ASSERT_GE(mount.driverFD(), 0);
        mount.setStatus(STATUS_MERIDIAN_LIMIT, "03:49:10", "+24*29:00");
        OnStepUnderTest driver(mount.driverFD());

        PublishedStates published;
        ASSERT_TRUE(driver.poll());
        mount.setStatus(STATUS_MERIDIAN_LIMIT, "03:49:14", "+24*29:05");
        ASSERT_TRUE(driver.poll());
        std::vector<std::string> states = published.eqStates();

        ASSERT_FALSE(states.empty());
        for (const auto &state : states)
            EXPECT_NE(state, "Alert") << "An idle mount without a goto was reported as failed";
    }
}

// OnStep :GU# during "Go Home", read once a second from an MLAstro One with OnStepX 10.27p: tracking before it, moving
// home ('h', and 'N' as no goto is running), one status just before arriving (neither 'h' nor 'H'), then at home
// ('H' = at home, 'N' = not slewing, 'n' = not tracking).
const char *STATUS_X_TRACKING    = "NpaEW150";
const char *STATUS_X_HOMING      = "nNphgaEo150";
const char *STATUS_X_NEARLY_HOME = "nNpeaEW150";
const char *STATUS_X_AT_HOME     = "nNpeHaEo150";

// "Go Home" must stay busy while the mount moves and end once OnStep reports it at home. Before this, TELESCOPE_HOME
// stayed busy forever and clients showed the home move as running after the mount had arrived.
TEST(LX200OnStepTest, homeEndsWhenOnStepReportsAtHome)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_X_TRACKING, "08:30:44", "+75*00:01");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestHome());
    ASSERT_TRUE(mount.waitForHomeRequests(1));
    // The first poll after :hC# may not show the move yet
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_X_HOMING, "09:10:00", "+82*00:00");
    ASSERT_TRUE(driver.poll());
    mount.setStatus(STATUS_X_NEARLY_HOME, "09:50:00", "+89*59:00");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> whileMoving = published.homeStates();

    EXPECT_EQ(mount.homeRequests(), 1);
    ASSERT_FALSE(whileMoving.empty());
    for (const auto &state : whileMoving)
        EXPECT_EQ(state, "Busy") << "The home move ended before OnStep reported the mount at home";

    PublishedStates atHome;
    mount.setStatus(STATUS_X_AT_HOME, "09:50:42", "+90*00:00");
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = atHome.homeStates();

    ASSERT_FALSE(states.empty()) << "The end of the home move was never published";
    EXPECT_EQ(states.back(), "Ok");

    // Later polls at home don't publish it again
    PublishedStates later;
    ASSERT_TRUE(driver.poll());
    EXPECT_TRUE(later.homeStates().empty());
}

// Abort during a home move stops the mount (:Q#) and ends the home move with an error instead of leaving it busy.
TEST(LX200OnStepTest, abortedHomeIsReported)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_X_TRACKING, "08:30:44", "+75*00:01");
    OnStepUnderTest driver(mount.driverFD());

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestHome());
    ASSERT_TRUE(mount.waitForHomeRequests(1));
    mount.setStatus(STATUS_X_HOMING, "09:10:00", "+82*00:00");
    ASSERT_TRUE(driver.poll());
    ASSERT_TRUE(driver.requestAbort());
    std::vector<std::string> states = published.homeStates();

    ASSERT_FALSE(states.empty());
    EXPECT_EQ(states.back(), "Alert");
}

// A controller that never reports the mount at home must not leave the home move running forever.
TEST(LX200OnStepTest, homeWithoutAtHomeStatusTimesOut)
{
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    mount.setStatus(STATUS_X_TRACKING, "08:30:44", "+75*00:01");
    OnStepUnderTest driver(mount.driverFD());
    driver.setHomeTimeoutSeconds(1);

    ASSERT_TRUE(driver.poll());

    PublishedStates published;
    ASSERT_TRUE(driver.requestHome());
    ASSERT_TRUE(mount.waitForHomeRequests(1));
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> beforeTimeout = published.homeStates();

    PublishedStates afterTimeout;
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    ASSERT_TRUE(driver.poll());
    std::vector<std::string> states = afterTimeout.homeStates();

    ASSERT_FALSE(beforeTimeout.empty());
    for (const auto &state : beforeTimeout)
        EXPECT_EQ(state, "Busy") << "The home move ended before the timeout";
    ASSERT_FALSE(states.empty()) << "The home move was never ended";
    EXPECT_EQ(states.back(), "Alert");
}

// The slew rate switch saved in the driver's configuration file (INDICONFIG), "" if none is saved.
std::string savedSlewRate()
{
    const char *configFile = getenv("INDICONFIG");
    FILE *fp = configFile ? fopen(configFile, "r") : nullptr;
    if (!fp)
        return "";
    std::string text;
    char chunk[4096];
    size_t n;
    while ((n = fread(chunk, 1, sizeof(chunk), fp)) > 0)
        text.append(chunk, n);
    fclose(fp);

    std::smatch vector;
    if (!std::regex_search(text, vector, std::regex("name=['\"]TELESCOPE_SLEW_RATE['\"][^>]*>([\\s\\S]*?)</newSwitchVector>")))
        return "";
    const std::string body = vector[1];
    std::smatch on;
    if (!std::regex_search(body, on, std::regex("<oneSwitch name=['\"](\\w+)['\"]>\\s*On\\s*</oneSwitch>")))
        return "";
    return on[1];
}

void removeSavedConfiguration()
{
    if (const char *configFile = getenv("INDICONFIG"))
    {
        std::remove(configFile);
        std::remove((std::string(configFile) + ".default").c_str());
    }
}

// A slew rate chosen by the user must be saved right away, so the next session restores it. Before this it was only
// saved with an explicit "Save configuration", and every new session started again at the saved (or default) 8x.
TEST(LX200OnStepTest, chosenSlewRateIsSaved)
{
    removeSavedConfiguration();
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    OnStepUnderTest driver(mount.driverFD());
    ASSERT_EQ(savedSlewRate(), "");

    {
        PublishedStates quiet;
        ASSERT_TRUE(driver.requestSlewRate("9"));
    }
    // Let the fake controller read the command
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_EQ(mount.rateCommands(), (std::vector<std::string> {":R9#"}));
    EXPECT_EQ(savedSlewRate(), "9") << "The chosen slew rate (Max) was not saved";
    removeSavedConfiguration();
}

// A rate that only changes in the OnStep status (e.g. set on the hand controller) is shown, but not saved: the
// saved rate is the one the user chose in a client.
TEST(LX200OnStepTest, slewRateFromStatusIsNotSaved)
{
    removeSavedConfiguration();
    FakeOnStep mount;
    ASSERT_GE(mount.driverFD(), 0);
    // Rate digit '9' (Max), second to last: read from an MLAstro One with OnStepX 10.27p
    mount.setStatus("nNpeHaEo190", "10:05:00", "+90*00:00");
    OnStepUnderTest driver(mount.driverFD());

    {
        PublishedStates quiet;
        ASSERT_TRUE(driver.poll());
    }

    EXPECT_EQ(driver.slewRateIndex(), 9);
    EXPECT_EQ(savedSlewRate(), "") << "A rate reported by the controller was saved";
    EXPECT_TRUE(mount.rateCommands().empty());
}

int main(int argc, char **argv)
{
    // Never touch the user's real ~/.indi (park data is written to $HOME/.indi).
    char homeTemplate[] = "/tmp/test_lx200_onstep_home_XXXXXX";
    const char *home = mkdtemp(homeTemplate);
    if (home)
        setenv("HOME", home, 1);
    // Never read or write the user's real ~/.indi driver configuration.
    const std::string configFile = "/tmp/test_lx200_onstep_" + std::to_string(getpid()) + "_config.xml";
    setenv("INDICONFIG", configFile.c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    std::remove(configFile.c_str());
    std::remove((configFile + ".default").c_str());
    if (home)
    {
        const std::string parkData = std::string(home) + "/.indi/ParkData.xml";
        std::remove(parkData.c_str());
        std::remove((std::string(home) + "/.indi").c_str());
        std::remove(home);
    }
    return rc;
}
