/*
    Tests for the INDI Alpaca Server bridge (indi_alpaca_server), which serves INDI devices to ASCOM Alpaca clients.

    The bridge is an INDI client. Here it connects to a fake INDI server on 127.0.0.1 that defines the device
    properties as an INDI driver does and records every new*Vector the bridge sends. Alpaca requests are handed to
    the bridge's request handler directly, as its HTTP server does, so no HTTP port is opened.

    The fake focusers define the properties of INDI::FocuserInterface (libs/indibase/indifocuserinterface.cpp) with
    its element names and default ranges, and answer moves as that class does: busy, then ok at the new position,
    or ok at once for a move that ends immediately, or alert on failure. The expected Alpaca behaviour follows the
    ASCOM IFocuserV3 interface (https://ascom-standards.org/newdocs/focuser.html) and the Alpaca error numbers
    (0x400 not implemented, 0x401 invalid value, 0x407 not connected).

    SPDX-License-Identifier: GPL-2.0-or-later
*/

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <httplib.h>

#ifdef _USE_SYSTEM_JSONLIB
#include <nlohmann/json.hpp>
#else
#include <indijson.hpp>
#endif

#include "basedevice.h"
#include "indilogger.h"
#include "drivers/alpaca/alpaca_client.h"
#include "drivers/alpaca/device_manager.h"

using json = nlohmann::json;

namespace
{

constexpr auto kTimeout = std::chrono::seconds(5);

// A command the bridge sent to the INDI server: newNumberVector, newSwitchVector or newTextVector.
struct IndiCommand
{
    std::string tag;
    std::string device;
    std::string name;
    std::map<std::string, std::string> elements;
};

// Plays the INDI server: the bridge connects to it, it defines devices and records what the bridge sends.
class FakeIndiServer
{
    public:
        FakeIndiServer()
        {
            m_ListenFd = socket(AF_INET, SOCK_STREAM, 0);
            int on = 1;
            setsockopt(m_ListenFd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
            sockaddr_in addr {};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = 0;
            if (bind(m_ListenFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 && listen(m_ListenFd, 1) == 0)
            {
                socklen_t len = sizeof(addr);
                getsockname(m_ListenFd, reinterpret_cast<sockaddr *>(&addr), &len);
                m_Port = ntohs(addr.sin_port);
            }
            m_Thread = std::thread([this] { run(); });
        }

        ~FakeIndiServer()
        {
            m_Stop = true;
            shutdown(m_ListenFd, SHUT_RDWR);
            close(m_ListenFd);
            int fd = m_ClientFd.exchange(-1);
            if (fd >= 0)
            {
                shutdown(fd, SHUT_RDWR);
                close(fd);
            }
            if (m_Thread.joinable())
                m_Thread.join();
        }

        int port() const
        {
            return m_Port;
        }

        bool waitForClient()
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            return m_Cond.wait_for(lock, kTimeout, [this] { return m_ClientFd >= 0 && m_Received.find("<getProperties") != std::string::npos; });
        }

        void send(const std::string &xml)
        {
            int fd = m_ClientFd;
            size_t sent = 0;
            while (fd >= 0 && sent < xml.size())
            {
                ssize_t n = ::send(fd, xml.data() + sent, xml.size() - sent, MSG_NOSIGNAL);
                if (n <= 0)
                    break;
                sent += n;
            }
        }

        // The next command the bridge sent, in order. False if none arrives within the timeout.
        bool nextCommand(IndiCommand &command, std::chrono::milliseconds timeout = kTimeout)
        {
            std::unique_lock<std::mutex> lock(m_Mutex);
            return m_Cond.wait_for(lock, timeout, [&] { return parseCommand(command); });
        }

        // All commands the bridge sent that were not read yet, after the ones in flight had time to arrive.
        std::vector<IndiCommand> drainCommands()
        {
            std::vector<IndiCommand> commands;
            IndiCommand command;
            while (nextCommand(command, std::chrono::milliseconds(200)))
                commands.push_back(command);
            return commands;
        }

    private:
        void run()
        {
            int fd = accept(m_ListenFd, nullptr, nullptr);
            if (fd < 0)
                return;
            m_ClientFd = fd;
            char buffer[4096];
            while (!m_Stop)
            {
                ssize_t n = recv(fd, buffer, sizeof(buffer), 0);
                if (n <= 0)
                    break;
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Received.append(buffer, n);
                m_Cond.notify_all();
            }
        }

        // Called with m_Mutex held: take the next complete new*Vector out of the received data.
        bool parseCommand(IndiCommand &command)
        {
            static const std::regex start("<(new(Number|Switch|Text)Vector)\\b");
            std::smatch match;
            std::string rest = m_Received.substr(m_Parsed);
            if (!std::regex_search(rest, match, start))
                return false;
            const std::string tag = match[1];
            const size_t begin = m_Parsed + match.position(0);
            const std::string endTag = "</" + tag + ">";
            const size_t end = m_Received.find(endTag, begin);
            if (end == std::string::npos)
                return false;
            const std::string element = m_Received.substr(begin, end + endTag.size() - begin);
            m_Parsed = end + endTag.size();

            static const std::regex deviceAttr("device=['\"]([^'\"]*)['\"]");
            static const std::regex nameAttr("name=['\"]([^'\"]*)['\"]");
            static const std::regex member("<one\\w+\\s+name=['\"]([^'\"]*)['\"][^>]*>([^<]*)<");
            command = IndiCommand();
            command.tag = tag;
            const std::string header = element.substr(0, element.find('>'));
            if (std::regex_search(header, match, deviceAttr))
                command.device = match[1];
            if (std::regex_search(header, match, nameAttr))
                command.name = match[1];
            for (auto it = std::sregex_iterator(element.begin(), element.end(), member); it != std::sregex_iterator(); ++it)
            {
                std::string value = (*it)[2];
                value.erase(0, value.find_first_not_of(" \t\r\n"));
                value.erase(value.find_last_not_of(" \t\r\n") + 1);
                command.elements[(*it)[1]] = value;
            }
            return true;
        }

        int m_ListenFd {-1};
        int m_Port {0};
        std::atomic<int> m_ClientFd {-1};
        std::atomic<bool> m_Stop {false};
        std::thread m_Thread;
        std::mutex m_Mutex;
        std::condition_variable m_Cond;
        std::string m_Received;
        size_t m_Parsed {0};
};

// INDI protocol messages, as a driver sends them.
std::string defText(const std::string &device, const std::string &name,
                    const std::vector<std::pair<std::string, std::string>> &elements)
{
    std::string xml = "<defTextVector device='" + device + "' name='" + name +
                      "' label='" + name + "' group='Main' state='Idle' perm='ro' timeout='60'>\n";
    for (const auto &element : elements)
        xml += "  <defText name='" + element.first + "' label='" + element.first + "'>" + element.second + "</defText>\n";
    return xml + "</defTextVector>\n";
}

std::string driverInfo(const std::string &device, uint32_t interface)
{
    return defText(device, "DRIVER_INFO",
    {
        {"DRIVER_NAME", device}, {"DRIVER_EXEC", "indi_fake"}, {"DRIVER_VERSION", "1.0"},
        {"DRIVER_INTERFACE", std::to_string(interface)}
    });
}

std::string setDriverInterface(const std::string &device, uint32_t interface)
{
    return "<setTextVector device='" + device + "' name='DRIVER_INFO' state='Idle'>\n"
           "  <oneText name='DRIVER_INTERFACE'>" + std::to_string(interface) + "</oneText>\n"
           "</setTextVector>\n";
}

std::string defConnection(const std::string &device, bool connected)
{
    return "<defSwitchVector device='" + device + "' name='CONNECTION' label='Connection' group='Main' "
           "state='Ok' perm='rw' rule='OneOfMany' timeout='60'>\n"
           "  <defSwitch name='CONNECT' label='Connect'>" + std::string(connected ? "On" : "Off") + "</defSwitch>\n"
           "  <defSwitch name='DISCONNECT' label='Disconnect'>" + std::string(connected ? "Off" : "On") + "</defSwitch>\n"
           "</defSwitchVector>\n";
}

std::string setConnection(const std::string &device, bool connected)
{
    return "<setSwitchVector device='" + device + "' name='CONNECTION' state='Ok'>\n"
           "  <oneSwitch name='CONNECT'>" + std::string(connected ? "On" : "Off") + "</oneSwitch>\n"
           "  <oneSwitch name='DISCONNECT'>" + std::string(connected ? "Off" : "On") + "</oneSwitch>\n"
           "</setSwitchVector>\n";
}

struct NumberElement
{
    std::string name;
    double min, max, value;
};

std::string defNumber(const std::string &device, const std::string &name, const std::string &state,
                      const std::vector<NumberElement> &elements)
{
    std::string xml = "<defNumberVector device='" + device + "' name='" + name + "' label='" + name +
                      "' group='Main' state='" + state + "' perm='rw' timeout='60'>\n";
    for (const auto &element : elements)
        xml += "  <defNumber name='" + element.name + "' label='" + element.name + "' format='%.f' min='" +
               std::to_string(element.min) + "' max='" + std::to_string(element.max) + "' step='1'>" +
               std::to_string(element.value) + "</defNumber>\n";
    return xml + "</defNumberVector>\n";
}

std::string setNumber(const std::string &device, const std::string &name, const std::string &state,
                      const std::string &element, double value)
{
    return "<setNumberVector device='" + device + "' name='" + name + "' state='" + state + "'>\n"
           "  <oneNumber name='" + element + "'>" + std::to_string(value) + "</oneNumber>\n"
           "</setNumberVector>\n";
}

std::string defSwitch(const std::string &device, const std::string &name, const std::string &rule,
                      const std::vector<std::pair<std::string, bool>> &elements)
{
    std::string xml = "<defSwitchVector device='" + device + "' name='" + name + "' label='" + name +
                      "' group='Main' state='Idle' perm='rw' rule='" + rule + "' timeout='60'>\n";
    for (const auto &element : elements)
        xml += "  <defSwitch name='" + element.first + "' label='" + element.first + "'>" +
               (element.second ? "On" : "Off") + "</defSwitch>\n";
    return xml + "</defSwitchVector>\n";
}

// Properties of INDI::FocuserInterface, with its default ranges
std::string focuserAbsolutePosition(const std::string &device, double position)
{
    return defNumber(device, "ABS_FOCUS_POSITION", "Ok", {{"FOCUS_ABSOLUTE_POSITION", 0, 100000, position}});
}

std::string focuserRelativePosition(const std::string &device)
{
    return defNumber(device, "REL_FOCUS_POSITION", "Ok", {{"FOCUS_RELATIVE_POSITION", 0, 100000, 0}});
}

std::string focuserMotion(const std::string &device)
{
    return defSwitch(device, "FOCUS_MOTION", "OneOfMany", {{"FOCUS_INWARD", true}, {"FOCUS_OUTWARD", false}});
}

std::string focuserAbort(const std::string &device)
{
    return defSwitch(device, "FOCUS_ABORT_MOTION", "AtMostOne", {{"ABORT", false}});
}

std::string focuserTemperature(const std::string &device, double celsius)
{
    return defNumber(device, "FOCUS_TEMPERATURE", "Ok", {{"TEMPERATURE", -50, 70, celsius}});
}

std::string delDevice(const std::string &device)
{
    return "<delProperty device='" + device + "'/>\n";
}

struct AlpacaReply
{
    int status {0};
    json body;

    int error() const
    {
        return body.value("ErrorNumber", -1);
    }
};

// An Alpaca request, handled as the bridge's HTTP server hands it over.
AlpacaReply alpaca(const std::string &method, const std::string &path, const std::string &body = "")
{
    httplib::Request req;
    req.method = method;
    req.path = path;
    req.body = body;
    httplib::Response res;
    DeviceManager::getInstance()->handleAlpacaRequest(req, res);
    AlpacaReply reply;
    reply.status = res.status;
    reply.body = json::parse(res.body, nullptr, false);
    return reply;
}

// "type/number" of every Alpaca device the bridge serves for the INDI device, e.g. {"camera/0", "telescope/0"}
std::set<std::string> alpacaDevicesOf(const std::string &deviceName)
{
    std::set<std::string> devices;
    auto reply = alpaca("GET", "/management/v1/configureddevices");
    if (!reply.body.contains("Value"))
        return devices;
    for (const auto &device : reply.body["Value"])
    {
        if (device["DeviceName"] == deviceName)
            devices.insert(device["DeviceType"].get<std::string>() + "/" + std::to_string(device["DeviceNumber"].get<int>()));
    }
    return devices;
}

bool waitUntil(const std::function<bool()> &condition)
{
    const auto deadline = std::chrono::steady_clock::now() + kTimeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (condition())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return condition();
}

class AlpacaBridgeTest : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            ASSERT_GT(m_Server.port(), 0);
            m_Client = std::make_shared<AlpacaClient>(DeviceManager::getInstance());
            DeviceManager::getInstance()->setAlpacaClient(m_Client);
            m_Client->setServer("127.0.0.1", m_Server.port());
            ASSERT_TRUE(m_Client->connectServer());
            ASSERT_TRUE(m_Server.waitForClient());
        }

        void TearDown() override
        {
            for (const auto &device : m_Defined)
            {
                m_Server.send(delDevice(device));
                EXPECT_TRUE(waitUntil([&] { return alpacaDevicesOf(device).empty(); })) << device;
            }
            m_Client->disconnectServer();
            DeviceManager::getInstance()->setAlpacaClient(nullptr);
        }

        // Define a device as its driver does at startup. DRIVER_INFO comes last, so all other properties are known
        // to the bridge once it serves the device.
        void defineDevice(const std::string & device, uint32_t interface, const std::string &properties = "",
                          bool connected = true)
        {
            m_Defined.insert(device);
            m_Server.send(defConnection(device, connected) + properties + driverInfo(device, interface));
        }

        // Define a focuser and connect to it as an Alpaca client does. Returns its Alpaca device path.
        std::string connectFocuser(const std::string & device, const std::string & properties, uint32_t interface = 0)
        {
            defineDevice(device, interface ? interface : static_cast<uint32_t>(INDI::BaseDevice::FOCUSER_INTERFACE), properties);
            std::string path;
            waitUntil([&]
            {
                for (const auto &alpacaDevice : alpacaDevicesOf(device))
                {
                    if (alpacaDevice.rfind("focuser/", 0) == 0)
                        path = "/api/v1/" + alpacaDevice;
                }
                return !path.empty();
            });
            if (!path.empty())
            {
                EXPECT_EQ(alpaca("PUT", path + "/connected", "Connected=True").error(), 0);
            }
            return path;
        }

        FakeIndiServer m_Server;
        std::shared_ptr<AlpacaClient> m_Client;
        std::set<std::string> m_Defined;
};

constexpr uint32_t kTelescope = INDI::BaseDevice::TELESCOPE_INTERFACE;
constexpr uint32_t kCamera = INDI::BaseDevice::CCD_INTERFACE;
constexpr uint32_t kFocuser = INDI::BaseDevice::FOCUSER_INTERFACE;

// A driver with two supported interfaces is served as one Alpaca device of each type.
TEST_F(AlpacaBridgeTest, DeviceWithTwoInterfacesIsServedAsTwoAlpacaDevices)
{
    defineDevice("Combo", kTelescope | kCamera);
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Combo").size() == 2; }));
    EXPECT_EQ(alpacaDevicesOf("Combo"), (std::set<std::string> {"camera/0", "telescope/0"}));

    // Each Alpaca device answers on its own type and number
    EXPECT_EQ(alpaca("GET", "/api/v1/telescope/0/name").body["Value"], "Combo");
    EXPECT_EQ(alpaca("GET", "/api/v1/camera/0/name").body["Value"], "Combo");
}

// A driver that adds an interface later (e.g. once it knows the hardware has a focuser) gets the new Alpaca
// device without the existing one changing its number.
TEST_F(AlpacaBridgeTest, InterfaceAddedLaterAddsAlpacaDevice)
{
    defineDevice("Other Mount", kTelescope);
    defineDevice("Growing", kTelescope);
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Growing").size() == 1; }));
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Other Mount").size() == 1; }));
    const std::set<std::string> otherBefore = alpacaDevicesOf("Other Mount");
    const std::set<std::string> growingBefore = alpacaDevicesOf("Growing");

    m_Server.send(setDriverInterface("Growing", kTelescope | kCamera));
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Growing").size() == 2; }));

    std::set<std::string> growingAfter = alpacaDevicesOf("Growing");
    EXPECT_EQ(growingAfter.count(*growingBefore.begin()), 1u) << "the telescope kept its number";
    EXPECT_EQ(growingAfter.count("camera/0"), 1u);
    EXPECT_EQ(alpacaDevicesOf("Other Mount"), otherBefore);
}

// Removing the INDI device removes all of its Alpaca devices and frees their numbers.
TEST_F(AlpacaBridgeTest, RemovedDeviceRemovesAllItsAlpacaDevices)
{
    defineDevice("Combo", kTelescope | kCamera);
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Combo").size() == 2; }));

    m_Server.send(delDevice("Combo"));
    m_Defined.erase("Combo");
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Combo").empty(); }));
    EXPECT_EQ(alpaca("GET", "/api/v1/camera/0/name").status, 404);
    EXPECT_EQ(alpaca("GET", "/api/v1/telescope/0/name").status, 404);

    defineDevice("Next", kCamera);
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Next").size() == 1; }));
    EXPECT_EQ(alpacaDevicesOf("Next"), (std::set<std::string> {"camera/0"}));
}

// A focuser is served as an Alpaca focuser.
TEST_F(AlpacaBridgeTest, FocuserIsServedAsAlpacaFocuser)
{
    defineDevice("Focuser", kFocuser, focuserAbsolutePosition("Focuser", 50000));
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Focuser").size() == 1; }));
    EXPECT_EQ(alpacaDevicesOf("Focuser"), (std::set<std::string> {"focuser/0"}));
    EXPECT_EQ(alpaca("GET", "/api/v1/focuser/0/name").body["Value"], "Focuser");
    EXPECT_EQ(alpaca("GET", "/api/v1/focuser/0/interfaceversion").body["Value"], 3);
    EXPECT_EQ(alpaca("GET", "/api/v1/focuser/0/supportedactions").body["Value"], json::array());
}

// The focuser port of a mount is served as an Alpaca focuser next to the telescope, with its own unique ID.
TEST_F(AlpacaBridgeTest, MountWithFocuserPortIsServedAsTelescopeAndFocuser)
{
    defineDevice("Mount", kTelescope | kFocuser, focuserAbsolutePosition("Mount", 50000));
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Mount").size() == 2; }));
    EXPECT_EQ(alpacaDevicesOf("Mount"), (std::set<std::string> {"focuser/0", "telescope/0"}));

    std::set<std::string> uniqueIDs;
    const AlpacaReply reply = alpaca("GET", "/management/v1/configureddevices");
    for (const auto &device : reply.body["Value"])
        uniqueIDs.insert(device["UniqueID"].get<std::string>());
    EXPECT_EQ(uniqueIDs.size(), 2u);
}

// Members other than the common ones need the Alpaca client to connect first.
TEST_F(AlpacaBridgeTest, FocuserIsNotConnectedUntilTheClientConnects)
{
    defineDevice("Focuser", kFocuser, focuserAbsolutePosition("Focuser", 50000));
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Focuser").size() == 1; }));
    const std::string path = "/api/v1/focuser/0";

    EXPECT_EQ(alpaca("GET", path + "/connected").body["Value"], false);
    EXPECT_EQ(alpaca("GET", path + "/position").error(), 0x407);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=100").error(), 0x407);

    // The INDI device is connected already: nothing is sent to it
    EXPECT_EQ(alpaca("PUT", path + "/connected", "Connected=True").error(), 0);
    EXPECT_TRUE(m_Server.drainCommands().empty());
    EXPECT_EQ(alpaca("GET", path + "/connected").body["Value"], true);
    EXPECT_EQ(alpaca("GET", path + "/position").body["Value"], 50000);

    EXPECT_EQ(alpaca("PUT", path + "/connected", "Connected=False").error(), 0);
    EXPECT_EQ(alpaca("GET", path + "/connected").body["Value"], false);
    EXPECT_EQ(alpaca("GET", path + "/position").error(), 0x407);
}

// Connecting connects the INDI device if it is not connected. Disconnecting does not disconnect it, as the same
// INDI device may also be the mount of a mount with a focuser port.
TEST_F(AlpacaBridgeTest, FocuserConnectConnectsIndiDeviceButDisconnectLeavesItConnected)
{
    defineDevice("Mount", kTelescope | kFocuser, focuserAbsolutePosition("Mount", 50000), false);
    ASSERT_TRUE(waitUntil([] { return alpacaDevicesOf("Mount").size() == 2; }));
    const std::string path = "/api/v1/focuser/0";

    EXPECT_EQ(alpaca("PUT", path + "/connected", "Connected=True").error(), 0);
    IndiCommand command;
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.tag, "newSwitchVector");
    EXPECT_EQ(command.name, "CONNECTION");
    EXPECT_EQ(command.elements["CONNECT"], "On");
    EXPECT_NE(command.elements["DISCONNECT"], "On");

    m_Server.send(setConnection("Mount", true));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/connected").body["Value"] == true; }));

    EXPECT_EQ(alpaca("PUT", path + "/connected", "Connected=False").error(), 0);
    EXPECT_TRUE(m_Server.drainCommands().empty()) << "the INDI device must stay connected";
}

// An absolute move: IsMoving is true from the moment Move returns, before the driver reports the move busy, and
// Position keeps the driver's position until the driver updates it.
TEST_F(AlpacaBridgeTest, FocuserAbsoluteMove)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000) +
                                            focuserRelativePosition("Focuser") + focuserMotion("Focuser"));
    ASSERT_FALSE(path.empty());

    EXPECT_EQ(alpaca("GET", path + "/absolute").body["Value"], true);
    EXPECT_EQ(alpaca("GET", path + "/maxstep").body["Value"], 100000);
    EXPECT_EQ(alpaca("GET", path + "/maxincrement").body["Value"], 100000);
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], false);

    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=12000").error(), 0);
    IndiCommand command;
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.tag, "newNumberVector");
    EXPECT_EQ(command.name, "ABS_FOCUS_POSITION");
    ASSERT_EQ(command.elements.count("FOCUS_ABSOLUTE_POSITION"), 1u);
    EXPECT_EQ(std::stod(command.elements["FOCUS_ABSOLUTE_POSITION"]), 12000);
    EXPECT_TRUE(m_Server.drainCommands().empty()) << "an absolute move sends nothing else";

    // The driver has not answered yet
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], true);
    EXPECT_EQ(alpaca("GET", path + "/position").body["Value"], 50000);

    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Busy", "FOCUS_ABSOLUTE_POSITION", 30000));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/position").body["Value"] == 30000; }));
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], true);

    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Ok", "FOCUS_ABSOLUTE_POSITION", 12000));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/ismoving").body["Value"] == false; }));
    EXPECT_EQ(alpaca("GET", path + "/position").body["Value"], 12000);
}

// A move the driver ends at once is reported ok at the target, without busy. A failed move is reported alert.
TEST_F(AlpacaBridgeTest, FocuserMoveEndsOnImmediateOkOrAlert)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000) +
                                            focuserTemperature("Focuser", 10));
    ASSERT_FALSE(path.empty());
    IndiCommand command;

    // A position update the driver sent before it received the move, ok at the old position, does not end the
    // move. The temperature update after it shows when the bridge has seen it.
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=50100").error(), 0);
    ASSERT_TRUE(m_Server.nextCommand(command));
    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Ok", "FOCUS_ABSOLUTE_POSITION", 50000));
    m_Server.send(setNumber("Focuser", "FOCUS_TEMPERATURE", "Ok", "TEMPERATURE", 11));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/temperature").body["Value"] == 11.0; }));
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], true);

    // The move to 50100 ends at once: ok at the target, without busy
    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Ok", "FOCUS_ABSOLUTE_POSITION", 50100));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/position").body["Value"] == 50100; }));
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], false);

    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=60000").error(), 0);
    ASSERT_TRUE(m_Server.nextCommand(command));
    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Busy", "FOCUS_ABSOLUTE_POSITION", 55000));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/position").body["Value"] == 55000; }));
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], true);

    // The move fails half way
    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Alert", "FOCUS_ABSOLUTE_POSITION", 55000));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/ismoving").body["Value"] == false; }));
}

// A move started by another INDI client is reported as moving.
TEST_F(AlpacaBridgeTest, FocuserMoveByAnotherClientIsMoving)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000));
    ASSERT_FALSE(path.empty());
    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Busy", "FOCUS_ABSOLUTE_POSITION", 51000));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/ismoving").body["Value"] == true; }));
    m_Server.send(setNumber("Focuser", "ABS_FOCUS_POSITION", "Ok", "FOCUS_ABSOLUTE_POSITION", 52000));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/ismoving").body["Value"] == false; }));
}

// A target outside the focuser's range, or a malformed one, is refused and nothing reaches the driver.
TEST_F(AlpacaBridgeTest, FocuserRefusesInvalidMoves)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000));
    ASSERT_FALSE(path.empty());

    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=100001").error(), 0x401);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=-1").error(), 0x401);
    EXPECT_EQ(alpaca("PUT", path + "/move", "").status, 400);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=abc").status, 400);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=12.5").status, 400);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=99999999999").status, 400);
    EXPECT_EQ(alpaca("GET", path + "/move").status, 400);
    EXPECT_TRUE(m_Server.drainCommands().empty());
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], false);
}

// A relative focuser moves by signed steps: the direction is set, then the number of steps.
TEST_F(AlpacaBridgeTest, FocuserRelativeMove)
{
    const std::string path = connectFocuser("Focuser", focuserRelativePosition("Focuser") + focuserMotion("Focuser"));
    ASSERT_FALSE(path.empty());

    EXPECT_EQ(alpaca("GET", path + "/absolute").body["Value"], false);
    EXPECT_EQ(alpaca("GET", path + "/position").error(), 0x400);
    EXPECT_EQ(alpaca("GET", path + "/maxincrement").body["Value"], 100000);

    IndiCommand command;
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=-300").error(), 0);
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.name, "FOCUS_MOTION");
    EXPECT_EQ(command.elements["FOCUS_INWARD"], "On");
    EXPECT_NE(command.elements["FOCUS_OUTWARD"], "On");
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.name, "REL_FOCUS_POSITION");
    EXPECT_EQ(std::stod(command.elements["FOCUS_RELATIVE_POSITION"]), 300);
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], true);
    m_Server.send(setNumber("Focuser", "REL_FOCUS_POSITION", "Busy", "FOCUS_RELATIVE_POSITION", 300));
    m_Server.send(setNumber("Focuser", "REL_FOCUS_POSITION", "Ok", "FOCUS_RELATIVE_POSITION", 300));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/ismoving").body["Value"] == false; }));

    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=200").error(), 0);
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.name, "FOCUS_MOTION");
    EXPECT_NE(command.elements["FOCUS_INWARD"], "On");
    EXPECT_EQ(command.elements["FOCUS_OUTWARD"], "On");
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.name, "REL_FOCUS_POSITION");
    EXPECT_EQ(std::stod(command.elements["FOCUS_RELATIVE_POSITION"]), 200);
    m_Server.send(setNumber("Focuser", "REL_FOCUS_POSITION", "Ok", "FOCUS_RELATIVE_POSITION", 200));
    ASSERT_TRUE(waitUntil([&] { return alpaca("GET", path + "/ismoving").body["Value"] == false; }));

    // No move, and too large a move
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=0").error(), 0);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=100001").error(), 0x401);
    EXPECT_TRUE(m_Server.drainCommands().empty());
}

// A focuser that moves only by direction and time cannot be moved by steps. FOCUS_MOTION would start an open-loop
// move on it, so it must not be sent.
TEST_F(AlpacaBridgeTest, FocuserWithoutStepsIsNeverSentMotion)
{
    const std::string path = connectFocuser("DC Focuser", focuserMotion("DC Focuser"));
    ASSERT_FALSE(path.empty());

    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=-300").error(), 0x400);
    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=300").error(), 0x400);
    EXPECT_EQ(alpaca("GET", path + "/maxstep").error(), 0x400);
    EXPECT_TRUE(m_Server.drainCommands().empty());
}

// Halt aborts the move and ends it.
TEST_F(AlpacaBridgeTest, FocuserHalt)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000) + focuserAbort("Focuser"));
    ASSERT_FALSE(path.empty());
    IndiCommand command;

    EXPECT_EQ(alpaca("PUT", path + "/move", "Position=10000").error(), 0);
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(alpaca("PUT", path + "/halt").error(), 0);
    ASSERT_TRUE(m_Server.nextCommand(command));
    EXPECT_EQ(command.tag, "newSwitchVector");
    EXPECT_EQ(command.name, "FOCUS_ABORT_MOTION");
    EXPECT_EQ(command.elements["ABORT"], "On");
    EXPECT_EQ(alpaca("GET", path + "/ismoving").body["Value"], false);
}

// Halt on a focuser that cannot abort is not implemented.
TEST_F(AlpacaBridgeTest, FocuserHaltWithoutAbort)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000));
    ASSERT_FALSE(path.empty());
    EXPECT_EQ(alpaca("PUT", path + "/halt").error(), 0x400);
    EXPECT_TRUE(m_Server.drainCommands().empty());
}

// Temperature comes from FOCUS_TEMPERATURE. Step size and temperature compensation have no INDI property.
TEST_F(AlpacaBridgeTest, FocuserTemperatureAndUnsupportedMembers)
{
    const std::string path = connectFocuser("Focuser", focuserAbsolutePosition("Focuser", 50000) +
                                            focuserTemperature("Focuser", 7.5));
    ASSERT_FALSE(path.empty());
    EXPECT_DOUBLE_EQ(alpaca("GET", path + "/temperature").body["Value"].get<double>(), 7.5);
    EXPECT_EQ(alpaca("GET", path + "/stepsize").error(), 0x400);
    EXPECT_EQ(alpaca("GET", path + "/tempcompavailable").body["Value"], false);
    EXPECT_EQ(alpaca("GET", path + "/tempcomp").body["Value"], false);
    EXPECT_EQ(alpaca("PUT", path + "/tempcomp", "TempComp=True").error(), 0x400);
    EXPECT_EQ(alpaca("PUT", path + "/commandblind", "Command=X&Raw=True").error(), 0x400);
    EXPECT_TRUE(m_Server.drainCommands().empty());

    const std::string other = connectFocuser("No Sensor", focuserAbsolutePosition("No Sensor", 0));
    ASSERT_FALSE(other.empty());
    EXPECT_EQ(alpaca("GET", other + "/temperature").error(), 0x400);
}

} // namespace

int main(int argc, char **argv)
{
    // The bridge is a client and saves no configuration, but never let anything reach the user's ~/.indi.
    char homeTemplate[] = "/tmp/test_alpaca_bridge_home_XXXXXX";
    const char *home = mkdtemp(homeTemplate);
    if (home)
        setenv("HOME", home, 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();
    if (home)
        rmdir(home);
    return rc;
}
