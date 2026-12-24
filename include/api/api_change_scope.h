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

#ifndef KICAD_API_CHANGE_SCOPE_H
#define KICAD_API_CHANGE_SCOPE_H

#include <kicommon.h>
#include <kiid.h>

/**
 * While one exists, changes to a document are made through the API; without one they are the
 * user's.  Used on the main thread only, where requests and API tasks run.
 */
class KICOMMON_API API_CHANGE_SCOPE
{
public:
    /// @param aCommit becomes the ID of the first undo command made in the scope
    explicit API_CHANGE_SCOPE( const KIID& aCommit = niluuid );
    ~API_CHANGE_SCOPE();

    API_CHANGE_SCOPE( const API_CHANGE_SCOPE& ) = delete;
    API_CHANGE_SCOPE& operator=( const API_CHANGE_SCOPE& ) = delete;

    static bool IsActive();

    /// Tell that an undo command was made, undone or redone in the scope.
    static void NoteCommand();

    /// @return true if NoteCommand() was called since the outermost scope began
    static bool HasCommand();

    /// @return the ID for a new undo command: the commit's for the first one, else one of its own
    static KIID NextCommandId();

private:
    KIID m_outerCommit;
};

#endif // KICAD_API_CHANGE_SCOPE_H
