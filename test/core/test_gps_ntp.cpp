/*
    Tests for how the GPS interface sets the system time through systemd-timedated (org.freedesktop.timedate1).

    timedate1 SetNTP(false) does not only stop the NTP service, it also disables it at boot. If the driver leaves it
    off until the GPS disconnects, a crash or a power cut leaves the system without time synchronization for good,
    and a Raspberry Pi without RTC battery then boots with a wrong date. These tests check that:
    - a clock that NTP already keeps synchronized is left alone;
    - otherwise NTP is switched off only around SetTime and switched back on at once, also when SetTime fails;
    - NTP switched off by the user stays off.

    The driver calls busctl. A fake busctl first on the PATH answers like timedate1, keeps the NTP state in a file
    and records every call.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "indigps.h"
#include "indilogger.h"

namespace
{

std::string g_Dir;

std::string path(const std::string &name)
{
    return g_Dir + "/" + name;
}

void writeFile(const std::string &name, const std::string &content)
{
    std::ofstream(path(name)) << content;
}

std::string readFile(const std::string &name)
{
    std::ifstream in(path(name));
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

// Replies like busctl talking to timedate1:
//   get-property <dest> <path> <interface> NTP|NTPSynchronized   ->  "b true" / "b false"
//   call <dest> <path> <interface> SetNTP bb <value> <interactive>      (fails if the file no_ntp_service exists)
//   call <dest> <path> <interface> SetTime xbb <usec> <relative> <interactive>   (fails if the file set_time_fails exists)
//   indi-test-probe   ->  prints FAKE_BUSCTL_PROBE, so main() can check that this script is the busctl that runs
// Every call that changes something is recorded in calls.log.
const char *FAKE_BUSCTL_PROBE = "indi-test-fake-busctl";
const char *FAKE_BUSCTL = R"SH(#!/bin/sh
dir=$(dirname "$0")
case "$1" in
indi-test-probe) echo "indi-test-fake-busctl" ;;
get-property)
    case "$5" in
    NTP) echo "b $(cat "$dir/ntp")" ;;
    NTPSynchronized) echo "b $(cat "$dir/synchronized")" ;;
    *) exit 1 ;;
    esac ;;
call)
    case "$5" in
    SetNTP)
        echo "SetNTP $7" >> "$dir/calls.log"
        [ -e "$dir/no_ntp_service" ] && exit 1
        echo "$7" > "$dir/ntp" ;;
    SetTime)
        echo "SetTime $7" >> "$dir/calls.log"
        [ -e "$dir/set_time_fails" ] && exit 1
        [ "$(cat "$dir/ntp")" = true ] && exit 1 ;;
    *) exit 1 ;;
    esac ;;
*) exit 1 ;;
esac
exit 0
)SH";

class GPSUnderTest : public INDI::GPS
{
    public:
        GPSUnderTest()
        {
            setDeviceName("GPS NTP Test");
        }

        bool setTime(time_t t)
        {
            return setSystemTime(t);
        }

        bool ntpLeftDisabled() const
        {
            return m_NTPDisabledByGPS;
        }

        // Runs "busctl" the way the interface does (execvp on the PATH) and checks that the fake answered.
        bool busctlIsFake()
        {
            std::string output;
            return runCommand({"busctl", "indi-test-probe"}, &output) && output.find(FAKE_BUSCTL_PROBE) != std::string::npos;
        }

        // The device is not connected, so this runs the disconnect path of updateProperties().
        void disconnectGPS()
        {
            updateProperties();
        }

    protected:
        const char *getDefaultName() override
        {
            return "GPS NTP Test";
        }

        IPState updateGPS() override
        {
            return IPS_OK;
        }
};

class GPSNTPTest : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            clearCalls();
            std::remove(path("set_time_fails").c_str());
            std::remove(path("no_ntp_service").c_str());
        }

        void clearCalls()
        {
            std::remove(path("calls.log").c_str());
        }

        void setState(bool ntp, bool synchronized)
        {
            writeFile("ntp", ntp ? "true\n" : "false\n");
            writeFile("synchronized", synchronized ? "true\n" : "false\n");
        }

        bool ntpEnabled()
        {
            return readFile("ntp") == "true\n";
        }

        std::string calls()
        {
            return readFile("calls.log");
        }

        GPSUnderTest gps;
        time_t gpsTime { 1796852907 };
        std::string setTimeCall { "SetTime 1796852907000000\n" };
};

}

TEST_F(GPSNTPTest, SynchronizedClockIsLeftAlone)
{
    setState(true, true);

    EXPECT_TRUE(gps.setTime(gpsTime));

    EXPECT_EQ(calls(), "");
    EXPECT_TRUE(ntpEnabled());
    EXPECT_FALSE(gps.ntpLeftDisabled());
}

TEST_F(GPSNTPTest, UnsynchronizedClockIsSetAndNTPComesBackAtOnce)
{
    setState(true, false);

    EXPECT_TRUE(gps.setTime(gpsTime));

    EXPECT_EQ(calls(), "SetNTP false\n" + setTimeCall + "SetNTP true\n");
    EXPECT_TRUE(ntpEnabled());
    EXPECT_FALSE(gps.ntpLeftDisabled());
}

TEST_F(GPSNTPTest, NTPComesBackWhenSetTimeFails)
{
    setState(true, false);
    writeFile("set_time_fails", "");

    EXPECT_FALSE(gps.setTime(gpsTime));

    EXPECT_EQ(calls(), "SetNTP false\n" + setTimeCall + "SetNTP true\n");
    EXPECT_TRUE(ntpEnabled());
    EXPECT_FALSE(gps.ntpLeftDisabled());
}

TEST_F(GPSNTPTest, NTPSwitchedOffByTheUserStaysOff)
{
    setState(false, false);

    EXPECT_TRUE(gps.setTime(gpsTime));

    EXPECT_EQ(calls(), setTimeCall);
    EXPECT_FALSE(ntpEnabled());
}

TEST_F(GPSNTPTest, NoNTPServiceOnlySetsTheTime)
{
    setState(false, false);
    writeFile("no_ntp_service", "");

    EXPECT_TRUE(gps.setTime(gpsTime));

    EXPECT_EQ(calls(), setTimeCall);
    EXPECT_FALSE(gps.ntpLeftDisabled());
}

TEST_F(GPSNTPTest, NTPIsSwitchedOffAndOnOnlyOncePerConnection)
{
    setState(true, false);
    EXPECT_TRUE(gps.setTime(gpsTime));
    EXPECT_EQ(calls(), "SetNTP false\n" + setTimeCall + "SetNTP true\n");

    // Next refresh, NTP still not synchronized: the clock is left to NTP.
    clearCalls();
    EXPECT_TRUE(gps.setTime(gpsTime));
    EXPECT_EQ(calls(), "");
    EXPECT_TRUE(ntpEnabled());

    // A new connection sets the time again.
    gps.disconnectGPS();
    EXPECT_TRUE(gps.setTime(gpsTime));
    EXPECT_EQ(calls(), "SetNTP false\n" + setTimeCall + "SetNTP true\n");
    EXPECT_TRUE(ntpEnabled());
}

int main(int argc, char **argv)
{
    const char *tmpDir = getenv("TMPDIR");
    std::string dirTemplate = std::string(tmpDir && *tmpDir ? tmpDir : "/tmp") + "/indi_gps_ntp_XXXXXX";
    if (mkdtemp(&dirTemplate[0]) == nullptr)
        return 1;
    g_Dir = dirTemplate;

    writeFile("busctl", FAKE_BUSCTL);
    chmod(path("busctl").c_str(), 0755);

    // The fake busctl must be found first, and the native (non-Flatpak) path must be taken.
    const char *oldPath = getenv("PATH");
    setenv("PATH", (g_Dir + ":" + (oldPath ? oldPath : "/usr/bin:/bin")).c_str(), 1);
    unsetenv("FLATPAK_ID");

    // Never read or write the user's real ~/.indi driver configuration.
    setenv("INDICONFIG", path("config.xml").c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);

    ::testing::InitGoogleTest(&argc, argv);

    // If the fake cannot run (a noexec temporary directory, no /bin/sh), execvp goes on along the PATH and finds the
    // real busctl, which would switch NTP off and set the clock of this machine. Run nothing in that case.
    int rc = 1;
    if (GPSUnderTest().busctlIsFake())
        rc = RUN_ALL_TESTS();
    else
        fprintf(stderr, "The fake busctl in %s does not run, refusing to test against the real timedate1. "
                        "Set TMPDIR to a directory that allows executables.\n", g_Dir.c_str());

    for (const char *name : {"busctl", "ntp", "synchronized", "calls.log", "set_time_fails", "config.xml"})
        std::remove(path(name).c_str());
    rmdir(g_Dir.c_str());
    return rc;
}
