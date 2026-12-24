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

#include <utility>


static int  s_depth = 0;
static bool s_hasCommand = false;
static KIID s_commit( 0 );      // niluuid may not be initialized yet


API_CHANGE_SCOPE::API_CHANGE_SCOPE( const KIID& aCommit ) :
        m_outerCommit( std::exchange( s_commit, aCommit ) )
{
    if( s_depth++ == 0 )
        s_hasCommand = false;
}


API_CHANGE_SCOPE::~API_CHANGE_SCOPE()
{
    s_depth--;
    s_commit = m_outerCommit;
}


bool API_CHANGE_SCOPE::IsActive()
{
    return s_depth > 0;
}


void API_CHANGE_SCOPE::NoteCommand()
{
    s_hasCommand = true;
}


bool API_CHANGE_SCOPE::HasCommand()
{
    return s_hasCommand;
}


KIID API_CHANGE_SCOPE::NextCommandId()
{
    if( s_commit == niluuid )
        return KIID();

    return std::exchange( s_commit, niluuid );
}
