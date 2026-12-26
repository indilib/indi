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
*/

#include "OnStepXHoming.h"

void OnStepXHoming::start(bool hasHomeSense, Clock::time_point now)
{
    m_active       = true;
    m_hasHomeSense = hasHomeSense;
    m_seenMoving   = false;
    m_quietPolls   = 0;
    m_lastMoving   = now;
}

OnStepXHoming::Result OnStepXHoming::update(bool homing, bool atHome, bool gotoActive, Clock::time_point now)
{
    if (!m_active)
        return Result::IDLE;

    // Checked before atHome: both show at the start of a sensor home.
    if (homing || gotoActive)
    {
        m_seenMoving = true;
        m_quietPolls = 0;
        m_lastMoving = now;
        return Result::RUNNING;
    }

    if (atHome)
    {
        m_active = false;
        return Result::AT_HOME;
    }

    m_quietPolls++;
    const auto limit = (m_hasHomeSense && m_seenMoving) ? OFFSET_MOVE_LIMIT : NO_FLAG_LIMIT;
    if (m_quietPolls >= NO_FLAG_POLLS && now - m_lastMoving >= limit)
    {
        m_active = false;
        return Result::FAILED;
    }
    return Result::RUNNING;
}
