/*
    Stopping a video recording must work whether or not the camera delivers frames.
*/

#include "indiccd.h"
#include "indilogger.h"
#include "stream/streammanager.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

char _me[] = "MockStreamDriver";
char *me = _me;

/** Camera with a capture thread that StopStreaming() waits for, as many camera drivers have. */
class MockStreamDriver : public INDI::CCD
{
    public:
        explicit MockStreamDriver(const std::string &directory)
        {
            setDeviceName(me);
            initProperties();
            SetCCDCapability(CCD_HAS_STREAMING);
            SetCCDParams(64, 48, 8, 5, 5);
            PrimaryCCD.setFrameBufferSize(64 * 48);
            Streamer->setPixelFormat(INDI_MONO, 8);
            Streamer->setSize(64, 48);

            char *names[] = { const_cast<char *>("RECORD_FILE_DIR"), const_cast<char *>("RECORD_FILE_NAME") };
            char *texts[] = { const_cast<char *>(directory.c_str()), const_cast<char *>("record") };
            Streamer->ISNewText(getDeviceName(), "RECORD_FILE", texts, names, 2);
        }

        ~MockStreamDriver() override
        {
            running = false;
            if (capture.joinable())
                capture.join();
        }

        const char *getDefaultName() override
        {
            return me;
        }

        bool StartStreaming() override
        {
            if (failToStart)
                return false;

            running = true;
            capture = std::thread([this]()
            {
                std::vector<uint8_t> frame(64 * 48);
                while (running)
                {
                    if (deliverFrames)
                    {
                        Streamer->newFrame(frame.data(), frame.size());
                        ++frames;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
            });
            return true;
        }

        bool StopStreaming() override
        {
            ++stops;
            running = false;
            // Waiting for the capture thread on the capture thread itself would never end
            if (std::this_thread::get_id() == capture.get_id())
                stoppedOnCaptureThread = true;
            else if (capture.joinable())
                capture.join();
            return true;
        }

        void record(const char *element)
        {
            ISState states[] = { ISS_ON };
            char *names[] = { const_cast<char *>(element) };
            Streamer->ISNewSwitch(getDeviceName(), "RECORD_STREAM", states, names, 1);
        }

        void stream(bool enable)
        {
            ISState states[] = { ISS_ON };
            char *names[] = { const_cast<char *>(enable ? "STREAM_ON" : "STREAM_OFF") };
            Streamer->ISNewSwitch(getDeviceName(), "CCD_VIDEO_STREAM", states, names, 1);
        }

        bool busy() const
        {
            return Streamer->isBusy();
        }

        bool waitForFrames(int count)
        {
            for (int i = 0; i < 400 && frames < count; ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return frames >= count;
        }

        bool waitForIdle()
        {
            for (int i = 0; i < 100 && busy(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            return !busy();
        }

        bool deliverFrames { true };
        bool failToStart { false };
        std::atomic<int> frames { 0 };
        std::atomic<int> stops { 0 };
        std::atomic<bool> stoppedOnCaptureThread { false };

    private:
        std::atomic<bool> running { false };
        std::thread capture;
};

class StreamRecordingTest : public ::testing::Test
{
    protected:
        void SetUp() override
        {
            char name[] = "/tmp/indi_stream_test_XXXXXX";
            ASSERT_NE(mkdtemp(name), nullptr);
            directory = name;
        }

        void TearDown() override
        {
            // The recorders write a single file, see RECORD_FILE_NAME above
            for (const char *extension : { ".ser", ".ogv", "" })
                remove((directory + "/record" + extension).c_str());
            rmdir(directory.c_str());
        }

        std::string directory;
};

TEST_F(StreamRecordingTest, stops_when_no_frame_arrives)
{
    MockStreamDriver driver(directory);
    driver.deliverFrames = false;

    driver.record("RECORD_ON");
    ASSERT_TRUE(driver.busy());

    driver.record("RECORD_OFF");
    EXPECT_TRUE(driver.waitForIdle()) << "exposures are refused while the stream manager is busy";
    EXPECT_EQ(driver.stops, 1);

    // The camera can record again
    driver.deliverFrames = true;
    driver.record("RECORD_ON");
    EXPECT_TRUE(driver.waitForFrames(3));
    driver.record("RECORD_OFF");
    EXPECT_TRUE(driver.waitForIdle());
    EXPECT_EQ(driver.stops, 2);
}

TEST_F(StreamRecordingTest, does_not_stop_the_camera_on_its_capture_thread)
{
    MockStreamDriver driver(directory);

    driver.record("RECORD_ON");
    ASSERT_TRUE(driver.waitForFrames(5));
    driver.record("RECORD_OFF");

    EXPECT_TRUE(driver.waitForIdle());
    EXPECT_EQ(driver.stops, 1);
    EXPECT_FALSE(driver.stoppedOnCaptureThread);
}

TEST_F(StreamRecordingTest, keeps_streaming_after_the_recording_stops)
{
    MockStreamDriver driver(directory);

    driver.stream(true);
    driver.record("RECORD_ON");
    ASSERT_TRUE(driver.waitForFrames(5));
    driver.record("RECORD_OFF");
    EXPECT_TRUE(driver.waitForFrames(driver.frames + 5));
    EXPECT_EQ(driver.stops, 0);
    EXPECT_TRUE(driver.busy());

    driver.stream(false);
    EXPECT_FALSE(driver.busy());
    EXPECT_EQ(driver.stops, 1);
}

// No client acknowledges the first preview here, so the second one waits for that and is sent late
TEST_F(StreamRecordingTest, can_be_destroyed_while_a_preview_is_sent)
{
    MockStreamDriver driver(directory);

    driver.stream(true);
    // Previews are limited to 10 per second. Frames are at least 5 ms apart, so 60 of them allow a second preview
    EXPECT_TRUE(driver.waitForFrames(60));
    driver.stream(false);
}

TEST_F(StreamRecordingTest, is_idle_when_the_camera_fails_to_start)
{
    MockStreamDriver driver(directory);
    driver.failToStart = true;

    driver.record("RECORD_ON");
    EXPECT_FALSE(driver.busy());

    driver.failToStart = false;
    driver.record("RECORD_ON");
    EXPECT_TRUE(driver.waitForFrames(3));
    driver.record("RECORD_OFF");
    EXPECT_TRUE(driver.waitForIdle());
}

TEST_F(StreamRecordingTest, stops_once_when_the_frame_limit_and_the_user_race)
{
    for (int i = 0; i < 20; ++i)
    {
        MockStreamDriver driver(directory);
        double values[] = { 1, 3 };
        char *names[] = { const_cast<char *>("RECORD_DURATION"), const_cast<char *>("RECORD_FRAME_TOTAL") };
        driver.ISNewNumber(driver.getDeviceName(), "RECORD_OPTIONS", values, names, 2);

        driver.record("RECORD_FRAME_ON");
        driver.waitForFrames(2);
        driver.record("RECORD_OFF");
        EXPECT_TRUE(driver.waitForIdle());
        EXPECT_EQ(driver.stops, 1);
    }
}

int main(int argc, char **argv)
{
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);

    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
