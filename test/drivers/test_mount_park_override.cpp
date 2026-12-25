/*
    Regression tests for commands that mount drivers handle themselves instead of leaving them to INDI::Telescope:
    their own alt/az or encoder goto, homing, tracking switch, catalogue slew and the like. INDI::Telescope refuses
    these while the mount is parking; the drivers did not, and so replaced a park without telling the client.

    Each driver talks to a fake mount that records what it receives. The replies are the shortest the driver accepts,
    taken from the driver's own protocol code. Every request is sent twice: while parking, when nothing may
    reach the mount, and while tracking, when it must, so that a wrong request cannot make a test pass.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <httplib.h>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <utility>
#include <vector>

#include "fake_serial_device.h"
#include "indilogger.h"
#include "drivers/telescope/astrotrac.h"
#include "drivers/telescope/crux_mount.h"
#include "drivers/telescope/ieqprolegacy.h"
#include "drivers/telescope/lx200_10micron.h"
#include "drivers/telescope/lx200_16.h"
#include "drivers/telescope/lx200_OnStep.h"
#include "drivers/telescope/lx200_pegasus_nyx101.h"
#include "drivers/telescope/lx200ap_v2.h"
#include "drivers/telescope/lx200classic.h"
#include "drivers/telescope/planewave_mount.h"
#include "drivers/telescope/synscandriver.h"

namespace
{

using Commands = std::vector<std::string>;

int count(const Commands &commands, const std::string &command)
{
    return std::count(commands.begin(), commands.end(), command);
}

// Client requests and the park state, common to the drivers under test.
template <typename Driver>
class UnderTest : public Driver
{
    public:
        explicit UnderTest(int fd)
        {
            this->setDeviceName("Mock Mount");
            // As at a client's first getProperties; this also runs initProperties().
            this->ISGetProperties(nullptr);
            this->PortFD = fd;
            this->setConnected(true);
            this->TrackState = INDI::Telescope::SCOPE_TRACKING;
        }

        void sendSwitch(const char *property, const char *element)
        {
            ISState states[] = { ISS_ON };
            char *names[] = { const_cast<char *>(element) };
            this->ISNewSwitch(this->getDeviceName(), property, states, names, 1);
        }

        void sendNumbers(const char *property, const std::vector<std::pair<const char *, double>> &elements)
        {
            std::vector<double> values;
            std::vector<char *> names;
            for (const auto &element : elements)
            {
                names.push_back(const_cast<char *>(element.first));
                values.push_back(element.second);
            }
            this->ISNewNumber(this->getDeviceName(), property, values.data(), names.data(), values.size());
        }

        void sendGoto()
        {
            sendNumbers("EQUATORIAL_EOD_COORD", {{"RA", 5}, {"DEC", 40}});
        }

        void poll()
        {
            this->ReadScopeStatus();
        }

        std::string park()
        {
            const std::string on = this->ParkSP[INDI::Telescope::PARK].getState() == ISS_ON ? "Park" :
                                   this->ParkSP[INDI::Telescope::UNPARK].getState() == ISS_ON ? "UnPark" : "none";
            return on + "/" + pstateStr(this->ParkSP.getState());
        }

        using INDI::Telescope::TrackState;
};

// The request reaches the mount as the given command while tracking, but not while parking.
template <typename Driver>
void expectRefusedWhileParking(Driver &driver, FakeSerialDevice &mount, const std::string &command,
                               const std::function<void()> &request)
{
    SCOPED_TRACE(command);
    driver.TrackState = INDI::Telescope::SCOPE_PARKING;
    mount.clear();
    request();
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);

    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;
    request();
    // Commands arrive in order, so one that was sent while parking would be here as well by now.
    for (int i = 0; i < 100 && count(mount.commands(), command) == 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_EQ(count(mount.commands(), command), 1);
}

// Accepts coordinates and gotos.
std::string lx200Reply(const std::string &command)
{
    if (command.rfind(":Sr", 0) == 0 || command.rfind(":Sd", 0) == 0 || command.rfind(":Sa", 0) == 0 ||
            command.rfind(":Sz", 0) == 0)
        return "1";
    if (command == ":MS#" || command == ":MA#")
        return "0";
    if (command == ":CM#" || command == ":CMR#" || command == ":LI#")
        return "Object#";
    if (command == ":Gr#" || command == ":GR#")
        return "10:20:30#";
    if (command == ":Gd#" || command == ":GD#")
        return "+45*10:20#";
    if (command.rfind(":Ls", 0) == 0 || command == ":Te#" || command == ":Td#")
        return "1";
    return "";
}

TEST(ParkIsNotOverridden, OnStep)
{
    FakeSerialDevice mount(lx200Reply);
    UnderTest<LX200_OnStep> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":MS#", [&]()
    {
        driver.sendGoto();
    });
    expectRefusedWhileParking(driver, mount, ":Td#", [&]()
    {
        driver.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_OFF");
    });
    driver.sendSwitch("ON_COORD_SET", "SYNC");
    expectRefusedWhileParking(driver, mount, ":CM#", [&]()
    {
        driver.sendGoto();
    });
}

TEST(ParkIsNotOverridden, LX200Classic)
{
    FakeSerialDevice mount(lx200Reply);
    UnderTest<LX200Classic> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":MS#", [&]()
    {
        driver.sendNumbers("Object Number", {{"ObjectN", 31}});
    });
    expectRefusedWhileParking(driver, mount, ":MS#", [&]()
    {
        driver.sendSwitch("SOLAR_SYSTEM", "5");
    });
}

TEST(ParkIsNotOverridden, LX20016Inch)
{
    FakeSerialDevice mount(lx200Reply);
    UnderTest<LX200_16> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":MA#", [&]()
    {
        driver.sendNumbers("HORIZONTAL_COORD", {{"ALT", 40}, {"AZ", 120}});
    });
    expectRefusedWhileParking(driver, mount, ":hF#", [&]()
    {
        driver.sendSwitch("Home", "Set Home");
    });
}

TEST(ParkIsNotOverridden, AstroPhysics)
{
    FakeSerialDevice mount(lx200Reply, [](const std::string & received, size_t &start) -> size_t
    {
        // Homing is "$HA#"; everything else starts with ':'.
        start = std::min(received.find_first_of(":$"), received.size());
        const size_t end = received.find('#', start);
        return end == std::string::npos ? 0 : end - start + 1;
    });
    UnderTest<LX200AstroPhysicsV2> driver(mount.driverFD());
    driver.sendSwitch("ON_COORD_SET", "SYNC");
    expectRefusedWhileParking(driver, mount, ":CMR#", [&]()
    {
        driver.sendNumbers("HOURANGLE_COORD", {{"HA", 1}, {"DEC", 40}});
    });
    expectRefusedWhileParking(driver, mount, "$HA#", [&]()
    {
        driver.sendSwitch("TELESCOPE_HOME", "GO");
    });
}

TEST(ParkIsNotOverridden, NYX101)
{
    FakeSerialDevice mount(lx200Reply);
    UnderTest<LX200NYX101> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":MN#", [&]()
    {
        driver.sendSwitch("FLIP", "Flip");
    });
}

class TenMicronUnderTest : public UnderTest<LX200_10MICRON>
{
    public:
        explicit TenMicronUnderTest(int fd) : UnderTest(fd)
        {
            // The driver keeps a copy of the port, which it sets here.
            Handshake();
        }
};

TEST(ParkIsNotOverridden, TenMicronSatellite)
{
    FakeSerialDevice mount([](const std::string & command) -> std::string
    {
        return command == ":TLES#" ? "V#" : lx200Reply(command);
    });
    TenMicronUnderTest driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":TLES#", [&]()
    {
        driver.sendSwitch("SAT_TRACKING_STAT", "SAT_TRACK");
    });
}

// Halt sends the same command as Abort, so the park has ended and may not stay busy.
TEST(ParkIsNotOverridden, TenMicronHaltEndsThePark)
{
    FakeSerialDevice mount(lx200Reply);
    TenMicronUnderTest driver(mount.driverFD());
    driver.sendSwitch("TELESCOPE_PARK", "PARK");
    ASSERT_EQ(driver.park(), "Park/Busy");
    ASSERT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);

    driver.sendSwitch("SAT_TRACKING_STAT", "SAT_HALT");
    EXPECT_EQ(driver.park(), "none/Alert");
    EXPECT_NE(driver.TrackState, INDI::Telescope::SCOPE_PARKING);
    EXPECT_FALSE(driver.isParked());
}

TEST(ParkIsNotOverridden, SynScan)
{
    // Gotos are "r" (RA/Dec) or "b" (alt/az), two hexadecimal numbers and a comma. The driver converts the alt/az
    // request to the one the mount type takes.
    FakeSerialDevice mount([](const std::string &)
    {
        return "#";
    }, [](const std::string & received, size_t &start) -> size_t
    {
        start = 0;
        if (received.empty())
            return 0;
        const size_t length = received[0] == 'r' || received[0] == 'b' ? 18 : 1;
        return received.size() < length ? 0 : length;
    });
    UnderTest<SynscanDriver> driver(mount.driverFD());
    const auto gotos = [&mount]()
    {
        const Commands commands = mount.commands();
        return std::count_if(commands.begin(), commands.end(), [](const std::string & command)
        {
            return command.size() == 18;
        });
    };
    driver.TrackState = INDI::Telescope::SCOPE_PARKING;
    driver.sendNumbers("HORIZONTAL_COORD", {{"AZ", 90}, {"ALT", 45}});
    EXPECT_EQ(gotos(), 0);
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);

    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;
    driver.sendNumbers("HORIZONTAL_COORD", {{"AZ", 90}, {"ALT", 45}});
    EXPECT_EQ(gotos(), 1);
}

TEST(ParkIsNotOverridden, AstroTrac)
{
    // Commands and replies are framed by '<' and '>'. "<1p#>" accepts a position.
    FakeSerialDevice mount([](const std::string & command)
    {
        return command.substr(0, 3) + "#>";
    }, [](const std::string & received, size_t &start) -> size_t
    {
        start = std::min(received.find('<'), received.size());
        const size_t end = received.find('>', start);
        return end == std::string::npos ? 0 : end - start + 1;
    });
    UnderTest<AstroTrac> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, "<1p10.000000>", [&]()
    {
        driver.sendNumbers("MOUNT_ENCODERS", {{"AXIS_RA", 10}, {"AXIS_DE", 20}});
    });

    // A parked mount, which may stand under a closed roof, must not move either.
    driver.SetParked(true);
    mount.clear();
    driver.sendNumbers("MOUNT_ENCODERS", {{"AXIS_RA", 30}, {"AXIS_DE", 40}});
    EXPECT_TRUE(driver.isParked());
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKED);

    driver.SetParked(false);
    driver.sendNumbers("MOUNT_ENCODERS", {{"AXIS_RA", 50}, {"AXIS_DE", 60}});
    // Each slew waits for its reply, so one that was sent while parked would be here as well.
    EXPECT_EQ(count(mount.commands(), "<1p30.000000>"), 0);
    EXPECT_EQ(count(mount.commands(), "<2p40.000000>"), 0);
    EXPECT_EQ(count(mount.commands(), "<1p50.000000>"), 1);
}

TEST(ParkIsNotOverridden, IEQProLegacy)
{
    FakeSerialDevice mount([](const std::string &)
    {
        return "1";
    });
    UnderTest<IEQProLegacy> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":MH#", [&]()
    {
        driver.sendSwitch("HOME", "GoToHome");
    });
    expectRefusedWhileParking(driver, mount, ":SZP#", [&]()
    {
        driver.sendSwitch("HOME", "SetCurrentAsHome");
    });
}

TEST(ParkIsNotOverridden, Crux)
{
    FakeSerialDevice mount([](const std::string &)
    {
        return "";
    });
    UnderTest<TitanTCS> driver(mount.driverFD());
    expectRefusedWhileParking(driver, mount, ":\\t0#", [&]()
    {
        driver.sendSwitch("TELESCOPE_TRACK_STATE", "TRACK_ON");
    });
    expectRefusedWhileParking(driver, mount, ":\\T1#", [&]()
    {
        driver.sendSwitch("TELESCOPE_TRACK_MODE", "TRACK_SOLAR");
    });
}

// A roof waits for Park and Ok. The driver published Idle for a parked mount, so the roof stayed locked.
TEST(ParkIsNotOverridden, CruxReportsTheParkedMountAsOk)
{
    std::atomic<int> parking {1};
    FakeSerialDevice mount([&](const std::string & command) -> std::string
    {
        // The status query is one long string that ends in ":\GE<number>)#".
        if (command.rfind(":\\GE", 0) != 0 || command.find(')') == std::string::npos)
            return "";
        return "($GR 10:20:30#$GD +45:10:20#$hP" + std::to_string(parking) + "#$?pe0#$?tm0#$?tr0#$?ts0#)";
    });
    UnderTest<TitanTCS> driver(mount.driverFD());
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Busy");
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);

    parking = 2;
    driver.TrackState = INDI::Telescope::SCOPE_IDLE;
    driver.poll();
    EXPECT_EQ(driver.park(), "Park/Ok");
    EXPECT_TRUE(driver.isParked());
}

// -------------------------------------------------------------------------------------------------- PlaneWave

// PWI4 answers every request with its status, one key=value per line.
class FakePWI4
{
    public:
        FakePWI4()
        {
            m_Server.Get(".*", [this](const httplib::Request & request, httplib::Response & response)
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Requests.push_back(request.path + (request.has_param("axis") ? "?axis=" + request.get_param_value("axis") : ""));
                response.set_content("pwi4.version=4.0.0\nmount.is_connected=true\nmount.geometry=0\n"
                                     "mount.slew_time_constant=0.5\n", "text/plain");
            });
            m_Port = m_Server.bind_to_any_port("127.0.0.1");
            m_Thread = std::thread([this]()
            {
                m_Server.listen_after_bind();
            });
            m_Server.wait_until_ready();
        }

        ~FakePWI4()
        {
            m_Server.stop();
            m_Thread.join();
        }

        int port() const
        {
            return m_Port;
        }

        Commands requests()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_Requests;
        }

    private:
        httplib::Server m_Server;
        std::thread m_Thread;
        std::mutex m_Mutex;
        Commands m_Requests;
        int m_Port {0};
};

TEST(ParkIsNotOverridden, PlaneWave)
{
    FakePWI4 mount;
    UnderTest<PlaneWave> driver(-1);
    std::string port = std::to_string(mount.port()), host = "127.0.0.1";
    char *texts[] = { &host[0], &port[0] };
    char *names[] = { const_cast<char *>("ADDRESS"), const_cast<char *>("PORT") };
    driver.ISNewText(driver.getDeviceName(), "DEVICE_ADDRESS", texts, names, 2);
    ASSERT_TRUE(driver.Handshake());

    const std::vector<std::pair<const char *, const char *>> requests =
    {
        {"MOUNT_HOME", "FIND_HOME"}, {"AXIS0_MOTOR", "AXIS0_DISABLE"}, {"AXIS1_MOTOR", "AXIS1_DISABLE"}
    };
    const size_t before = mount.requests().size();
    driver.TrackState = INDI::Telescope::SCOPE_PARKING;
    for (const auto &request : requests)
        driver.sendSwitch(request.first, request.second);
    EXPECT_EQ(mount.requests().size(), before);
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);

    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;
    for (const auto &request : requests)
        driver.sendSwitch(request.first, request.second);
    const Commands sent = mount.requests();
    EXPECT_EQ(count(sent, "/mount/find_home"), 1);
    EXPECT_EQ(count(sent, "/mount/disable?axis=0"), 1);
    EXPECT_EQ(count(sent, "/mount/disable?axis=1"), 1);
}

}

// libindidriver has a main() of its own, which would run the driver event loop instead of the tests.
int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi: driver configuration and park data.
    char home[] = "/tmp/test_mount_park_override_XXXXXX";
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
