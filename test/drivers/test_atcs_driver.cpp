/*
    The ATCS driver against a fake controller on a pseudo terminal.

    Connecting and loading a configuration must not move the mount, and a config
    load must not rewrite PEC or the slew/view rate when the controller already
    reports that value.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <mutex>
#if defined(__APPLE__) || defined(__OpenBSD__) || defined(__NetBSD__)
#include <util.h>
#elif defined(__FreeBSD__)
#include <libutil.h>
#else
#include <pty.h>
#endif
#include <string>
#include <utility>
#include <sys/select.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "indilogger.h"
#include "lilxml.h"
#include "drivers/telescope/atcl_commands.h"
#include "drivers/telescope/atcl_format.h"
#include "drivers/telescope/atcl_steps.h"
#include "drivers/telescope/atcs_driver.h"

namespace
{

const char *DEVICE_NAME = "Mock ATCS";

struct AtclCommand
{
    std::string mnemonic;
    std::string param;
};

bool isMotion(const std::string &mnemonic)
{
    // GoTo, park (including mark-park), manual motion, and home.
    return mnemonic == "GTrn" || mnemonic == "CStr" || mnemonic == "CStd" || mnemonic == "GTop" || mnemonic == "AMpp" ||
           mnemonic == "KSpu" || mnemonic == "KSpd" || mnemonic == "KSpl" || mnemonic == "KSpr" || mnemonic == "AHsk" ||
           mnemonic == "AHds" || mnemonic == "AFhi" || mnemonic == "AFcn" || mnemonic == "AFlp" || mnemonic == "AFsp" ||
           mnemonic == "AFlz" || mnemonic == "ACrn";
}

std::string describe(const std::vector<AtclCommand> &commands)
{
    std::string text;
    for (const auto &command : commands)
    {
        text += " ";
        text += command.mnemonic;
        if (!command.param.empty())
        {
            text += "=";
            text += command.param;
        }
    }
    return text;
}

// Fake PrimeTCS-Ui. Reply shapes are taken from ATCL2_Client240605.xlsx, the
// PrimeTCS-Ui sheets named in atcl_commands.h, and from the session bytes in
// atcl_session.h. A getter answer is the data text ended by ';'. A setter answer
// is the single ack byte 0x8F. 0xB1 is enter. Firmware "4.00.103" and model
// "PrimeTCS-Ui" are the values that sheet reports for this controller.
// Getters used during connect and config load return data. Everything else is
// acknowledged.
class FakeATCS
{
    public:
        FakeATCS()
        {
            if (openpty(&m_Master, &m_Slave, nullptr, nullptr, nullptr) != 0)
                return;
            makeRaw(m_Master);
            makeRaw(m_Slave);
            m_Thread = std::thread(&FakeATCS::serve, this);
        }

        ~FakeATCS()
        {
            m_Stop = true;
            if (m_Thread.joinable())
                m_Thread.join();
            if (m_Slave >= 0)
                close(m_Slave);
            if (m_Master >= 0)
                close(m_Master);
        }

        std::string port() const
        {
            const char *name = (m_Slave >= 0) ? ttyname(m_Slave) : nullptr;
            return name != nullptr ? name : "";
        }

        void setPec(const std::string &enabled, const std::string &trained)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Pec = enabled;
            m_Trained = trained;
            m_AnswerTrained = true;
        }

        void omitPecTrained()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_AnswerTrained = false;
        }

        void setSlew(const std::string &slew, const std::string &viewIndex)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Slew = slew;
            m_View = viewIndex;
        }

        std::vector<AtclCommand> commands()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            return m_Commands;
        }

        void clear()
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Commands.clear();
        }

        /* The next commands with this mnemonic are answered with NACK and are not stored. */
        void rejectMnemonic(const std::string &mnemonic)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_Reject = mnemonic;
        }

        void setQuickKey(int index, const std::string &value)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            if (index >= 0 && index < 7)
                m_Quick[index] = value;
        }

        /* KGq1 returns this text instead of the stored slot, including an empty string. */
        void setQuickKeyRead(const std::string &value)
        {
            std::lock_guard<std::mutex> lock(m_Mutex);
            m_QuickRead = value;
            m_QuickReadOn = true;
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
            std::string received;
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
                received.append(chunk, n);

                while (true)
                {
                    const size_t bang = received.find('!');
                    const size_t semi = received.find(';');
                    if (bang == std::string::npos || semi == std::string::npos || bang > semi)
                    {
                        if (bang == std::string::npos && !received.empty() &&
                                static_cast<unsigned char>(received[0]) == 0xB1)
                        {
                            received.erase(0, 1);
                            const unsigned char ack = 0x8F;
                            if (write(m_Master, &ack, 1) < 0)
                                return;
                            continue;
                        }
                        if (bang == std::string::npos && received.size() > 64)
                            received.clear();
                        break;
                    }
                    const std::string body = received.substr(bang + 1, semi - bang - 1);
                    received.erase(0, semi + 1);
                    if (body.size() >= 4)
                        answer(body);
                }
            }
        }

        void answer(const std::string &body)
        {
            const std::string mnemonic = body.substr(0, 4);
            std::string param;
            char echo = 0;
            bool sequenced = false;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                sequenced = m_Sequenced;
            }
            if (sequenced && body.size() > 4 && std::isupper(static_cast<unsigned char>(body.back())))
            {
                echo = body.back();
                param = body.substr(4, body.size() - 5);
            }
            else if (body.size() > 4)
                param = body.substr(4);

            std::string data;
            bool isData = false;
            bool reject = false;
            {
                std::lock_guard<std::mutex> lock(m_Mutex);
                m_Commands.push_back({mnemonic, param});
                reject = !m_Reject.empty() && mnemonic == m_Reject;
                if (mnemonic == "QEps")
                    m_Sequenced = true;
                else if (mnemonic == "MSpe")
                    m_Pec = param;
                else if (mnemonic == "KSsl")
                    m_Slew = "Yes";
                else if (mnemonic == "KCsl")
                    m_Slew = "No";
                else if (mnemonic == "KScv")
                    m_View = param;
                else if (mnemonic == "MSsx")
                    m_StepsX = param;
                else if (mnemonic == "MSsy")
                    m_StepsY = param;
                else if (!reject && mnemonic.size() == 4 && mnemonic.compare(0, 3, "KSq") == 0 &&
                         mnemonic[3] >= '1' && mnemonic[3] <= '7')
                    m_Quick[mnemonic[3] - '1'] = param;

                if (reject)
                {
                    /* A refused command is not stored, so a getter does not echo a setter that was NACK'd. */
                }
                else if (mnemonic == "QGps")
                    data = "No", isData = true;
                else if (mnemonic == "HGfv")
                    data = "4.00.103", isData = true;
                else if (mnemonic == "HGsm")
                    data = "PrimeTCS-Ui", isData = true;
                else if (mnemonic == "MGpe")
                    data = m_Pec, isData = true;
                else if (mnemonic == "MGpt" && m_AnswerTrained)
                    data = m_Trained, isData = true;
                else if (mnemonic == "KGsl")
                    data = m_Slew, isData = true;
                else if (mnemonic == "KGcv")
                    data = m_View, isData = true;
                else if (mnemonic == "AGas")
                    data = "NotAligned", isData = true;
                else if (mnemonic == "RGtr")
                    data = "Drift", isData = true;
                else if (mnemonic == "AGak")
                    data = "No", isData = true;
                else if (mnemonic == "QGva")
                    data = "No", isData = true;
                else if (mnemonic == "QGct")
                    data = "Yes", isData = true;
                else if (mnemonic == "CGcf")
                    data = "Precise", isData = true;
                else if (mnemonic == "PGep")
                    data = "Now", isData = true;
                else if (mnemonic == "MGsx")
                    data = m_StepsX, isData = true;
                else if (mnemonic == "MGsy")
                    data = m_StepsY, isData = true;
                else if (mnemonic.size() == 4 && mnemonic.compare(0, 3, "KGq") == 0 && mnemonic[3] >= '1' &&
                         mnemonic[3] <= '7')
                {
                    const int slot = mnemonic[3] - '1';
                    if (slot == 0 && m_QuickReadOn)
                        data = m_QuickRead;
                    else
                        data = m_Quick[slot];
                    isData = !data.empty();
                }
                else
                {
                    /* Pointing getters are plain numbers. A setter's text is what its getter returns. */
                    for (int i = 0; i < atcl::kSetupFieldCount; ++i)
                    {
                        const atcl::SetupField &field = atcl::kSetupFields[i];
                        if (std::strcmp(field.property, "ATCS_POINTING_TERMS") != 0)
                            continue;
                        if (mnemonic == field.setMnem)
                            m_PointingValue[i] = param;
                        if (mnemonic == field.getMnem)
                        {
                            data = m_PointingValue[i].empty() ? "0" : m_PointingValue[i];
                            isData = true;
                            break;
                        }
                    }
                }
            }

            if (reject)
            {
                const unsigned char nack = 0xA5;
                if (write(m_Master, &nack, 1) < 0)
                    return;
            }
            else if (isData)
            {
                std::string reply = data;
                if (echo != 0)
                    reply.push_back(echo);
                reply.push_back(';');
                if (write(m_Master, reply.data(), reply.size()) < 0)
                    return;
            }
            else
            {
                const unsigned char ack = 0x8F;
                if (write(m_Master, &ack, 1) < 0)
                    return;
            }
        }

        int m_Master {-1};
        int m_Slave {-1};
        std::thread m_Thread;
        std::atomic<bool> m_Stop {false};
        std::mutex m_Mutex;
        bool m_Sequenced {false};
        std::string m_Pec {"No"};
        std::string m_Trained {"No"};
        bool m_AnswerTrained {true};
        std::string m_Slew {"No"};
        std::string m_View {"3"};
        /* PrimeTCS-Ui 4.00.103 settings save: KSq1..7. The driver only uses slot 1. */
        std::string m_Quick[7] {"DriftToggle", "GoToLast", "Mark", "Return", "TimeStamp", "GoToAnchor", "CalFromEnc"};
        std::string m_QuickRead;
        bool m_QuickReadOn {false};
        /* Comma thousands, the shape MGsx uses in a Maestro settings file. */
        std::string m_StepsX {"48,384,000"};
        std::string m_StepsY {"48,384,000"};
        /* Empty until a pointing setter stores the text its getter should return. */
        std::string m_PointingValue[atcl::kSetupFieldCount];
        std::string m_Reject;
        std::vector<AtclCommand> m_Commands;
};

class ATCSUnderTest : public ATCS
{
    public:
        ATCSUnderTest()
        {
            setDeviceName(DEVICE_NAME);
            ISGetProperties(nullptr);
        }

        bool connectTo(const std::string &port)
        {
            std::vector<char> portText(port.begin(), port.end());
            portText.push_back('\0');
            char portName[] = "PORT";
            char *texts[1] = {portText.data()};
            char *textNames[1] = {portName};
            ISNewText(getDeviceName(), "DEVICE_PORT", texts, textNames, 1);

            ISState searchStates[2] = {ISS_OFF, ISS_ON};
            char enabled[] = "INDI_ENABLED";
            char disabled[] = "INDI_DISABLED";
            char *searchNames[2] = {enabled, disabled};
            ISNewSwitch(getDeviceName(), "DEVICE_AUTO_SEARCH", searchStates, searchNames, 2);

            ISState connectState[1] = {ISS_ON};
            char connect[] = "CONNECT";
            char *connectNames[1] = {connect};
            ISNewSwitch(getDeviceName(), "CONNECTION", connectState, connectNames, 1);
            return isConnected();
        }

        void loadConfiguration()
        {
            ISState states[1] = {ISS_ON};
            char load[] = "CONFIG_LOAD";
            char *names[1] = {load};
            ISNewSwitch(getDeviceName(), "CONFIG_PROCESS", states, names, 1);
        }

        int publishedSlewIndex() const
        {
            return SlewRateSP.findOnSwitchIndex();
        }

        bool publishedPecOn() const
        {
            return PECStateSP[PEC_ON].getState() == ISS_ON;
        }

        using INDI::Telescope::TrackState;
        using ATCS::publishedStatusSteps;
        using ATCS::publishedMotorValueSteps;
        using ATCS::publishedMotorState;
        using ATCS::publishedDrift;
        using ATCS::publishedDriftResult;
        using ATCS::publishedDriftResultState;
};

std::string configFile()
{
    return "/tmp/test_atcs_driver_" + std::to_string(getpid()) + "_config.xml";
}

void writeSwitch(std::ostream &out, const char *name, const char *on, const std::vector<const char *> &elements)
{
    out << "<newSwitchVector device='" << DEVICE_NAME << "' name='" << name << "'>\n";
    for (const char *element : elements)
        out << "  <oneSwitch name='" << element << "'>" << (std::strcmp(element, on) == 0 ? "On" : "Off")
            << "</oneSwitch>\n";
    out << "</newSwitchVector>\n";
}

// A saved configuration like the one the driver writes itself.
void writeConfiguration(const std::string &port, bool pecOn, const char *slewOn)
{
    std::ofstream config(configFile());
    config << "<INDIDriver>\n";
    config << "<newTextVector device='" << DEVICE_NAME << "' name='DEVICE_PORT'>\n";
    config << "  <oneText name='PORT'>" << port << "</oneText>\n";
    config << "</newTextVector>\n";
    writeSwitch(config, "CONNECTION_MODE", "CONNECTION_SERIAL", {"CONNECTION_SERIAL", "CONNECTION_TCP"});
    writeSwitch(config, "DEVICE_BAUD_RATE", "115200",
    {"1200", "2400", "4800", "9600", "19200", "38400", "57600", "115200", "230400"});
    writeSwitch(config, "DEVICE_AUTO_SEARCH", "INDI_DISABLED", {"INDI_ENABLED", "INDI_DISABLED"});
    writeSwitch(config, "PEC", pecOn ? "PEC ON" : "PEC OFF", {"PEC OFF", "PEC ON"});
    writeSwitch(config, "TELESCOPE_SLEW_RATE", slewOn, {"1x", "2x", "3x", "4x", "5x"});
    config << "</INDIDriver>\n";
}

std::vector<AtclCommand> matching(const std::vector<AtclCommand> &commands, const std::vector<std::string> &mnemonics)
{
    std::vector<AtclCommand> found;
    for (const auto &command : commands)
    {
        for (const auto &mnemonic : mnemonics)
        {
            if (command.mnemonic == mnemonic)
                found.push_back(command);
        }
    }
    return found;
}

std::vector<AtclCommand> motionCommands(const std::vector<AtclCommand> &commands)
{
    std::vector<AtclCommand> found;
    for (const auto &command : commands)
    {
        if (isMotion(command.mnemonic))
            found.push_back(command);
    }
    return found;
}

int countMnemonic(const std::vector<AtclCommand> &commands, const char *mnemonic)
{
    int count = 0;
    for (const auto &command : commands)
    {
        if (command.mnemonic == mnemonic)
            ++count;
    }
    return count;
}

bool readBackAfterSet(const std::vector<AtclCommand> &commands, const char *setMnem, const char *getMnem)
{
    bool sawSet = false;
    for (const auto &command : commands)
    {
        if (command.mnemonic == setMnem)
            sawSet = true;
        else if (sawSet && command.mnemonic == getMnem)
            return true;
    }
    return false;
}

void setMotorSteps(ATCSUnderTest &driver, double x, double y)
{
    double values[2] = {x, y};
    char xName[] = "STEPS_X";
    char yName[] = "STEPS_Y";
    char *names[2] = {xName, yName};
    ISNewNumber(driver.getDeviceName(), "ATCS_MOTOR_VALUES", values, names, 2);
}

void setDrift(ATCSUnderTest &driver, double driftX, double driftY)
{
    double values[2] = {driftX, driftY};
    char dx[] = "DRIFT_X";
    char dy[] = "DRIFT_Y";
    char *names[2] = {dx, dy};
    ISNewNumber(driver.getDeviceName(), "ATCS_DRIFT_TRIM", values, names, 2);
}

void armSetup(ATCSUnderTest &driver)
{
    ISState states[2] = {ISS_OFF, ISS_ON};
    char off[] = "NO";
    char on[] = "ARM";
    char *names[2] = {off, on};
    ISNewSwitch(driver.getDeviceName(), "ATCS_SETUP_ARM", states, names, 2);
}

void setPointingTerms(ATCSUnderTest &driver, const std::vector<std::pair<const char *, double>> &terms)
{
    double values[32];
    char storage[32][8];
    char *names[32];
    const int n = static_cast<int>(terms.size());
    for (int i = 0; i < n; ++i)
    {
        values[i] = terms[i].second;
        std::snprintf(storage[i], sizeof(storage[i]), "%s", terms[i].first);
        names[i] = storage[i];
    }
    ISNewNumber(driver.getDeviceName(), "ATCS_POINTING_TERMS", values, names, n);
}

std::string commandParam(const std::vector<AtclCommand> &commands, const char *mnemonic)
{
    for (const auto &command : commands)
    {
        if (command.mnemonic == mnemonic)
            return command.param;
    }
    return {};
}

std::string pointingFile()
{
    return "/tmp/test_atcs_driver_" + std::to_string(getpid()) + "_pointing.txt";
}

void setPointingPath(ATCSUnderTest &driver, const std::string &path)
{
    std::vector<char> text(path.begin(), path.end());
    text.push_back('\0');
    char element[] = "PATH";
    char *texts[1] = {text.data()};
    char *names[1] = {element};
    ISNewText(driver.getDeviceName(), "ATCS_POINTING_FILE", texts, names, 1);
}

void loadPointingFile(ATCSUnderTest &driver)
{
    ISState states[2] = {ISS_OFF, ISS_ON};
    char save[] = "SAVE";
    char load[] = "LOAD";
    char *names[2] = {save, load};
    ISNewSwitch(driver.getDeviceName(), "ATCS_POINTING_FILE_ACTION", states, names, 2);
}

} // namespace

// The saved PEC playback and view rate are what the controller already reports.
TEST(ATCSDriverTest, connectAndConfigLoadDoNotMoveOrRewrite)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    mount.setPec("No", "No");
    mount.setSlew("No", "3");
    writeConfiguration(mount.port(), false, "3x");

    ATCSUnderTest driver;
    const bool connected = driver.connectTo(mount.port());
    const std::vector<AtclCommand> duringConnect = mount.commands();
    mount.clear();
    driver.loadConfiguration();
    const std::vector<AtclCommand> duringLoad = mount.commands();

    ASSERT_TRUE(connected);
    std::vector<AtclCommand> duringSession = duringConnect;
    duringSession.insert(duringSession.end(), duringLoad.begin(), duringLoad.end());
    const std::vector<AtclCommand> motion = motionCommands(duringSession);
    EXPECT_TRUE(motion.empty()) << "Motion command(s) during connect/config load:" << describe(motion);

    const std::vector<AtclCommand> reads = matching(duringLoad, {"MGpe", "KGsl", "KGcv"});
    EXPECT_GE(reads.size(), 3u) << "Config load did not read PEC and the slew/view rate:" << describe(duringLoad);

    const std::vector<AtclCommand> writes = matching(duringLoad, {"MSpe", "KSsl", "KCsl", "KScv"});
    EXPECT_TRUE(writes.empty()) << "Unchanged PEC or slew/view rate was rewritten:" << describe(writes);
    EXPECT_TRUE(matching(duringSession, {"KSq1", "KSq2", "KSq3", "KSq4", "KSq5", "KSq6", "KSq7"}).empty())
            << "Connect or config load wrote a quick key:" << describe(duringSession);

    EXPECT_FALSE(driver.publishedPecOn());
    EXPECT_EQ(driver.publishedSlewIndex(), 2);
    EXPECT_TRUE(matching(duringSession, {"MSsx", "MSsy"}).empty())
            << "Connect or config load wrote steps/rev:" << describe(duringSession);
}

// A different saved value is still written. The skip is a compare, not "never write".
TEST(ATCSDriverTest, configLoadWritesPecAndSlewWhenTheyDiffer)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    mount.setPec("No", "Yes");
    mount.setSlew("No", "3");
    writeConfiguration(mount.port(), true, "1x");

    ATCSUnderTest driver;
    const bool connected = driver.connectTo(mount.port());
    mount.clear();
    driver.loadConfiguration();
    const std::vector<AtclCommand> duringLoad = mount.commands();

    ASSERT_TRUE(connected);
    const std::vector<AtclCommand> motion = motionCommands(duringLoad);
    EXPECT_TRUE(motion.empty()) << "Motion command(s) during config load:" << describe(motion);

    const std::vector<AtclCommand> pec = matching(duringLoad, {"MSpe"});
    ASSERT_EQ(pec.size(), 1u) << describe(duringLoad);
    EXPECT_EQ(pec[0].param, "Yes");

    const std::vector<AtclCommand> clearSlew = matching(duringLoad, {"KCsl"});
    const std::vector<AtclCommand> view = matching(duringLoad, {"KScv"});
    EXPECT_EQ(clearSlew.size(), 1u) << describe(duringLoad);
    ASSERT_EQ(view.size(), 1u) << describe(duringLoad);
    EXPECT_EQ(view[0].param, "1");

    EXPECT_TRUE(driver.publishedPecOn());
    EXPECT_EQ(driver.publishedSlewIndex(), 0);
    EXPECT_TRUE(matching(duringLoad, {"KSq1", "KSq2", "KSq3", "KSq4", "KSq5", "KSq6", "KSq7"}).empty())
            << "Config load wrote a quick key:" << describe(duringLoad);
}

// 48,384,000 steps/rev running 0.4% fast: round(48384000 / 1.004) = 48191235.
// Positive drift is a fast mount: stars drift east and solved RA decreases.
TEST(ATCSDriverTest, driftTrimMathRoundsFastTrackingDown)
{
    EXPECT_EQ(48191235LL, atcl::stepsForRateError(48384000LL, 0.004));
    const double drift = 0.004 * atcl::kSiderealArcsecPerMin;
    const double rateError = atcl::rateErrorFromDriftArcsecPerMin(drift);
    EXPECT_EQ(48191235LL, atcl::stepsForRateError(48384000LL, rateError));
    const long long slow = atcl::stepsForRateError(48384000LL, -0.004);
    EXPECT_GT(slow, 48384000LL);
    EXPECT_EQ(std::llround(48384000.0L / 0.996L), slow);

    // 06h42m05s -> 06h41m54s in 34m28s is 11 seconds of RA on a fast mount
    // (solved RA decreased; stars drifted east). RA-axis arcsec/min = 15 * 11 / (34 + 28/60)
    // = 4.787234, not multiplied by cos(Dec). round(48384000 / (1+f)) = 48128695.
    const double measured = 15.0 * 11.0 / (34.0 + 28.0 / 60.0);
    EXPECT_NEAR(measured, 4.787234, 1e-6);
    const long long fromNight = atcl::stepsForRateError(48384000LL, atcl::rateErrorFromDriftArcsecPerMin(4.787234));
    EXPECT_EQ(48128695LL, fromNight);

    const std::string stage = atcl::formatStepsStageLine("X", 48384000LL, 48128695LL);
    EXPECT_EQ(stage, "Staged X: 48,128,695 (now 48,384,000)");
    EXPECT_LE(stage.size(), 40u);
    EXPECT_EQ(atcl::formatStepsStageLine("Y", 48384000LL, 48191235LL), "Staged Y: 48,191,235 (now 48,384,000)");
    EXPECT_EQ(atcl::formatDriftStagedLog(true, 48128695LL, false, 0),
              "Drift trim staged X 48,128,695. Press Set on Motors to write.");

    const std::string startup = atcl::formatMotorStepsLog(48384000LL, 48384000LL);
    EXPECT_EQ(startup, "Motor steps/rev X=48,384,000 Y=48,384,000.");
    EXPECT_EQ(startup.find("7560"), std::string::npos);

    const std::string changed = atcl::formatStepsChangedWarning("X", 48384000LL, 48128695LL);
    EXPECT_EQ(changed, "Steps/rev X changed from 48,384,000 to 48,128,695. The controller keeps this value "
                       "across power cycles. Alignment was cleared; align on a star before the next GoTo.");
    EXPECT_EQ(atcl::formatStepsChangedWarning("Y", 48384000LL, 48191235LL),
              "Steps/rev Y changed from 48,384,000 to 48,191,235. The controller keeps this value "
              "across power cycles. Alignment was cleared; align on a star before the next GoTo.");
    EXPECT_EQ(changed.find("Re-sync"), std::string::npos) << changed;
    EXPECT_EQ(changed.find("flash"), std::string::npos) << changed;
    EXPECT_EQ(changed.find("Maestro"), std::string::npos) << changed;
}

TEST(ATCSDriverTest, stepsPerRevRejectedWhileTracking)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;
    mount.clear();

    setMotorSteps(driver, 48500000, 48384000);

    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsy"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
    EXPECT_EQ(driver.publishedMotorState(), IPS_ALERT);
}

TEST(ATCSDriverTest, stepsPerRevRejectedWhileSlewingOrParking)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    mount.clear();

    driver.TrackState = INDI::Telescope::SCOPE_SLEWING;
    setMotorSteps(driver, 48500000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);

    driver.TrackState = INDI::Telescope::SCOPE_PARKING;
    setMotorSteps(driver, 48500000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
}

// Homing and aligning are handled in the driver, not in INDI::Telescope, which refuses them during a park.
TEST(ATCSDriverTest, homingAndAligningAreRefusedWhileParking)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    const auto press = [&driver](const char *property, const char *element)
    {
        ISState states[1] = {ISS_ON};
        char *names[1] = {const_cast<char *>(element)};
        ISNewSwitch(driver.getDeviceName(), property, states, names, 1);
    };
    const auto pressAll = [&press]()
    {
        press("TELESCOPE_HOME", "FIND");
        press("ATCS_ALIGNMENT_ACTIONS", "FIND_HOME");
        press("ATCS_ALIGNMENT_ACTIONS", "FROM_LAST");
        press("ATCS_ALIGN_ALTAZ_GO", "ALIGN");
        press("ATCS_HOME_DISCOVER", "DISCOVER");
    };
    press("ATCS_HOME_CONFIRM", "AT_TELESCOPE");
    mount.clear();

    driver.TrackState = INDI::Telescope::SCOPE_PARKING;
    pressAll();
    EXPECT_TRUE(mount.commands().empty()) << describe(mount.commands());
    EXPECT_EQ(driver.TrackState, INDI::Telescope::SCOPE_PARKING);

    // The same requests do reach the controller otherwise.
    driver.TrackState = INDI::Telescope::SCOPE_IDLE;
    pressAll();
    EXPECT_EQ(countMnemonic(mount.commands(), "AGhd"), 2) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "AFlp"), 1);
    EXPECT_EQ(countMnemonic(mount.commands(), "AFlz"), 1);
    EXPECT_EQ(countMnemonic(mount.commands(), "AHds"), 1);
}

TEST(ATCSDriverTest, stepsPerRevParkedSetReadsBack)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    setMotorSteps(driver, 48191235, 48384000);
    const std::vector<AtclCommand> after = mount.commands();
    const std::vector<AtclCommand> wrote = matching(after, {"MSsx"});
    ASSERT_EQ(wrote.size(), 1u) << describe(after);
    EXPECT_EQ(wrote[0].param, "48191235");
    EXPECT_EQ(countMnemonic(after, "MSsy"), 0);
    EXPECT_TRUE(readBackAfterSet(after, "MSsx", "MGsx")) << describe(after);
    EXPECT_TRUE(readBackAfterSet(after, "MSsx", "MGsy")) << describe(after);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48191235);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(1), 48384000);
    EXPECT_DOUBLE_EQ(driver.publishedStatusSteps(0), 48191235);
    EXPECT_EQ(driver.publishedMotorState(), IPS_OK);
    EXPECT_GE(countMnemonic(after, "AGas"), 1) << describe(after);
    EXPECT_STREQ(driver.getText("ATCS_ALIGNMENT")[0].getText(), "NotAligned");
}

TEST(ATCSDriverTest, stepsPerRevRangeIntegerAndFivePercent)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    setMotorSteps(driver, 999, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);

    setMotorSteps(driver, 48384000.4, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);

    setMotorSteps(driver, 51287040, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);

    setMotorSteps(driver, 50803200, 48384000);
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"MSsx"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "50803200");
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 50803200);
}

TEST(ATCSDriverTest, driftTrimComputesUntilStepsSet)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    const double fast = 0.004 * atcl::kSiderealArcsecPerMin;
    setDrift(driver, fast, 0);
    EXPECT_DOUBLE_EQ(driver.publishedDrift(0), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
    EXPECT_EQ(driver.publishedDriftResult(0), atcl::formatStepsStageLine("X", 48384000LL, 48191235LL));
    EXPECT_EQ(driver.publishedDriftResult(1), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);

    armSetup(driver);
    // Spin boxes left at the controller count, so Set writes the staged value.
    setMotorSteps(driver, 48384000, 48384000);
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"MSsx"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "48191235");
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48191235);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResult(1), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_IDLE);
    EXPECT_TRUE(readBackAfterSet(mount.commands(), "MSsx", "MGsx")) << describe(mount.commands());
}

// Solved RA fell 06h42m05s -> 06h41m54s in 34m28s (stars drifted east, mount tracks fast).
// 11 seconds of RA is 15*11 RA-axis arcsec, not multiplied by cos(Dec): 4.787234 arcsec/min.
TEST(ATCSDriverTest, driftTrimReplacesInsteadOfStacking)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    const std::string expected = atcl::formatStepsStageLine("X", 48384000LL, 48128695LL);
    setDrift(driver, 4.787234, 0);
    EXPECT_EQ(driver.publishedDriftResult(0), expected);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
    setDrift(driver, 4.787234, 0);
    EXPECT_EQ(driver.publishedDriftResult(0), expected);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);

    armSetup(driver);
    setMotorSteps(driver, 48384000, 48384000);
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"MSsx"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "48128695");
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48128695);
}

TEST(ATCSDriverTest, driftTrimDecAxis)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_IDLE;
    mount.clear();

    setDrift(driver, 0, 0.004 * atcl::kSiderealArcsecPerMin);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsy"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(1), 48384000);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResult(1), atcl::formatStepsStageLine("Y", 48384000LL, 48191235LL));
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);

    armSetup(driver);
    setMotorSteps(driver, 48384000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"MSsy"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "48191235");
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(1), 48191235);

    mount.clear();
    setDrift(driver, 0.06 * atcl::kSiderealArcsecPerMin, 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResult(1), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_IDLE);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
}

TEST(ATCSDriverTest, typedStepsWinOverTheStage)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    setDrift(driver, 0.004 * atcl::kSiderealArcsecPerMin, 0);
    setMotorSteps(driver, 48500000, 48384000);
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"MSsx"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "48500000");
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48500000);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_IDLE);

    mount.clear();
    setMotorSteps(driver, 48500000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
}

TEST(ATCSDriverTest, zeroDriftClearsTheStage)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    setDrift(driver, 4.787234, 0);
    EXPECT_NE(driver.publishedDriftResult(0).find("Staged X:"), std::string::npos);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);
    setDrift(driver, 0, 0);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResult(1), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_IDLE);

    armSetup(driver);
    setMotorSteps(driver, 48384000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
}

TEST(ATCSDriverTest, motorsSetAppliesOnlySubmittedStagedAxes)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    const double fast = 0.004 * atcl::kSiderealArcsecPerMin;
    setDrift(driver, fast, fast);
    EXPECT_EQ(driver.publishedDriftResult(0), atcl::formatStepsStageLine("X", 48384000LL, 48191235LL));
    EXPECT_EQ(driver.publishedDriftResult(1), atcl::formatStepsStageLine("Y", 48384000LL, 48191235LL));
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);

    double value = 48384000;
    char element[] = "STEPS_X";
    char *names[1] = {element};
    ISNewNumber(driver.getDeviceName(), "ATCS_MOTOR_VALUES", &value, names, 1);
    const std::vector<AtclCommand> wroteX = matching(mount.commands(), {"MSsx"});
    ASSERT_EQ(wroteX.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wroteX[0].param, "48191235");
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsy"), 0);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_NE(driver.publishedDriftResult(1).find("Staged Y:"), std::string::npos);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);

    mount.clear();
    setMotorSteps(driver, 48191235, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    const std::vector<AtclCommand> wroteY = matching(mount.commands(), {"MSsy"});
    ASSERT_EQ(wroteY.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wroteY[0].param, "48191235");
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResult(1), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_IDLE);
}

TEST(ATCSDriverTest, disconnectClearsTheStage)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    setDrift(driver, 4.787234, 0);
    EXPECT_NE(driver.publishedDriftResult(0).find("Staged X:"), std::string::npos);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);

    ASSERT_TRUE(driver.Disconnect());
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();
    setMotorSteps(driver, 48384000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(driver.publishedDriftResult(0), "-");
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_IDLE);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
}

TEST(ATCSDriverTest, stagedMotorsWriteRefusedShowsAlert)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    setDrift(driver, 0.004 * atcl::kSiderealArcsecPerMin, 0);
    const std::string staged = atcl::formatStepsStageLine("X", 48384000LL, 48191235LL);
    EXPECT_EQ(driver.publishedDriftResult(0), staged);
    EXPECT_EQ(driver.publishedDriftResult(1), "-");
    EXPECT_LE(staged.size(), 40u);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);

    setMotorSteps(driver, 48384000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(driver.publishedDriftResult(0), staged);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_ALERT);

    armSetup(driver);
    driver.TrackState = INDI::Telescope::SCOPE_TRACKING;
    mount.clear();
    setMotorSteps(driver, 48384000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(driver.publishedDriftResult(0), staged);
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_ALERT);

    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    setDrift(driver, 4.787234, 0);
    EXPECT_EQ(driver.publishedDriftResult(0), atcl::formatStepsStageLine("X", 48384000LL, 48128695LL));
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);

    mount.clear();
    setMotorSteps(driver, 51287040, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_EQ(driver.publishedDriftResult(0), atcl::formatStepsStageLine("X", 48384000LL, 48128695LL));
    EXPECT_EQ(driver.publishedDriftResultState(), IPS_BUSY);
}

TEST(ATCSDriverTest, motorValuesNeedTheSetupArm)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    driver.TrackState = INDI::Telescope::SCOPE_PARKED;
    mount.clear();

    setMotorSteps(driver, 48500000, 48384000);
    EXPECT_EQ(countMnemonic(mount.commands(), "MSsx"), 0);
    EXPECT_DOUBLE_EQ(driver.publishedMotorValueSteps(0), 48384000);
}

bool deliverSnoop(ATCSUnderTest &driver, const std::string &xml)
{
    LilXML *lp = newLilXML();
    char errmsg[MAXRBUF] = {0};
    std::string buffer = xml;
    XMLEle **nodes = parseXMLChunk(lp, buffer.data(), static_cast<int>(buffer.size()), errmsg);
    if (nodes == nullptr)
    {
        delLilXML(lp);
        return false;
    }
    for (int i = 0; nodes[i] != nullptr; i++)
    {
        driver.ISSnoopDevice(nodes[i]);
        delXMLEle(nodes[i]);
    }
    free(nodes);
    delLilXML(lp);
    return true;
}

double publishedNumber(ATCSUnderTest &driver, const char *property, const char *element)
{
    auto np = driver.getNumber(property);
    for (int i = 0; i < static_cast<int>(np.count()); ++i)
    {
        if (np[i].getName() != nullptr && std::strcmp(np[i].getName(), element) == 0)
            return np[i].getValue();
    }
    return 0;
}

std::string publishedText(ATCSUnderTest &driver, const char *property, const char *element)
{
    auto tp = driver.getText(property);
    for (int i = 0; i < static_cast<int>(tp.count()); ++i)
    {
        if (tp[i].getName() != nullptr && std::strcmp(tp[i].getName(), element) == 0)
        {
            const char *text = tp[i].getText();
            return text != nullptr ? text : "";
        }
    }
    return "";
}

TEST(ATCSDriverTest, gpsSnoopIsIgnoredAndDomeRemains)
{
    std::remove(configFile().c_str());
    {
        ATCSUnderTest driver;
        EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_GPS"), "");
        EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_DOME"), "Dome Simulator");
        EXPECT_STREQ(driver.getSwitch("DOME_POLICY").getName(), "DOME_POLICY");

        char gpsText[] = "External GPS";
        char domeText[] = "Roof Dome";
        char gpsName[] = "ACTIVE_GPS";
        char domeName[] = "ACTIVE_DOME";
        char *texts[] = {gpsText, domeText};
        char *names[] = {gpsName, domeName};
        ISNewText(driver.getDeviceName(), "ACTIVE_DEVICES", texts, names, 2);
        EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_GPS"), "");
        EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_DOME"), "Roof Dome");
    }

    {
        std::ofstream config(configFile());
        config << "<INDIDriver>\n";
        config << "<newTextVector device='" << DEVICE_NAME << "' name='ACTIVE_DEVICES'>\n";
        config << "  <oneText name='ACTIVE_GPS'>External GPS</oneText>\n";
        config << "  <oneText name='ACTIVE_DOME'>Roof Dome</oneText>\n";
        config << "</newTextVector>\n";
        config << "</INDIDriver>\n";
    }
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_GPS"), "");
    EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_DOME"), "Roof Dome");
    ASSERT_TRUE(driver.connectTo(mount.port()));
    const double latitude = publishedNumber(driver, "GEOGRAPHIC_COORD", "LAT");
    const std::string utc = publishedText(driver, "TIME_UTC", "UTC");
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='External GPS' name='GEOGRAPHIC_COORD' state='Ok'>"
                             "<oneNumber name='LAT'>12.5</oneNumber>"
                             "<oneNumber name='LONG'>34.5</oneNumber>"
                             "<oneNumber name='ELEV'>100</oneNumber>"
                             "</setNumberVector>"));
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setTextVector device='External GPS' name='TIME_UTC' state='Ok'>"
                             "<oneText name='UTC'>2026-12-15T00:00:00</oneText>"
                             "<oneText name='OFFSET'>0</oneText>"
                             "</setTextVector>"));
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "GEOGRAPHIC_COORD", "LAT"), latitude);
    EXPECT_EQ(publishedText(driver, "TIME_UTC", "UTC"), utc);
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setSwitchVector device='Roof Dome' name='DOME_PARK' state='Ok'>"
                             "<oneSwitch name='PARK'>On</oneSwitch>"
                             "</setSwitchVector>"));
    std::remove(configFile().c_str());
}

void setPecPlayback(ATCSUnderTest &driver, bool on)
{
    ISState states[1] = {ISS_ON};
    char element[8] = "PEC ON";
    if (!on)
        std::snprintf(element, sizeof(element), "PEC OFF");
    char *names[1] = {element};
    ISNewSwitch(driver.getDeviceName(), "PEC", states, names, 1);
}

TEST(ATCSDriverTest, pecTrainingText)
{
    FakeATCS untrained;
    ASSERT_FALSE(untrained.port().empty());
    ATCSUnderTest off;
    ASSERT_TRUE(off.connectTo(untrained.port()));
    EXPECT_EQ(publishedText(off, "ATCS_PEC_TRAINED", "STATUS"), "Not trained");
    EXPECT_EQ(off.getText("ATCS_PEC_TRAINED").getState(), IPS_IDLE);
    EXPECT_STREQ(off.getText("ATCS_PEC_TRAINED").getLabel(), "PEC Training");
    untrained.clear();
    setPecPlayback(off, true);
    EXPECT_EQ(countMnemonic(untrained.commands(), "MSpe"), 0);
    EXPECT_FALSE(off.publishedPecOn());

    FakeATCS trained;
    ASSERT_FALSE(trained.port().empty());
    trained.setPec("No", "Yes");
    ATCSUnderTest on;
    ASSERT_TRUE(on.connectTo(trained.port()));
    EXPECT_EQ(publishedText(on, "ATCS_PEC_TRAINED", "STATUS"), "Trained");
    EXPECT_EQ(on.getText("ATCS_PEC_TRAINED").getState(), IPS_OK);

    FakeATCS unknown;
    ASSERT_FALSE(unknown.port().empty());
    unknown.omitPecTrained();
    ATCSUnderTest unread;
    ASSERT_TRUE(unread.connectTo(unknown.port()));
    EXPECT_EQ(publishedText(unread, "ATCS_PEC_TRAINED", "STATUS"), "-");
    EXPECT_EQ(unread.getText("ATCS_PEC_TRAINED").getState(), IPS_IDLE);
    unknown.clear();
    setPecPlayback(unread, true);
    EXPECT_EQ(countMnemonic(unknown.commands(), "MSpe"), 0);
}

TEST(ATCSDriverTest, propertyLabelsFitTheClient)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));

    int checked = 0;
    for (const auto &prop : driver.getProperties())
    {
        const char *name = prop.getName();
        if (name == nullptr)
            continue;
        if (std::strncmp(name, "ATCS_", 5) != 0 && std::strcmp(name, "HORIZONTAL_COORD") != 0)
            continue;
        const char *label = prop.getLabel();
        const std::string text = label != nullptr ? label : "";
        EXPECT_LE(text.size(), 20u) << name << " property label '" << text << "' is " << text.size() << " characters";
        ++checked;
    }
    EXPECT_GT(checked, 25);

    EXPECT_STREQ(driver.getText("ATCS_DRIFT_RESULT").getLabel(), "Drift Result");
    EXPECT_STREQ(driver.getNumber("ATCS_VELOCITIES").getLabel(), "Velocities (\"/s)");
    EXPECT_STREQ(driver.getSwitch("ATCS_CONSISTENT_DEC").getLabel(), "Approach Dec");
    EXPECT_STREQ(driver.getNumber("ATCS_CONSISTENT_OFFSET").getLabel(), "Approach Offset");
    EXPECT_STREQ(driver.getSwitch("ATCS_HOME_CONFIRM").getLabel(), "Discover Confirm");
    EXPECT_STREQ(driver.getSwitch("ATCS_CONSISTENT_APPROACH").getLabel(), "Cons Approach");
    EXPECT_STREQ(driver.getSwitch("ATCS_CAL_BLOCK").getLabel(), "Cal Blocking");
    EXPECT_STREQ(driver.getSwitch("ATCS_POINTING_FILE_ACTION").getLabel(), "Pointing Params");
    EXPECT_STREQ(driver.getSwitch("ATCS_ALIGN_CONFIRM").getLabel(), "Void Align Arm");
    EXPECT_STREQ(driver.getText("ATCS_SETTINGS_FILE").getLabel(), "Settings File");
    EXPECT_STREQ(driver.getText("ATCS_SETTINGS_FILE").getGroupName(), "ATCS Setup");
    EXPECT_STREQ(driver.getSwitch("ATCS_SETTINGS_FILE_ACTION").getLabel(), "All Settings");
    EXPECT_STREQ(driver.getSwitch("ATCS_SETTINGS_FILE_ACTION").getGroupName(), "ATCS Setup");
    std::vector<std::string> setupOrder;
    for (const auto &prop : driver.getProperties())
    {
        const char *group = prop.getGroupName();
        const char *name = prop.getName();
        if (group != nullptr && name != nullptr && std::strcmp(group, "ATCS Setup") == 0)
            setupOrder.push_back(name);
    }
    ASSERT_GE(setupOrder.size(), 5u);
    EXPECT_EQ(setupOrder[0], "ATCS_SETUP_ARM");
    EXPECT_EQ(setupOrder[1], "ATCS_SETTINGS_FILE");
    EXPECT_EQ(setupOrder[2], "ATCS_SETTINGS_FILE_ACTION");
    EXPECT_EQ(setupOrder[3], "ATCS_Q_KEY");
    EXPECT_EQ(setupOrder[4], "ATCS_MOTOR_VALUES");
    EXPECT_STREQ(driver.getSwitch("ATCS_HOME_CONFIRM")[1].getLabel(), "I am at the telescope");
    EXPECT_STREQ(driver.getSwitch("ATCS_ALIGNMENT_ACTIONS")[3].getLabel(), "Align from starting position");
    EXPECT_STREQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").getLabel(), "Refraction Source");
    EXPECT_STREQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").getGroupName(), "Pointing");
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 0);
    EXPECT_STREQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE").getLabel(), "Weather Pressure");
    EXPECT_STREQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE").getGroupName(), "Pointing");
    EXPECT_EQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE").findOnSwitchIndex(), 0);
    EXPECT_STREQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE")[0].getName(), "ATCS_PRESSURE_STATION");
    EXPECT_STREQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE")[0].getLabel(), "Station (Local)");
    EXPECT_STREQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE")[1].getName(), "ATCS_PRESSURE_SEALEVEL");
    EXPECT_STREQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE")[1].getLabel(), "Sea-Level (QNH)");
    EXPECT_STREQ(driver.getSwitch("ATCS_Q_KEY").getLabel(), "Q Key");
    EXPECT_STREQ(driver.getSwitch("ATCS_Q_KEY").getGroupName(), "ATCS Setup");
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getPermission(), IP_RW);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getRule(), ISR_1OFMANY);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").count(), static_cast<size_t>(atcl::kQuickKeyFunctionCount));
    for (int i = 0; i < atcl::kQuickKeyFunctionCount; ++i)
    {
        EXPECT_STREQ(driver.getSwitch("ATCS_Q_KEY")[static_cast<size_t>(i)].getName(), atcl::kQuickKeyFunctions[i]);
        EXPECT_STREQ(driver.getSwitch("ATCS_Q_KEY")[static_cast<size_t>(i)].getLabel(), atcl::kQuickKeyFunctions[i]);
    }
}

void setWeatherStation(ATCSUnderTest &driver, const char *station)
{
    char element[] = "ACTIVE_WEATHER";
    char text[MAXINDINAME];
    std::snprintf(text, sizeof(text), "%s", station);
    char *texts[1] = {text};
    char *names[1] = {element};
    driver.ISNewText(driver.getDeviceName(), "ACTIVE_DEVICES", texts, names, 1);
}

void setRefractionSource(ATCSUnderTest &driver, bool automatic)
{
    ISState states[2] = {automatic ? ISS_OFF : ISS_ON, automatic ? ISS_ON : ISS_OFF};
    char manual[] = "MANUAL";
    char weather[] = "WEATHER";
    char *names[2] = {manual, weather};
    driver.ISNewSwitch(driver.getDeviceName(), "ATCS_REFRACTION_SOURCE", states, names, 2);
}

void setRefraction(ATCSUnderTest &driver, double pressureMb, double temperatureC)
{
    double values[2] = {pressureMb, temperatureC};
    char pressure[] = "PRESSURE";
    char temperature[] = "TEMPERATURE";
    char *names[2] = {pressure, temperature};
    driver.ISNewNumber(driver.getDeviceName(), "ATCS_REFRACTION_SET", values, names, 2);
}

void setWeatherPressure(ATCSUnderTest &driver, bool seaLevel)
{
    ISState states[2] = {seaLevel ? ISS_OFF : ISS_ON, seaLevel ? ISS_ON : ISS_OFF};
    char station[] = "ATCS_PRESSURE_STATION";
    char sea[] = "ATCS_PRESSURE_SEALEVEL";
    char *names[2] = {station, sea};
    driver.ISNewSwitch(driver.getDeviceName(), "ATCS_WEATHER_PRESSURE_TYPE", states, names, 2);
}

void setSiteElevation(ATCSUnderTest &driver, double meters)
{
    double values[1] = {meters};
    char elev[] = "ELEV";
    char *names[1] = {elev};
    driver.ISNewNumber(driver.getDeviceName(), "GEOGRAPHIC_COORD", values, names, 1);
}

// Snooped WEATHER_PARAMETERS. Temperature is °C and pressure is hPa, which is the
// millibar unit PSrp stores. Element shapes follow INDI::Weather.
TEST(ATCSDriverTest, weatherRefractionSnoopWritesWhenAutoAndIdle)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_WEATHER"), "");
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 0);
    mount.clear();

    setWeatherStation(driver, "WeatherFlow");
    EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_WEATHER"), "WeatherFlow");
    EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_GPS"), "");
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0);

    setRefractionSource(driver, true);
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(wrote.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].mnemonic, "PSrt");
    EXPECT_EQ(wrote[0].param, "+12.4degC");
    EXPECT_EQ(wrote[1].mnemonic, "PSrp");
    EXPECT_EQ(wrote[1].param, "0902.90mb");
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 12.4);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 902.90, 1e-9);

    mount.clear();
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>20.0</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>980</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0);

    FakeATCS alertMount;
    ASSERT_FALSE(alertMount.port().empty());
    ATCSUnderTest alerted;
    ASSERT_TRUE(alerted.connectTo(alertMount.port()));
    alertMount.clear();
    setWeatherStation(alerted, "WeatherFlow");
    setRefractionSource(alerted, true);
    ASSERT_TRUE(deliverSnoop(alerted,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Alert'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(alertMount.commands(), "PSrt"), 0);
    EXPECT_EQ(countMnemonic(alertMount.commands(), "PSrp"), 0);

    FakeATCS rangeMount;
    ASSERT_FALSE(rangeMount.port().empty());
    ATCSUnderTest ranged;
    ASSERT_TRUE(ranged.connectTo(rangeMount.port()));
    rangeMount.clear();
    setWeatherStation(ranged, "WeatherFlow");
    setRefractionSource(ranged, true);
    ASSERT_TRUE(deliverSnoop(ranged,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>15.0</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>50</oneNumber>"
                             "</setNumberVector>"));
    const std::vector<AtclCommand> tempOnly = matching(rangeMount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(tempOnly.size(), 1u) << describe(rangeMount.commands());
    EXPECT_EQ(tempOnly[0].mnemonic, "PSrt");
    EXPECT_EQ(tempOnly[0].param, "+15.0degC");

    FakeATCS baroMount;
    ASSERT_FALSE(baroMount.port().empty());
    ATCSUnderTest baro;
    ASSERT_TRUE(baro.connectTo(baroMount.port()));
    baroMount.clear();
    setWeatherStation(baro, "Vantage");
    setRefractionSource(baro, true);
    ASSERT_TRUE(deliverSnoop(baro,
                             "<setNumberVector device='Vantage' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>10.0</oneNumber>"
                             "<oneNumber name='WEATHER_BAROMETER'>1013.25</oneNumber>"
                             "</setNumberVector>"));
    const std::vector<AtclCommand> baroWrote = matching(baroMount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(baroWrote.size(), 2u) << describe(baroMount.commands());
    EXPECT_EQ(baroWrote[0].param, "+10.0degC");
    EXPECT_EQ(baroWrote[1].param, "1013.25mb");

    FakeATCS movingMount;
    ASSERT_FALSE(movingMount.port().empty());
    ATCSUnderTest moving;
    ASSERT_TRUE(moving.connectTo(movingMount.port()));
    moving.TrackState = INDI::Telescope::SCOPE_SLEWING;
    movingMount.clear();
    setWeatherStation(moving, "WeatherFlow");
    setRefractionSource(moving, true);
    ASSERT_TRUE(deliverSnoop(moving,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(movingMount.commands(), "PSrt"), 0) << describe(movingMount.commands());
    EXPECT_EQ(countMnemonic(movingMount.commands(), "PSrp"), 0) << describe(movingMount.commands());

    moving.TrackState = INDI::Telescope::SCOPE_IDLE;
    ASSERT_TRUE(deliverSnoop(moving,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    const std::vector<AtclCommand> afterStop = matching(movingMount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(afterStop.size(), 2u) << describe(movingMount.commands());
    EXPECT_EQ(afterStop[0].param, "+12.4degC");
    EXPECT_EQ(afterStop[1].param, "0902.90mb");
}

// WeatherInterface defines WEATHER_PARAMETERS as Ok at 0 before the first reading.
// That defNumberVector must not send 0 °C or start the 5-minute hold.
TEST(ATCSDriverTest, weatherDefinitionDoesNotSendZeroCelsius)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    mount.clear();

    ASSERT_TRUE(deliverSnoop(driver,
                             "<defNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' label='Parameters' "
                             "group='Main Control' state='Ok' perm='ro' timeout='60' timestamp='2026-12-22T00:00:00'>"
                             "<defNumber name='WEATHER_TEMPERATURE' label='Temperature (C)' format='%4.2f' "
                             "min='-50' max='80' step='0'>0</defNumber>"
                             "<defNumber name='WEATHER_PRESSURE' label='Pressure (hPa)' format='%4.2f' "
                             "min='0' max='1500' step='0'>0</defNumber>"
                             "</defNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());

    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>18.0</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.9</oneNumber>"
                             "</setNumberVector>"));
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(wrote.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].mnemonic, "PSrt");
    EXPECT_EQ(wrote[0].param, "+18.0degC");
    EXPECT_EQ(wrote[1].mnemonic, "PSrp");
    EXPECT_EQ(wrote[1].param, "0902.90mb");
}

// A Busy setNumberVector can still be all zeros. It must not send 0 °C or
// start the 5-minute hold that would hide the Ok reading which follows.
TEST(ATCSDriverTest, weatherBusyZeroDoesNotHideTheReading)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    mount.clear();

    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Busy'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>0</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>0</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());

    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>18.0</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.9</oneNumber>"
                             "</setNumberVector>"));
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(wrote.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].mnemonic, "PSrt");
    EXPECT_EQ(wrote[0].param, "+18.0degC");
    EXPECT_EQ(wrote[1].mnemonic, "PSrp");
    EXPECT_EQ(wrote[1].param, "0902.90mb");
}

// Disconnecting the weather driver deletes its properties. The cached sample
// must not be written when Auto is selected afterwards.
TEST(ATCSDriverTest, weatherDeleteDoesNotSendStaleReading)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    mount.clear();

    const char *sample =
        "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
        "<oneNumber name='WEATHER_TEMPERATURE'>18.0</oneNumber>"
        "<oneNumber name='WEATHER_PRESSURE'>902.9</oneNumber>"
        "</setNumberVector>";
    ASSERT_TRUE(deliverSnoop(driver, sample));
    ASSERT_TRUE(deliverSnoop(driver, "<delProperty device='WeatherFlow' name='WEATHER_PARAMETERS'/>"));
    setRefractionSource(driver, true);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());

    ASSERT_TRUE(deliverSnoop(driver, sample));
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(wrote.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "+18.0degC");
    EXPECT_EQ(wrote[1].param, "0902.90mb");

    FakeATCS allMount;
    ASSERT_FALSE(allMount.port().empty());
    ATCSUnderTest allDriver;
    ASSERT_TRUE(allDriver.connectTo(allMount.port()));
    setWeatherStation(allDriver, "WeatherFlow");
    allMount.clear();
    ASSERT_TRUE(deliverSnoop(allDriver, sample));
    ASSERT_TRUE(deliverSnoop(allDriver, "<delProperty device='WeatherFlow'/>"));
    setRefractionSource(allDriver, true);
    EXPECT_EQ(countMnemonic(allMount.commands(), "PSrt"), 0) << describe(allMount.commands());
    EXPECT_EQ(countMnemonic(allMount.commands(), "PSrp"), 0) << describe(allMount.commands());

    FakeATCS keptMount;
    ASSERT_FALSE(keptMount.port().empty());
    ATCSUnderTest kept;
    ASSERT_TRUE(kept.connectTo(keptMount.port()));
    setWeatherStation(kept, "WeatherFlow");
    keptMount.clear();
    ASSERT_TRUE(deliverSnoop(kept, sample));
    ASSERT_TRUE(deliverSnoop(kept, "<delProperty device='WeatherFlow' name='WEATHER_STATUS'/>"));
    setRefractionSource(kept, true);
    const std::vector<AtclCommand> keptWrote = matching(keptMount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(keptWrote.size(), 2u) << describe(keptMount.commands());
    EXPECT_EQ(keptWrote[0].param, "+18.0degC");
    EXPECT_EQ(keptWrote[1].param, "0902.90mb");
}

// The last sent sample survives in the driver. A new controller after reconnect
// must receive that same reading again, not wait for the deadband.
TEST(ATCSDriverTest, weatherRefractionResendsAfterReconnect)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    mount.clear();

    const char *sample =
        "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
        "<oneNumber name='WEATHER_TEMPERATURE'>18.0</oneNumber>"
        "<oneNumber name='WEATHER_PRESSURE'>902.9</oneNumber>"
        "</setNumberVector>";
    ASSERT_TRUE(deliverSnoop(driver, sample));
    ASSERT_EQ(countMnemonic(mount.commands(), "PSrt"), 1);
    ASSERT_EQ(countMnemonic(mount.commands(), "PSrp"), 1);

    mount.clear();
    ASSERT_TRUE(deliverSnoop(driver, sample));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0);

    // The connection switch is what a client uses. Disconnect() alone leaves CONNECT on,
    // so the next connect request is treated as already connected and skips the handshake.
    ISState off[2] = {ISS_OFF, ISS_ON};
    char connect[] = "CONNECT";
    char disconnect[] = "DISCONNECT";
    char *connectionNames[2] = {connect, disconnect};
    driver.ISNewSwitch(driver.getDeviceName(), "CONNECTION", off, connectionNames, 2);
    EXPECT_FALSE(driver.isConnected());
    ASSERT_TRUE(driver.connectTo(mount.port()));
    EXPECT_EQ(publishedText(driver, "ACTIVE_DEVICES", "ACTIVE_WEATHER"), "WeatherFlow");
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    EXPECT_GE(countMnemonic(mount.commands(), "HGfv"), 1);
    mount.clear();
    ASSERT_TRUE(deliverSnoop(driver, sample));
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(wrote.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "+18.0degC");
    EXPECT_EQ(wrote[1].param, "0902.90mb");
}

// Sea-level pressure is converted with LocationNP elevation before PSrp.
// 1013.25 hPa at 2000 m and a 10 °C site temperature (T0 = 296.15 K) is 800.30 mb.
TEST(ATCSDriverTest, weatherSeaLevelPressureUsesSiteElevation)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setSiteElevation(driver, 2000.0);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "GEOGRAPHIC_COORD", "ELEV"), 2000.0);
    setWeatherPressure(driver, true);
    EXPECT_EQ(driver.getSwitch("ATCS_WEATHER_PRESSURE_TYPE").findOnSwitchIndex(), 1);
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    mount.clear();

    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>10.0</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>1013.25</oneNumber>"
                             "</setNumberVector>"));
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(wrote.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "+10.0degC");
    double station = 0;
    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, publishedNumber(driver, "GEOGRAPHIC_COORD", "ELEV"), true,
                10.0, station));
    EXPECT_EQ(wrote[1].param, atcl::formatRefractionPressure(station));
    EXPECT_EQ(wrote[1].param, "0800.30mb");
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), station, 1e-6);
}

// Set on ATCS_REFRACTION_SET while Auto (Weather) is selected writes the typed
// pressure and temperature and switches the source to Manual. Later station
// samples stay cached. Selecting Auto (Weather) once sends that cached reading.
TEST(ATCSDriverTest, refractionSetWhileAutoSwitchesToManual)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    ASSERT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    mount.clear();

    setRefraction(driver, 1013.25, 5.0);
    const std::vector<AtclCommand> manual = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(manual.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(manual[0].mnemonic, "PSrp");
    EXPECT_EQ(manual[0].param, "1013.25mb");
    EXPECT_EQ(manual[1].mnemonic, "PSrt");
    EXPECT_EQ(manual[1].param, "+05.0degC");
    const auto source = driver.getSwitch("ATCS_REFRACTION_SOURCE");
    EXPECT_EQ(source.findOnSwitchIndex(), 0);
    EXPECT_EQ(source[0].getState(), ISS_ON);
    EXPECT_EQ(source[1].getState(), ISS_OFF);
    EXPECT_EQ(source.getState(), IPS_OK);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 5.0);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 1013.25, 1e-9);

    mount.clear();
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>21.5</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>980.00</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 5.0);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 1013.25, 1e-9);
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 0);

    mount.clear();
    setRefractionSource(driver, true);
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    const std::vector<AtclCommand> restored = matching(mount.commands(), {"PSrt", "PSrp"});
    ASSERT_EQ(restored.size(), 2u) << describe(mount.commands());
    EXPECT_EQ(restored[0].mnemonic, "PSrt");
    EXPECT_EQ(restored[0].param, "+21.5degC");
    EXPECT_EQ(restored[1].mnemonic, "PSrp");
    EXPECT_EQ(restored[1].param, "0980.00mb");
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 21.5);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 980.00, 1e-9);
}

// A refused or blocked ATCS_REFRACTION_SET write must leave Auto (Weather) selected.
TEST(ATCSDriverTest, rejectedRefractionSetLeavesAutoSelected)
{
    FakeATCS refused;
    ASSERT_FALSE(refused.port().empty());
    ATCSUnderTest rejected;
    ASSERT_TRUE(rejected.connectTo(refused.port()));
    setWeatherStation(rejected, "WeatherFlow");
    setRefractionSource(rejected, true);
    ASSERT_TRUE(deliverSnoop(rejected,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    refused.rejectMnemonic("PSrt");
    refused.clear();
    setRefraction(rejected, 1013.25, 5.0);
    EXPECT_EQ(rejected.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    EXPECT_EQ(rejected.getSwitch("ATCS_REFRACTION_SOURCE")[1].getState(), ISS_ON);
    EXPECT_EQ(rejected.getNumber("ATCS_REFRACTION_SET").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(rejected, "ATCS_REFRACTION_SET", "TEMPERATURE"), 12.4);
    EXPECT_NEAR(publishedNumber(rejected, "ATCS_REFRACTION_SET", "PRESSURE"), 902.90, 1e-9);

    FakeATCS movingMount;
    ASSERT_FALSE(movingMount.port().empty());
    ATCSUnderTest moving;
    ASSERT_TRUE(moving.connectTo(movingMount.port()));
    setWeatherStation(moving, "WeatherFlow");
    setRefractionSource(moving, true);
    ASSERT_TRUE(deliverSnoop(moving,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    moving.TrackState = INDI::Telescope::SCOPE_SLEWING;
    movingMount.clear();
    setRefraction(moving, 1013.25, 5.0);
    EXPECT_EQ(countMnemonic(movingMount.commands(), "PSrt"), 0) << describe(movingMount.commands());
    EXPECT_EQ(countMnemonic(movingMount.commands(), "PSrp"), 0) << describe(movingMount.commands());
    EXPECT_EQ(moving.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    EXPECT_EQ(moving.getSwitch("ATCS_REFRACTION_SOURCE")[1].getState(), ISS_ON);
    EXPECT_DOUBLE_EQ(publishedNumber(moving, "ATCS_REFRACTION_SET", "TEMPERATURE"), 12.4);
    EXPECT_NEAR(publishedNumber(moving, "ATCS_REFRACTION_SET", "PRESSURE"), 902.90, 1e-9);
}

// Set with the values Auto already applied must still leave Manual selected, and must
// not send PSrt or PSrp again. A later station sample must not overwrite them.
TEST(ATCSDriverTest, unchangedRefractionSetWhileAutoSwitchesToManual)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    ASSERT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    mount.clear();

    setRefraction(driver, 902.90, 12.4);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());
    const auto source = driver.getSwitch("ATCS_REFRACTION_SOURCE");
    EXPECT_EQ(source.findOnSwitchIndex(), 0);
    EXPECT_EQ(source[0].getState(), ISS_ON);
    EXPECT_EQ(source[1].getState(), ISS_OFF);
    EXPECT_EQ(source.getState(), IPS_OK);
    EXPECT_EQ(driver.getNumber("ATCS_REFRACTION_SET").getState(), IPS_OK);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 12.4);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 902.90, 1e-9);

    mount.clear();
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>21.5</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>980.00</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 0);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 12.4);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 902.90, 1e-9);
}

// Pointing terms are the one writable copy of the 31 coefficients.
TEST(ATCSDriverTest, pointingTermsAreWritableOnThePointingTab)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));

    EXPECT_FALSE(driver.getNumber("ATCS_PM_CURRENT").isValid());
    const auto current = driver.getNumber("ATCS_POINTING_TERMS");
    ASSERT_TRUE(current.isValid());
    EXPECT_EQ(current.getPermission(), IP_RW);
    EXPECT_STREQ(current.getGroupName(), "Pointing");
    EXPECT_STREQ(current.getLabel(), "Pointing Terms");
    ASSERT_EQ(current.count(), 31u);

    const char *elements[] = {"IX", "IY", "OY", "YX", "SH", "SA", "FS", "FF", "SX", "SY"};
    for (const char *element : elements)
    {
        bool found = false;
        for (size_t i = 0; i < current.count(); ++i)
        {
            if (current[i].getName() != nullptr && std::strcmp(current[i].getName(), element) == 0)
            {
                found = true;
                break;
            }
        }
        EXPECT_TRUE(found) << element;
    }
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 0.0);
    for (size_t i = 0; i < current.count(); ++i)
    {
        if (std::strcmp(current[i].getName(), "IX") == 0)
        {
            EXPECT_DOUBLE_EQ(current[i].getMin(), -10000.0);
            EXPECT_DOUBLE_EQ(current[i].getMax(), 10000.0);
        }
        if (std::strcmp(current[i].getName(), "X1F") == 0)
        {
            EXPECT_DOUBLE_EQ(current[i].getMin(), 1.0);
            EXPECT_DOUBLE_EQ(current[i].getMax(), 20.0);
        }
    }

    EXPECT_STREQ(driver.getText("ATCS_POINTING_FILE").getLabel(), "Pointing File");
    EXPECT_STREQ(driver.getText("ATCS_POINTING_FILE").getGroupName(), "Pointing");
    EXPECT_EQ(driver.getText("ATCS_POINTING_FILE").getPermission(), IP_RW);
    EXPECT_STREQ(driver.getSwitch("ATCS_POINTING_FILE_ACTION").getLabel(), "Pointing Params");
    EXPECT_STREQ(driver.getSwitch("ATCS_POINTING_FILE_ACTION").getGroupName(), "Pointing");
    EXPECT_TRUE(matching(mount.commands(), {"PSix", "PSiy", "PSff"}).empty())
            << "Connect wrote pointing coefficients:" << describe(mount.commands());
}

TEST(ATCSDriverTest, pointingTermsWriteSendsSettersAndReadsThemBack)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    mount.clear();

    setPointingTerms(driver, {{"IX", 12.5}, {"IY", -3.25}, {"FF", 1.5}});
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"PSix", "PSiy", "PSff", "PSsx"});
    ASSERT_EQ(wrote.size(), 3u) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 1);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSiy"), 1);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSff"), 1);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSsx"), 0);
    for (const auto &command : wrote)
    {
        if (command.mnemonic == "PSix")
        {
            EXPECT_EQ(command.param, "12.5");
        }
        else if (command.mnemonic == "PSiy")
        {
            EXPECT_EQ(command.param, "-3.2");
        }
        else if (command.mnemonic == "PSff")
        {
            EXPECT_EQ(command.param, "1.5");
        }
    }
    EXPECT_TRUE(readBackAfterSet(mount.commands(), "PSix", "PGix"));
    EXPECT_TRUE(readBackAfterSet(mount.commands(), "PSiy", "PGiy"));
    EXPECT_TRUE(readBackAfterSet(mount.commands(), "PSff", "PGff"));

    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_OK);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 12.5);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IY"), -3.2);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "FF"), 1.5);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "SX"), 0.0);
}

TEST(ATCSDriverTest, pointingTermsRejectsBeforeAnythingIsSent)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setPointingTerms(driver, {{"IX", 12.5}});
    ASSERT_EQ(countMnemonic(mount.commands(), "PSix"), 1);
    mount.clear();

    setPointingTerms(driver, {{"IX", 10001}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 0) << describe(mount.commands());
    EXPECT_TRUE(matching(mount.commands(), {"PSix", "PSiy", "PSff", "PX1f"}).empty()) << describe(mount.commands());
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 12.5);

    mount.clear();
    setPointingTerms(driver, {{"IX", -10001}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 0);
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 12.5);

    mount.clear();
    setPointingTerms(driver, {{"X1F", 21}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PX1f"), 0);
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);

    mount.clear();
    setPointingTerms(driver, {{"IX", 8}, {"IY", 10001}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "PSiy"), 0);
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 12.5);

    mount.clear();
    setPointingTerms(driver, {{"NOPE", 1}});
    EXPECT_TRUE(matching(mount.commands(), {"PSix", "PSiy", "PSff", "PSsx"}).empty());
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 12.5);

    driver.TrackState = INDI::Telescope::SCOPE_SLEWING;
    mount.clear();
    setPointingTerms(driver, {{"IX", 20}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 0) << describe(mount.commands());
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 12.5);

    driver.TrackState = INDI::Telescope::SCOPE_IDLE;
    ASSERT_TRUE(driver.Disconnect());
    mount.clear();
    setPointingTerms(driver, {{"IX", 20}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 0) << describe(mount.commands());
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
}

TEST(ATCSDriverTest, pointingFileLoadRefreshesPointingTerms)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "FF"), 0.0);

    const std::string path = pointingFile();
    {
        std::ofstream out(path);
        out << "% Maestro saved settings file.\n";
        out << "PSff+1.5 -- SetDynaCorrFF\n";
    }
    setPointingPath(driver, path);
    mount.clear();
    loadPointingFile(driver);

    EXPECT_EQ(countMnemonic(mount.commands(), "PSff"), 1) << describe(mount.commands());
    EXPECT_EQ(driver.getSwitch("ATCS_POINTING_FILE_ACTION").getState(), IPS_OK);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "FF"), 1.5);
    EXPECT_STREQ(driver.getText("ATCS_POINTING_FILE").getLabel(), "Pointing File");
    EXPECT_STREQ(driver.getSwitch("ATCS_POINTING_FILE_ACTION").getLabel(), "Pointing Params");
    std::remove(path.c_str());
}

// %.4g turns 1234.56 into 1235 and 9999.6 into 1e+04. The wire text is fixed point.
TEST(ATCSDriverTest, pointingTermsUseFixedPointAboveOneThousand)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));

    struct Sample
    {
        const char *element;
        double value;
        const char *mnemonic;
        const char *wire;
    };
    const Sample samples[] =
    {
        {"IX", 123.45, "PSix", "123.5"},
        {"IX", 1234.56, "PSix", "1234.6"},
        {"IX", 9999.6, "PSix", "9999.6"},
        {"X1F", 4.25, "PX1f", "4.25"},
        {"X1M", 12.34, "PX1m", "12.3"},
    };
    for (const Sample &sample : samples)
    {
        mount.clear();
        setPointingTerms(driver, {{sample.element, sample.value}});
        EXPECT_EQ(commandParam(mount.commands(), sample.mnemonic), sample.wire) << sample.element;
        EXPECT_EQ(commandParam(mount.commands(), sample.mnemonic).find('e'), std::string::npos) << sample.wire;
        EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_OK) << sample.element;
    }
}

TEST(ATCSDriverTest, pointingTermsReadBackFailureIsAlert)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    mount.rejectMnemonic("PGix");
    mount.clear();

    setPointingTerms(driver, {{"IX", 20}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 1) << describe(mount.commands());
    EXPECT_EQ(commandParam(mount.commands(), "PSix"), "20.0");
    EXPECT_GE(countMnemonic(mount.commands(), "PGix"), 1);
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
}

TEST(ATCSDriverTest, pointingTermsRollsBackWhenASetterFails)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    mount.rejectMnemonic("PSiy");
    mount.clear();

    setPointingTerms(driver, {{"IX", 10}, {"IY", 4}});
    EXPECT_EQ(countMnemonic(mount.commands(), "PSix"), 2) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSiy"), 1) << describe(mount.commands());
    int seenSix = 0;
    for (const auto &command : mount.commands())
    {
        if (command.mnemonic != "PSix")
            continue;
        if (seenSix == 0)
            EXPECT_EQ(command.param, "10.0");
        else
            EXPECT_EQ(command.param, "0.0");
        ++seenSix;
    }
    EXPECT_EQ(seenSix, 2);
    EXPECT_EQ(driver.getNumber("ATCS_POINTING_TERMS").getState(), IPS_ALERT);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IX"), 0.0);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_POINTING_TERMS", "IY"), 0.0);
}

void selectQuickKey(ATCSUnderTest &driver, const char *property, const char *function)
{
    INDI::PropertySwitch sp = driver.getSwitch(property);
    std::vector<ISState> states(sp.count(), ISS_OFF);
    std::vector<char *> names(sp.count());
    for (size_t i = 0; i < sp.count(); ++i)
    {
        names[i] = const_cast<char *>(sp[i].getName());
        if (std::strcmp(names[i], function) == 0)
            states[i] = ISS_ON;
    }
    ISNewSwitch(driver.getDeviceName(), property, states.data(), names.data(), static_cast<int>(names.size()));
}

void selectNone(ATCSUnderTest &driver)
{
    INDI::PropertySwitch sp = driver.getSwitch("ATCS_Q_KEY");
    std::vector<ISState> states(sp.count(), ISS_OFF);
    std::vector<char *> names(sp.count());
    for (size_t i = 0; i < sp.count(); ++i)
        names[i] = const_cast<char *>(sp[i].getName());
    ISNewSwitch(driver.getDeviceName(), "ATCS_Q_KEY", states.data(), names.data(), static_cast<int>(names.size()));
}

void disconnectDriver(ATCSUnderTest &driver)
{
    ISState off[2] = {ISS_OFF, ISS_ON};
    char connect[] = "CONNECT";
    char disconnect[] = "DISCONNECT";
    char *connectionNames[2] = {connect, disconnect};
    driver.ISNewSwitch(driver.getDeviceName(), "CONNECTION", off, connectionNames, 2);
}

TEST(ATCSDriverTest, qKeyRoundTripDoesNotWriteOnConnect)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));

    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq2"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "KGq2"), 0);
    EXPECT_GE(countMnemonic(mount.commands(), "KGq1"), 1);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("DriftToggle"));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);

    {
        std::ofstream config(configFile());
        config << "<INDIDriver>\n";
        config << "<newTextVector device='" << DEVICE_NAME << "' name='DEVICE_PORT'>\n";
        config << "  <oneText name='PORT'>" << mount.port() << "</oneText>\n";
        config << "</newTextVector>\n";
        writeSwitch(config, "CONNECTION_MODE", "CONNECTION_SERIAL", {"CONNECTION_SERIAL", "CONNECTION_TCP"});
        const std::vector<const char *> qNames(atcl::kQuickKeyFunctions,
                                               atcl::kQuickKeyFunctions + atcl::kQuickKeyFunctionCount);
        writeSwitch(config, "ATCS_Q_KEY", "Hunt", qNames);
        config << "</INDIDriver>\n";
    }
    mount.clear();
    driver.loadConfiguration();
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq2"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq7"), 0);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("DriftToggle"));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);

    ISState saveState[1] = {ISS_ON};
    char save[] = "CONFIG_SAVE";
    char *saveNames[1] = {save};
    ISNewSwitch(driver.getDeviceName(), "CONFIG_PROCESS", saveState, saveNames, 1);
    {
        std::ifstream saved(configFile());
        std::stringstream buffer;
        buffer << saved.rdbuf();
        EXPECT_EQ(buffer.str().find("ATCS_Q_KEY"), std::string::npos) << buffer.str();
    }

    mount.clear();
    selectQuickKey(driver, "ATCS_Q_KEY", "DriftToggle");
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 0);

    selectNone(driver);
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 0);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("DriftToggle"));

    driver.TrackState = INDI::Telescope::SCOPE_SLEWING;
    selectQuickKey(driver, "ATCS_Q_KEY", "GoToPark");
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"KSq1"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "GoToPark");
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq2"), 0);
    EXPECT_EQ(countMnemonic(mount.commands(), "KGq2"), 0);
    EXPECT_TRUE(readBackAfterSet(mount.commands(), "KSq1", "KGq1")) << describe(mount.commands());
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("GoToPark"));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);
    driver.TrackState = INDI::Telescope::SCOPE_IDLE;

    mount.rejectMnemonic("KSq1");
    mount.clear();
    selectQuickKey(driver, "ATCS_Q_KEY", "Hunt");
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 1);
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq2"), 0);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("GoToPark"));
}

TEST(ATCSDriverTest, qKeyReadBackFailureAndUnknownAreAlert)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    mount.rejectMnemonic("KGq1");
    mount.clear();

    selectQuickKey(driver, "ATCS_Q_KEY", "GoToPark");
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 1) << describe(mount.commands());
    EXPECT_EQ(commandParam(mount.commands(), "KSq1"), "GoToPark");
    EXPECT_GE(countMnemonic(mount.commands(), "KGq1"), 1);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), -1);

    FakeATCS mismatch;
    ASSERT_FALSE(mismatch.port().empty());
    ATCSUnderTest other;
    ASSERT_TRUE(other.connectTo(mismatch.port()));
    mismatch.setQuickKeyRead("NotAFunction");
    mismatch.clear();
    selectQuickKey(other, "ATCS_Q_KEY", "Mark");
    EXPECT_EQ(commandParam(mismatch.commands(), "KSq1"), "Mark");
    EXPECT_TRUE(readBackAfterSet(mismatch.commands(), "KSq1", "KGq1")) << describe(mismatch.commands());
    EXPECT_EQ(other.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(other.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), -1);

    mismatch.setQuickKeyRead("Hunt");
    mismatch.clear();
    selectQuickKey(other, "ATCS_Q_KEY", "GoToPark");
    EXPECT_EQ(commandParam(mismatch.commands(), "KSq1"), "GoToPark");
    EXPECT_EQ(other.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(other.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("Hunt"));
}

// Selecting the cached function must still write when the controller's KGq1 has changed.
TEST(ATCSDriverTest, qKeyWritesCachedValueWhenControllerDiffers)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("DriftToggle"));

    mount.setQuickKey(0, "Hunt");
    mount.clear();
    selectQuickKey(driver, "ATCS_Q_KEY", "DriftToggle");
    const std::vector<AtclCommand> wrote = matching(mount.commands(), {"KSq1"});
    ASSERT_EQ(wrote.size(), 1u) << describe(mount.commands());
    EXPECT_EQ(wrote[0].param, "DriftToggle");
    EXPECT_GE(countMnemonic(mount.commands(), "KGq1"), 1);
    EXPECT_TRUE(readBackAfterSet(mount.commands(), "KSq1", "KGq1")) << describe(mount.commands());
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("DriftToggle"));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);
}

TEST(ATCSDriverTest, qKeyConnectFailureIsAlertAndReconnectReadsAgain)
{
    FakeATCS silent;
    ASSERT_FALSE(silent.port().empty());
    silent.rejectMnemonic("KGq1");
    ATCSUnderTest unread;
    ASSERT_TRUE(unread.connectTo(silent.port()));
    EXPECT_GE(countMnemonic(silent.commands(), "KGq1"), 1);
    EXPECT_EQ(countMnemonic(silent.commands(), "KSq1"), 0);
    EXPECT_EQ(countMnemonic(silent.commands(), "KGq2"), 0);
    EXPECT_EQ(unread.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(unread.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), -1);

    FakeATCS blank;
    ASSERT_FALSE(blank.port().empty());
    blank.setQuickKey(0, "");
    ATCSUnderTest emptyKey;
    ASSERT_TRUE(emptyKey.connectTo(blank.port()));
    EXPECT_EQ(emptyKey.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(emptyKey.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), -1);
    EXPECT_EQ(countMnemonic(blank.commands(), "KSq1"), 0);

    FakeATCS unknown;
    ASSERT_FALSE(unknown.port().empty());
    unknown.setQuickKey(0, "NotAFunction");
    ATCSUnderTest odd;
    ASSERT_TRUE(odd.connectTo(unknown.port()));
    EXPECT_EQ(odd.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), -1);
    EXPECT_EQ(odd.getSwitch("ATCS_Q_KEY").getState(), IPS_IDLE);
    EXPECT_EQ(countMnemonic(unknown.commands(), "KSq1"), 0);
    EXPECT_EQ(countMnemonic(unknown.commands(), "KGq2"), 0);

    FakeATCS spaced;
    ASSERT_FALSE(spaced.port().empty());
    spaced.setQuickKey(0, "  Hunt  ");
    ATCSUnderTest trimmed;
    ASSERT_TRUE(trimmed.connectTo(spaced.port()));
    EXPECT_EQ(trimmed.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("Hunt"));
    EXPECT_EQ(trimmed.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);

    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    selectQuickKey(driver, "ATCS_Q_KEY", "GoToPark");
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("GoToPark"));

    disconnectDriver(driver);
    EXPECT_FALSE(driver.isConnected());
    mount.setQuickKey(0, "Wobble");
    mount.clear();
    ASSERT_TRUE(driver.connectTo(mount.port()));
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 0) << describe(mount.commands());
    EXPECT_GE(countMnemonic(mount.commands(), "KGq1"), 1);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("Wobble"));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);

    disconnectDriver(driver);
    mount.rejectMnemonic("KGq1");
    mount.clear();
    ASSERT_TRUE(driver.connectTo(mount.port()));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_ALERT);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), -1);
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq1"), 0);
}

TEST(ATCSDriverTest, settingsFileLoadRefreshesQKey)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    armSetup(driver);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("DriftToggle"));

    const std::string path = "/tmp/test_atcs_driver_" + std::to_string(getpid()) + "_qkey.txt";
    {
        std::ofstream out(path);
        out << "% Maestro saved settings file.\n";
        out << "KSq1GoToPark -- SetQuickKey1Function\n";
    }
    std::vector<char> text(path.begin(), path.end());
    text.push_back('\0');
    char element[] = "PATH";
    char *texts[1] = {text.data()};
    char *names[1] = {element};
    ISNewText(driver.getDeviceName(), "ATCS_SETTINGS_FILE", texts, names, 1);

    mount.clear();
    ISState states[2] = {ISS_OFF, ISS_ON};
    char save[] = "SAVE";
    char load[] = "LOAD";
    char *actionNames[2] = {save, load};
    ISNewSwitch(driver.getDeviceName(), "ATCS_SETTINGS_FILE_ACTION", states, actionNames, 2);

    EXPECT_EQ(driver.getSwitch("ATCS_SETTINGS_FILE_ACTION").getState(), IPS_OK);
    EXPECT_EQ(commandParam(mount.commands(), "KSq1"), "GoToPark") << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq2"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "KSq7"), 0);
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").findOnSwitchIndex(), atcl::quickKeyIndex("GoToPark"));
    EXPECT_EQ(driver.getSwitch("ATCS_Q_KEY").getState(), IPS_OK);
    std::remove(path.c_str());
}

// A settings file can replace PSrt/PSrp while Auto (Weather) stays selected.
// The station sample is sent again immediately, not after the next deadband change.
TEST(ATCSDriverTest, settingsFileLoadOnAutoRepushesWeather)
{
    FakeATCS mount;
    ASSERT_FALSE(mount.port().empty());
    ATCSUnderTest driver;
    ASSERT_TRUE(driver.connectTo(mount.port()));
    setWeatherStation(driver, "WeatherFlow");
    setRefractionSource(driver, true);
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    armSetup(driver);

    const std::string path = "/tmp/test_atcs_driver_" + std::to_string(getpid()) + "_refraction.txt";
    {
        std::ofstream out(path);
        out << "% Maestro saved settings file.\n";
        out << "PSrt+05.0degC -- SetRefractionCorrTemperature\n";
        out << "PSrp1013.25mb -- SetRefractionCorrPressure\n";
    }
    std::vector<char> text(path.begin(), path.end());
    text.push_back('\0');
    char element[] = "PATH";
    char *texts[1] = {text.data()};
    char *names[1] = {element};
    ISNewText(driver.getDeviceName(), "ATCS_SETTINGS_FILE", texts, names, 1);

    mount.clear();
    ISState states[2] = {ISS_OFF, ISS_ON};
    char save[] = "SAVE";
    char load[] = "LOAD";
    char *actionNames[2] = {save, load};
    ISNewSwitch(driver.getDeviceName(), "ATCS_SETTINGS_FILE_ACTION", states, actionNames, 2);

    EXPECT_EQ(driver.getSwitch("ATCS_SETTINGS_FILE_ACTION").getState(), IPS_OK);
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").findOnSwitchIndex(), 1);
    EXPECT_EQ(driver.getSwitch("ATCS_REFRACTION_SOURCE").getState(), IPS_OK);

    int fileTemp = -1;
    int filePressure = -1;
    int weatherTemp = -1;
    int weatherPressure = -1;
    const std::vector<AtclCommand> commands = mount.commands();
    for (int i = 0; i < static_cast<int>(commands.size()); ++i)
    {
        if (commands[i].mnemonic == "PSrt" && commands[i].param == "+05.0degC")
            fileTemp = i;
        if (commands[i].mnemonic == "PSrp" && commands[i].param == "1013.25mb")
            filePressure = i;
        if (commands[i].mnemonic == "PSrt" && commands[i].param == "+12.4degC")
            weatherTemp = i;
        if (commands[i].mnemonic == "PSrp" && commands[i].param == "0902.90mb")
            weatherPressure = i;
    }
    EXPECT_GT(fileTemp, -1) << describe(commands);
    EXPECT_GT(filePressure, -1) << describe(commands);
    EXPECT_GT(weatherTemp, fileTemp) << describe(commands);
    EXPECT_GT(weatherPressure, filePressure) << describe(commands);
    EXPECT_DOUBLE_EQ(publishedNumber(driver, "ATCS_REFRACTION_SET", "TEMPERATURE"), 12.4);
    EXPECT_NEAR(publishedNumber(driver, "ATCS_REFRACTION_SET", "PRESSURE"), 902.90, 1e-9);

    mount.clear();
    ASSERT_TRUE(deliverSnoop(driver,
                             "<setNumberVector device='WeatherFlow' name='WEATHER_PARAMETERS' state='Ok'>"
                             "<oneNumber name='WEATHER_TEMPERATURE'>12.4</oneNumber>"
                             "<oneNumber name='WEATHER_PRESSURE'>902.90</oneNumber>"
                             "</setNumberVector>"));
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrt"), 0) << describe(mount.commands());
    EXPECT_EQ(countMnemonic(mount.commands(), "PSrp"), 0) << describe(mount.commands());
    std::remove(path.c_str());
}

int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi driver configuration.
    setenv("INDICONFIG", configFile().c_str(), 1);
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    const int rc = RUN_ALL_TESTS();
    std::remove(configFile().c_str());
    std::remove((configFile() + ".default").c_str());
    return rc;
}
