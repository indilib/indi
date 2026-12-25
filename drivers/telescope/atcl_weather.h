/*
    Decide when a snooped INDI weather sample may update ATCS refraction.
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

    INDI::Weather publishes WEATHER_PARAMETERS. Temperature is
    WEATHER_TEMPERATURE in °C. Pressure is WEATHER_PRESSURE in hPa/mbar
    (WeatherFlow Tempest). Older drivers such as Vantage and MBox name that
    element WEATHER_BAROMETER, in the same unit. ATCS PSrp is millibars.
    Some drivers publish sea-level pressure; stationPressureFromSeaLevel
    converts that to the local station pressure refraction needs.
*/

#pragma once

namespace atcl
{

constexpr double kWeatherMinIntervalSec = 300.0;
constexpr double kWeatherTempDeadbandC = 0.5;
constexpr double kWeatherPressureDeadbandMb = 1.0;
constexpr double kWeatherTempMinC = -60.0;
constexpr double kWeatherTempMaxC = 60.0;
constexpr double kWeatherPressureMinMb = 100.0;
constexpr double kWeatherPressureMaxMb = 1500.0;

/* One element of a snooped WEATHER_PARAMETERS vector. numeric is false when
   the text was empty or not a number, so a missing reading is not treated as 0. */
struct WeatherElementView
{
    const char *name = nullptr;
    double value = 0;
    bool numeric = false;
};

struct WeatherMessage
{
    const char *state = nullptr;
    const WeatherElementView *elements = nullptr;
    int count = 0;
};

/* messageReject is set for Alert, Busy, Idle, an unknown state, or a vector
   with neither temperature nor pressure. A channel reject is set when that
   element was present and unusable. A usable channel stays available beside a
   rejected one. Busy is rejected: a weather driver may publish zeros in that
   state before it has a reading. */
struct WeatherObservation
{
    bool temperature = false;
    bool pressure = false;
    double temperatureC = 0;
    double pressureMb = 0;
    const char *messageReject = nullptr;
    const char *temperatureReject = nullptr;
    const char *pressureReject = nullptr;
};

/* pressureMb and temperatureC keep the parsed number when the channel is
   out of range, so a sea-level reading can be converted before that check. */
WeatherObservation readWeatherMessage(const WeatherMessage &message);

/* International barometric formula, troposphere lapse 0.0065 K/m:
   P_station = P_sealevel * (1 - 0.0065 * elevation_m / T0_kelvin) ^ 5.25588.
   T0 is the sea-level temperature. When temperatureValid and the site
   temperature in kelvin is positive, T0_kelvin = T_site + 0.0065 * elevation_m,
   and that value is used when it is positive. Otherwise T0_kelvin is the ISA
   sea-level temperature, 288.15 K. Returns false when an input is not finite
   or the base is not positive. */
bool stationPressureFromSeaLevel(double seaLevelMb, double elevationM, bool temperatureValid, double temperatureC,
                                 double &stationMb);

/* Copies observation and, when it holds a finite pressure, replaces pressureMb
   with the station pressure before the 100–1500 hPa check. */
WeatherObservation seaLevelToStationPressure(const WeatherObservation &observation, double elevationM);

/* attempted is false until the driver has tried a write in this Auto session.
   The first accepted sample is sent immediately. Later samples wait for
   minIntervalSec, then each channel must move by its deadband. */
struct WeatherGate
{
    bool automatic = false;
    bool attempted = false;
    double secondsSinceAttempt = 0;
    double minIntervalSec = kWeatherMinIntervalSec;
    bool haveTemperature = false;
    bool havePressure = false;
    double temperatureC = 0;
    double pressureMb = 0;
    double temperatureDeadbandC = kWeatherTempDeadbandC;
    double pressureDeadbandMb = kWeatherPressureDeadbandMb;
};

struct WeatherPush
{
    bool temperature = false;
    bool pressure = false;
    double temperatureC = 0;
    double pressureMb = 0;
};

WeatherPush selectWeatherPush(const WeatherObservation &observation, const WeatherGate &gate);

} // namespace atcl
