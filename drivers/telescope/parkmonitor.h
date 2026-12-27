/*
    Detects the end of a park for mounts that report their position but neither slewing nor parked.

    SPDX-License-Identifier: LGPL-2.1-or-later
*/

#pragma once

#include <chrono>
#include <cmath>

/**
 * @brief Tells from successive positions whether the mount has come to a stop.
 *
 * The mount has stopped once it moved no faster than MAX_RATE for the settle time. MAX_RATE is above the sidereal
 * rate (0.0042 deg/s), because the RA of a mount that stands still increases at that rate, and far below any slew
 * rate. RA is deliberately not scaled by cos(DEC): at the pole, a common park position, that would hide the motion
 * of the RA axis.
 */
class ParkMonitor
{
    public:
        explicit ParkMonitor(double settleSeconds = 5) : m_SettleSeconds(settleSeconds) {}

        /** @brief Start over. Call it when the park command was sent. */
        void reset()
        {
            m_HasReference = false;
        }

        /**
         * @brief Add a position that was just read from the mount.
         * @param ra right ascension in hours.
         * @param dec declination in degrees.
         * @return true if the mount has stopped.
         */
        bool hasStopped(double ra, double dec)
        {
            using namespace std::chrono;
            return hasStopped(ra, dec, duration<double>(steady_clock::now().time_since_epoch()).count());
        }

        /** @brief As above, with the time of the reading in seconds. */
        bool hasStopped(double ra, double dec, double now)
        {
            const double elapsed = now - m_Time;
            const double allowed = TOLERANCE + MAX_RATE * elapsed;

            if (!m_HasReference || std::abs(std::remainder(ra - m_RA, 24.0)) * 15 > allowed || std::abs(dec - m_DEC) > allowed)
            {
                m_HasReference = true;
                m_RA   = ra;
                m_DEC  = dec;
                m_Time = now;
                return false;
            }
            return elapsed >= m_SettleSeconds;
        }

    private:
        static constexpr double MAX_RATE  = 0.01; // degrees per second
        static constexpr double TOLERANCE = 0.02; // degrees, for the resolution of the reported position

        double m_SettleSeconds;
        bool m_HasReference {false};
        double m_RA {0}, m_DEC {0}, m_Time {0};
};
