/*
    OnStepX INDI Driver — Home move tracking
    Copyright (C) 2026 Ed Lee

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

    Decides when a home move (:hC#) has ended, from the firmware's status flags.
    Pure logic: no INDI or comm dependencies.  The flags alone are ambiguous
    (OnStepX Home.cpp, Guide.cpp; hjd1964/OnStepX issue #163):

      'h' and 'H'   a sensor home resets the coordinates to home before it
                    searches, so both can show while the mount is far away.
      neither       a sensor home clears 'h' before the final move to the sense
                    offset, so neither shows until that move arrives.
      'H' alone     at home, but a sensor home stopped partway (:Q#) is also
                    reported like this, at the wrong position.  The caller must
                    call stop() when it sends an abort.

    So a home move ends at 'H' without 'h' and with no goto, or when nothing has
    shown it running for too long.  A sensor search that times out inside the
    firmware can't be told from a success.
*/

#pragma once

#include <chrono>

class OnStepXHoming
{
    public:
        using Clock = std::chrono::steady_clock;

        enum class Result
        {
            IDLE,       // no home move is being tracked
            RUNNING,
            AT_HOME,    // ended at home
            FAILED      // ended, or never started, without reaching home
        };

        // With home sensors, the longest wait with neither flag showing: the
        // move to the sense offset (up to 180 deg) at a slow slew rate.
        static constexpr std::chrono::seconds OFFSET_MOVE_LIMIT { 300 };
        // Otherwise 'h' shows from the start to the end of the move.  The wait
        // covers an NV stall and the instant between 'h' clearing and 'H'.
        static constexpr std::chrono::seconds NO_FLAG_LIMIT { 10 };
        // ...and at least this many polls, for clients with a long polling period.
        static constexpr int NO_FLAG_POLLS = 3;

        void start(bool hasHomeSense, Clock::time_point now);

        // Stop tracking (abort, disconnect).
        void stop()
        {
            m_active = false;
        }

        bool active() const
        {
            return m_active;
        }

        // Feed one status poll.  AT_HOME and FAILED also stop the tracking.
        Result update(bool homing, bool atHome, bool gotoActive, Clock::time_point now);

    private:
        bool              m_active { false };
        bool              m_hasHomeSense { false };
        bool              m_seenMoving { false };
        int               m_quietPolls { 0 };
        Clock::time_point m_lastMoving {};
};
