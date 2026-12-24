/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#ifndef EESCHEMA_HELPERS_H_
#define EESCHEMA_HELPERS_H_

#include <wx/string.h>
#include <erc/erc_settings.h>
#include <project/project_file.h>
#include <sch_io/sch_io_mgr.h>
#include <schematic_settings.h>

class SCHEMATIC;
class SCH_EDIT_FRAME;
class SETTINGS_MANAGER;
class PROJECT;
class REPORTER;
class PROGRESS_REPORTER;

/// A schematic bound to a project replaces its ERC and schematic settings, and one loaded from an old file adds its
/// bus aliases to the project, so an open editor's are put back
struct BORROWED_SETTINGS
{
    explicit BORROWED_SETTINGS( PROJECT_FILE& aFile ) :
            m_file( aFile ),
            m_erc( aFile.m_ErcSettings ),
            m_schematic( aFile.m_SchematicSettings ),
            m_busAliases( aFile.m_BusAliases )
    {
    }

    ~BORROWED_SETTINGS()
    {
        delete m_file.m_ErcSettings;
        delete m_file.m_SchematicSettings;
        m_file.m_ErcSettings = m_erc;
        m_file.m_SchematicSettings = m_schematic;
        m_file.m_BusAliases = m_busAliases;
    }

    PROJECT_FILE&                             m_file;
    ERC_SETTINGS*                             m_erc;
    SCHEMATIC_SETTINGS*                       m_schematic;
    std::map<wxString, std::vector<wxString>> m_busAliases;
};

/**
 * Helper functions to do things like load schematics behind the scenes for special functions
 *
 * Similar to the Pcbnew scripting helpers, this is just to have one spot
 * for these types of "hacky" solutions
 */
class EESCHEMA_HELPERS
{
public:
    static void              SetSchEditFrame( SCH_EDIT_FRAME* aSchEditFrame );
    // A root reporter requests strict root-input validation before loader recovery.
    // aSheetErrors: for callers that will save the schematic.  A sub-sheet that cannot be read then fails
    // the load, with the reason in it; otherwise it is left as far as it was read.
    static SCHEMATIC*        LoadSchematic( const wxString& aFileName, bool aSetActive,
                                            bool aForceDefaultProject,
                                            PROJECT* aProject = nullptr,
                                            bool aCalculateConnectivity = true,
                                            REPORTER* aRootReporter = nullptr,
                                            PROGRESS_REPORTER* aProgressReporter = nullptr,
                                            wxString* aSheetErrors = nullptr );
    static SCHEMATIC*        LoadSchematic( const wxString& aFileName,
                                            SCH_IO_MGR::SCH_FILE_T aFormat,
                                            bool aSetActive, bool aForceDefaultProject,
                                            PROJECT* aProject = nullptr,
                                            bool aCalculateConnectivity = true,
                                            REPORTER* aRootReporter = nullptr,
                                            PROGRESS_REPORTER* aProgressReporter = nullptr,
                                            wxString* aSheetErrors = nullptr );

private:
    static SCH_EDIT_FRAME*   s_SchEditFrame;
};

#endif
