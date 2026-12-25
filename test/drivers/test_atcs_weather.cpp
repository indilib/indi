/*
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

    Weather samples follow INDI::Weather WEATHER_PARAMETERS. Pressure is hPa,
    the same unit as ATCS millibars. The wire forms are PSrt sDD.DdegC and
    PSrp DDDD.DDmb from the ATCL client workbook.
*/

#include "atcl_format.h"
#include "atcl_weather.h"

#include <cmath>
#include <initializer_list>
#include <vector>

#include <gtest/gtest.h>

namespace
{

atcl::WeatherElementView el(const char *name, double value, bool numeric = true)
{
    return {name, value, numeric};
}

atcl::WeatherObservation observe(const char *state, std::initializer_list<atcl::WeatherElementView> elements)
{
    std::vector<atcl::WeatherElementView> held(elements);
    atcl::WeatherMessage message;
    message.state = state;
    message.elements = held.data();
    message.count = static_cast<int>(held.size());
    return atcl::readWeatherMessage(message);
}

atcl::WeatherGate armedGate()
{
    atcl::WeatherGate gate;
    gate.automatic = true;
    return gate;
}

} // namespace

TEST(WeatherFormat, RefractionWireForms)
{
    EXPECT_EQ(atcl::formatRefractionPressure(902.90), "0902.90mb");
    EXPECT_EQ(atcl::formatRefractionPressure(1013.25), "1013.25mb");
    EXPECT_EQ(atcl::formatRefractionPressure(100.0), "0100.00mb");
    EXPECT_EQ(atcl::formatRefractionPressure(1500.0), "1500.00mb");
    EXPECT_EQ(atcl::formatRefractionTemperature(12.0), "+12.0degC");
    EXPECT_EQ(atcl::formatRefractionTemperature(-3.2), "-03.2degC");
    EXPECT_EQ(atcl::formatRefractionTemperature(0.0), "+00.0degC");

    auto pressure = atcl::parseWithUnit(atcl::formatRefractionPressure(902.90));
    ASSERT_TRUE(pressure);
    EXPECT_NEAR(*pressure, 902.90, 1e-9);
    auto temperature = atcl::parseWithUnit(atcl::formatRefractionTemperature(-3.2));
    ASSERT_TRUE(temperature);
    EXPECT_NEAR(*temperature, -3.2, 1e-9);
}

TEST(WeatherSnoop, ParametersAndBarometerFallback)
{
    const auto both = observe("Ok", {el("WEATHER_TEMPERATURE", 12.4), el("WEATHER_PRESSURE", 902.90),
                                     el("WEATHER_HUMIDITY", 40.0)
                                    });
    EXPECT_TRUE(both.temperature);
    EXPECT_TRUE(both.pressure);
    EXPECT_NEAR(both.temperatureC, 12.4, 1e-9);
    EXPECT_NEAR(both.pressureMb, 902.90, 1e-9);
    EXPECT_EQ(both.messageReject, nullptr);

    const auto barometer = observe("Ok", {el("WEATHER_TEMPERATURE", 10.0), el("WEATHER_BAROMETER", 1013.25)});
    EXPECT_TRUE(barometer.pressure);
    EXPECT_NEAR(barometer.pressureMb, 1013.25, 1e-9);

    const auto pressureWins = observe("Ok", {el("WEATHER_PRESSURE", 900.0), el("WEATHER_BAROMETER", 1013.25)});
    EXPECT_NEAR(pressureWins.pressureMb, 900.0, 1e-9);

    const auto busy = observe("Busy", {el("WEATHER_TEMPERATURE", 8.0), el("WEATHER_PRESSURE", 1000.0)});
    EXPECT_FALSE(busy.temperature);
    EXPECT_FALSE(busy.pressure);
    EXPECT_STREQ(busy.messageReject, "busy");
    const auto busyPush = atcl::selectWeatherPush(busy, armedGate());
    EXPECT_FALSE(busyPush.temperature);
    EXPECT_FALSE(busyPush.pressure);
}

TEST(WeatherSnoop, InitialSyncManualAndRejections)
{
    const auto sample = observe("Ok", {el("WEATHER_TEMPERATURE", 12.4), el("WEATHER_PRESSURE", 902.90)});
    atcl::WeatherGate gate = armedGate();
    const auto first = atcl::selectWeatherPush(sample, gate);
    EXPECT_TRUE(first.temperature);
    EXPECT_TRUE(first.pressure);
    EXPECT_NEAR(first.temperatureC, 12.4, 1e-9);
    EXPECT_NEAR(first.pressureMb, 902.90, 1e-9);

    gate.automatic = false;
    const auto manual = atcl::selectWeatherPush(sample, gate);
    EXPECT_FALSE(manual.temperature);
    EXPECT_FALSE(manual.pressure);

    const auto alert = observe("Alert", {el("WEATHER_TEMPERATURE", 12.4), el("WEATHER_PRESSURE", 902.90)});
    EXPECT_FALSE(alert.temperature);
    EXPECT_FALSE(alert.pressure);
    EXPECT_STREQ(alert.messageReject, "alert");
    gate.automatic = true;
    const auto alertPush = atcl::selectWeatherPush(alert, gate);
    EXPECT_FALSE(alertPush.temperature);
    EXPECT_FALSE(alertPush.pressure);

    const auto idle = observe("Idle", {el("WEATHER_TEMPERATURE", 12.4), el("WEATHER_PRESSURE", 902.90)});
    EXPECT_STREQ(idle.messageReject, "idle");
    EXPECT_FALSE(atcl::selectWeatherPush(idle, armedGate()).temperature);

    const auto zeroPressure = observe("Ok", {el("WEATHER_TEMPERATURE", 0.0), el("WEATHER_PRESSURE", 0.0)});
    EXPECT_TRUE(zeroPressure.temperature);
    EXPECT_NEAR(zeroPressure.temperatureC, 0.0, 1e-9);
    EXPECT_FALSE(zeroPressure.pressure);
    EXPECT_STREQ(zeroPressure.pressureReject, "out-of-range");

    const auto nanTemp = observe("Ok", {el("WEATHER_TEMPERATURE", std::nan(""), true), el("WEATHER_PRESSURE", 1013.0)});
    EXPECT_FALSE(nanTemp.temperature);
    EXPECT_STREQ(nanTemp.temperatureReject, "non-finite");
    EXPECT_TRUE(nanTemp.pressure);
    const auto nanPush = atcl::selectWeatherPush(nanTemp, armedGate());
    EXPECT_FALSE(nanPush.temperature);
    EXPECT_TRUE(nanPush.pressure);

    const auto blank = observe("Ok", {el("WEATHER_TEMPERATURE", 0.0, false), el("WEATHER_PRESSURE", 1013.0)});
    EXPECT_FALSE(blank.temperature);
    EXPECT_STREQ(blank.temperatureReject, "non-finite");

    EXPECT_TRUE(observe("Ok", {el("WEATHER_TEMPERATURE", -60.0), el("WEATHER_PRESSURE", 100.0)}).temperature);
    EXPECT_TRUE(observe("Ok", {el("WEATHER_TEMPERATURE", 60.0), el("WEATHER_PRESSURE", 1500.0)}).pressure);
    EXPECT_STREQ(observe("Ok", {el("WEATHER_TEMPERATURE", -60.1), el("WEATHER_PRESSURE", 1013.0)}).temperatureReject,
                 "out-of-range");
    EXPECT_STREQ(observe("Ok", {el("WEATHER_TEMPERATURE", 60.1), el("WEATHER_PRESSURE", 1013.0)}).temperatureReject,
                 "out-of-range");
    EXPECT_STREQ(observe("Ok", {el("WEATHER_TEMPERATURE", 10.0), el("WEATHER_PRESSURE", 99.9)}).pressureReject,
                 "out-of-range");
    EXPECT_STREQ(observe("Ok", {el("WEATHER_TEMPERATURE", 10.0), el("WEATHER_PRESSURE", 1500.1)}).pressureReject,
                 "out-of-range");
    EXPECT_STREQ(observe("Ok", {}).messageReject, "missing");
}

TEST(WeatherSnoop, DeadbandAndRateLimit)
{
    const auto held = observe("Ok", {el("WEATHER_TEMPERATURE", 12.4), el("WEATHER_PRESSURE", 902.90)});
    atcl::WeatherGate gate = armedGate();
    gate.attempted = true;
    gate.haveTemperature = true;
    gate.havePressure = true;
    gate.temperatureC = 12.4;
    gate.pressureMb = 902.90;

    gate.secondsSinceAttempt = 299.0;
    const auto early = observe("Ok", {el("WEATHER_TEMPERATURE", 20.0), el("WEATHER_PRESSURE", 980.0)});
    const auto limited = atcl::selectWeatherPush(early, gate);
    EXPECT_FALSE(limited.temperature);
    EXPECT_FALSE(limited.pressure);

    gate.secondsSinceAttempt = 300.0;
    const auto inside = atcl::selectWeatherPush(held, gate);
    EXPECT_FALSE(inside.temperature);
    EXPECT_FALSE(inside.pressure);

    const auto small = observe("Ok", {el("WEATHER_TEMPERATURE", 12.8), el("WEATHER_PRESSURE", 903.4)});
    const auto suppressed = atcl::selectWeatherPush(small, gate);
    EXPECT_FALSE(suppressed.temperature);
    EXPECT_FALSE(suppressed.pressure);

    const auto tempStep = observe("Ok", {el("WEATHER_TEMPERATURE", 12.9), el("WEATHER_PRESSURE", 902.90)});
    const auto tempPush = atcl::selectWeatherPush(tempStep, gate);
    EXPECT_TRUE(tempPush.temperature);
    EXPECT_FALSE(tempPush.pressure);
    EXPECT_NEAR(tempPush.temperatureC, 12.9, 1e-9);

    const auto pressureStep = observe("Ok", {el("WEATHER_TEMPERATURE", 12.4), el("WEATHER_PRESSURE", 903.90)});
    const auto pressurePush = atcl::selectWeatherPush(pressureStep, gate);
    EXPECT_FALSE(pressurePush.temperature);
    EXPECT_TRUE(pressurePush.pressure);
    EXPECT_NEAR(pressurePush.pressureMb, 903.90, 1e-6);
}

/* P_station = P_sealevel * (1 - 0.0065 * h / T0) ^ 5.25588.
   T0 is the ISA 288.15 K sea-level temperature unless a site temperature is
   named, in which case T0 = T_site + 0.0065 * h. */
TEST(WeatherSnoop, SeaLevelToStationPressure)
{
    double station = 0;
    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, 0.0, false, 0.0, station));
    EXPECT_DOUBLE_EQ(station, 1013.25);

    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, 1000.0, false, 0.0, station));
    EXPECT_NEAR(station, 898.7456253218, 1e-6);

    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, 2000.0, false, 0.0, station));
    EXPECT_NEAR(station, 794.9520124674, 1e-6);
    const double isa2000 = station;

    /* 0 °C at the site and 2000 m is T0 = 286.15 K, not the site temperature. */
    double atZeroC = 0;
    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, 2000.0, true, 0.0, atZeroC));
    EXPECT_NEAR(atZeroC, 793.5732442666, 1e-6);
    EXPECT_GT(std::fabs(atZeroC - isa2000), 1.0);

    double fallback = 0;
    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, 2000.0, true, std::nan(""), fallback));
    EXPECT_NEAR(fallback, isa2000, 1e-6);

    ASSERT_TRUE(atcl::stationPressureFromSeaLevel(1013.25, -100.0, false, 0.0, station));
    EXPECT_NEAR(station, 1025.3209530231, 1e-6);
    EXPECT_GT(station, 1013.25);

    EXPECT_FALSE(atcl::stationPressureFromSeaLevel(1013.25, 50000.0, false, 0.0, station));
    EXPECT_FALSE(atcl::stationPressureFromSeaLevel(std::nan(""), 0.0, false, 0.0, station));
    EXPECT_FALSE(atcl::stationPressureFromSeaLevel(1013.25, std::nan(""), true, 15.0, station));

    const auto seaLevel = observe("Ok", {el("WEATHER_TEMPERATURE", 15.0), el("WEATHER_PRESSURE", 1013.25)});
    const auto unchanged = atcl::seaLevelToStationPressure(seaLevel, 0.0);
    EXPECT_TRUE(unchanged.pressure);
    EXPECT_DOUBLE_EQ(unchanged.pressureMb, 1013.25);

    /* 1600 hPa is outside 100–1500 until the elevation conversion.
       15 °C at the site and 2000 m is T0 = 301.15 K. */
    const auto high = observe("Ok", {el("WEATHER_TEMPERATURE", 15.0), el("WEATHER_PRESSURE", 1600.0)});
    EXPECT_FALSE(high.pressure);
    EXPECT_STREQ(high.pressureReject, "out-of-range");
    EXPECT_NEAR(high.pressureMb, 1600.0, 1e-9);
    const auto converted = atcl::seaLevelToStationPressure(high, 2000.0);
    EXPECT_TRUE(converted.pressure);
    EXPECT_EQ(converted.pressureReject, nullptr);
    EXPECT_NEAR(converted.pressureMb, 1268.8053992336, 1e-6);

    const auto low = observe("Ok", {el("WEATHER_TEMPERATURE", 15.0), el("WEATHER_PRESSURE", 50.0)});
    const auto stillLow = atcl::seaLevelToStationPressure(low, 2000.0);
    EXPECT_FALSE(stillLow.pressure);
    EXPECT_STREQ(stillLow.pressureReject, "out-of-range");
}
