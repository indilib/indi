/*
    Regression tests for the end of a slew in the Losmandy Gemini driver, against a fake mount on a pseudo terminal.

    The driver asked for the movement state (":Gv#") twice in a poll. When the mount answered "no movement" just after
    the goto command and "slewing" a moment later, the driver went idle without ending the slew. An idle mount is not
    asked again, so the driver reported it as not tracking while it finished the slew and tracked.

    The replies follow the driver's own protocol code: ":Gv#" returns N (no movement), T (tracking), G (guiding),
    C (centering), S (slewing) or ! (stalled).

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/telescope/lx200gemini.h"

namespace
{

class GeminiUnderTest : public LX200Gemini
{
    public:
        explicit GeminiUnderTest(int fd)
        {
            setDeviceName("Mock Gemini");
            // As at a client's first getProperties; this also runs initProperties().
            ISGetProperties(nullptr);
            PortFD = fd;
            setConnected(true);
            TrackState = SCOPE_TRACKING;
        }

        void sendGoto()
        {
            double values[] = {5, 40};
            char *names[] = {const_cast<char *>("RA"), const_cast<char *>("DEC")};
            ISNewNumber(getDeviceName(), "EQUATORIAL_EOD_COORD", values, names, 2);
        }

        void sendSwitch(const char *property, const char *element)
        {
            ISState states[] = {ISS_ON};
            char *names[] = {const_cast<char *>(element)};
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        void sendAbort()
        {
            sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
        }

        std::string coordState() const
        {
            return pstateStr(EqNP.getState());
        }

        // Counted here and not at the mount: the driver flushes the output before its next query, which can drop the
        // command from a pseudo terminal.
        bool SetTrackEnabled(bool enabled) override
        {
            trackingRequests += enabled;
            return LX200Gemini::SetTrackEnabled(enabled);
        }

        int trackingRequests {0};

        using INDI::Telescope::TrackState;
        using LX200Gemini::ReadScopeStatus;
};

class LX200GeminiSlew : public ::testing::Test
{
    protected:
        LX200GeminiSlew()
            : mount([this](const std::string & command)
        {
            return reply(command);
        }, [](const std::string & received, size_t &start) -> size_t
        {
            // Native commands start with '<' (get) or '>' (set), all others with ':'.
            start = std::min(received.find_first_of(":<>"), received.size());
            const size_t end = received.find('#', start);
            return end == std::string::npos ? 0 : end - start + 1;
        }), driver(mount.driverFD())
        {
        }

        std::string reply(const std::string &command)
        {
            if (command == ":Gv#")
            {
                std::lock_guard<std::mutex> lock(mutex);
                if (movements.empty())
                    return std::string(1, lastMovement);
                const std::string movement = movements.substr(0, 1);
                movements.erase(0, 1);
                return movement;
            }
            if (command == ":h?#")
                return "0";
            if (command.rfind(":Sr", 0) == 0 || command.rfind(":Sd", 0) == 0)
                return "1";
            if (command == ":MS#")
                return "0";
            if (command == ":CM#")
                return "Synced#";
            if (command == ":GR#")
                return "05:00:00#";
            if (command == ":GD#")
                return "+40*00:00#";
            if (command == ":Gm#")
                return "E#";
            // Native properties
            if (command[0] == '<')
                return "1#";
            return "";
        }

        // The mount's next answers to ":Gv#", one character each, and the one it repeats after them.
        void setMovements(const std::string &next, char last = 'T')
        {
            std::lock_guard<std::mutex> lock(mutex);
            movements = next;
            lastMovement = last;
        }

        int received(const std::string &command)
        {
            const auto commands = mount.commands();
            return std::count(commands.begin(), commands.end(), command);
        }

        // Counts the commands that begin like this. A native command ends with a checksum.
        int receivedLike(const std::string &begin)
        {
            const auto commands = mount.commands();
            return std::count_if(commands.begin(), commands.end(), [&](const std::string & command)
            {
                return command.rfind(begin, 0) == 0;
            });
        }

        // Polls until the driver reacts. The limit is only there to end a failing test.
        bool pollUntil(const std::function<bool()> &condition)
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            while (!condition())
            {
                if (std::chrono::steady_clock::now() > deadline)
                    return false;
                driver.ReadScopeStatus();
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return true;
        }

        bool pollUntilToldToTrack()
        {
            return pollUntil([this] { return driver.trackingRequests > 0; });
        }

        void startSlew()
        {
            driver.sendGoto();
            ASSERT_EQ(driver.TrackState, INDI::Telescope::SCOPE_SLEWING);
        }

        void expectSlewing()
        {
            EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_SLEWING);
            EXPECT_EQ(driver.coordState(), "Busy");
        }

        void expectTracking()
        {
            EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_TRACKING);
            EXPECT_EQ(driver.coordState(), "Ok");
        }

        std::mutex mutex;
        std::string movements;
        char lastMovement {'T'};
        FakeSerialDevice mount;
        GeminiUnderTest driver;
};

TEST_F(LX200GeminiSlew, EndsTracking)
{
    startSlew();
    setMovements("S");
    driver.ReadScopeStatus();
    expectSlewing();

    driver.ReadScopeStatus();
    expectTracking();
    EXPECT_EQ(driver.trackingRequests, 0);
}

// The mount starts to move between the first and the second answer.
TEST_F(LX200GeminiSlew, IsNotEndedBeforeTheMountMoves)
{
    startSlew();
    setMovements("NSS");
    for (int i = 0; i < 3; i++)
    {
        driver.ReadScopeStatus();
        expectSlewing();
    }

    driver.ReadScopeStatus();
    expectTracking();
    EXPECT_EQ(driver.trackingRequests, 0);
}

// Only answers in a row confirm each other, also across slews.
TEST_F(LX200GeminiSlew, IsNotEndedBySeparateReportsOfNoMovement)
{
    startSlew();
    setMovements("NSN");
    for (int i = 0; i < 3; i++)
    {
        driver.ReadScopeStatus();
        expectSlewing();
    }

    // The mount reported no movement last, then a new goto starts
    startSlew();
    setMovements("NS");
    for (int i = 0; i < 2; i++)
    {
        driver.ReadScopeStatus();
        expectSlewing();
    }
    EXPECT_EQ(driver.trackingRequests, 0);
}

// The polling period is configurable: the time without movement counts, not the number of polls.
TEST_F(LX200GeminiSlew, DoesNotDependOnThePollingPeriod)
{
    startSlew();
    setMovements(std::string(30, 'N'));
    for (int i = 0; i < 30; i++)
    {
        driver.ReadScopeStatus();
        expectSlewing();
    }
    EXPECT_EQ(driver.trackingRequests, 0);

    driver.ReadScopeStatus();
    expectTracking();
    EXPECT_EQ(driver.trackingRequests, 0);
}

// A mount that ends the slew without tracking is told to track, once. The slew ends when it confirms.
TEST_F(LX200GeminiSlew, EndsWithoutTracking)
{
    startSlew();
    setMovements("S", 'N');
    ASSERT_TRUE(pollUntilToldToTrack());
    expectSlewing();

    setMovements("N");
    driver.ReadScopeStatus();
    expectSlewing();

    driver.ReadScopeStatus();
    expectTracking();
    EXPECT_EQ(driver.trackingRequests, 1);
}

// The mount starts to move only after the driver told it to track.
TEST_F(LX200GeminiSlew, StartsLate)
{
    startSlew();
    setMovements("", 'N');
    ASSERT_TRUE(pollUntilToldToTrack());
    expectSlewing();

    setMovements("SS");
    for (int i = 0; i < 2; i++)
    {
        driver.ReadScopeStatus();
        expectSlewing();
    }

    driver.ReadScopeStatus();
    expectTracking();
    EXPECT_EQ(driver.trackingRequests, 1);
}

// A mount that never tracks is reported as idle in the end, and the next slew starts afresh.
TEST_F(LX200GeminiSlew, GivesUpWaitingForTracking)
{
    startSlew();
    setMovements("", 'N');
    ASSERT_TRUE(pollUntilToldToTrack());
    expectSlewing();

    ASSERT_TRUE(pollUntil([this] { return driver.TrackState != INDI::Telescope::SCOPE_SLEWING; }));
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_IDLE);
    EXPECT_EQ(driver.coordState(), "Idle");
    EXPECT_EQ(driver.trackingRequests, 1);

    startSlew();
    setMovements("N");
    driver.ReadScopeStatus();
    expectSlewing();
    driver.ReadScopeStatus();
    expectTracking();
    EXPECT_EQ(driver.trackingRequests, 1);
}

// A stalled mount is neither slewing nor may it be told to track.
TEST_F(LX200GeminiSlew, Stalls)
{
    startSlew();
    setMovements("S!!");
    driver.ReadScopeStatus();
    expectSlewing();

    driver.ReadScopeStatus();
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_IDLE);
    EXPECT_EQ(driver.coordState(), "Idle");
    EXPECT_EQ(driver.trackingRequests, 0);
}

// What clients send while the mount slews. Recorded on a G11 with a Gemini-2: with ">131:" (sidereal tracking) on its way the
// right ascension axis crawls on and never arrives.
class LX200GeminiCommandsInSlew : public LX200GeminiSlew
{
    protected:
        void SetUp() override
        {
            startSlew();
            setMovements("", 'S');
            driver.ReadScopeStatus();
            expectSlewing();
        }
};

TEST_F(LX200GeminiCommandsInSlew, DISABLED_TrackingIsNotSwitched)
{
    driver.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    expectSlewing();
    driver.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    expectSlewing();
    driver.sendSwitch("TELESCOPE_TRACK_MODE", "TRACK_LUNAR");
    driver.ReadScopeStatus();
    expectSlewing();
    EXPECT_EQ(receivedLike(">13"), 0);
}

TEST_F(LX200GeminiCommandsInSlew, DISABLED_MountIsNotSynced)
{
    driver.sendSwitch("ON_COORD_SET", "SYNC");
    driver.sendGoto();
    driver.ReadScopeStatus();
    expectSlewing();
    EXPECT_EQ(received(":CM#"), 0);
    EXPECT_EQ(received(":MS#"), 1);
}

// Ekos can send the same goto twice. An abort then ends the slew, and the tracking can be switched off.
TEST_F(LX200GeminiCommandsInSlew, DISABLED_AbortEndsARepeatedSlew)
{
    driver.sendGoto();
    driver.sendAbort();
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_TRACKING);

    driver.ReadScopeStatus();
    driver.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    driver.ReadScopeStatus();
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_IDLE);
    EXPECT_EQ(receivedLike(">135:"), 1);
}

}

// libindidriver has a main() of its own, which would run the driver event loop instead of the tests.
int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi: driver configuration and park data.
    char home[] = "/tmp/test_lx200_gemini_XXXXXX";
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
