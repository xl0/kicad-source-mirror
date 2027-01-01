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

#include <api/headless_sch_context.h>
#include <api/sch_api_save.h>
#include <eeschema_helpers.h>
#include <kiway.h>
#include <local_history.h>
#include <project.h>
#include <sch_file_versions.h>
#include <sch_live_files.h>
#include <schematic.h>
#include <tool/tool_manager.h>
#include <tracked_files.h>
#include <kiface_base.h>
#include <wx/debug.h>
#include <wx/filename.h>


HEADLESS_SCH_CONTEXT::HEADLESS_SCH_CONTEXT( SCHEMATIC** aSchematicSlot, PROJECT* aProject,
                                            KIWAY* aKiway ) :
        m_schematicSlot( aSchematicSlot ),
        m_project( aProject ),
        m_kiway( aKiway ),
        m_toolManager( std::make_unique<TOOL_MANAGER>() )
{
    wxCHECK( m_schematicSlot && *m_schematicSlot, /* void */ );
    wxCHECK( m_project, /* void */ );

    m_toolManager->SetEnvironment( *m_schematicSlot, nullptr, nullptr,
                                   Kiface().KifaceSettings(), nullptr );
    trackFiles();
}


HEADLESS_SCH_CONTEXT::~HEADLESS_SCH_CONTEXT()
{
    TRACKED_FILES::Instance().DropDocument( this );
    untrackFiles();
}


void HEADLESS_SCH_CONTEXT::trackFiles()
{
    const TRACKED_FILES::REFUSED incomplete = SchIncompleteFiles( **m_schematicSlot, *m_project );

    untrackFiles();
    m_trackedFiles = SchSheetFiles( **m_schematicSlot, *m_project );

    if( !m_trackedFiles.empty() )
        LIVE_FILES::TrackLoaded( SerializeSheetFiles( **m_schematicSlot, *m_project ), incomplete );

    noteReadOnly( m_refuseOlder && LIVE_FILES::OlderFormat( m_trackedFiles, SEXPR_SCHEMATIC_FILE_VERSION ) );
}


void HEADLESS_SCH_CONTEXT::noteReadOnly( bool aReadOnly )
{
    TRACKED_FILES::Instance().NoteDocument( this, m_trackedFiles, m_project->GetProjectFullName(), aReadOnly,
                                            SchIncompleteFiles( **m_schematicSlot, *m_project ) );
}


void HEADLESS_SCH_CONTEXT::RefuseOlderFormat()
{
    m_refuseOlder = true;
    noteReadOnly( LIVE_FILES::OlderFormat( m_trackedFiles, SEXPR_SCHEMATIC_FILE_VERSION ) );
}


bool HEADLESS_SCH_CONTEXT::Convert( wxString& aError )
{
    if( m_trackedFiles.empty() || !TRACKED_FILES::Instance().IsReadOnly( m_trackedFiles.front() ) )
        return true;

    if( aError = LIVE_FILES::RefuseWindowlessSave( *m_project, m_kiway ? &m_kiway->LocalHistory() : nullptr,
                                                         FILEEXT::KiCadSchematicFileExtension );
         !aError.IsEmpty() )
        return false;

    noteReadOnly( false );

    const wxString where = LIVE_FILES::ConvertFiles( *m_project, m_kiway ? &m_kiway->LocalHistory() : nullptr,
                                                     m_trackedFiles,
                                                     [&]()
                                                     {
                                                         return SaveSchematic( aError );
                                                     },
                                                     aError );

    // Read-only again if the files are still what they were
    RefuseOlderFormat();
    return !where.IsEmpty();
}


void HEADLESS_SCH_CONTEXT::untrackFiles()
{
    for( const wxString& path : m_trackedFiles )
        TRACKED_FILES::Instance().Untrack( path );

    m_trackedFiles.clear();
}


SCHEMATIC* HEADLESS_SCH_CONTEXT::GetSchematic() const
{
    return *m_schematicSlot;
}


PROJECT& HEADLESS_SCH_CONTEXT::Prj() const
{
    wxASSERT( m_project );
    return *m_project;
}


TOOL_MANAGER* HEADLESS_SCH_CONTEXT::GetToolManager() const
{
    return m_toolManager.get();
}


wxString HEADLESS_SCH_CONTEXT::GetCurrentFileName() const
{
    SCHEMATIC* schematic = *m_schematicSlot;

    if( !schematic )
        return wxEmptyString;

    return schematic->GetFileName();
}


bool HEADLESS_SCH_CONTEXT::SaveSchematic( wxString& aError )
{
    wxCHECK( *m_schematicSlot && m_project, false );

    if( aError = LIVE_FILES::RefuseWindowlessSave( *m_project, m_kiway ? &m_kiway->LocalHistory() : nullptr,
                                                         FILEEXT::KiCadSchematicFileExtension );
         !aError.IsEmpty() )
        return false;

    if( !SCH_API_SAVE::SaveSchematic( **m_schematicSlot, *m_project ) )
        return false;

    // There may be sheets that are new since the files were loaded
    for( const wxString& path : SchSheetFiles( **m_schematicSlot, *m_project ) )
    {
        if( !TRACKED_FILES::Instance().IsTracked( path ) )
        {
            TRACKED_FILES::Instance().Track( path, TRACKED_FILES::ReadFile( path ) );
            m_trackedFiles.push_back( path );
        }
    }

    if( m_kiway )
        m_kiway->LocalHistory().RemoveAutosaveFiles( m_project->GetProjectPath(), m_trackedFiles );

    if( const wxString reason = LIVE_FILES::ProjectSaveError( *m_project ); !reason.IsEmpty() )
    {
        aError = _( "The schematic was saved, but the changed project settings were not." ) + wxS( " " ) + reason;
        return false;
    }

    return true;
}


bool HEADLESS_SCH_CONTEXT::SaveSchematicAs( const wxString& aFileName, wxString& aError )
{
    wxCHECK( *m_schematicSlot && m_project, false );

    if( !SCH_API_SAVE::SaveSchematicAs( **m_schematicSlot, *m_project, aFileName, aError ) )
        return false;

    trackFiles();
    return true;
}


bool HEADLESS_SCH_CONTEXT::SaveSchematicCopy( const wxString& aFileName, bool aCreateProject, bool aOverwrite )
{
    wxCHECK( *m_schematicSlot && m_project, false );

    if( wxFileName( aFileName ).SameAs( ( *m_schematicSlot )->GetFileName() ) )
    {
        wxString ignored;
        return SaveSchematic( ignored );
    }

    return SCH_API_SAVE::SaveSchematicCopy( **m_schematicSlot, *m_project, aFileName, aCreateProject,
                                            aOverwrite );
}


bool HEADLESS_SCH_CONTEXT::RevertToSaved( wxString& aError )
{
    SCHEMATIC* schematic = *m_schematicSlot;
    wxCHECK( schematic && m_project, false );

    wxString fileName = schematic->GetFileName();

    if( fileName.IsEmpty() || !wxFileExists( fileName ) )
        return false;

    TRACKED_FILES::READS reads;
    wxString             sheetErrors;
    SCHEMATIC*           reloaded = EESCHEMA_HELPERS::LoadSchematic( fileName, false, false, m_project, true, nullptr,
                                                                     nullptr, &sheetErrors );

    if( !reloaded )
    {
        // The failed one took the project's schematic settings away with it, and this one stays open
        schematic->SetProject( m_project );
        aError = sheetErrors;
        return false;
    }

    delete schematic;
    *m_schematicSlot = reloaded;
    m_toolManager->SetEnvironment( reloaded, nullptr, nullptr, Kiface().KifaceSettings(), nullptr );
    trackFiles();

    return true;
}
