/*******************************************************************************
 Copyright(c) 2020 Rick Bassham. All rights reserved.
 This library is free software; you can redistribute it and/or
 modify it under the terms of the GNU Library General Public
 License version 2 as published by the Free Software Foundation.
 .
 This library is distributed in the hope that it will be useful,
 but WITHOUT ANY WARRANTY; without even the implied warranty of
 MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 Library General Public License for more details.
 .
 You should have received a copy of the GNU Library General Public License
 along with this library; see the file COPYING.LIB.  If not, write to
 the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 Boston, MA 02110-1301, USA.
*******************************************************************************/

#include <gtest/gtest.h>

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <cstdlib>
#include <cstring>
#include <stdio.h>

#include <indilogger.h>

#include "alignment_scope.h"

double round(double value, int decimal_places)
{
    const double multiplier = std::pow(10.0, decimal_places);
    return std::round(value * multiplier) / multiplier;
}

TEST(ALIGNMENT_TEST, Test_TDVRoundTripEquatorial)
{
    Scope s(INDI::AlignmentSubsystem::MathPluginManagement::EQUATORIAL);
    ASSERT_TRUE(s.updateLocation(29.05, 48.15, 0));
    s.Handshake();

    // Vega
    double ra = 18.6156, dec = 38.78361;

    INDI::IEquatorialCoordinates RaDec {ra, rangeDec(dec)};
    TelescopeDirectionVector TDV = s.TelescopeDirectionVectorFromEquatorialCoordinates(RaDec);
    INDI::IEquatorialCoordinates RaDecResult;
    s.EquatorialCoordinatesFromTelescopeDirectionVector(TDV, RaDecResult);

    RaDecResult.rightascension = range24(RaDecResult.rightascension);
    RaDecResult.declination = rangeDec(RaDecResult.declination);

    ASSERT_DOUBLE_EQ(RaDec.rightascension, RaDecResult.rightascension);
    ASSERT_DOUBLE_EQ(RaDec.declination, RaDecResult.declination);
}

TEST(ALIGNMENT_TEST, Test_TDVRoundTripAltAz)
{
    Scope s(INDI::AlignmentSubsystem::MathPluginManagement::ALTAZ);
    ASSERT_TRUE(s.updateLocation(29.05, 48.15, 0));
    s.Handshake();

    double alt = 35.7, az = 80.0;
    INDI::IHorizontalCoordinates AltAz;
    AltAz.altitude = range360(alt);
    AltAz.azimuth = range360(az);
    TelescopeDirectionVector TDV = s.TelescopeDirectionVectorFromAltitudeAzimuth(AltAz);
    INDI::IHorizontalCoordinates AltAzResult;
    s.AltitudeAzimuthFromTelescopeDirectionVector(TDV, AltAzResult);

    AltAzResult.altitude = range360(AltAzResult.altitude);
    AltAzResult.azimuth = range360(AltAzResult.azimuth);

    ASSERT_DOUBLE_EQ(AltAz.altitude, AltAzResult.altitude);
    ASSERT_DOUBLE_EQ(AltAz.azimuth, AltAzResult.azimuth);
}

TEST(ALIGNMENT_TEST, Test_ThreeSyncPointsEquatorial)
{
    Scope s(INDI::AlignmentSubsystem::MathPluginManagement::EQUATORIAL);
    ASSERT_TRUE(s.updateLocation(29.05, 48.15, 0));
    s.Handshake();

    double VegaJ2000RA = 18.6156972;
    double VegaJ2000Dec = 38.7856944;

    double ArcturusJ2000RA = 14.2612083;
    double ArcturusJ2000Dec = 19.1872694;

    double MizarJ2000RA = 13.3988500;
    double MizarJ2000Dec = 54.9254167;

    // The test scope will do a "perfect" sync with whatever we send it.
    s.Sync(VegaJ2000RA, VegaJ2000Dec);
    s.Sync(ArcturusJ2000RA, ArcturusJ2000Dec);
    s.Sync(MizarJ2000RA, MizarJ2000Dec);

    double VegaSkyRA, VegaSkyDec;
    s.TelescopeEquatorialToSky(VegaJ2000RA, VegaJ2000Dec, VegaSkyRA, VegaSkyDec);

    // I would expect these to be closer than 1 decimal apart, but it seems to work
    ASSERT_DOUBLE_EQ(round(VegaJ2000RA, 1), round(VegaSkyRA, 1));
    ASSERT_DOUBLE_EQ(round(VegaJ2000Dec, 3), round(VegaSkyDec, 3));

    double VegaMountRA, VegaMountDec;
    s.SkyToTelescopeEquatorial(VegaSkyRA, VegaSkyDec, VegaMountRA, VegaMountDec);
    ASSERT_DOUBLE_EQ(round(VegaJ2000RA, 1), round(VegaMountRA, 1));
    ASSERT_DOUBLE_EQ(round(VegaJ2000Dec, 3), round(VegaMountDec, 3));
}

TEST(ALIGNMENT_TEST, Test_ThreeSyncPointsAltAz)
{
    Scope s(INDI::AlignmentSubsystem::MathPluginManagement::ALTAZ);
    ASSERT_TRUE(s.updateLocation(29.05, 48.15, 0));
    s.Handshake();

    double VegaJ2000RA = 18.6156972;
    double VegaJ2000Dec = 38.7856944;

    double ArcturusJ2000RA = 14.2612083;
    double ArcturusJ2000Dec = 19.1872694;

    double MizarJ2000RA = 13.3988500;
    double MizarJ2000Dec = 54.9254167;

    // The test scope will do a "perfect" sync with whatever we send it.
    ASSERT_TRUE(s.Sync(VegaJ2000RA, VegaJ2000Dec));
    ASSERT_TRUE(s.Sync(ArcturusJ2000RA, ArcturusJ2000Dec));
    ASSERT_TRUE(s.Sync(MizarJ2000RA, MizarJ2000Dec));

    double testPointAlt = 35.123456, testPointAz = 80.123456;
    double skyRA, skyDec;
    ASSERT_TRUE(s.TelescopeAltAzToSky(testPointAlt, testPointAz, skyRA, skyDec));

    // convert the ra/dec we received to alt/az to compare
    INDI::IGeographicCoordinates location;
    s.GetDatabaseReferencePosition(location);
    INDI::IEquatorialCoordinates raDec {skyRA, skyDec};
    INDI::IHorizontalCoordinates altAz;
    INDI::EquatorialToHorizontal(&raDec, &location, ln_get_julian_from_sys(), &altAz);
    // I would expect these to be closer than 1 decimal apart, but it seems to work
    ASSERT_DOUBLE_EQ(round(testPointAlt, 1), round(altAz.altitude, 1));
    ASSERT_DOUBLE_EQ(round(testPointAz, 1), round(altAz.azimuth, 1));

    double roundTripAlt, roundTripAz;
    ASSERT_TRUE(s.SkyToTelescopeAltAz(skyRA, skyDec, roundTripAlt, roundTripAz));

    ASSERT_DOUBLE_EQ(round(testPointAlt, 1), round(roundTripAlt, 1));
    ASSERT_DOUBLE_EQ(round(testPointAz, 1), round(roundTripAz, 1));
}

// A client adds a sync point through the properties instead of AddAlignmentEntry*().
TEST(ALIGNMENT_TEST, Test_SyncPointThroughProperties)
{
    Scope s(INDI::AlignmentSubsystem::MathPluginManagement::EQUATORIAL);
    ASSERT_TRUE(s.updateLocation(29.05, 48.15, 0));
    s.Handshake();

    const double jd = 2461000.5, ra = 5, dec = 20;
    INDI::IEquatorialCoordinates mount {5.1, 21};
    TelescopeDirectionVector TDV = s.TelescopeDirectionVectorFromEquatorialCoordinates(mount);

    double values[] = {jd, ra, dec, TDV.x, TDV.y, TDV.z};
    char date[] = "ALIGNMENT_POINT_ENTRY_OBSERVATION_JULIAN_DATE";
    char raName[] = "ALIGNMENT_POINT_ENTRY_RA";
    char decName[] = "ALIGNMENT_POINT_ENTRY_DEC";
    char x[] = "ALIGNMENT_POINT_ENTRY_VECTOR_X";
    char y[] = "ALIGNMENT_POINT_ENTRY_VECTOR_Y";
    char z[] = "ALIGNMENT_POINT_ENTRY_VECTOR_Z";
    char *names[] = {date, raName, decName, x, y, z};
    s.ISNewNumber(s.getDeviceName(), "ALIGNMENT_POINT_MANDATORY_NUMBERS", values, names, 6);

    // APPEND is the default action
    ISState on[] = {ISS_ON};
    char commit[] = "ALIGNMENT_POINTSET_COMMIT";
    char *commitNames[] = {commit};
    s.ISNewSwitch(s.getDeviceName(), "ALIGNMENT_POINTSET_COMMIT", on, commitNames, 1);

    ASSERT_EQ(s.GetAlignmentDatabase().size(), 1u);
    const auto &entry = s.GetAlignmentDatabase().back();
    EXPECT_DOUBLE_EQ(entry.ObservationJulianDate, jd);
    EXPECT_DOUBLE_EQ(entry.RightAscension, ra);
    EXPECT_DOUBLE_EQ(entry.Declination, dec);
    EXPECT_DOUBLE_EQ(entry.TelescopeDirection.x, TDV.x);

    // the math plugin uses the new point right away
    double mountRA = 0, mountDec = 0;
    ASSERT_TRUE(s.SkyToTelescopeEquatorial(ra, dec, mountRA, mountDec, jd));
    EXPECT_NEAR(mountRA, mount.rightascension, 1e-6);
    EXPECT_NEAR(mountDec, mount.declination, 1e-6);
}

int main(int argc, char **argv)
{
    INDI::Logger::getInstance().configure("", INDI::Logger::file_off,
                                          INDI::Logger::DBG_ERROR, INDI::Logger::DBG_ERROR);

    ::testing::InitGoogleTest(&argc, argv);

    return RUN_ALL_TESTS();
}
