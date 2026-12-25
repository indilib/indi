/*******************************************************************************
  MLAstro Robotic Polar Alignment (RPA)

  Copyright (C) 2026 Jasem Mutlaq (mutlaqja@ikarustech.com)

  ESP32-based serial protocol (MLAstroRPA custom protocol).

  This library is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License as published by the Free Software Foundation; either
  version 2.1 of the License, or (at your option) any later version.

  This library is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
*******************************************************************************/

#include "mlastro_rpa.h"

#include "indicom.h"
#include "indilogger.h"
#include "connectionplugins/connectionserial.h"

#include <cmath>
#include <cstring>
#include <memory>
#include <termios.h>

static std::unique_ptr<MLAstroRPA> rpa(new MLAstroRPA());

/////////////////////////////////////////////////////////////////////////////
/// Constructor
/////////////////////////////////////////////////////////////////////////////
MLAstroRPA::MLAstroRPA()
    : PACInterface(this)
{
    setVersion(1, 4);
    SetCapability(PAC_HAS_SPEED    |
                  PAC_CAN_REVERSE  |
                  PAC_HAS_POSITION |
                  PAC_CAN_HOME     |
                  PAC_HAS_BACKLASH |
                  PAC_CAN_JOG);

    m_JogTimer.setInterval(JOG_RESEND_MS);
    m_JogTimer.callOnTimeout([this]()
    {
        resendJog();
    });
}

/////////////////////////////////////////////////////////////////////////////
/// Basic device info
/////////////////////////////////////////////////////////////////////////////
const char *MLAstroRPA::getDefaultName()
{
    return "MLAstro RPA";
}

/////////////////////////////////////////////////////////////////////////////
/// initProperties
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::initProperties()
{
    INDI::DefaultDevice::initProperties();

    // Initialise the PAC interface properties (main control tab)
    PACI::initProperties(MAIN_CONTROL_TAB);

    // Speed: 1–5 levels as defined by the MLAstro protocol
    SpeedNP[0].setMin(1);
    SpeedNP[0].setMax(5);
    SpeedNP[0].setStep(1);
    SpeedNP[0].setValue(3);

    // ── Main Control tab ──────────────────────────────────────────────────

    // Current machine state (read-only text)
    StatusTP[0].fill("STATUS", "State", "Unknown");
    StatusTP.fill(getDeviceName(), "RPA_STATUS", "Status", MAIN_CONTROL_TAB, IP_RO, 60, IPS_IDLE);

    // WiFi connection light
    WiFiLP[0].fill("WIFI", "WiFi", IPS_IDLE);
    WiFiLP.fill(getDeviceName(), "RPA_WIFI", "WiFi", MAIN_CONTROL_TAB, IPS_IDLE);

    // ── Options tab ───────────────────────────────────────────────────────

    // Azimuth soft limits
    AzSoftLimitsNP[AZ_LIMIT_MIN].fill("AZ_LIMIT_MIN", "Min (deg)", "%.2f", -90, 0, 0.5, -9.0);
    AzSoftLimitsNP[AZ_LIMIT_MAX].fill("AZ_LIMIT_MAX", "Max (deg)", "%.2f", 0, 90, 0.5, 9.0);
    AzSoftLimitsNP.fill(getDeviceName(), "AZ_SOFT_LIMITS", "AZ Limits",
                        OPTIONS_TAB, IP_RW, 60, IPS_IDLE);

    // Altitude soft limits
    AltSoftLimitsNP[ALT_LIMIT_MIN].fill("ALT_LIMIT_MIN", "Min (deg)", "%.2f", -90, 0, 0.5, -9.0);
    AltSoftLimitsNP[ALT_LIMIT_MAX].fill("ALT_LIMIT_MAX", "Max (deg)", "%.2f", 0, 90, 0.5, 9.0);
    AltSoftLimitsNP.fill(getDeviceName(), "ALT_SOFT_LIMITS", "ALT Limits",
                         OPTIONS_TAB, IP_RW, 60, IPS_IDLE);

    // Altitude overshoot routine — the platform settles more stably when it
    // comes to rest moving upward. When enabled for a direction, the device
    // overshoots the target on that leg and returns for a final upward approach.
    AltOvershootSP[ALT_OVERSHOOT_ENABLED].fill("INDI_ENABLED", "Enable Overshoot on Firmware", ISS_OFF);
    AltOvershootSP[ALT_OVERSHOOT_DISABLED].fill("INDI_DISABLED", "Disable", ISS_ON);
    AltOvershootSP.fill(getDeviceName(), "ALT_OVERSHOOT", "Alt Overshoot",
                        OPTIONS_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    AltOvershootDirSP[ALT_OVERSHOOT_UP].fill("OVERSHOOT_UP", "On Move Up", ISS_OFF);
    AltOvershootDirSP[ALT_OVERSHOOT_DOWN].fill("OVERSHOOT_DOWN", "On Move Down", ISS_ON);
    AltOvershootDirSP.fill(getDeviceName(), "ALT_OVERSHOOT_DIR", "Overshoot Direction",
                           OPTIONS_TAB, IP_RW, ISR_NOFMANY, 60, IPS_IDLE);

    AltOvershootAmountNP[0].fill("AMOUNT", "Amount (deg)", "%.4f", 0, 10.9997, 0.1, 2.0);
    AltOvershootAmountNP.fill(getDeviceName(), "ALT_OVERSHOOT_AMOUNT", "Overshoot Amount",
                              OPTIONS_TAB, IP_RW, 60, IPS_IDLE);

    // ── Correction tab ────────────────────────────────────────────────────
    // Driver-side correction shaping (mirrors the MLAstro N.I.N.A. plugin):
    //   * "Correction Percentage" (default 75%, 1-100%) is applied to Azimuth on
    //     every automated correction, and to Altitude when the software overshoot
    //     is not active for the current correction direction. Applying slightly
    //     less than the full error prevents overcorrection; the client simply
    //     repeats the run until the error converges.
    //   * "Software Overshoot (ALT)": when enabled for the current correction
    //     direction, the Alt axis corrects 100% of the error and then travels the
    //     configured overshoot (0-240 arcmin) past the target, so the platform
    //     always settles from the same direction.
    CorrectionPercentNP[0].fill("CORRECTION_PERCENT", "Correction (%)", "%.0f", 1, 100, 1, 75);
    CorrectionPercentNP.fill(getDeviceName(), "RPA_CORRECTION_PERCENT", "Correction Percentage",
                             CORRECTION_TAB, IP_RW, 60, IPS_IDLE);

    CorrectionOvershootSP[CORR_OVERSHOOT_ENABLED].fill("INDI_ENABLED", "Enable overshoot", ISS_OFF);
    CorrectionOvershootSP[CORR_OVERSHOOT_DISABLED].fill("INDI_DISABLED", "Disable", ISS_ON);
    CorrectionOvershootSP.fill(getDeviceName(), "RPA_CORRECTION_OVERSHOOT", "Software Overshoot (ALT)",
                               CORRECTION_TAB, IP_RW, ISR_1OFMANY, 60, IPS_IDLE);

    CorrectionOvershootDirSP[CORR_OVERSHOOT_UP].fill("OVERSHOOT_UP", "Run overshoot for moving Up", ISS_OFF);
    CorrectionOvershootDirSP[CORR_OVERSHOOT_DOWN].fill("OVERSHOOT_DOWN", "Run overshoot for moving Down",
            ISS_ON);
    CorrectionOvershootDirSP.fill(getDeviceName(), "RPA_CORRECTION_OVERSHOOT_DIR", "Run Overshoot Direction",
                                  CORRECTION_TAB, IP_RW, ISR_NOFMANY, 60, IPS_IDLE);

    CorrectionOvershootAmountNP[0].fill("AMOUNT", "Amount (arcmin)", "%.1f", 0, 240, 1, 30);
    CorrectionOvershootAmountNP.fill(getDeviceName(), "RPA_CORRECTION_OVERSHOOT_AMOUNT",
                                     "Overshoot Amount (arcmin)", CORRECTION_TAB, IP_RW, 60, IPS_IDLE);

    // ── Motor Config tab ──────────────────────────────────────────────────

    // Azimuth motor settings
    AzMotorNP[AZ_RUN_CURRENT].fill("AZ_RUN_CURRENT",   "Run Current (mA)",   "%.0f", 100, 3000, 50, 800);
    AzMotorNP[AZ_HOLD_CURRENT].fill("AZ_HOLD_CURRENT", "Hold Current (mA)",  "%.0f", 0,   2000, 50, 200);
    AzMotorNP[AZ_MICROSTEPS].fill("AZ_MICROSTEPS",     "Microsteps",         "%.0f", 1,   256,  1,  64);
    AzMotorNP[AZ_ACCEL].fill("AZ_ACCEL",               "Acceleration",       "%.0f", 100, 50000, 100, 5000);
    AzMotorNP[AZ_DECEL].fill("AZ_DECEL",               "Deceleration",       "%.0f", 100, 50000, 100, 5000);
    AzMotorNP[AZ_STEPS_PER_DEG].fill("AZ_STEPS_PER_DEG", "Steps/Degree",     "%.0f", 1, 100000, 1, 3200);
    AzMotorNP[AZ_START_BOOST].fill("AZ_START_BOOST",   "Start Boost (%)",    "%.0f", 0, 100, 1, 10);
    AzMotorNP[AZ_COOL_STEP].fill("AZ_COOL_STEP",       "CoolStep (%)",       "%.0f", 0, 100, 1, 0);
    AzMotorNP[AZ_RUN_MODE].fill("AZ_RUN_MODE",         "Mode (0=SC 1=SpC)",  "%.0f", 0, 1,   1, 0);
    AzMotorNP.fill(getDeviceName(), "AZ_MOTOR_CONFIG", "Azimuth Motor",
                   MOTOR_CONFIG_TAB, IP_RW, 60, IPS_IDLE);

    // Altitude motor settings
    AltMotorNP[ALT_RUN_CURRENT].fill("ALT_RUN_CURRENT",   "Run Current (mA)",  "%.0f", 100, 3000, 50, 800);
    AltMotorNP[ALT_HOLD_CURRENT].fill("ALT_HOLD_CURRENT", "Hold Current (mA)", "%.0f", 0,   2000, 50, 200);
    AltMotorNP[ALT_MICROSTEPS].fill("ALT_MICROSTEPS",     "Microsteps",        "%.0f", 1,   256,  1,  64);
    AltMotorNP[ALT_ACCEL].fill("ALT_ACCEL",               "Acceleration",      "%.0f", 100, 50000, 100, 5000);
    AltMotorNP[ALT_DECEL].fill("ALT_DECEL",               "Deceleration",      "%.0f", 100, 50000, 100, 5000);
    AltMotorNP[ALT_STEPS_PER_DEG].fill("ALT_STEPS_PER_DEG", "Steps/Degree",   "%.0f", 1, 100000, 1, 3200);
    AltMotorNP[ALT_START_BOOST].fill("ALT_START_BOOST",   "Start Boost (%)",   "%.0f", 0, 100, 1, 10);
    AltMotorNP[ALT_COOL_STEP].fill("ALT_COOL_STEP",       "CoolStep (%)",      "%.0f", 0, 100, 1, 0);
    AltMotorNP[ALT_RUN_MODE].fill("ALT_RUN_MODE",         "Mode (0=SC 1=SpC)", "%.0f", 0, 1,   1, 0);
    AltMotorNP.fill(getDeviceName(), "ALT_MOTOR_CONFIG", "Altitude Motor",
                    MOTOR_CONFIG_TAB, IP_RW, 60, IPS_IDLE);

    // Save & Reboot button
    SaveRebootSP[0].fill("SAVE_REBOOT", "Save & Reboot", ISS_OFF);
    SaveRebootSP.fill(getDeviceName(), "RPA_SAVE_REBOOT", "Save & Reboot",
                      MOTOR_CONFIG_TAB, IP_RW, ISR_ATMOST1, 60, IPS_IDLE);

    // ── Network tab ──────────────────────────────────────────────────────
    StationSSIDTP[0].fill("STATION_SSID", "Station SSID", "");
    StationSSIDTP.fill(getDeviceName(), "RPA_STATION_SSID", "Station SSID",
                       NETWORK_TAB, IP_RW, 60, IPS_IDLE);

    // Write-only: never read back, never saved to the local config file.
    StationPasswordTP[0].fill("STATION_PASSWORD", "Station Password", "");
    StationPasswordTP.fill(getDeviceName(), "RPA_STATION_PASSWORD", "Station Password",
                           NETWORK_TAB, IP_WO, 60, IPS_IDLE);

    APConfigTP[AP_SSID].fill("AP_SSID", "AP SSID", "");
    APConfigTP[AP_IP].fill("AP_IP", "AP IP Address", "");
    APConfigTP.fill(getDeviceName(), "RPA_AP_CONFIG", "Access Point",
                    NETWORK_TAB, IP_RW, 60, IPS_IDLE);

    // Write-only: never read back, never saved to the local config file.
    APPasswordTP[0].fill("AP_PASSWORD", "AP Password", "");
    APPasswordTP.fill(getDeviceName(), "RPA_AP_PASSWORD", "AP Password",
                      NETWORK_TAB, IP_WO, 60, IPS_IDLE);

    // ── Info tab ──────────────────────────────────────────────────────────
    FirmwareInfoTP[FIRMWARE_VERSION].fill("FIRMWARE_VERSION", "Firmware", "");
    FirmwareInfoTP[FIRMWARE_SERIAL].fill("FIRMWARE_SERIAL",   "Serial Number", "");
    FirmwareInfoTP.fill(getDeviceName(), "RPA_FIRMWARE_INFO", "Firmware", INFO_TAB, IP_RO, 60, IPS_IDLE);

    WiFiInfoTP[WIFI_INFO_AP_SSID].fill("AP_SSID",  "AP SSID",     "");
    WiFiInfoTP[WIFI_INFO_AP_IP].fill("AP_IP",      "AP IP",       "");
    WiFiInfoTP[WIFI_INFO_AP_MAC].fill("AP_MAC",    "AP MAC",      "");
    WiFiInfoTP[WIFI_INFO_STA_SSID].fill("STA_SSID", "Station SSID", "");
    WiFiInfoTP[WIFI_INFO_STA_IP].fill("STA_IP",    "Station IP",  "");
    WiFiInfoTP[WIFI_INFO_STA_MAC].fill("STA_MAC",  "Station MAC", "");
    WiFiInfoTP.fill(getDeviceName(), "RPA_WIFI_INFO", "WiFi Info", INFO_TAB, IP_RO, 60, IPS_IDLE);

    setDriverInterface(AUX_INTERFACE | PAC_INTERFACE);

    // Serial connection
    serialConnection = new Connection::Serial(this);
    serialConnection->registerHandshake([&]()
    {
        return Handshake();
    });
    serialConnection->setDefaultBaudRate(Connection::Serial::B_115200);
    registerConnection(serialConnection);

    addAuxControls();
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// updateProperties
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::updateProperties()
{
    INDI::DefaultDevice::updateProperties();

    if (isConnected())
    {
        defineProperty(StatusTP);
        defineProperty(WiFiLP);
        defineProperty(AzSoftLimitsNP);
        defineProperty(AltSoftLimitsNP);
        defineProperty(AltOvershootSP);
        defineProperty(AltOvershootDirSP);
        defineProperty(AltOvershootAmountNP);
        // Clients order the tabs by when they first see them: define the PAC properties here so that
        // Motion Control comes right after Options, before the driver's own tabs.
        PACI::updateProperties();
        defineProperty(CorrectionPercentNP);
        defineProperty(CorrectionOvershootSP);
        defineProperty(CorrectionOvershootDirSP);
        defineProperty(CorrectionOvershootAmountNP);
        defineProperty(AzMotorNP);
        defineProperty(AltMotorNP);
        defineProperty(SaveRebootSP);
        defineProperty(StationSSIDTP);
        defineProperty(StationPasswordTP);
        defineProperty(APConfigTP);
        defineProperty(APPasswordTP);
        defineProperty(FirmwareInfoTP);
        defineProperty(WiFiInfoTP);
    }
    else
    {
        deleteProperty(StatusTP);
        deleteProperty(WiFiLP);
        deleteProperty(AzSoftLimitsNP);
        deleteProperty(AltSoftLimitsNP);
        deleteProperty(AltOvershootSP);
        deleteProperty(AltOvershootDirSP);
        deleteProperty(AltOvershootAmountNP);
        deleteProperty(CorrectionPercentNP);
        deleteProperty(CorrectionOvershootSP);
        deleteProperty(CorrectionOvershootDirSP);
        deleteProperty(CorrectionOvershootAmountNP);
        deleteProperty(AzMotorNP);
        deleteProperty(AltMotorNP);
        deleteProperty(SaveRebootSP);
        deleteProperty(StationSSIDTP);
        deleteProperty(StationPasswordTP);
        deleteProperty(APConfigTP);
        deleteProperty(APPasswordTP);
        deleteProperty(FirmwareInfoTP);
        deleteProperty(WiFiInfoTP);

        // The device stops a jog by itself once the move commands stop (500 ms watchdog).
        clearJog();
        m_InJogMode = false;

        PACI::updateProperties();
    }

    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// saveConfigItems
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::saveConfigItems(FILE *fp)
{
    INDI::DefaultDevice::saveConfigItems(fp);
    PACI::saveConfigItems(fp);

    // Device-specific settings. Saving these here makes them persist on the very
    // first save as well (saveConfig(property) alone only records into an already
    // existing config file). Password / SSID text properties are intentionally
    // excluded: the passwords are write-only and the firmware re-reports the rest.
    AzSoftLimitsNP.save(fp);
    AltSoftLimitsNP.save(fp);
    AltOvershootSP.save(fp);
    AltOvershootDirSP.save(fp);
    AltOvershootAmountNP.save(fp);
    AzMotorNP.save(fp);
    AltMotorNP.save(fp);
    CorrectionPercentNP.save(fp);
    CorrectionOvershootSP.save(fp);
    CorrectionOvershootDirSP.save(fp);
    CorrectionOvershootAmountNP.save(fp);
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// Handshake
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::Handshake()
{
    PortFD = serialConnection->getPortFD();
    m_BacklashLogged = false;

    // Flush any stale data
    tcflush(PortFD, TCIOFLUSH);

    // Small pause to let the device settle
    usleep(200000);

    // Send the takeover handshake command
    char res[DRIVER_LEN] = {0};
    if (!sendCommand("[MLAstroRPA-TC]", res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("Unexpected handshake response: %s", res);
        return false;
    }

    // Newer firmware replies "ok,firmware X.Y.Z,SN:AA:BB:CC:DD:EE:F0".
    // Older firmware just replies "ok" with no version/serial info.
    const char *fwStart = strchr(res, ',');
    const char *snField = strstr(res, "SN:");
    if (fwStart && snField && snField > fwStart)
    {
        fwStart++;  // skip comma
        size_t fwLen = static_cast<size_t>(snField - fwStart);
        while (fwLen > 0 && (fwStart[fwLen - 1] == ',' || fwStart[fwLen - 1] == ' '))
            fwLen--;

        char fwVersion[64] = {0};
        if (fwLen >= sizeof(fwVersion))
            fwLen = sizeof(fwVersion) - 1;
        strncpy(fwVersion, fwStart, fwLen);

        FirmwareInfoTP[FIRMWARE_VERSION].setText(fwVersion);
        FirmwareInfoTP[FIRMWARE_SERIAL].setText(snField + 3);
        FirmwareInfoTP.setState(IPS_OK);
        FirmwareInfoTP.apply();

        LOGF_INFO("Connected to %s (Serial: %s).", fwVersion, snField + 3);
    }

    // Lock the device into relative (angle) mode for all subsequent moves
    if (!sendCommand("JoRe:1", res))
    {
        LOG_WARN("Could not set relative mode – proceeding anyway.");
    }

    // Read initial telemetry to populate properties
    char telem[DRIVER_LEN] = {0};
    if (sendCommand("?", telem))
        parseTelemetry(telem);

    LOG_INFO("MLAstro RPA connected and ready.");
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// TimerHit
/////////////////////////////////////////////////////////////////////////////
void MLAstroRPA::TimerHit()
{
    if (!isConnected())
        return;

    char res[DRIVER_LEN] = {0};
    if (sendCommand("?", res))
        parseTelemetry(res);

    checkMotionComplete();

    SetTimer(getCurrentPollingPeriod());
}

/////////////////////////////////////////////////////////////////////////////
/// parseTelemetry
/// Format: <STATUS|Mpos:X.XXXXX,Y.YYYYY|>key:val,key:val,...
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::parseTelemetry(const char *response)
{
    if (!response || *response == '\0')
        return false;

    // ── 1. Extract STATUS ────────────────────────────────────────────────
    const char *lt = strchr(response, '<');
    const char *pipe1 = strchr(response, '|');
    if (lt && pipe1 && pipe1 > lt)
    {
        char status[64] = {0};
        int len = static_cast<int>(pipe1 - lt - 1);
        if (len > 0 && len < static_cast<int>(sizeof(status)))
        {
            strncpy(status, lt + 1, len);
            status[len] = '\0';
            if (strcmp(StatusTP[0].getText(), status) != 0)
            {
                StatusTP[0].setText(status);
                StatusTP.setState(IPS_OK);
                StatusTP.apply();
            }
            m_IsMoving = (strstr(status, "MOVING")   != nullptr ||
                          strstr(status, "ALIGNING")  != nullptr);
            m_IsHoming = (strstr(status, "HOMING")    != nullptr);
        }
    }

    // ── 2. Extract Mpos: AZ, ALT ─────────────────────────────────────────
    const char *mpos = strstr(response, "Mpos:");
    if (mpos)
    {
        double azDeg = 0.0, altDeg = 0.0;
        if (sscanf(mpos + 5, "%lf,%lf", &azDeg, &altDeg) == 2)
        {
            PositionNP[POSITION_AZ].setValue(azDeg);
            PositionNP[POSITION_ALT].setValue(altDeg);
            PositionNP.setState(m_IsMoving ? IPS_BUSY : IPS_OK);
            PositionNP.apply();
        }
    }

    // ── 3. Parse DATA_SETTING key:value pairs ────────────────────────────
    const char *dataStart = strstr(response, "|>");
    if (!dataStart)
        return true;  // No data section; that's OK.
    dataStart += 2;   // Skip "|>"

    // Work on a mutable copy
    char data[DRIVER_LEN] = {0};
    strncpy(data, dataStart, DRIVER_LEN - 1);

    bool sawBacklash = false;
    char *token = strtok(data, ",");
    while (token)
    {
        char key[32] = {0};
        char val[64] = {0};

        if (sscanf(token, "%31[^:]:%63s", key, val) == 2)
        {
            double v = atof(val);

            if      (strcmp(key, "SLvl") == 0)
            {
                SpeedNP[0].setValue(v);
                SpeedNP.setState(IPS_OK);
                SpeedNP.apply();
            }
            else if (strcmp(key, "Home") == 0)
            {
                // A home reference is set: Return Home needs one.
                m_IsHomed = (v != 0.0);
            }
            else if (strcmp(key, "WSta") == 0)
            {
                WiFiLP[0].setState(v != 0.0 ? IPS_OK : IPS_IDLE);
                WiFiLP.apply();
            }
            else if (strcmp(key, "Back") == 0)
            {
                sawBacklash = true;
                int idx = (v != 0.0) ? DefaultDevice::INDI_ENABLED : DefaultDevice::INDI_DISABLED;
                BacklashSP.reset();
                BacklashSP[idx].setState(ISS_ON);
                BacklashSP.setState(IPS_OK);
                BacklashSP.apply();
            }
            else if (strcmp(key, "AzBl") == 0)
            {
                sawBacklash = true;
                BacklashNP[BACKLASH_AZ].setValue(v);
                BacklashNP.setState(IPS_OK);
                BacklashNP.apply();
            }
            else if (strcmp(key, "AlBl") == 0)
            {
                sawBacklash = true;
                BacklashNP[BACKLASH_ALT].setValue(v);
                BacklashNP.setState(IPS_OK);
                BacklashNP.apply();
            }
            else if (strcmp(key, "AzPH") == 0)
            {
                // AzPH is the actual motor position — already captured via Mpos; keep in sync
                PositionNP[POSITION_AZ].setValue(v);
            }
            else if (strcmp(key, "AlPH") == 0)
            {
                PositionNP[POSITION_ALT].setValue(v);
            }
            // ── Soft limits
            else if (strcmp(key, "AzL1") == 0)
            {
                AzSoftLimitsNP[AZ_LIMIT_MIN].setValue(v);
                AzSoftLimitsNP.setState(IPS_OK);
                AzSoftLimitsNP.apply();
            }
            else if (strcmp(key, "AzL2") == 0)
            {
                AzSoftLimitsNP[AZ_LIMIT_MAX].setValue(v);
                AzSoftLimitsNP.setState(IPS_OK);
                AzSoftLimitsNP.apply();
            }
            else if (strcmp(key, "AlL1") == 0)
            {
                AltSoftLimitsNP[ALT_LIMIT_MIN].setValue(v);
                AltSoftLimitsNP.setState(IPS_OK);
                AltSoftLimitsNP.apply();
            }
            else if (strcmp(key, "AlL2") == 0)
            {
                AltSoftLimitsNP[ALT_LIMIT_MAX].setValue(v);
                AltSoftLimitsNP.setState(IPS_OK);
                AltSoftLimitsNP.apply();
            }
            // ── Altitude overshoot routine
            else if (strcmp(key, "Over") == 0)
            {
                int idx = (v != 0.0) ? ALT_OVERSHOOT_ENABLED : ALT_OVERSHOOT_DISABLED;
                AltOvershootSP.reset();
                AltOvershootSP[idx].setState(ISS_ON);
                AltOvershootSP.setState(IPS_OK);
                AltOvershootSP.apply();
            }
            else if (strcmp(key, "OvUp") == 0)
            {
                AltOvershootDirSP[ALT_OVERSHOOT_UP].setState(v != 0.0 ? ISS_ON : ISS_OFF);
                AltOvershootDirSP.setState(IPS_OK);
                AltOvershootDirSP.apply();
            }
            else if (strcmp(key, "OvDn") == 0)
            {
                AltOvershootDirSP[ALT_OVERSHOOT_DOWN].setState(v != 0.0 ? ISS_ON : ISS_OFF);
                AltOvershootDirSP.setState(IPS_OK);
                AltOvershootDirSP.apply();
            }
            else if (strcmp(key, "OvD") == 0)
            {
                m_OvshD = v;
                AltOvershootAmountNP[0].setValue(m_OvshD + m_OvshM / 60.0 + m_OvshS / 3600.0);
                AltOvershootAmountNP.setState(IPS_OK);
                AltOvershootAmountNP.apply();
            }
            else if (strcmp(key, "OvM") == 0)
            {
                m_OvshM = v;
                AltOvershootAmountNP[0].setValue(m_OvshD + m_OvshM / 60.0 + m_OvshS / 3600.0);
                AltOvershootAmountNP.apply();
            }
            else if (strcmp(key, "OvS") == 0)
            {
                m_OvshS = v;
                AltOvershootAmountNP[0].setValue(m_OvshD + m_OvshM / 60.0 + m_OvshS / 3600.0);
                AltOvershootAmountNP.apply();
            }
            // ── Azimuth motor config
            else if (strcmp(key, "AzIR")  == 0)
            {
                AzMotorNP[AZ_RUN_CURRENT].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzIH")  == 0)
            {
                AzMotorNP[AZ_HOLD_CURRENT].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzMS")  == 0)
            {
                AzMotorNP[AZ_MICROSTEPS].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzAc")  == 0)
            {
                AzMotorNP[AZ_ACCEL].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzDec") == 0)
            {
                AzMotorNP[AZ_DECEL].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzSD")  == 0)
            {
                AzMotorNP[AZ_STEPS_PER_DEG].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzSB")  == 0)
            {
                AzMotorNP[AZ_START_BOOST].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzSC")  == 0)
            {
                AzMotorNP[AZ_COOL_STEP].setValue(v);
                AzMotorNP.apply();
            }
            else if (strcmp(key, "AzRM")  == 0)
            {
                AzMotorNP[AZ_RUN_MODE].setValue(v);
                AzMotorNP.setState(IPS_OK);
                AzMotorNP.apply();
            }
            // Azimuth reverse — sync PAC reverse property
            else if (strcmp(key, "AzRD")  == 0)
            {
                int idx = (v != 0.0) ? DefaultDevice::INDI_ENABLED : DefaultDevice::INDI_DISABLED;
                AZReverseSP.reset();
                AZReverseSP[idx].setState(ISS_ON);
                AZReverseSP.setState(IPS_OK);
                AZReverseSP.apply();
            }
            // ── Altitude motor config
            else if (strcmp(key, "AlIR")  == 0)
            {
                AltMotorNP[ALT_RUN_CURRENT].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlIH")  == 0)
            {
                AltMotorNP[ALT_HOLD_CURRENT].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlMS")  == 0)
            {
                AltMotorNP[ALT_MICROSTEPS].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlAc")  == 0)
            {
                AltMotorNP[ALT_ACCEL].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlDe")  == 0)
            {
                AltMotorNP[ALT_DECEL].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlSD")  == 0)
            {
                AltMotorNP[ALT_STEPS_PER_DEG].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlSB")  == 0)
            {
                AltMotorNP[ALT_START_BOOST].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlSC")  == 0)
            {
                AltMotorNP[ALT_COOL_STEP].setValue(v);
                AltMotorNP.apply();
            }
            else if (strcmp(key, "AlRM")  == 0)
            {
                AltMotorNP[ALT_RUN_MODE].setValue(v);
                AltMotorNP.setState(IPS_OK);
                AltMotorNP.apply();
            }
            // Altitude reverse
            else if (strcmp(key, "AlRD")  == 0)
            {
                int idx = (v != 0.0) ? DefaultDevice::INDI_ENABLED : DefaultDevice::INDI_DISABLED;
                ALTReverseSP.reset();
                ALTReverseSP[idx].setState(ISS_ON);
                ALTReverseSP.setState(IPS_OK);
                ALTReverseSP.apply();
            }
            // ── WiFi info (string values)
            else if (strcmp(key, "APss") == 0)
            {
                WiFiInfoTP[WIFI_INFO_AP_SSID].setText(val);
                WiFiInfoTP.apply();
            }
            else if (strcmp(key, "APip") == 0)
            {
                WiFiInfoTP[WIFI_INFO_AP_IP].setText(val);
                WiFiInfoTP.apply();
            }
            else if (strcmp(key, "APma") == 0)
            {
                WiFiInfoTP[WIFI_INFO_AP_MAC].setText(val);
                WiFiInfoTP.apply();
            }
            else if (strcmp(key, "STAs") == 0)
            {
                WiFiInfoTP[WIFI_INFO_STA_SSID].setText(val);
                WiFiInfoTP.apply();
            }
            else if (strcmp(key, "STAi") == 0)
            {
                WiFiInfoTP[WIFI_INFO_STA_IP].setText(val);
                WiFiInfoTP.setState(IPS_OK);
                WiFiInfoTP.apply();
            }
            else if (strcmp(key, "STAm") == 0)
            {
                WiFiInfoTP[WIFI_INFO_STA_MAC].setText(val);
                WiFiInfoTP.apply();
            }
        }
        token = strtok(nullptr, ",");
    }

    // The firmware reports its backlash state on every poll but the driver used to
    // parse it silently, so a client log could never show whether it was enabled.
    // Log it once per connection to make that diagnosable.
    if (sawBacklash && !m_BacklashLogged)
    {
        m_BacklashLogged = true;
        const bool enabled = BacklashSP[DefaultDevice::INDI_ENABLED].getState() == ISS_ON;
        LOGF_INFO("Backlash compensation %s (AZ %d, ALT %d steps).",
                  enabled ? "enabled" : "disabled",
                  static_cast<int>(BacklashNP[BACKLASH_AZ].getValue()),
                  static_cast<int>(BacklashNP[BACKLASH_ALT].getValue()));
    }

    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// checkMotionComplete
/////////////////////////////////////////////////////////////////////////////
void MLAstroRPA::checkMotionComplete()
{
    // If we were busy and are no longer moving, finalize states
    if (!m_IsMoving)
    {
        if (ManualAdjustmentNP.getState() == IPS_BUSY)
        {
            ManualAdjustmentNP.setState(IPS_OK);
            ManualAdjustmentNP.apply();
            LOG_INFO("MLAstro RPA motion complete.");
        }

        if (m_IsHoming && HomeSP.getState() == IPS_BUSY)
        {
            m_IsHoming = false;
            HomeSP.setState(IPS_OK);
            HomeSP.apply();
            LOG_INFO("MLAstro RPA homing complete.");
        }
    }
}

/////////////////////////////////////////////////////////////////////////////
/// degreesToDMS – helper
/////////////////////////////////////////////////////////////////////////////
void MLAstroRPA::degreesToDMS(double degrees, int &d, int &m, int &s, bool &positive)
{
    positive = (degrees >= 0.0);
    double abs_deg = std::fabs(degrees);
    d = static_cast<int>(abs_deg);
    double rem = (abs_deg - d) * 60.0;
    m = static_cast<int>(rem);
    s = static_cast<int>((rem - m) * 60.0 + 0.5);  // round to nearest arcsec
    // Handle carry-over
    if (s >= 60)
    {
        s -= 60;
        m += 1;
    }
    if (m >= 60)
    {
        m -= 60;
        d += 1;
    }
}

/////////////////////////////////////////////////////////////////////////////
/// sendRelativeMove – sets angle then issues the direction command
/////////////////////////////////////////////////////////////////////////////
IPState MLAstroRPA::sendRelativeMove(double degrees, const char *cmdPos, const char *cmdNeg)
{
    if (degrees == 0.0)
        return IPS_OK;

    // In jog mode the move command would start a jog instead of a move by an angle.
    if (isJogging())
    {
        LOG_ERROR("Stop jogging before moving an axis.");
        return IPS_ALERT;
    }

    int d, m, s;
    bool positive;
    degreesToDMS(degrees, d, m, s, positive);

    // Set degrees/minutes/seconds on the device, then fire the direction command
    char cmd[DRIVER_LEN] = {0};
    snprintf(cmd, DRIVER_LEN, "ReDe:%d,ReAM:%d,ReAS:%d,%s", d, m, s,
             positive ? cmdPos : cmdNeg);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return IPS_ALERT;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("Unexpected move response: %s", res);
        // Log protocol errors for diagnostics
        if (strstr(res, "Soft Limit"))
            LOG_ERROR("Motion rejected: soft limit reached.");
        else if (strstr(res, "Hard Limit"))
            LOG_ERROR("Motion rejected: hard limit triggered.");
        else if (strstr(res, "Not homed"))
            LOG_ERROR("Motion rejected: device is not homed.");
        else if (strstr(res, "System Locked"))
            LOG_ERROR("Motion rejected: system is locked (error state).");
        return IPS_ALERT;
    }

    LOGF_INFO("Relative move: %.4f° → D=%d M=%d S=%d dir=%s",
              degrees, d, m, s, positive ? "positive" : "negative");

    m_IsMoving = true;
    return IPS_BUSY;
}

/////////////////////////////////////////////////////////////////////////////
/// applyCorrectionAZ – scale a requested step by the correction percentage
/////////////////////////////////////////////////////////////////////////////
double MLAstroRPA::applyCorrectionAZ(double azDegrees) const
{
    return azDegrees * CorrectionPercentNP[0].getValue() / 100.0;
}

/////////////////////////////////////////////////////////////////////////////
/// applyCorrectionALT – correction percentage, or full error + overshoot
/////////////////////////////////////////////////////////////////////////////
double MLAstroRPA::applyCorrectionALT(double altDegrees) const
{
    // A zero request is never turned into an overshoot move.
    if (altDegrees == 0.0)
        return 0.0;

    const bool master = CorrectionOvershootSP[CORR_OVERSHOOT_ENABLED].getState() == ISS_ON;
    const bool dirEnabled = (altDegrees > 0.0)
                            ? CorrectionOvershootDirSP[CORR_OVERSHOOT_UP].getState()   == ISS_ON
                            : CorrectionOvershootDirSP[CORR_OVERSHOOT_DOWN].getState() == ISS_ON;

    if (master && dirEnabled)
    {
        // Full correction plus the configured overshoot past the target.
        const double overshoot = CorrectionOvershootAmountNP[0].getValue() / 60.0; // arcmin → deg
        return altDegrees + (altDegrees > 0.0 ? overshoot : -overshoot);
    }

    return altDegrees * CorrectionPercentNP[0].getValue() / 100.0;
}

/////////////////////////////////////////////////////////////////////////////
/// MoveAZ
/////////////////////////////////////////////////////////////////////////////
IPState MLAstroRPA::MoveAZ(double degrees)
{
    const double requested = degrees;
    degrees = applyCorrectionAZ(degrees);

    if (degrees != requested)
        LOGF_INFO("MoveAZ: correction applied — requested %.4f° → %.4f° (%.0f%%).",
                  requested, degrees, CorrectionPercentNP[0].getValue());

    // positive = East → MAzR, negative = West → MAzL
    return sendRelativeMove(degrees, "MAzR:1", "MAzL:1");
}

/////////////////////////////////////////////////////////////////////////////
/// MoveALT
/////////////////////////////////////////////////////////////////////////////
IPState MLAstroRPA::MoveALT(double degrees)
{
    const double requested = degrees;
    degrees = applyCorrectionALT(degrees);

    if (degrees != requested)
        LOGF_INFO("MoveALT: correction applied — requested %.4f° → %.4f°.",
                  requested, degrees);

    // positive = Up → MAlU, negative = Down → MAlD
    return sendRelativeMove(degrees, "MAlU:1", "MAlD:1");
}

/////////////////////////////////////////////////////////////////////////////
/// MoveBoth
/// Uses the MLAstro alignment chained command to move both axes with a single
/// serial command.  The device handles the AZ→ALT sequencing internally and
/// the completion is detected via telemetry (STATUS transitions from ALIGNING
/// to ALIGN_COMPLETED / READY), exactly like single-axis alignment moves.
/////////////////////////////////////////////////////////////////////////////
IPState MLAstroRPA::MoveBoth(double azDegrees, double altDegrees)
{
    const double requestedAz  = azDegrees;
    const double requestedAlt = altDegrees;

    azDegrees  = applyCorrectionAZ(azDegrees);
    altDegrees = applyCorrectionALT(altDegrees);

    // If the correction percentage scaled both axes down to nothing there is no
    // move to issue – report success so the client keeps iterating.
    if (azDegrees == 0.0 && altDegrees == 0.0)
    {
        LOGF_INFO("MoveBoth: requested AZ %.4f° / ALT %.4f° scaled to zero — no move.",
                  requestedAz, requestedAlt);
        return IPS_OK;
    }

    if (isJogging())
    {
        LOG_ERROR("Stop jogging before moving the axes.");
        return IPS_ALERT;
    }

    if (azDegrees != requestedAz || altDegrees != requestedAlt)
        LOGF_INFO("MoveBoth: correction applied — requested AZ %.4f° / ALT %.4f° → AZ %.4f° / ALT %.4f°.",
                  requestedAz, requestedAlt, azDegrees, altDegrees);

    int azD, azM, azS;
    bool azPos;
    degreesToDMS(azDegrees, azD, azM, azS, azPos);

    int altD, altM, altS;
    bool altPos;
    degreesToDMS(altDegrees, altD, altM, altS, altPos);

    // Chain all error params + execute command in one line.
    // AzDi: 1 = Right/Positive, 0 = Left/Negative
    // AlDi: 1 = Up/Positive,    0 = Down/Negative
    char cmd[DRIVER_LEN] = {0};
    snprintf(cmd, DRIVER_LEN,
             "AzED:%d,AzEM:%d,AzES:%d,AzDi:%d,AlED:%d,AlEM:%d,AlES:%d,AlDi:%d,AAll:1",
             azD, azM, azS, azPos ? 1 : 0,
             altD, altM, altS, altPos ? 1 : 0);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return IPS_ALERT;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("MoveBoth: unexpected response: %s", res);
        if (strstr(res, "Soft Limit"))
            LOG_ERROR("Motion rejected: soft limit reached.");
        else if (strstr(res, "Hard Limit"))
            LOG_ERROR("Motion rejected: hard limit triggered.");
        else if (strstr(res, "Not homed"))
            LOG_ERROR("Motion rejected: device is not homed.");
        else if (strstr(res, "System Locked"))
            LOG_ERROR("Motion rejected: system is locked (error state).");
        return IPS_ALERT;
    }

    m_IsMoving = true;
    LOGF_INFO("MoveBoth: AZ %.4f° (D=%d M=%d S=%d %s), ALT %.4f° (D=%d M=%d S=%d %s) — device sequencing internally.",
              azDegrees, azD, azM, azS, azPos ? "R" : "L",
              altDegrees, altD, altM, altS, altPos ? "U" : "D");
    return IPS_BUSY;
}

/////////////////////////////////////////////////////////////////////////////
/// AbortMotion
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::AbortMotion()
{
    char res[DRIVER_LEN] = {0};
    if (!sendCommand("STOP:1", res))
        return false;

    m_IsMoving = false;
    m_IsHoming = false;

    // A jog ends with the abort (the PAC interface resets the jog switches); relative moves need JoRe:1 again.
    clearJog();
    if (m_InJogMode)
    {
        if (sendCommand("JoRe:1", res) && strncmp(res, "ok", 2) == 0)
            m_InJogMode = false;
        else
            LOGF_WARN("Could not switch back to relative mode: %s", res);
    }
    LOG_INFO("MLAstro RPA motion stopped.");
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// SetPACSpeed  (SLvl: 1–5)
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::SetPACSpeed(uint16_t speed)
{
    char cmd[64] = {0};
    snprintf(cmd, sizeof(cmd), "SLvl:%u", speed);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("SetPACSpeed: unexpected response: %s", res);
        return false;
    }
    LOGF_INFO("Speed set to level %u.", speed);
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// ReverseAZ
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::ReverseAZ(bool enabled)
{
    char cmd[64] = {0};
    snprintf(cmd, sizeof(cmd), "AzRD:%d", enabled ? 1 : 0);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("ReverseAZ: unexpected response: %s", res);
        return false;
    }
    LOGF_INFO("AZ direction %s.", enabled ? "reversed" : "normal");
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// ReverseALT
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::ReverseALT(bool enabled)
{
    char cmd[64] = {0};
    snprintf(cmd, sizeof(cmd), "AlRD:%d", enabled ? 1 : 0);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("ReverseALT: unexpected response: %s", res);
        return false;
    }
    LOGF_INFO("ALT direction %s.", enabled ? "reversed" : "normal");
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// SetHome
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::SetHome()
{
    char res[DRIVER_LEN] = {0};
    if (!sendCommand("SetH:1", res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("SetHome: unexpected response: %s", res);
        return false;
    }
    m_IsHomed = true;
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// GoHome
/////////////////////////////////////////////////////////////////////////////
IPState MLAstroRPA::GoHome()
{
    if (isJogging())
    {
        LOG_ERROR("Stop jogging before returning home.");
        return IPS_ALERT;
    }

    if (!m_IsHomed)
    {
        LOG_ERROR("No home position set. Please set home first.");
        return IPS_ALERT;
    }

    char res[DRIVER_LEN] = {0};
    if (!sendCommand("RetH:1", res))
        return IPS_ALERT;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("GoHome: unexpected response: %s", res);
        if (strstr(res, "Not homed"))
            LOG_ERROR("Device reports: not homed.");
        return IPS_ALERT;
    }

    m_IsHoming = true;
    m_IsMoving = true;
    return IPS_BUSY;
}

/////////////////////////////////////////////////////////////////////////////
/// ResetHome
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::ResetHome()
{
    char res[DRIVER_LEN] = {0};
    if (!sendCommand("RstH:1", res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("ResetHome: unexpected response: %s", res);
        return false;
    }
    m_IsHomed = false;
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// Jog  –  continuous motion in the device's jog mode (JoRe:0). The move
/// command (e.g. MAzR:1) must be repeated every 200-300 ms while held; the
/// device stops by itself 500 ms after the last one. :0 releases it.
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::JogAZ(int direction)
{
    // Positive = right (as MANUAL_AZ_STEP and MoveAZ)
    return jogAxis(m_JogAZ, direction, "MAzR", "MAzL");
}

bool MLAstroRPA::JogALT(int direction)
{
    // Positive = up (as MANUAL_ALT_STEP and MoveALT)
    return jogAxis(m_JogALT, direction, "MAlU", "MAlD");
}

bool MLAstroRPA::jogAxis(int &active, int direction, const char *cmdPos, const char *cmdNeg)
{
    char cmd[32] = {0};
    char res[DRIVER_LEN] = {0};
    direction = (direction > 0) - (direction < 0);

    if (direction == active)
        return true;

    // Release the held direction first, also when reversing.
    if (active != 0)
    {
        snprintf(cmd, sizeof(cmd), "%s:0", active > 0 ? cmdPos : cmdNeg);
        const bool released = sendCommand(cmd, res);
        active = 0;
        if (!released)
        {
            // Without the repeated move command the device stops within 500 ms anyway.
            finishJogIfIdle();
            return false;
        }
    }

    if (direction == 0)
    {
        finishJogIfIdle();
        return true;
    }

    if (ManualAdjustmentNP.getState() == IPS_BUSY || m_IsHoming)
    {
        LOG_ERROR("Wait for the current move to finish before jogging.");
        finishJogIfIdle();
        return false;
    }

    // The device checks its soft limits only for the target of a relative move, never in jog mode: the driver
    // watches the position itself, starting from here.
    if (!isJogging() && !readJogPosition())
    {
        LOG_ERROR("Jog refused: the position could not be read.");
        finishJogIfIdle();
        return false;
    }

    if (!m_InJogMode)
    {
        if (!sendCommand("JoRe:0", res) || strncmp(res, "ok", 2) != 0)
        {
            LOGF_ERROR("Could not switch to jog mode: %s", res);
            return false;
        }
        m_InJogMode = true;
    }

    snprintf(cmd, sizeof(cmd), "%s:1", direction > 0 ? cmdPos : cmdNeg);
    if (!sendCommand(cmd, res) || strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("Jog rejected: %s", res);
        finishJogIfIdle();
        return false;
    }

    active = direction;
    m_JogStart = std::chrono::steady_clock::now();
    if (!m_JogTimer.isActive())
        m_JogTimer.start();
    LOGF_INFO("Jogging %s...", !strcmp(cmdPos, "MAzR") ? (direction > 0 ? "azimuth right" : "azimuth left") :
              (direction > 0 ? "altitude up" : "altitude down"));
    return true;
}

void MLAstroRPA::endAxisJog(int &active, const char *cmdPos, const char *cmdNeg, INDI::PropertySwitch &jogSP,
                            IPState state)
{
    if (active != 0)
    {
        char cmd[32] = {0};
        char res[DRIVER_LEN] = {0};
        snprintf(cmd, sizeof(cmd), "%s:0", active > 0 ? cmdPos : cmdNeg);
        sendCommand(cmd, res);
        active = 0;
    }
    jogSP.reset();
    jogSP.setState(state);
    jogSP.apply();
}

void MLAstroRPA::resendJog()
{
    if (!isConnected() || !isJogging())
    {
        clearJog();
        return;
    }

    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(
                             std::chrono::steady_clock::now() - m_JogStart).count();
    if (seconds >= JOG_MAX_SECONDS)
    {
        LOGF_WARN("Jog stopped after %d seconds. Turn the jog switch on again to continue.", JOG_MAX_SECONDS);
        if (m_JogAZ != 0)
            endAxisJog(m_JogAZ, "MAzR", "MAzL", JogAZSP, IPS_ALERT);
        if (m_JogALT != 0)
            endAxisJog(m_JogALT, "MAlU", "MAlD", JogALTSP, IPS_ALERT);
        finishJogIfIdle();
        return;
    }

    struct Axis
    {
        int &active;
        const char *cmdPos;
        const char *cmdNeg;
        INDI::PropertySwitch &jogSP;
        const char *name;
        double &lastPosition;
        double min;
        double max;
        double decel;
    };

    // Without a position the soft limits can't be watched: stop.
    const auto lastTime = m_JogPositionTime;
    const double lastAZ = m_JogLastAZ, lastALT = m_JogLastALT;
    if (!readJogPosition())
    {
        LOG_ERROR("Jog stopped: the position could not be read.");
        if (m_JogAZ != 0)
            endAxisJog(m_JogAZ, "MAzR", "MAzL", JogAZSP, IPS_ALERT);
        if (m_JogALT != 0)
            endAxisJog(m_JogALT, "MAlU", "MAlD", JogALTSP, IPS_ALERT);
        finishJogIfIdle();
        return;
    }
    const double elapsed = std::chrono::duration<double>(m_JogPositionTime - lastTime).count();

    Axis axes[] =
    {
        {
            m_JogAZ, "MAzR", "MAzL", JogAZSP, "azimuth", m_JogLastAZ,
            AzSoftLimitsNP[AZ_LIMIT_MIN].getValue(), AzSoftLimitsNP[AZ_LIMIT_MAX].getValue(),
            AzMotorNP[AZ_DECEL].getValue() / AzMotorNP[AZ_STEPS_PER_DEG].getValue()
        },
        {
            m_JogALT, "MAlU", "MAlD", JogALTSP, "altitude", m_JogLastALT,
            AltSoftLimitsNP[ALT_LIMIT_MIN].getValue(), AltSoftLimitsNP[ALT_LIMIT_MAX].getValue(),
            AltMotorNP[ALT_DECEL].getValue() / AltMotorNP[ALT_STEPS_PER_DEG].getValue()
        }
    };
    const double previous[] = {lastAZ, lastALT};
    for (size_t i = 0; i < 2; i++)
    {
        Axis &axis = axes[i];
        if (axis.active == 0)
            continue;

        // Stop when the axis, released now, would end beyond a soft limit: at its measured speed it runs on for
        // JOG_LOOKAHEAD_S and then brakes over speed^2 / (2 * deceleration), with the device's deceleration
        // (AzDec, AlDe, in steps/s^2) and steps per degree. The speed, not the jog direction, tells which way it
        // moves, so a jog back from beyond a limit still runs.
        if (elapsed > 0)
        {
            const double speed = (axis.lastPosition - previous[i]) / elapsed;
            const double braking = speed * std::fabs(speed) / (2 * axis.decel);
            const double ahead = axis.lastPosition + speed * JOG_LOOKAHEAD_S + braking;
            if ((speed > 0 && ahead > axis.max) || (speed < 0 && ahead < axis.min))
            {
                LOGF_WARN("Jog stopped at %.2f°: the %s soft limit (%.2f°) is near.", axis.lastPosition, axis.name,
                          speed > 0 ? axis.max : axis.min);
                endAxisJog(axis.active, axis.cmdPos, axis.cmdNeg, axis.jogSP, IPS_ALERT);
                continue;
            }
        }
        char cmd[32] = {0};
        char res[DRIVER_LEN] = {0};
        snprintf(cmd, sizeof(cmd), "%s:1", axis.active > 0 ? axis.cmdPos : axis.cmdNeg);
        if (!sendCommand(cmd, res) || strncmp(res, "ok", 2) != 0)
        {
            // E.g. "error: Hard Limit": the device stopped this axis.
            LOGF_ERROR("Jog stopped: %s", res);
            endAxisJog(axis.active, axis.cmdPos, axis.cmdNeg, axis.jogSP, IPS_ALERT);
        }
    }
    finishJogIfIdle();
}

bool MLAstroRPA::readJogPosition()
{
    char res[DRIVER_LEN] = {0};
    double az = 0, alt = 0;
    if (!sendCommand("?", res))
        return false;
    const char *mpos = strstr(res, "Mpos:");
    if (!mpos || sscanf(mpos + 5, "%lf,%lf", &az, &alt) != 2)
        return false;
    parseTelemetry(res);
    m_JogLastAZ = az;
    m_JogLastALT = alt;
    m_JogPositionTime = std::chrono::steady_clock::now();
    return true;
}

void MLAstroRPA::clearJog()
{
    m_JogAZ = 0;
    m_JogALT = 0;
    m_JogTimer.stop();
}

void MLAstroRPA::finishJogIfIdle()
{
    if (isJogging())
        return;

    m_JogTimer.stop();
    if (!m_InJogMode || !isConnected())
        return;

    // Relative moves (corrections, Manual Adjustment) need relative mode again.
    char res[DRIVER_LEN] = {0};
    if (sendCommand("JoRe:1", res) && strncmp(res, "ok", 2) == 0)
        m_InJogMode = false;
    else
        LOGF_WARN("Could not switch back to relative mode: %s", res);
}

/////////////////////////////////////////////////////////////////////////////
/// SetBacklashEnabled
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::SetBacklashEnabled(bool enabled)
{
    char cmd[64] = {0};
    snprintf(cmd, sizeof(cmd), "Back:%d", enabled ? 1 : 0);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("SetBacklashEnabled: unexpected response: %s", res);
        return false;
    }
    LOGF_INFO("Backlash compensation %s.", enabled ? "enabled" : "disabled");
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// SetBacklashAZ
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::SetBacklashAZ(int32_t steps)
{
    char cmd[64] = {0};
    snprintf(cmd, sizeof(cmd), "AzBl:%d", steps);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("SetBacklashAZ: unexpected response: %s", res);
        return false;
    }
    LOGF_INFO("AZ backlash set to %d steps.", steps);
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// SetBacklashALT
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::SetBacklashALT(int32_t steps)
{
    char cmd[64] = {0};
    snprintf(cmd, sizeof(cmd), "AlBl:%d", steps);

    char res[DRIVER_LEN] = {0};
    if (!sendCommand(cmd, res))
        return false;

    if (strncmp(res, "ok", 2) != 0)
    {
        LOGF_ERROR("SetBacklashALT: unexpected response: %s", res);
        return false;
    }
    LOGF_INFO("ALT backlash set to %d steps.", steps);
    return true;
}

/////////////////////////////////////////////////////////////////////////////
/// ISNewNumber
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        // ── Soft limits
        if (AzSoftLimitsNP.isNameMatch(name))
        {
            AzSoftLimitsNP.update(values, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN, "AzL1:%.2f,AzL2:%.2f",
                     AzSoftLimitsNP[AZ_LIMIT_MIN].getValue(),
                     AzSoftLimitsNP[AZ_LIMIT_MAX].getValue());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AzSoftLimitsNP.setState(IPS_OK);
                saveConfig(AzSoftLimitsNP);
            }
            else
                AzSoftLimitsNP.setState(IPS_ALERT);
            AzSoftLimitsNP.apply();
            return true;
        }

        if (AltSoftLimitsNP.isNameMatch(name))
        {
            AltSoftLimitsNP.update(values, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN, "AlL1:%.2f,AlL2:%.2f",
                     AltSoftLimitsNP[ALT_LIMIT_MIN].getValue(),
                     AltSoftLimitsNP[ALT_LIMIT_MAX].getValue());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AltSoftLimitsNP.setState(IPS_OK);
                saveConfig(AltSoftLimitsNP);
            }
            else
                AltSoftLimitsNP.setState(IPS_ALERT);
            AltSoftLimitsNP.apply();
            return true;
        }

        // ── Altitude overshoot amount (OvD/OvM/OvS)
        if (AltOvershootAmountNP.isNameMatch(name))
        {
            AltOvershootAmountNP.update(values, names, n);
            int d, m, s;
            bool positive;
            degreesToDMS(AltOvershootAmountNP[0].getValue(), d, m, s, positive);
            char cmd[64] = {0};
            snprintf(cmd, sizeof(cmd), "OvD:%d,OvM:%d,OvS:%d", d, m, s);
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AltOvershootAmountNP.setState(IPS_OK);
                saveConfig(AltOvershootAmountNP);
            }
            else
                AltOvershootAmountNP.setState(IPS_ALERT);
            AltOvershootAmountNP.apply();
            return true;
        }

        // ── Motor config (AZ)
        if (AzMotorNP.isNameMatch(name))
        {
            AzMotorNP.update(values, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN,
                     "AzIR:%.0f,AzIH:%.0f,AzMS:%.0f,AzAc:%.0f,AzDec:%.0f,"
                     "AzSD:%.0f,AzSB:%.0f,AzSC:%.0f,AzRM:%.0f",
                     AzMotorNP[AZ_RUN_CURRENT].getValue(),
                     AzMotorNP[AZ_HOLD_CURRENT].getValue(),
                     AzMotorNP[AZ_MICROSTEPS].getValue(),
                     AzMotorNP[AZ_ACCEL].getValue(),
                     AzMotorNP[AZ_DECEL].getValue(),
                     AzMotorNP[AZ_STEPS_PER_DEG].getValue(),
                     AzMotorNP[AZ_START_BOOST].getValue(),
                     AzMotorNP[AZ_COOL_STEP].getValue(),
                     AzMotorNP[AZ_RUN_MODE].getValue());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AzMotorNP.setState(IPS_OK);
                saveConfig(AzMotorNP);
            }
            else
                AzMotorNP.setState(IPS_ALERT);
            AzMotorNP.apply();
            return true;
        }

        // ── Motor config (ALT)
        if (AltMotorNP.isNameMatch(name))
        {
            AltMotorNP.update(values, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN,
                     "AlIR:%.0f,AlIH:%.0f,AlMS:%.0f,AlAc:%.0f,AlDe:%.0f,"
                     "AlSD:%.0f,AlSB:%.0f,AlSC:%.0f,AlRM:%.0f",
                     AltMotorNP[ALT_RUN_CURRENT].getValue(),
                     AltMotorNP[ALT_HOLD_CURRENT].getValue(),
                     AltMotorNP[ALT_MICROSTEPS].getValue(),
                     AltMotorNP[ALT_ACCEL].getValue(),
                     AltMotorNP[ALT_DECEL].getValue(),
                     AltMotorNP[ALT_STEPS_PER_DEG].getValue(),
                     AltMotorNP[ALT_START_BOOST].getValue(),
                     AltMotorNP[ALT_COOL_STEP].getValue(),
                     AltMotorNP[ALT_RUN_MODE].getValue());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AltMotorNP.setState(IPS_OK);
                saveConfig(AltMotorNP);
            }
            else
                AltMotorNP.setState(IPS_ALERT);
            AltMotorNP.apply();
            return true;
        }

        // ── Driver-side correction percentage (local setting, no serial command)
        if (CorrectionPercentNP.isNameMatch(name))
        {
            CorrectionPercentNP.update(values, names, n);
            CorrectionPercentNP.setState(IPS_OK);
            CorrectionPercentNP.apply();
            saveConfig(CorrectionPercentNP);
            return true;
        }

        // ── Driver-side correction overshoot amount (local setting, no serial command)
        if (CorrectionOvershootAmountNP.isNameMatch(name))
        {
            CorrectionOvershootAmountNP.update(values, names, n);
            CorrectionOvershootAmountNP.setState(IPS_OK);
            CorrectionOvershootAmountNP.apply();
            saveConfig(CorrectionOvershootAmountNP);
            return true;
        }

        // Delegate to PACInterface for its number properties
        if (PACI::processNumber(dev, name, values, names, n))
            return true;
    }

    return INDI::DefaultDevice::ISNewNumber(dev, name, values, names, n);
}

/////////////////////////////////////////////////////////////////////////////
/// ISNewSwitch
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        // ── Altitude overshoot master enable
        if (AltOvershootSP.isNameMatch(name))
        {
            AltOvershootSP.update(states, names, n);
            bool enabled = AltOvershootSP[ALT_OVERSHOOT_ENABLED].getState() == ISS_ON;
            char cmd[64] = {0};
            snprintf(cmd, sizeof(cmd), "Over:%d", enabled ? 1 : 0);
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AltOvershootSP.setState(IPS_OK);
                saveConfig(AltOvershootSP);
            }
            else
                AltOvershootSP.setState(IPS_ALERT);
            AltOvershootSP.apply();
            return true;
        }

        // ── Altitude overshoot per-direction enable
        if (AltOvershootDirSP.isNameMatch(name))
        {
            AltOvershootDirSP.update(states, names, n);
            bool up   = AltOvershootDirSP[ALT_OVERSHOOT_UP].getState()   == ISS_ON;
            bool down = AltOvershootDirSP[ALT_OVERSHOOT_DOWN].getState() == ISS_ON;
            char cmd[64] = {0};
            snprintf(cmd, sizeof(cmd), "OvUp:%d,OvDn:%d", up ? 1 : 0, down ? 1 : 0);
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                AltOvershootDirSP.setState(IPS_OK);
                saveConfig(AltOvershootDirSP);
            }
            else
                AltOvershootDirSP.setState(IPS_ALERT);
            AltOvershootDirSP.apply();
            return true;
        }

        // ── Driver-side correction overshoot master enable (local setting)
        if (CorrectionOvershootSP.isNameMatch(name))
        {
            CorrectionOvershootSP.update(states, names, n);
            CorrectionOvershootSP.setState(IPS_OK);
            CorrectionOvershootSP.apply();
            saveConfig(CorrectionOvershootSP);
            return true;
        }

        // ── Driver-side correction overshoot per-direction enable (local setting)
        if (CorrectionOvershootDirSP.isNameMatch(name))
        {
            CorrectionOvershootDirSP.update(states, names, n);
            CorrectionOvershootDirSP.setState(IPS_OK);
            CorrectionOvershootDirSP.apply();
            saveConfig(CorrectionOvershootDirSP);
            return true;
        }

        // ── Save & Reboot
        if (SaveRebootSP.isNameMatch(name))
        {
            SaveRebootSP.reset();
            char res[DRIVER_LEN] = {0};
            if (sendCommand("Save&Reboot:1", res) && strncmp(res, "ok", 2) == 0)
            {
                SaveRebootSP.setState(IPS_OK);
                LOG_INFO("Settings saved. Controller is rebooting…");
            }
            else
            {
                SaveRebootSP.setState(IPS_ALERT);
                LOG_ERROR("Save & Reboot command failed.");
            }
            SaveRebootSP.apply();
            return true;
        }

        // Delegate to PACInterface for its switch properties
        if (PACI::processSwitch(dev, name, states, names, n))
            return true;
    }

    return INDI::DefaultDevice::ISNewSwitch(dev, name, states, names, n);
}

/////////////////////////////////////////////////////////////////////////////
/// ISNewText
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n)
{
    if (dev != nullptr && strcmp(dev, getDeviceName()) == 0)
    {
        // ── Station (client) WiFi SSID
        if (StationSSIDTP.isNameMatch(name))
        {
            StationSSIDTP.update(texts, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN, "STAs:%s", StationSSIDTP[0].getText());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                StationSSIDTP.setState(IPS_OK);
                LOG_INFO("Station SSID updated. Use Save & Reboot to persist.");
            }
            else
                StationSSIDTP.setState(IPS_ALERT);
            StationSSIDTP.apply();
            return true;
        }

        // ── Station (client) WiFi password (write-only, never saved locally)
        if (StationPasswordTP.isNameMatch(name))
        {
            StationPasswordTP.update(texts, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN, "STAp:%s", StationPasswordTP[0].getText());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                StationPasswordTP.setState(IPS_OK);
                LOG_INFO("Station password updated. Use Save & Reboot to persist.");
            }
            else
                StationPasswordTP.setState(IPS_ALERT);
            StationPasswordTP.apply();
            return true;
        }

        // ── Access Point SSID and IP
        if (APConfigTP.isNameMatch(name))
        {
            APConfigTP.update(texts, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN, "APss:%s,APip:%s",
                     APConfigTP[AP_SSID].getText(),
                     APConfigTP[AP_IP].getText());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                APConfigTP.setState(IPS_OK);
                LOG_INFO("Access Point settings updated. Use Save & Reboot to persist.");
            }
            else
                APConfigTP.setState(IPS_ALERT);
            APConfigTP.apply();
            return true;
        }

        // ── Access Point password (write-only, never saved locally)
        if (APPasswordTP.isNameMatch(name))
        {
            APPasswordTP.update(texts, names, n);
            char cmd[DRIVER_LEN] = {0};
            snprintf(cmd, DRIVER_LEN, "APpa:%s", APPasswordTP[0].getText());
            char res[DRIVER_LEN] = {0};
            if (sendCommand(cmd, res) && strncmp(res, "ok", 2) == 0)
            {
                APPasswordTP.setState(IPS_OK);
                LOG_INFO("Access Point password updated. Use Save & Reboot to persist.");
            }
            else
                APPasswordTP.setState(IPS_ALERT);
            APPasswordTP.apply();
            return true;
        }
    }

    return INDI::DefaultDevice::ISNewText(dev, name, texts, names, n);
}

/////////////////////////////////////////////////////////////////////////////
/// Communication
/////////////////////////////////////////////////////////////////////////////
bool MLAstroRPA::sendCommand(const char *cmd, char *res)
{
    int nbytes_written = 0, nbytes_read = 0, rc = -1;

    tcflush(PortFD, TCIOFLUSH);

    // Append newline and send
    char formatted[DRIVER_LEN] = {0};
    snprintf(formatted, DRIVER_LEN, "%s\n", cmd);

    LOGF_DEBUG("CMD <%s>", cmd);

    rc = tty_write_string(PortFD, formatted, &nbytes_written);
    if (rc != TTY_OK)
    {
        char errstr[MAXRBUF] = {0};
        tty_error_msg(rc, errstr, MAXRBUF);
        LOGF_ERROR("Serial write error: %s.", errstr);
        return false;
    }

    if (res == nullptr)
        return true;

    rc = tty_nread_section(PortFD, res, DRIVER_LEN, DRIVER_STOP_CHAR, DRIVER_TIMEOUT, &nbytes_read);
    if (rc != TTY_OK)
    {
        char errstr[MAXRBUF] = {0};
        tty_error_msg(rc, errstr, MAXRBUF);
        LOGF_ERROR("Serial read error: %s.", errstr);
        return false;
    }

    // Strip trailing CR/LF
    if (nbytes_read > 0 && (res[nbytes_read - 1] == '\n' || res[nbytes_read - 1] == '\r'))
        res[--nbytes_read] = '\0';
    if (nbytes_read > 0 && (res[nbytes_read - 1] == '\r'))
        res[--nbytes_read] = '\0';

    LOGF_DEBUG("RES <%s>", res);

    tcflush(PortFD, TCIOFLUSH);
    return true;
}

void MLAstroRPA::hexDump(char *buf, const char *data, int size)
{
    for (int i = 0; i < size; i++)
        sprintf(buf + 3 * i, "%02X ", static_cast<uint8_t>(data[i]));
    if (size > 0)
        buf[3 * size - 1] = '\0';
}
