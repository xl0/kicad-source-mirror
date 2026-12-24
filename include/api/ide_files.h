/*
 * This program source code file is part of KiCad, a free EDA CAD application.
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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef KICAD_IDE_FILES_H
#define KICAD_IDE_FILES_H

#include <kicommon.h>
#include <wx/string.h>

/**
 * The directories of files for agents, straight in the temporary directory, which others write to as well. One is
 * called kicad-agent-<process id>-<8 hexadecimal digits> and holds files called <number>-<document>.<what>, where
 * <what> is view.png, area.png, selection.png or selection.md.
 */
namespace IDE_FILES
{

/// The path for a directory of this process, whose name nobody can guess
KICOMMON_API wxString NewDirectoryPath( const wxString& aParent );

/// True for a directory of this user's that nobody else can use, and not for a link to one
KICOMMON_API bool IsOwnDirectory( const wxString& aPath );

/**
 * Remove what instances of KiCad left in aParent that did not live to do so: from directories that by name, owner
 * and mode are such an instance's, the files that by name are for agents, and then the directory if it is empty.
 *
 * Only what has not changed for a day goes. That no process here has the id is no proof that the instance is gone:
 * it may run in a container that shares aParent.
 */
KICOMMON_API void RemoveStale( const wxString& aParent );

} // namespace IDE_FILES

#endif // KICAD_IDE_FILES_H
