/*
    Regression test for the PMC-Eight driver: a goto during a slew stops the slew, and the driver sends the goto
    again 2.5 s later. That retry was never cancelled, so it overrode a park or an abort in between.

    The driver talks to a fake mount on a pseudo terminal. The replies follow the formats and lengths that
    pmc8driver.cpp checks for.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include "fake_serial_device.h"
#include "indidevapi.h"
#include "indilogger.h"
#include "drivers/telescope/pmc8.h"

namespace
{

using Commands = std::vector<std::string>;

int count(const Commands &commands, const std::string &command)
{
    return std::count(commands.begin(), commands.end(), command);
}

struct FakePMC8
{
    FakeSerialDevice device
    {
        [](const std::string & command) -> std::string
        {
            const std::string name = command.substr(0, 4);
            // More than 24 characters: firmware 2, which can stop a goto.
            if (name == "ESGv")
                return "ESGvES20A01.2 2020.01.01 G11!";
            if (name == "ESGi")
                return "ESGi" + std::string(26, '0') + "!";
            if (command == "ESPt300000!")
                return "ESGt3!";
            if (name == "ESPt")
                return "ESGt" + command.substr(4);
            // Data of the query for one axis, e.g. "ESGr0!": zeros in the length the driver expects.
            const size_t digits = name == "ESGr" ? 4 : name == "ESGp" ? 6 : name == "ESGf" ? 2 : 1;
            return command.substr(0, 5) + std::string(digits, '0') + "!";
        },
        [](const std::string & received, size_t &start) -> size_t
        {
            start = 0;
            const size_t end = received.find('!');
            return end == std::string::npos ? 0 : end + 1;
        }
    };

    // Gotos sent for the RA axis, the ones to the park position 0 not included.
    int gotos()
    {
        const Commands commands = device.commands();
        return std::count_if(commands.begin(), commands.end(), [](const std::string & command)
        {
            return command.rfind("ESPt0", 0) == 0 && command != "ESPt0000000!";
        });
    }
};

class PMC8UnderTest : public PMC8
{
    public:
        explicit PMC8UnderTest(int fd)
        {
            setDeviceName("Mock PMC8");
            // As at a client's first getProperties; this also runs initProperties().
            ISGetProperties(nullptr);
            PortFD = fd;
            setConnected(true);
            // Reads the firmware version.
            updateProperties();
        }

        void sendSwitch(const char *property, const char *element)
        {
            ISState states[] = { ISS_ON };
            char *names[] = { const_cast<char *>(element) };
            ISNewSwitch(getDeviceName(), property, states, names, 1);
        }

        // The driver stops the slew and sends the goto 2.5 s later.
        void gotoDuringSlew()
        {
            TrackState = SCOPE_SLEWING;
            double values[] = { 5, 40 };
            char *names[] = { const_cast<char *>("RA"), const_cast<char *>("DEC") };
            ISNewNumber(getDeviceName(), "EQUATORIAL_EOD_COORD", values, names, 2);
        }

        IPState parkState() const
        {
            return ParkSP.getState();
        }

        using INDI::Telescope::TrackState;
};

TEST(PMC8GotoRetry, isCancelledByParkAndAbort)
{
    FakePMC8 mount, parkedMount, abortedMount;
    PMC8UnderTest driver(mount.device.driverFD());
    PMC8UnderTest parked(parkedMount.device.driverFD());
    PMC8UnderTest aborted(abortedMount.device.driverFD());

    driver.gotoDuringSlew();
    ASSERT_EQ(count(mount.device.commands(), "ESPt300000!"), 1);
    // The next poll finds the slew stopped.
    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;

    parked.gotoDuringSlew();
    parked.sendSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(parked.parkState(), IPS_BUSY);
    ASSERT_EQ(count(parkedMount.device.commands(), "ESPt0000000!"), 1);

    aborted.gotoDuringSlew();
    aborted.sendSwitch("TELESCOPE_ABORT_MOTION", "ABORT");
    aborted.TrackState = INDI::Telescope::SCOPE_TRACKING;

    // The driver's timers run in the event loop.
    int never = 0;
    IEDeferLoop(2800, &never);

    EXPECT_EQ(mount.gotos(), 1);
    EXPECT_EQ(parkedMount.gotos(), 0);
    EXPECT_EQ(parked.TrackState, INDI::Telescope::SCOPE_PARKING);
    EXPECT_EQ(abortedMount.gotos(), 0);
}

}

// libindidriver has a main() of its own, which would run the driver event loop instead of the tests.
int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi: driver configuration and park data.
    char home[] = "/tmp/test_pmc8_park_XXXXXX";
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
