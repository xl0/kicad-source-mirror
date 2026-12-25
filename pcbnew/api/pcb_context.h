/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 * @author Jon Evans <jon@craftyjon.com>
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

#ifndef KICAD_PCB_CONTEXT_H
#define KICAD_PCB_CONTEXT_H

#include <memory>

#include <wx/string.h>

#include <api/board_context.h>

class BOARD_NETLIST_UPDATER;
class NETLIST;
class PCB_EDIT_FRAME;
class REPORTER;


/// PCB-editor-specific context; extends BOARD_CONTEXT with save/filename operations
class PCB_CONTEXT : public BOARD_CONTEXT
{
public:
    virtual wxString GetCurrentFileName() const = 0;

    /// @param aError is why saving the board or edited project settings failed, and which was saved.
    virtual bool SaveBoard( wxString& aError ) = 0;

    /**
     * Save the board to a new path and change the active board/project.  Headless-only.  If the
     * project file can't be written there, the open board stays the one it was.
     *
     * @param aError is the reason for a failure, if known, and what was written.
     */
    virtual bool SaveBoardAs( const wxString& aFileName, wxString& aError ) = 0;

    virtual bool SavePcbCopy( const wxString& aFileName, bool aCreateProject, bool aHeadless,
                              bool aOverwrite = false ) = 0;

    /**
     * Read a netlist file and preload component footprints.
     */
    virtual bool ReadNetlistFromFile( const wxString& aFilename, NETLIST& aNetlist, REPORTER& aReporter ) = 0;

    /**
     * Create a netlist updater bound to this context's board.
     */
    virtual std::unique_ptr<BOARD_NETLIST_UPDATER> MakeNetlistUpdater() = 0;

    virtual bool IsContentModified() const = 0;

    virtual void SetContentModified( bool aModified = true ) = 0;

    /// See BASE_SCREEN::GetTimesUnmodified()
    virtual unsigned GetTimesUnmodified() const = 0;

    /**
     * Post-import board sync (nets, classes, DRC, ratsnest).  If interactive, new footprints are
     * also spread, for the user to drag them.
     */
    virtual void OnNetlistChanged( BOARD_NETLIST_UPDATER& aUpdater, bool aInteractive = true ) = 0;

    // Reload the board from disk, discarding unsaved changes; returns false if there is no
    // saved file to revert to (then aError stays empty) or the reload failed
    virtual bool RevertToSaved( wxString& aError ) = 0;

    /// Convert the file of a read-only board to the current format, which makes it editable.
    virtual bool Convert( wxString& aError ) = 0;
};


std::shared_ptr<PCB_CONTEXT> CreatePcbFrameContext( PCB_EDIT_FRAME* aFrame );

#endif
