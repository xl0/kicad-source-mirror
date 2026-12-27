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
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <api/api_change_scope.h>
#include <api/api_utils.h>

#include <utility>

#include <wx/evtloop.h>


static API_CHANGE_SCOPE* s_innermost = nullptr;
static wxEventLoopBase*  s_keptIn = nullptr;    ///< The event loop from which the work of a KEEP_WINDOWS was begun
static bool              s_keptYielding = false; ///< Whether that loop yielded then


static bool isYielding()
{
    wxEventLoopBase* loop = wxEventLoopBase::GetActive();
    return loop && loop->IsYielding();
}


API_CHANGE_SCOPE::API_CHANGE_SCOPE( const KIID& aCommit, const std::string& aClient ) :
        m_outer( s_innermost ),
        m_outermost( this ),
        m_loop( wxEventLoopBase::GetActive() ),
        m_yielding( isYielding() ),
        m_commit( aCommit ),
        m_client( aClient )
{
    // Under a dialog, or served while other work yields, a request is a piece of work of its own
    if( m_outer && m_outer->m_loop == m_loop && m_outer->m_yielding == m_yielding )
        m_outermost = m_outer->m_outermost;

    s_innermost = this;
}


API_CHANGE_SCOPE::~API_CHANGE_SCOPE()
{
    s_innermost = m_outer;
}


bool API_CHANGE_SCOPE::IsActive()
{
    return s_innermost && !s_innermost->m_outermost->m_handedToUser
           && s_innermost->m_loop == wxEventLoopBase::GetActive() && s_innermost->m_yielding == isYielding();
}


std::string API_CHANGE_SCOPE::GetClient()
{
    return IsActive() ? s_innermost->m_outermost->m_client : std::string();
}


bool API_CHANGE_SCOPE::KeepsWindows()
{
    // What the user does while the work yields, or in a dialog of its, is theirs
    if( s_keptIn && s_keptIn == wxEventLoopBase::GetActive() && s_keptYielding == isYielding() )
        return true;

    return IsActive() && !s_innermost->m_outermost->m_mayRaise
           && s_innermost->m_outermost->m_client != kiapi::common::StandaloneCrossProbeClientName;
}


void API_CHANGE_SCOPE::AllowRaise()
{
    if( s_innermost )
        s_innermost->m_outermost->m_mayRaise = true;
}


void API_CHANGE_SCOPE::NoteDialog()
{
    if( IsActive() )
        s_innermost->m_outermost->m_handedToUser = true;
}


bool API_CHANGE_SCOPE::NoteProblem( const wxString& aProblem )
{
    if( !IsActive() )
        return false;

    s_innermost->m_outermost->m_problem = aProblem;
    return true;
}


wxString API_CHANGE_SCOPE::TakeProblem()
{
    return s_innermost ? std::exchange( s_innermost->m_outermost->m_problem, wxEmptyString ) : wxString();
}


void API_CHANGE_SCOPE::NoteCommand()
{
    if( s_innermost )
        s_innermost->m_outermost->m_hasCommand = true;
}


bool API_CHANGE_SCOPE::HasCommand()
{
    return s_innermost && s_innermost->m_outermost->m_hasCommand;
}


KIID API_CHANGE_SCOPE::NextCommandId()
{
    if( !s_innermost || s_innermost->m_commit == niluuid )
        return KIID();

    return std::exchange( s_innermost->m_commit, niluuid );
}


KEEP_WINDOWS::KEEP_WINDOWS() :
        m_outer( std::exchange( s_keptIn, wxEventLoopBase::GetActive() ) ),
        m_outerYielding( std::exchange( s_keptYielding, isYielding() ) )
{
}


KEEP_WINDOWS::~KEEP_WINDOWS()
{
    s_keptIn = m_outer;
    s_keptYielding = m_outerYielding;
}
