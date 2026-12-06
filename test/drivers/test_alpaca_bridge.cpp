/*
    Tests for the INDI Alpaca Server bridge (indi_alpaca_server), which serves INDI devices to ASCOM Alpaca clients.

    The bridge is an INDI client. Here it connects to a fake INDI server on 127.0.0.1 that defines the device
    properties as an INDI driver does and records every new*Vector the bridge sends. Alpaca requests are handed to
    the bridge's request handler directly, as its HTTP server does, so no HTTP port is opened.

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

std::string delDevice(const std::string &device)
{
    return "<delProperty device='" + device + "'/>\n";
}

struct AlpacaReply
{
    int status {0};
    json body;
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

        // Define a device as its driver does at startup
        void defineDevice(const std::string &device, uint32_t interface, const std::string &properties = "")
        {
            m_Defined.insert(device);
            m_Server.send(driverInfo(device, interface) + defConnection(device, true) + properties);
        }

        FakeIndiServer m_Server;
        std::shared_ptr<AlpacaClient> m_Client;
        std::set<std::string> m_Defined;
};

constexpr uint32_t kTelescope = INDI::BaseDevice::TELESCOPE_INTERFACE;
constexpr uint32_t kCamera = INDI::BaseDevice::CCD_INTERFACE;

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
