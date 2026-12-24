/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <live_editors.h>

#include <algorithm>

#include <wx/timer.h>


/// Polling is a few stat() calls per file
static constexpr int POLL_MS = 200;


LIVE_EDITORS::LIVE_EDITORS() = default;
LIVE_EDITORS::~LIVE_EDITORS() = default;


LIVE_EDITORS& LIVE_EDITORS::Instance()
{
    static LIVE_EDITORS s_instance;
    return s_instance;
}


void LIVE_EDITORS::Add( LIVE_EDITOR* aEditor )
{
    m_editors.push_back( aEditor );

    if( !m_timer )
    {
        m_timer = std::make_unique<wxTimer>();
        m_timer->Bind( wxEVT_TIMER,
                       [this]( wxTimerEvent& )
                       {
                           tick();
                       } );
        m_timer->Start( POLL_MS );
    }
}


void LIVE_EDITORS::Remove( LIVE_EDITOR* aEditor )
{
    std::erase( m_editors, aEditor );

    if( !m_editors.empty() )
        return;

    // Not deleted while its own event may be what led here
    if( m_ticking )
        m_timer->Stop();
    else
        m_timer.reset();
}


bool LIVE_EDITORS::IsOpen( const LIVE_EDITOR* aEditor ) const
{
    return std::find( m_editors.begin(), m_editors.end(), aEditor ) != m_editors.end();
}


std::vector<LIVE_EDITOR*> LIVE_EDITORS::Others( const LIVE_EDITOR* aEditor ) const
{
    std::vector<LIVE_EDITOR*> others;
    const wxString            project = aEditor->ProjectFile();

    if( project.IsEmpty() )
        return others;

    for( LIVE_EDITOR* editor : m_editors )
    {
        if( editor != aEditor && editor->ProjectFile() == project )
            others.push_back( editor );
    }

    return others;
}


void LIVE_EDITORS::tick()
{
    if( m_ticking )
        return;

    m_ticking = true;

    for( LIVE_EDITOR* editor : std::vector<LIVE_EDITOR*>( m_editors ) )
    {
        if( IsOpen( editor ) )
            editor->Tick();
    }

    m_ticking = false;
}
