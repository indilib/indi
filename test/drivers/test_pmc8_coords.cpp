/*
    Regression test for the PMC8 driver: get_pmc8_coords() must not derive the pier side from motor counts
    it failed to read. The counts were left uninitialized in that case, and gcc -O2 rejected the code with
    -Werror=maybe-uninitialized (issue #2542).

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include "indilogger.h"
#include "drivers/telescope/pmc8driver.h"

TEST(PMC8Coords, FailedPositionReadLeavesPierSideUnchanged)
{
    set_pmc8_simulation(false);

    const double latitudes[] = { 45.0, -45.0 };
    for (double latitude : latitudes)
    {
        set_pmc8_location(latitude, 0);

        double ra = 1.0, dec = 2.0;
        INDI::Telescope::TelescopePierSide sop = INDI::Telescope::PIER_UNKNOWN;

        // No device: writing the position query fails, as it does when the mount is unplugged.
        EXPECT_FALSE(get_pmc8_coords(-1, ra, dec, sop));
        EXPECT_EQ(sop, INDI::Telescope::PIER_UNKNOWN) << "latitude " << latitude;
        EXPECT_DOUBLE_EQ(ra, 1.0);
        EXPECT_DOUBLE_EQ(dec, 2.0);
    }
}

int main(int argc, char **argv)
{
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
