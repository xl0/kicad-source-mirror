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

#ifndef KICAD_SCH_CONTEXT_H
#define KICAD_SCH_CONTEXT_H

#include <memory>
#include <optional>

#include <sch_sheet_path.h>
#include <wx/string.h>

class KIWAY;
class PROJECT;
class SCHEMATIC;
class SCH_EDIT_FRAME;
class TOOL_MANAGER;


/// An interface for the frame surface that the SCH API handlers need; to enable headless mode
class SCH_CONTEXT
{
public:
    virtual ~SCH_CONTEXT() = default;

    virtual SCHEMATIC* GetSchematic() const = 0;

    virtual PROJECT& Prj() const = 0;

    virtual TOOL_MANAGER* GetToolManager() const = 0;

    virtual KIWAY* GetKiway() const = 0;

    virtual wxString GetCurrentFileName() const = 0;

    virtual bool CanAcceptApiCommands() const = 0;

    virtual std::optional<SCH_SHEET_PATH> GetCurrentSheet() const = 0;

    /// @param aError is why saving the sheets or edited project settings failed, and which were saved.
    virtual bool SaveSchematic( wxString& aError ) = 0;

    /**
     * Save the schematic to a new path and change the active schematic/project.  Headless-only.  If
     * the project file can't be written there, the open schematic stays the one it was.
     *
     * @param aError is the reason for a failure, if known, and what was written.
     */
    virtual bool SaveSchematicAs( const wxString& aFileName, wxString& aError ) = 0;

    virtual bool SaveSchematicCopy( const wxString& aFileName, bool aCreateProject, bool aOverwrite ) = 0;

    // Reload the document from disk, discarding unsaved changes; returns false if there is no
    // saved file to revert to (then aError stays empty) or the reload failed
    virtual bool RevertToSaved( wxString& aError ) = 0;

    /// Convert the files of a read-only schematic to the current format, which makes it editable.
    virtual bool Convert( wxString& aError ) = 0;
};


std::shared_ptr<SCH_CONTEXT> CreateSchFrameContext( SCH_EDIT_FRAME* aFrame );

#endif
