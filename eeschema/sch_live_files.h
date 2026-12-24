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

#ifndef SCH_LIVE_FILES_H
#define SCH_LIVE_FILES_H

#include <live_files.h>

class PROJECT;
class SCHEMATIC;
class SCH_EDIT_FRAME;

/// The schematic editor's side of LIVE_FILES
std::unique_ptr<LIVE_DOCUMENT> MakeSchLiveDocument( SCH_EDIT_FRAME& aFrame );

/// The sheet files of a schematic, each once, the first top-level one first.  Empty if untitled.
std::vector<wxString> SchSheetFiles( SCHEMATIC& aSchematic, const PROJECT& aProject );

/// The files a save of the schematic writes: its sheets and the project's
std::vector<wxString> SchDocumentFiles( SCHEMATIC& aSchematic, const PROJECT& aProject );

/// The files that loading the schematic could not take in as they are, each with the reason
TRACKED_FILES::REFUSED SchIncompleteFiles( SCHEMATIC& aSchematic, const PROJECT& aProject );

/// For each sheet file exactly the bytes SCH_API_SAVE::SaveSchematic() would write
std::map<wxString, std::string> SerializeSheetFiles( SCHEMATIC& aSchematic, const PROJECT& aProject );

#endif // SCH_LIVE_FILES_H
