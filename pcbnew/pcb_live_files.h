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

#ifndef PCB_LIVE_FILES_H
#define PCB_LIVE_FILES_H

#include <live_files.h>

class BOARD;
class PCB_EDIT_FRAME;
class PROJECT;

/// The board editor's side of LIVE_FILES
std::unique_ptr<LIVE_DOCUMENT> MakePcbLiveDocument( PCB_EDIT_FRAME& aFrame );

/// The files a save of the board writes: its own and the project's.  Empty for an untitled board.
std::vector<wxString> PcbDocumentFiles( const BOARD& aBoard, const PROJECT& aProject );

/// Exactly the bytes PCB_IO_KICAD_SEXPR::SaveBoard() would write
std::string SerializeBoardFile( BOARD& aBoard );

#endif // PCB_LIVE_FILES_H
