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
#include <iterator>
#include <mutex>
#include <new>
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

        bool showsTracking() const
        {
            return TrackStateSP[TRACK_ON].getState() == ISS_ON;
        }

        // Counted here and not at the mount, which may record the command only after the test has looked.
        bool SetTrackEnabled(bool enabled) override
        {
            trackingRequests += enabled;
            return LX200Gemini::SetTrackEnabled(enabled);
        }

        int trackingRequests {0};

        using INDI::Telescope::TrackState;
        using LX200Gemini::ReadScopeStatus;
        using LX200Gemini::updateProperties;
};

// The memory of a new driver holds whatever was there before.
TEST(LX200Gemini, DISABLED_StartsInUsedMemory)
{
    alignas(GeminiUnderTest) static volatile unsigned char memory[sizeof(GeminiUnderTest)];
    std::fill(std::begin(memory), std::end(memory), 0xA5);
    auto *driver = new (const_cast<unsigned char *>(memory)) GeminiUnderTest(-1);
    EXPECT_TRUE(driver->isConnected());
    driver->~GeminiUnderTest();
}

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
                return isParking ? "2" : "0";
            if (command.rfind(":Sr", 0) == 0 || command.rfind(":Sd", 0) == 0)
                return "1";
            if (command == ":MS#" || command == ":MM#")
                return std::string(1, gotoReply);
            if (command == ":CM#")
                return "Synced#";
            if (command == ":GR#")
                return onTarget ? "05:00:00#" : "03:00:00#";
            if (command.rfind("<99:", 0) == 0)
                return status == NO_REPLY ? "?#" : std::to_string(status) + "#";
            if (command == ":GD#")
                return "+40*00:00#";
            // The firmware level
            if (command == ":GVN#")
                return "6.0#";
            if (command == ":OO#")
                return "RA Stall!#";
            if (command == ":Gm#")
                return "E#";
            // Native properties, and what the driver reads when it connects
            if (command[0] == '<' || command.rfind(":G", 0) == 0)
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
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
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

        static constexpr char NO_REPLY = 0;
        // The status "<99:" has the bits 1 (aligned), 4 (object selected) and 8 (goto ongoing)
        std::atomic<int> status {5};
        std::atomic<char> gotoReply {'0'};
        std::atomic<bool> isParking {false};
        // Otherwise 23 degrees away from it
        std::atomic<bool> onTarget {true};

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

TEST_F(LX200GeminiSlew, ParkCommandReachesTheMount)
{
    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    EXPECT_EQ(received(":hP#"), 1);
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

TEST_F(LX200GeminiCommandsInSlew, TrackingIsNotSwitched)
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

TEST_F(LX200GeminiCommandsInSlew, MountIsNotSynced)
{
    driver.sendSwitch("ON_COORD_SET", "SYNC");
    driver.sendGoto();
    driver.ReadScopeStatus();
    expectSlewing();
    EXPECT_EQ(received(":CM#"), 0);
    EXPECT_EQ(received(":MS#"), 1);
}

// Ekos can send the same goto twice. An abort then ends the slew, and the tracking can be switched off.
TEST_F(LX200GeminiCommandsInSlew, AbortEndsARepeatedSlew)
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

// The replies are from recordings of a G11 with a Gemini-2, firmware 6.02, over UDP, on 2026-12-26: slews that arrive, one
// that was stalled by hand and one that was stopped. At a stall the goto bit clears, ":Gv#" returns "!" for less than a
// second, then S until the other axis has slowed down.
class LX200GeminiStall : public LX200GeminiSlew
{
    protected:
        static constexpr int MOVING = 13, ENDED = 5;

        void poll(char movement, int newStatus)
        {
            status = newStatus;
            setMovements("", movement);
            driver.ReadScopeStatus();
        }

        void startMoving()
        {
            onTarget = false;
            startSlew();
            poll('C', MOVING);
            poll('S', MOVING);
            expectSlewing();
        }

        void stall()
        {
            startMoving();
            poll('!', ENDED);
            expectSlewing();
        }

        void stallAndRest()
        {
            stall();
            poll('S', ENDED);
            expectSlewing();
            pollWhileSlewing('T', ENDED);
            expectFailed();
        }

        void expectFailed()
        {
            EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_TRACKING);
            EXPECT_EQ(driver.coordState(), "Alert");
            EXPECT_TRUE(driver.showsTracking());
        }

        void expectClearedBy(const char *property, const char *element)
        {
            SCOPED_TRACE(property);
            stallAndRest();
            for (int i = 0; i < 5; i++)
                poll('T', ENDED);
            expectFailed();

            driver.sendSwitch(property, element);
            poll('T', ENDED);
            expectTracking();
        }

        // The limit is only there to end a failing test.
        std::chrono::steady_clock::duration pollWhileSlewing(char movement, int newStatus)
        {
            const auto start = std::chrono::steady_clock::now();
            status = newStatus;
            setMovements("", movement);
            EXPECT_TRUE(pollUntil([this] { return driver.TrackState != INDI::Telescope::SCOPE_SLEWING; }));
            return std::chrono::steady_clock::now() - start;
        }

        bool endsWithin(std::chrono::seconds time, char movement, int newStatus)
        {
            const auto end = std::chrono::steady_clock::now() + time;
            while (std::chrono::steady_clock::now() < end)
            {
                poll(movement, newStatus);
                if (driver.TrackState != INDI::Telescope::SCOPE_SLEWING)
                    return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            return false;
        }

        void abort()
        {
            const size_t count = mount.commands().size();
            driver.sendAbort();
            EXPECT_EQ(mount.waitForCommands(count + 1).back(), ":Q#");
        }

        void expectStop(char movement)
        {
            const int stops = received(":Q#");
            poll(movement, ENDED);
            EXPECT_EQ(received(":Q#"), stops + 1);
        }

        void expectNoStop(std::chrono::seconds time, char movement, int newStatus = ENDED)
        {
            const int stops = received(":Q#");
            const auto end  = std::chrono::steady_clock::now() + time;
            while (std::chrono::steady_clock::now() < end)
            {
                poll(movement, newStatus);
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
            EXPECT_EQ(received(":Q#"), stops);
        }

        // Recorded on 2026-12-28: a mount that is stopped before the right ascension axis has started starts it when the other
        // axis has come to rest. Only a stop command sent then ends that.
        void expectStopsUntilAtRest()
        {
            expectStop('S');
            expectStop('C');
            expectNoStop(std::chrono::seconds(1), 'T');
            expectStop('S');
            expectNoStop(std::chrono::seconds(4), 'T');
            // From now on somebody else moves the mount, for example at the hand controller
            expectNoStop(std::chrono::seconds(1), 'S');
        }
};

TEST_F(LX200GeminiStall, SlewArrives)
{
    startMoving();
    onTarget = true;
    poll('C', MOVING);
    expectSlewing();
    poll('T', ENDED);
    expectTracking();
    EXPECT_EQ(received(":Q#"), 0);
}

// Clients react to the failure at once, so it is not shown while an axis still moves.
TEST_F(LX200GeminiStall, FailureIsShownWhenTheMountIsAtRest)
{
    stall();
    // The other axis slows down by itself, or runs on
    EXPECT_FALSE(endsWithin(std::chrono::seconds(2), 'S', ENDED));
    EXPECT_EQ(received(":Q#"), 0);
    EXPECT_FALSE(endsWithin(std::chrono::seconds(3), 'S', ENDED));
    expectSlewing();
    poll('T', ENDED);
    expectFailed();
    // Nothing starts to move by itself
    EXPECT_EQ(received(":MS#"), 1);
    EXPECT_EQ(receivedLike(">13"), 0);
}

// Recorded on 2026-12-27: the display says "RA Stall!" for longer than ":Gv#" reports it, but a stop command replaces it with
// "Interrupted!".
TEST_F(LX200GeminiStall, DisplayIsReadOnceBeforeTheStop)
{
    driver.updateProperties();
    startMoving();
    EXPECT_EQ(received(":OO#"), 0);
    EXPECT_FALSE(endsWithin(std::chrono::seconds(4), 'S', ENDED));

    const auto commands = mount.commands();
    const auto display = std::find(commands.begin(), commands.end(), ":OO#");
    const auto stop    = std::find(commands.begin(), commands.end(), ":Q#");
    EXPECT_NE(display, commands.end());
    EXPECT_NE(stop, commands.end());
    EXPECT_LT(display - commands.begin(), stop - commands.begin());
    EXPECT_EQ(received(":OO#"), 1);
}

// Clients can look at the state rarely, and none may take the slew for a complete one.
TEST_F(LX200GeminiStall, FailureIsShownUntilTheNextCommand)
{
    expectClearedBy("TELESCOPE_ABORT_MOTION", "ABORT");
    expectClearedBy("TELESCOPE_TRACK_STATE", "TRACK_ON");
    expectClearedBy("TELESCOPE_MOTION_NS", "MOTION_NORTH");

    stallAndRest();
    driver.sendSwitch("ON_COORD_SET", "SYNC");
    driver.sendGoto();
    poll('T', ENDED);
    expectTracking();
    EXPECT_EQ(received(":CM#"), 1);
}

TEST_F(LX200GeminiStall, NextSlewArrives)
{
    stallAndRest();
    startMoving();
    onTarget = true;
    poll('T', ENDED);
    expectTracking();
    EXPECT_EQ(received(":MS#"), 2);
}

// Ekos ignores a failure during a flip and waits for the tracking.
TEST_F(LX200GeminiStall, FailedFlipGoesBackToTracking)
{
    driver.sendSwitch("ON_COORD_SET", "FLIP");
    stall();
    EXPECT_EQ(received(":MM#"), 1);
    pollWhileSlewing('T', ENDED);
    poll('T', ENDED);
    expectTracking();
}

// The report of the stall was missed, or the mount was stopped at the hand controller.
TEST_F(LX200GeminiStall, SlewThatEndedElsewhereFails)
{
    startMoving();
    poll('T', ENDED);
    expectSlewing();
    pollWhileSlewing('T', ENDED);
    expectFailed();
}

// Recorded on 2026-12-25: declination stalled, right ascension went on at centering speed, past the target, until a stop.
TEST_F(LX200GeminiStall, CreepingAxisIsStopped)
{
    startMoving();
    status = ENDED;
    setMovements("", 'C');
    EXPECT_TRUE(pollUntil([this] { return received(":Q#") > 0; }));
    expectSlewing();
    // The stop has no reply and can get lost
    poll('C', ENDED);
    expectSlewing();
    EXPECT_GT(received(":Q#"), 1);
    poll('T', ENDED);
    expectFailed();
}

TEST_F(LX200GeminiStall, MountThatDoesNotStopIsReported)
{
    startMoving();
    EXPECT_GT(pollWhileSlewing('C', ENDED), std::chrono::seconds(10));
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_IDLE);
    EXPECT_EQ(driver.coordState(), "Alert");
}

// For example at the safety limit. A tracking command would not bring it to the target.
TEST_F(LX200GeminiStall, SlewWithoutMovementFails)
{
    startMoving();
    pollWhileSlewing('N', MOVING);
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_IDLE);
    EXPECT_EQ(driver.coordState(), "Alert");
    EXPECT_FALSE(driver.showsTracking());
    EXPECT_EQ(driver.trackingRequests, 0);
}

TEST_F(LX200GeminiStall, UnreadableStatusIsNoStall)
{
    startMoving();
    EXPECT_FALSE(endsWithin(std::chrono::seconds(4), 'S', NO_REPLY));
    EXPECT_EQ(received(":Q#"), 0);
    onTarget = true;
    poll('T', NO_REPLY);
    expectTracking();
}

// Two wrong readings, with a good slew between them
TEST_F(LX200GeminiStall, SeparateReadingsAreNoStall)
{
    startMoving();
    poll('S', ENDED);
    EXPECT_FALSE(endsWithin(std::chrono::seconds(4), 'S', MOVING));
    poll('S', ENDED);
    expectSlewing();
    EXPECT_EQ(received(":Q#"), 0);
}

// The mount stalls, and before the driver knows it, a client sends a new goto. The old report must not end the new slew.
TEST_F(LX200GeminiStall, OldReportDoesNotEndANewSlew)
{
    startMoving();
    startSlew();
    const int stops = received(":Q#");
    poll('!', MOVING);
    expectSlewing();
    poll('S', MOVING);
    expectSlewing();
    onTarget = true;
    poll('T', ENDED);
    expectTracking();
    EXPECT_EQ(received(":Q#"), stops);
}

// From here on: commands of clients between the stall and the moment when the failure is shown
TEST_F(LX200GeminiStall, NewSlewReplacesTheStalledOne)
{
    stall();
    EXPECT_FALSE(endsWithin(std::chrono::seconds(2), 'S', ENDED));
    startSlew();
    const int stops = received(":Q#");
    // The time of the old one doesn't count
    EXPECT_FALSE(endsWithin(std::chrono::seconds(2), 'T', ENDED));
    EXPECT_FALSE(endsWithin(std::chrono::seconds(1), 'S', MOVING));
    onTarget = true;
    poll('T', ENDED);
    expectTracking();
    EXPECT_EQ(received(":Q#"), stops);
    EXPECT_EQ(received(":MS#"), 2);
}

TEST_F(LX200GeminiStall, AbortEndsTheStalledSlew)
{
    stall();
    driver.sendAbort();
    for (int i = 0; i < 3; i++)
        poll('T', ENDED);
    expectTracking();
    EXPECT_EQ(received(":Q#"), 1);
}

// Without a target the mount goes nowhere, and tracking is no arrival.
TEST_F(LX200GeminiStall, RefusedSlewStaysFailed)
{
    onTarget = false;
    gotoReply = '6';
    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;
    driver.ReadScopeStatus();
    driver.sendGoto();
    for (int i = 0; i < 3; i++)
        poll('T', ENDED);
    expectFailed();
}

// The driver has stopped the first one for it.
TEST_F(LX200GeminiStall, RefusedSlewEndsTheOneBefore)
{
    startMoving();
    gotoReply = '6';
    driver.sendGoto();
    poll('S', ENDED);
    expectSlewing();
    pollWhileSlewing('T', ENDED);
    expectFailed();
}

TEST_F(LX200GeminiStall, AbortedSlewIsStoppedUntilTheMountIsAtRest)
{
    startMoving();
    abort();
    expectStopsUntilAtRest();
}

TEST_F(LX200GeminiStall, AbortedParkIsStoppedUntilTheMountIsAtRest)
{
    isParking = true;
    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    poll('S', MOVING);
    ASSERT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);
    abort();
    isParking = false;
    expectStopsUntilAtRest();
}

TEST_F(LX200GeminiStall, NextMovementAfterAnAbortIsNotStopped)
{
    startMoving();
    abort();
    expectStop('S');
    driver.sendSwitch("TELESCOPE_MOTION_NS", "MOTION_NORTH");
    expectNoStop(std::chrono::seconds(1), 'S');
    // The end of a manual movement needs no more than one stop
    abort();
    expectNoStop(std::chrono::seconds(1), 'S');

    startMoving();
    abort();
    expectStop('S');
    startSlew();
    expectNoStop(std::chrono::seconds(1), 'S', MOVING);
    expectSlewing();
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
