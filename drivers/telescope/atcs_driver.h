/*
    INDI telescope driver for the Astrometric Telescope Control System.
    Copyright (C) 2026 Ajai Sehgal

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
    Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA

    v1 talks ATCL over USB serial and ATCP over TCP to a PrimeTCS-Ui.
    It does not implement a dome, a focuser, or INDI pulse guiding
    (use the AG port / ST-4).
*/

#pragma once

#include "atcl_atcp.h"
#include "atcl_session.h"
#include "atcl_setup.h"
#include "atcl_weather.h"

#include <inditelescope.h>

#include <chrono>
#include <map>
#include <memory>
#include <string>

class ATCS : public INDI::Telescope
{
    public:
        ATCS();

        const char *getDefaultName() override;
        bool initProperties() override;
        void ISGetProperties(const char *dev) override;
        bool updateProperties() override;
        bool ISNewSwitch(const char *dev, const char *name, ISState *states, char *names[], int n) override;
        bool ISNewNumber(const char *dev, const char *name, double values[], char *names[], int n) override;
        bool ISNewText(const char *dev, const char *name, char *texts[], char *names[], int n) override;
        bool ISSnoopDevice(XMLEle *root) override;

        bool Handshake() override;
        bool Connect() override;
        bool Disconnect() override;
        bool ReadScopeStatus() override;

        bool Goto(double ra, double dec) override;
        bool Sync(double ra, double dec) override;
        bool Abort() override;
        bool Park() override;
        bool UnPark() override;
        bool SetCurrentPark() override;
        bool SetDefaultPark() override;
        bool MoveNS(INDI_DIR_NS dir, TelescopeMotionCommand command) override;
        bool MoveWE(INDI_DIR_WE dir, TelescopeMotionCommand command) override;
        bool SetSlewRate(int index) override;
        bool SetTrackMode(uint8_t mode) override;
        bool SetTrackEnabled(bool enabled) override;
        bool SetTrackRate(double raRate, double deRate) override;
        bool updateTime(ln_date *utc, double utc_offset) override;
        bool updateLocation(double latitude, double longitude, double elevation) override;
        IPState ExecuteHomeAction(TelescopeHomeAction action) override;
        bool saveConfigItems(FILE *fp) override;

    private:
        enum class SyncMode
        {
            Auto,
            Calibrate,
            Align
        };
        enum class HomePhase
        {
            Idle,
            Seeking,
            Aligning
        };

        struct ExecResult
        {
            bool ok = false;
            std::string data;
            atcl::ReplyKind kind = atcl::ReplyKind::Transport;
        };

        bool establish(int enterAttempts);
        bool handshakeTcp();
        bool recoverLink();
        bool writeNetworkText(INDI::PropertyText &tp, char *texts[], char *names[], int n, const char *setter,
                              bool passcode);
        void saveNetworkField(const INDI::PropertyText &tp);
        void useControllerAddressForTcp();
        void shutdownLink();
        bool reportedPecMatches(bool on);
        bool reportedSlewIndexMatches(int index);
        void restoreFoundSettings();
        ExecResult exec(const char *mnemonic, const std::string &param = {});
        bool execOk(const char *mnemonic, const std::string &param = {});
        void noteResult(const ExecResult &result);
        void onAsync(const atcl::AsyncMessage &message);
        void consumeSscn();
        void applySscn(const std::string &mnemonic, const std::string &value);

        bool readStaticConfig();
        bool pollFast();
        bool pollMotion();
        bool pollHealth();
        void pollStatic();
        void publishStatus();
        void publishCoordinates();
        bool readGps();
        void publishGps();
        void showGpsSwitch(INDI::PropertySwitch &sp, bool enabled);
        void applySiteLocation();
        void readSetup();
        bool applySetupGroup(int group, const double previous[]);
        const char *setupWriteBlocked(bool needsArm);
        void publishSetup();
        /* ATCS_POINTING_TERMS: range-check the request, write it, and read it back. */
        bool writePointingTerms(double values[], char *names[], int n);
        bool readPointingTerms();
        bool readFileSetting(const std::string &getter, std::string &value);
        bool saveSettingsFile(const std::string &typed, bool pointingOnly);
        bool loadSettingsFile(const std::string &typed, bool pointingOnly);
        INDI::PropertyNumber &setupProperty(int group);
        INDI::PropertySwitch &choiceProperty(int index);
        void syncTrackState();
        void finishSlewIfDone();
        void finishParkIfDone();
        void finishHomeIfDone();
        void checkAbortEscalation();
        void checkVerifyTimeout();
        void showVerifyPrompt();
        bool stepsMotionAllowed(const char * &why) const;
        long long controllerSteps(int axis) const;
        void clearDriftInput(IPState state);
        bool controllerVerifyBlocksSteps();
        void publishStagedNote();
        void publishPecTrained();
        void resetQuickKey();
        IPState qKeyState() const;
        void showQKey(IPState state);
        bool messageWritesStagedSteps(double values[], char *names[], int n) const;
        void clearStepsStage();
        void readBackSteps();
        bool handleDriftTrim(double values[], char *names[], int n);
        void rememberTrackMode(const std::string &rate);
        bool sendTrackRateName(const char *name);
        bool applySlewIndex(int index, bool allowUnalignedCap);
        bool applySoftLimits(double previous[7]);
        bool setLedBrightness(int target);
        bool ensurePanRaDec();
        bool startManual(bool northSouth, bool positive);
        bool stopManual(bool northSouth);
        void restoreSlewAfterManual();
        std::string lastAsyncText() const;
        void warnIfConfigLooksWrong();
        bool pushTime(const ln_date &utc);
        bool pushLocation(double latitude, double longitude);
        bool readSiteFields();
        void publishSiteControls();
        void setLinkMessage(const char *text, IPState state);
        bool readText(const char *mnemonic, std::string &dest);
        bool refreshAlignState();
        void publishUnalignedCoords(bool force = false);
        void failHome(const char *why);
        void completeHomeAlign();
        void completeHomeSeek();
        void finishAlignmentAction(bool ok);
        void ensureActiveWeather();
        const char *weatherDeviceName() const;
        void watchWeather();
        bool refractionFromWeather() const;
        bool seaLevelPressure() const;
        void resetWeatherTracking();
        void ingestWeather(XMLEle *root);
        void clearDeletedWeather(XMLEle *root);
        void pushWeather();
        void noteWeatherReject(const atcl::WeatherObservation &obs);
        void publishRefractionUpdate(bool pressure, double mb, bool temperature, double celsius);
        void switchRefractionToManual();
        void adoptRefractionBaseline();
        const char *refractionSetter(const char *element) const;

        /* What the controller held before establish() changed it, so disconnect can put it back. */
        struct FoundSettings
        {
            bool valid = false;
            bool packetSeq = false;
            std::string coordFormat;
            std::string epoch;
            std::string cmdTimeout;
        };
        FoundSettings found_;

        std::unique_ptr<atcl::FdTransport> transport_;
        std::unique_ptr<atcl::ATCLSession> session_;
        std::unique_ptr<atcl::ATCPLink> link_;
        uint32_t netPasscode_ = 0;
        bool useBgup_ = false;
        std::string keepalive_;
        std::chrono::steady_clock::time_point lastCommand_ {};

        int replyTimeoutMs_ = 1000;
        int timeouts_ = 0;
        bool seeking_ = false;
        bool internal_ = false;
        bool loggedInternal_ = false;
        bool propsDefined_ = false;
        bool manualNs_ = false;
        bool manualWe_ = false;
        bool slewOnly_ = false;
        bool gotoHint_ = false;
        bool stopOnDisconnect_ = false;
        /* Set when the ATCP socket is already dead, so disconnect does not talk to it. */
        bool linkDown_ = false;
        bool pushTime_ = false;
        bool pushLocation_ = false;
        SyncMode syncMode_ = SyncMode::Auto;

        std::string firmware_;
        std::string model_;
        std::string alignState_ = "NotAligned";
        std::string trackRate_ = "Drift";
        std::string moveMode_ = "Track/Drift";
        std::string orientation_ = "N/A";
        std::string avoidance_ = "Lower";
        std::string alignType_;
        std::string homeDirX_ = "Positive";
        std::string homeDirY_ = "Positive";
        bool consistOn_ = false;
        std::string consistDec_ = "North";
        double consistOffset_ = 5;
        double ut1Sec_ = 0;
        std::string mountType_;
        std::string fault_ = "None";
        std::string softViolation_ = "None";
        std::string lastMessage_;
        std::string siteName_;
        bool gpsProbed_ = false;
        bool gpsSupported_ = false;
        bool gpsTimeOn_ = false;
        bool gpsPositionOn_ = false;
        bool gpsTimeValid_ = false;
        bool gpsPositionValid_ = false;
        std::string gpsLat_;
        std::string gpsLon_;
        std::string gpsElev_;
        bool haveSiteElev_ = false;
        double siteElevMeters_ = 0;
        std::string timeFormat_ = "24hr";
        std::string dateFormat_ = "mm/dd/yy";
        std::string controllerUtc_;
        std::string controllerDate_;
        std::string controllerTimeAgg_;
        std::string parkMark_ = "No";
        std::string homeDiscovered_ = "No";
        std::string atHome_ = "No";
        std::string startPosition_;
        std::string homeError_ = "No";
        std::string calBlocking_ = "No";
        std::string pecEnabled_ = "No";
        std::string pecTrained_;
        std::string viewMode_ = "PanRA/Dec";
        std::string viewInvert_ = "No";
        std::string viewMirror_ = "No";
        std::string slewHardware_ = "No";
        std::string gotoOrient_ = "Current";
        std::string encX_ = "No";
        std::string encY_ = "No";
        std::string verifyText_;
        bool verifyPending_ = false;
        /* Pending steps/rev from Drift Trim. Motors Set writes these when that axis was not edited. */
        bool stepsStaged_[2] {};
        bool stepsStageAlert_ {};
        long long stepsStagedFrom_[2] {};
        long long stepsStagedTo_[2] {};
        bool atPark_ = false;
        bool autoMove_ = false;
        bool haveSky_ = false;
        bool haveHoriz_ = false;
        bool haveAxial_ = false;
        bool haveVel_ = false;
        bool southern_ = false;
        double ra_ = 0;
        double dec_ = 0;
        double ha_ = 0;
        double az_ = 0;
        double alt_ = 0;
        int gotoProgress_ = 0;
        double axialX_ = 0;
        double axialY_ = 0;
        double velX_ = 0;
        double velY_ = 0;
        double siteLat_ = 0;
        double siteLonEast_ = 0;
        double siteTzHours_ = 0;
        int siteNumber_ = 1;
        double homeTimeoutSec_ = 60;
        double gotoHorizon_ = 0;
        double softLimits_[6] {}; /* east, west, down, up, up enabled, meridian warning */
        double pressure_ = 0;
        double temperature_ = 0;
        atcl::WeatherObservation weatherObs_{};
        bool weatherAttempted_ = false;
        bool weatherHaveTemp_ = false;
        bool weatherHavePres_ = false;
        double weatherTemp_ = 0;
        double weatherPres_ = 0;
        const char *weatherNoted_ = nullptr;
        bool weatherElevWarned_ = false;
        std::chrono::steady_clock::time_point weatherAttemptAt_{};
        double parkAxial_[2] {};
        double homeIndex_[2] {};
        double guideRate_ = 15;
        int ledBrightness_ = 0;
        std::string stepsX_;
        std::string stepsY_;
        std::string dynaCorr_;
        std::string refraction_;
        std::string gotoBlocksAg_ = "No";
        std::string viewVel_[4];
        std::string velMaxX_;
        std::string velMaxY_;
        std::string qKey_;
        /* True when the last KGq1 failed or came back as a name this driver does not publish
           after a write. An unknown name read at connect leaves this false and the switch Idle. */
        bool qKeyUnreadable_ = false;
        std::string pointingPath_;
        std::string settingsPath_;
        int pollCount_ = 0;
        int staticCursor_ = 0;

        HomePhase homePhase_ = HomePhase::Idle;
        /* The Align row seeks and then aligns. The stand-alone Home button only seeks. */
        bool homeAlignAfterSeek_ = false;
        bool sawHomeAnchor_ = false;
        bool homeClockArmed_ = false;
        bool unalignedCoordAlert_ = false;
        std::chrono::steady_clock::time_point motionSince_ {};
        std::chrono::steady_clock::time_point homeCommandedAt_ {};
        std::chrono::steady_clock::time_point abortSince_ {};
        std::chrono::steady_clock::time_point homeSince_ {};
        std::chrono::steady_clock::time_point parkSince_ {};
        std::chrono::steady_clock::time_point verifySince_ {};
        bool abortEscalationArmed_ = false;
        bool ignoreStopUntilMotion_ = false;
        int verifyTimeoutSec_ = 120;

        std::map<std::string, std::string> sscn_;
        std::vector<std::string> sscnPending_;
        std::vector<atcl::AsyncMessage> recentAsync_;

        INDI::PropertySwitch SyncModeSP {3};
        INDI::PropertySwitch TimePolicySP {2};
        INDI::PropertySwitch LocationPolicySP {2};
        INDI::PropertySwitch DisconnectPolicySP {2};
        INDI::PropertySwitch EstopSP {1};
        INDI::PropertySwitch VerifyActionSP {2};
        INDI::PropertyText VerifyTextTP {1};
        INDI::PropertyNumber VerifyTimeoutNP {1};
        INDI::PropertyText ControllerTP {1};
        INDI::PropertyText LinkTP {1};
        INDI::PropertyText MessageTP {1};
        INDI::PropertyText MoveModeTP {1};
        INDI::PropertyText OrientationTP {1};
        INDI::PropertyText AlignStateTP {1};
        INDI::PropertyText FaultTP {1};
        INDI::PropertyText SoftLimitTP {1};
        INDI::PropertyNumber TimeToLimitNP {1};
        INDI::PropertyNumber GotoProgressNP {1};
        INDI::PropertyNumber HorizontalNP {2};
        INDI::PropertyLight LimitsLP {10};
        INDI::PropertyNumber SoftLimitsNP {7};
        INDI::PropertySwitch AvoidanceSP {3};
        INDI::PropertyText MountInfoTP {1};
        double setupValue_[atcl::kSetupFieldCount] {};
        std::string choiceValue_[atcl::kChoiceCount];
        INDI::PropertyNumber MotorValuesNP {6};
        INDI::PropertyNumber EncoderSetupNP {12};
        INDI::PropertyNumber BacklashNP {6};
        INDI::PropertyNumber GearNP {4};
        INDI::PropertyNumber HardLimitSetupNP {7};
        INDI::PropertyNumber RefractionSetNP {4};
        INDI::PropertyNumber PointingTermsNP {31};
        INDI::PropertySwitch SetupArmSP {2};
        INDI::PropertyText PointingFileTP {1};
        INDI::PropertySwitch PointingFileSP {2};
        INDI::PropertyText SettingsFileTP {1};
        INDI::PropertyText NetAddressTP {1};
        INDI::PropertyText NetSubnetTP {1};
        INDI::PropertyText NetGatewayTP {1};
        INDI::PropertyText NetPasscodeTP {1};
        INDI::PropertySwitch SettingsFileSP {2};
        INDI::PropertySwitch MotorPolXSP {2};
        INDI::PropertySwitch MotorPolYSP {2};
        INDI::PropertySwitch MotorYValidSP {2};
        INDI::PropertySwitch EncPolXSP {2};
        INDI::PropertySwitch EncPolYSP {2};
        INDI::PropertyNumber DriftTrimNP {2};
        INDI::PropertyText DriftNoteTP {2};
        INDI::PropertyNumber MotorNP {2};
        INDI::PropertyNumber VelocityNP {6};
        INDI::PropertyNumber GuideRateNP {1};
        INDI::PropertyText ViewTP {1};
        INDI::PropertyNumber AxialNP {4};
        INDI::PropertyText PointingTP {1};
        INDI::PropertyNumber RefractionNP {2};
        INDI::PropertySwitch RefractionSourceSP {2};
        INDI::PropertySwitch WeatherPressureSP {2};
        INDI::PropertyText SiteTP {1};
        INDI::PropertyText TimeStatusTP {1};
        INDI::PropertySwitch GpsTimeSP {2};
        INDI::PropertySwitch GpsPositionSP {2};
        INDI::PropertyText GpsTP {6};
        INDI::PropertyText PowerTP {1};
        INDI::PropertyText AgTP {1};
        INDI::PropertyNumber CommsNP {7};
        INDI::PropertyText HomeTP {1};
        INDI::PropertyNumber HomePosNP {2};
        INDI::PropertyNumber HomeTimeoutNP {1};
        INDI::PropertySwitch HomeDirXSP {2};
        INDI::PropertySwitch HomeDirYSP {2};
        INDI::PropertyNumber ParkAxialNP {2};
        INDI::PropertySwitch AlignTypeSP {2};
        INDI::PropertySwitch CalBlockSP {2};
        INDI::PropertySwitch ConsistSP {2};
        INDI::PropertySwitch ConsistDecSP {2};
        INDI::PropertyNumber ConsistOffsetNP {1};
        INDI::PropertySwitch SiteSelectSP {7};
        INDI::PropertyText SiteNameTP {1};
        INDI::PropertyNumber SitePlaceNP {3};
        INDI::PropertyNumber Ut1NP {1};
        INDI::PropertySwitch GotoOrientSP {4};
        INDI::PropertySwitch GotoBlocksAgSP {2};
        INDI::PropertySwitch FaultClearSP {1};
        INDI::PropertySwitch FaultConfirmSP {2};
        INDI::PropertySwitch AlignActionSP {1};
        INDI::PropertySwitch AlignConfirmSP {2};
        INDI::PropertySwitch AlignActionsSP {4};
        INDI::PropertySwitch StartPosSP {7};
        INDI::PropertyNumber AlignAltAzNP {2};
        INDI::PropertySwitch AlignAltAzSP {1};
        INDI::PropertySwitch HomeDiscoverSP {1};
        INDI::PropertyNumber LedNP {1};
        INDI::PropertySwitch HomeConfirmSP {2};
        INDI::PropertyText PecTrainedTP {1};
        INDI::PropertySwitch QKeySP {0};

        enum
        {
            LIM_DOWN,
            LIM_UP,
            LIM_EW,
            LIM_MERIDIAN,
            LIM_HARD_RA,
            LIM_HARD_DEC,
            LIM_AX_E,
            LIM_AX_W,
            LIM_AX_U,
            LIM_AX_D
        };

    protected:
        /* The driver test reads what was published. Clients use the properties. */
        double publishedStatusSteps(int axis) const
        {
            return MotorNP[axis].getValue();
        }
        double publishedMotorValueSteps(int axis) const
        {
            return MotorValuesNP[axis].getValue();
        }
        IPState publishedMotorState() const
        {
            return MotorValuesNP.getState();
        }
        double publishedDrift(int index) const
        {
            return DriftTrimNP[index].getValue();
        }
        std::string publishedDriftResult(int axis) const
        {
            const char *text = DriftNoteTP[axis].getText();
            return text != nullptr ? text : "";
        }
        IPState publishedDriftResultState() const
        {
            return DriftNoteTP.getState();
        }
};
