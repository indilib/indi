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
    if (value < lo || value > hi)
    {
        reject = "out-of-range";
        return;
    }
    ok = true;
    kept = value;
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
    if (state[0] == '\0' || isState(state, "Idle"))
    {
        obs.messageReject = "idle";
        return obs;
    }
    if (!isState(state, "Ok") && !isState(state, "Busy"))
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
