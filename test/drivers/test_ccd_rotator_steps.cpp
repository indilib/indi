/*
    Test for the ROTSTEPS FITS keyword written by INDI::CCD.

    The rotator position is a step count. Written as a double with no decimals, CFITSIO keeps one digit, so
    -52462 steps was saved as -5E+04. The keyword must be an integer and keep every digit.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <cstdlib>
#include <string>
#include <unistd.h>
#include <vector>

#include <fitsio.h>

#include "indiccd.h"
#include "indilogger.h"
#include "lilxml.h"

namespace
{

const char *DEVICE_NAME = "Mock CCD";

class MockCCD : public INDI::CCD
{
    public:
        MockCCD()
        {
            setDeviceName(DEVICE_NAME);
            initProperties();
        }

        const char *getDefaultName() override
        {
            return DEVICE_NAME;
        }

        // The rotator reports its position, as the snooped rotator driver does.
        void rotatorReports(const std::string &steps)
        {
            const std::string rotator = ActiveDeviceTP[ACTIVE_ROTATOR].getText();
            const std::string xml = "<setNumberVector device='" + rotator + "' name='ABS_ROTATOR_POSITION' state='Ok'>"
                                    "<oneNumber name='ROTATOR_ABSOLUTE_POSITION'>" + steps + "</oneNumber>"
                                    "</setNumberVector>";
            char error[MAXRBUF] = {0};
            LilXML *parser = newLilXML();
            XMLEle *root = nullptr;
            for (const char c : xml)
                if ((root = readXMLEle(parser, c, error)) != nullptr)
                    break;
            ASSERT_NE(root, nullptr) << error;
            ISSnoopDevice(root);
            delXMLEle(root);
            delLilXML(parser);
        }

        std::vector<INDI::FITSRecord> keywords()
        {
            std::vector<INDI::FITSRecord> records;
            addFITSKeywords(&PrimaryCCD, records);
            return records;
        }

    protected:
        bool Connect() override
        {
            return true;
        }
        bool Disconnect() override
        {
            return true;
        }
};

// Write the record the way INDI::CCD does, and return the value that a reader gets back.
double savedValue(const INDI::FITSRecord &record)
{
    fitsfile *fptr = nullptr;
    int status = 0;
    double value = 0;
    fits_create_file(&fptr, "mem://", &status);
    fits_create_img(fptr, SHORT_IMG, 0, nullptr, &status);
    if (record.type() == INDI::FITSRecord::LONGLONG)
        fits_update_key_lng(fptr, record.key().c_str(), record.valueInt(), record.comment().c_str(), &status);
    else
        fits_update_key_dbl(fptr, record.key().c_str(), record.valueDouble(), record.decimal(), record.comment().c_str(),
                            &status);
    fits_read_key(fptr, TDOUBLE, record.key().c_str(), &value, nullptr, &status);
    fits_close_file(fptr, &status);
    EXPECT_EQ(status, 0);
    return value;
}

void expectSaved(const std::string &steps, double expected)
{
    MockCCD ccd;
    ccd.rotatorReports(steps);
    bool found = false;
    for (const auto &record : ccd.keywords())
    {
        if (record.key() != "ROTSTEPS")
            continue;
        found = true;
        EXPECT_EQ(record.type(), INDI::FITSRecord::LONGLONG);
        EXPECT_EQ(savedValue(record), expected);
    }
    EXPECT_TRUE(found);
}

}

TEST(CCDRotatorSteps, KeepsEveryDigit)
{
    expectSaved("-52462", -52462);
    expectSaved("52462", 52462);
    expectSaved("1405", 1405);
    expectSaved("0", 0);
}

TEST(CCDRotatorSteps, NoKeywordWithoutARotatorReport)
{
    MockCCD ccd;
    for (const auto &record : ccd.keywords())
        EXPECT_NE(record.key(), "ROTSTEPS");
}

int main(int argc, char **argv)
{
    // Never read or write the user's real ~/.indi configuration.
    const std::string home = "/tmp/test_ccd_rotator_steps_" + std::to_string(getpid());
    const std::string configFile = home + "/config.xml";
    std::string mkdir = "mkdir -p '" + home + "/.indi'";
    if (std::system(mkdir.c_str()) != 0)
        return 1;
    setenv("HOME", home.c_str(), 1);
    setenv("INDICONFIG", configFile.c_str(), 1);

    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);

    ::testing::InitGoogleTest(&argc, argv);
    int rc = RUN_ALL_TESTS();

    std::string cleanup = "rm -rf '" + home + "'";
    if (std::system(cleanup.c_str()) != 0)
        rc = rc ? rc : 1;
    return rc;
}
