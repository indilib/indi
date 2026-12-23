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
*/

#include "atcl_weather.h"

#include <cmath>
#include <cstring>

namespace atcl
{
namespace
{

bool isState(const char *state, const char *want)
{
    return state != nullptr && std::strcmp(state, want) == 0;
}

bool usableNumber(bool numeric, double value)
{
    return numeric && std::isfinite(value);
}

void takeChannel(bool numeric, double value, double lo, double hi, bool &ok, double &kept, const char *&reject)
{
    if (!usableNumber(numeric, value))
    {
        reject = "non-finite";
        return;
    }
    /* Keep the number when it is out of range. A sea-level reading above 1500 hPa
       can still be a valid station pressure after the elevation conversion. */
    kept = value;
    if (value < lo || value > hi)
    {
        reject = "out-of-range";
        return;
    }
    ok = true;
}

} // namespace

WeatherObservation readWeatherMessage(const WeatherMessage &message)
{
    WeatherObservation obs;
    const char *state = message.state != nullptr ? message.state : "";
    if (isState(state, "Alert"))
    {
        obs.messageReject = "alert";
        return obs;
    }
    /* Busy is not a reading. OpenWeatherMap, AAG Solo, and Weather Watcher
       publish WEATHER_PARAMETERS as Busy with every element still 0 before the
       first real sample. Accepting that 0 °C would start the hold and hide the
       Ok update that follows. */
    if (state[0] == '\0' || isState(state, "Idle") || isState(state, "Busy"))
    {
        obs.messageReject = isState(state, "Busy") ? "busy" : "idle";
        return obs;
    }
    if (!isState(state, "Ok"))
    {
        obs.messageReject = "state";
        return obs;
    }

    bool sawTemp = false;
    bool sawPressure = false;
    bool sawBarometer = false;
    bool tempNumeric = false;
    bool pressureNumeric = false;
    bool barometerNumeric = false;
    double temp = 0;
    double pressure = 0;
    double barometer = 0;
    const int count = message.count > 0 && message.elements != nullptr ? message.count : 0;
    for (int i = 0; i < count; ++i)
    {
        const WeatherElementView &el = message.elements[i];
        if (el.name == nullptr)
            continue;
        if (std::strcmp(el.name, "WEATHER_TEMPERATURE") == 0)
        {
            sawTemp = true;
            temp = el.value;
            tempNumeric = el.numeric;
        }
        else if (std::strcmp(el.name, "WEATHER_PRESSURE") == 0)
        {
            sawPressure = true;
            pressure = el.value;
            pressureNumeric = el.numeric;
        }
        else if (std::strcmp(el.name, "WEATHER_BAROMETER") == 0)
        {
            sawBarometer = true;
            barometer = el.value;
            barometerNumeric = el.numeric;
        }
    }

    if (sawTemp)
        takeChannel(tempNumeric, temp, kWeatherTempMinC, kWeatherTempMaxC, obs.temperature, obs.temperatureC,
                    obs.temperatureReject);
    if (sawPressure)
        takeChannel(pressureNumeric, pressure, kWeatherPressureMinMb, kWeatherPressureMaxMb, obs.pressure,
                    obs.pressureMb, obs.pressureReject);
    else if (sawBarometer)
        takeChannel(barometerNumeric, barometer, kWeatherPressureMinMb, kWeatherPressureMaxMb, obs.pressure,
                    obs.pressureMb, obs.pressureReject);

    if (!obs.temperature && !obs.pressure && obs.temperatureReject == nullptr && obs.pressureReject == nullptr)
        obs.messageReject = "missing";
    return obs;
}

bool stationPressureFromSeaLevel(double seaLevelMb, double elevationM, bool temperatureValid, double temperatureC,
                                 double &stationMb)
{
    if (!std::isfinite(seaLevelMb) || !std::isfinite(elevationM))
        return false;
    /* ISA sea-level temperature. A missing or unusable sample uses this.
       A usable sample is the temperature at the site. The formula wants the
       sea-level temperature: T0 = T_site + 0.0065 K/m * elevation. */
    double kelvin = 288.15;
    if (temperatureValid && std::isfinite(temperatureC))
    {
        const double siteKelvin = temperatureC + 273.15;
        if (siteKelvin > 0.0)
        {
            const double seaLevelKelvin = siteKelvin + (0.0065 * elevationM);
            if (seaLevelKelvin > 0.0)
                kelvin = seaLevelKelvin;
        }
    }
    const double base = 1.0 - (0.0065 * elevationM) / kelvin;
    if (!(base > 0.0))
        return false;
    const double station = seaLevelMb * std::pow(base, 5.25588);
    if (!std::isfinite(station))
        return false;
    stationMb = station;
    return true;
}

WeatherObservation seaLevelToStationPressure(const WeatherObservation &observation, double elevationM)
{
    WeatherObservation obs = observation;
    const bool outOfRange = obs.pressureReject != nullptr && std::strcmp(obs.pressureReject, "out-of-range") == 0;
    if (!obs.pressure && !outOfRange)
        return obs;
    double station = 0;
    if (!stationPressureFromSeaLevel(obs.pressureMb, elevationM, obs.temperature, obs.temperatureC, station) ||
            station < kWeatherPressureMinMb || station > kWeatherPressureMaxMb)
    {
        obs.pressure = false;
        obs.pressureReject = "out-of-range";
        return obs;
    }
    obs.pressure = true;
    obs.pressureMb = station;
    obs.pressureReject = nullptr;
    return obs;
}

WeatherPush selectWeatherPush(const WeatherObservation &observation, const WeatherGate &gate)
{
    WeatherPush push;
    if (!gate.automatic || observation.messageReject != nullptr)
        return push;
    const bool due = !gate.attempted || gate.secondsSinceAttempt >= gate.minIntervalSec;
    if (!due)
        return push;

    if (observation.temperature)
    {
        const bool fresh = !gate.attempted || !gate.haveTemperature;
        const bool moved = std::fabs(observation.temperatureC - gate.temperatureC) + 1e-6 >= gate.temperatureDeadbandC;
        if (fresh || moved)
        {
            push.temperature = true;
            push.temperatureC = observation.temperatureC;
        }
    }
    if (observation.pressure)
    {
        const bool fresh = !gate.attempted || !gate.havePressure;
        const bool moved = std::fabs(observation.pressureMb - gate.pressureMb) + 1e-6 >= gate.pressureDeadbandMb;
        if (fresh || moved)
        {
            push.pressure = true;
            push.pressureMb = observation.pressureMb;
        }
    }
    return push;
}

} // namespace atcl
