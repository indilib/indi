/*
    Tests of the unit and magnitude conversions in indicom: as2rad() and rad2as() convert between arcseconds
    and radians (1296000 arcseconds in a full turn), and calc_rel_magnitude() is the inverse of
    calc_photon_flux().

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#include <gtest/gtest.h>

#include <cmath>

#include "indicom.h"

TEST(IndicomConversions, ArcsecondsToRadians)
{
    // 180 degrees = 648000 arcseconds = pi radians.
    EXPECT_NEAR(as2rad(648000.0), M_PI, 1e-12);
    EXPECT_NEAR(as2rad(1.0), M_PI / 648000.0, 1e-18);
    EXPECT_DOUBLE_EQ(as2rad(0.0), 0.0);
}

TEST(IndicomConversions, RadiansToArcseconds)
{
    EXPECT_NEAR(rad2as(M_PI), 648000.0, 1e-6);
    EXPECT_NEAR(rad2as(1.0), 206264.80624709636, 1e-6);
    const double angles[] = {-3600.0, 0.5, 1.0, 60.0, 1296000.0};
    for (double as : angles)
        EXPECT_NEAR(rad2as(as2rad(as)), as, 1e-9 * std::fabs(as));
}

TEST(IndicomConversions, ParallaxOfOneArcsecondIsOneParsec)
{
    // A star with a parallax of 1" over a 1 AU baseline is 1 pc = 206264.806 AU away.
    EXPECT_NEAR(estimate_distance(1.0, 1.0), 206264.806, 1e-3);
}

TEST(IndicomConversions, RelativeMagnitudeInvertsPhotonFlux)
{
    const double bandwidth = 100e-9;
    const double wavelength = 550e-9;
    const double steradian = 1e-6;
    const double magnitudes[] = {-1.5, 0.0, 1.0, 5.0, 12.3};
    for (double magnitude : magnitudes)
    {
        const double flux = calc_photon_flux(magnitude, bandwidth, wavelength, steradian);
        EXPECT_NEAR(calc_rel_magnitude(flux, bandwidth, wavelength, steradian), magnitude, 1e-9) << magnitude;
    }
}
