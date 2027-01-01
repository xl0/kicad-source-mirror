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

#include <api/sch_api_save.h>

#include <utility>

#include <base_screen.h>
#include <common.h>
#include <kiplatform/io.h>
#include <pgm_base.h>
#include <project.h>
#include <project/project_file.h>
#include <sch_io/sch_io.h>
#include <sch_io/sch_io_mgr.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <tracked_files.h>
#include <wildcards_and_files_ext.h>

#include <wx/filename.h>
#include <wx/log.h>


namespace SCH_API_SAVE
{

bool SaveSheetToFile( SCH_SHEET* aSheet, SCHEMATIC& aSchematic, const wxString& aPath )
{
    wxCHECK( aSheet, false );

    if( aPath.IsEmpty() )
        return false;

    wxFileName schematicFileName( aPath );
    schematicFileName.MakeAbsolute();

    if( !schematicFileName.DirExists() && !wxMkdir( schematicFileName.GetPath() ) )
        return false;

    // A write-protected sheet nobody edited doesn't stop the others from being saved
    if( schematicFileName.FileExists() && !schematicFileName.IsFileWritable() )
        return !aSheet->GetScreen()->IsContentModified();

    if( schematicFileName.FileExists() )
        KIPLATFORM::IO::MakeWriteable( schematicFileName.GetFullPath() );

    SCH_IO_MGR::SCH_FILE_T pluginType = SCH_IO_MGR::GuessPluginTypeFromSchPath( schematicFileName.GetFullPath() );

    if( pluginType == SCH_IO_MGR::SCH_FILE_UNKNOWN )
        pluginType = SCH_IO_MGR::SCH_KICAD;

    IO_RELEASER<SCH_IO> pi( SCH_IO_MGR::FindPlugin( pluginType ) );

    try
    {
        pi->SaveSchematicFile( schematicFileName.GetFullPath(), aSheet, &aSchematic );
        return true;
    }
    catch( const IO_ERROR& ioe )
    {
        wxLogTrace( wxS( "KI_TRACE_API" ), wxS( "SaveSheetToFile failed: %s" ), ioe.What() );
        return false;
    }
}


namespace
{

void syncProjectFile( SCHEMATIC& aSchematic, PROJECT& aProject, SCH_SCREEN* aRootScreen )
{
    aSchematic.RecordERCExclusions();

    aProject.GetProjectFile().m_SchematicSettings->m_SchDrawingSheetFileName = BASE_SCREEN::m_DrawingSheetFileName;

    aProject.GetProjectFile().m_IP2581Bom.schRevision = aRootScreen->GetTitleBlock().GetRevision();

    std::vector<TOP_LEVEL_SHEET_INFO> topLevelSheets = aSchematic.TopLevelSheetInfos();

    if( !topLevelSheets.empty() )
        aProject.GetProjectFile().GetTopLevelSheets() = std::move( topLevelSheets );

    std::vector<FILE_INFO_PAIR>& sheets = aProject.GetProjectFile().GetSheets();
    sheets.clear();

    if( !aSchematic.HasHierarchy() )
        aSchematic.RefreshHierarchy();

    for( SCH_SHEET_PATH& sheetPath : aSchematic.Hierarchy() )
    {
        SCH_SHEET* sheet = sheetPath.Last();

        wxCHECK2( sheet, continue );

        if( !sheet->IsVirtualRootSheet() )
            sheets.emplace_back( std::make_pair( sheet->m_Uuid, sheet->GetName() ) );
    }
}


bool saveScreens( SCHEMATIC& aSchematic )
{
    SCH_SCREEN* rootScreen = aSchematic.RootScreen();

    if( !rootScreen || rootScreen->GetFileName().IsEmpty() )
        return false;

    SCH_SCREENS screens( aSchematic.Root() );
    screens.BuildClientSheetPathList();

    if( !screens.FindFileWrittenTwice().IsEmpty() )
        return false;

    bool success = true;

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        SCH_SCREEN* screen = screens.GetScreen( i );

        wxCHECK2( screen, continue );

        wxFileName fileName = screen->GetFileName();

        if( screen->GetFileName().IsEmpty() || !fileName.IsOk() )
            continue;

        std::vector<SCH_SHEET_PATH>& sheets = screen->GetClientSheetPaths();

        if( sheets.size() == 1 )
            screen->SetVirtualPageNumber( 1 );
        else
            screen->SetVirtualPageNumber( 0 );

        if( SaveSheetToFile( screens.GetSheet( i ), aSchematic, fileName.GetFullPath() ) )
            screen->SetContentModified( false );
        else
            success = false;
    }

    return success;
}

} // namespace


void SyncProjectFile( SCHEMATIC& aSchematic, PROJECT& aProject )
{
    if( SCH_SCREEN* rootScreen = aSchematic.RootScreen() )
        syncProjectFile( aSchematic, aProject, rootScreen );
}


void UpdateProjectFile( SCHEMATIC& aSchematic, PROJECT& aProject )
{
    SCH_SCREEN* rootScreen = aSchematic.RootScreen();

    // The first top-level sheet need not be named after the project
    wxFileName projectFile( aProject.GetProjectFullName() );

    if( !rootScreen || !projectFile.HasName() || !projectFile.IsOk() )
        return;

    syncProjectFile( aSchematic, aProject, rootScreen );
    Pgm().GetSettingsManager().SaveProject( projectFile.GetFullPath(), &aProject );
}


bool SaveSchematic( SCHEMATIC& aSchematic, PROJECT& aProject )
{
    if( !saveScreens( aSchematic ) )
        return false;

    UpdateProjectFile( aSchematic, aProject );
    return true;
}


bool SaveSchematicCopy( SCHEMATIC& aSchematic, PROJECT& aProject, const wxString& aFileName, bool aCreateProject,
                        bool aOverwrite )
{
    wxFileName schematicFileName( aFileName );
    schematicFileName.MakeAbsolute();

    if( !schematicFileName.IsOk() || !schematicFileName.IsDirWritable() )
        return false;

    // Root() is the virtual root, whose screen only holds the top-level sheets
    SCH_SHEET*  rootSheet = aSchematic.GetTopLevelSheet();
    SCH_SCREEN* rootScreen = aSchematic.RootScreen();

    if( !rootSheet || !rootScreen )
        return false;

    if( schematicFileName.GetFullPath() == rootScreen->GetFileName() )
        return SaveSchematic( aSchematic, aProject );

    if( !SaveSheetToFile( rootSheet, aSchematic, schematicFileName.GetFullPath() ) )
        return false;

    if( aCreateProject )
    {
        wxFileName projectFile( schematicFileName );
        projectFile.SetExt( FILEEXT::ProjectFileExtension );

        if( aOverwrite || !projectFile.FileExists() )
        {
            if( !Pgm().GetSettingsManager().SaveProjectCopy( projectFile.GetFullPath() ) )
                return false;
        }
    }

    return true;
}


bool MoveProject( PROJECT& aProject, const wxString& aProjectFile, bool aWriteFiles )
{
    std::vector<TOP_LEVEL_SHEET_INFO>& sheets = aProject.GetProjectFile().GetTopLevelSheets();
    std::vector<TOP_LEVEL_SHEET_INFO>  old = std::exchange( sheets, {} );

    if( Pgm().GetSettingsManager().SaveProjectAs( aProjectFile, &aProject, aWriteFiles ) )
        return true;

    sheets = std::move( old );
    return false;
}


bool SaveSchematicAs( SCHEMATIC& aSchematic, PROJECT& aProject, const wxString& aFileName, wxString& aError )
{
    wxFileName schematicFileName( EnsureFileExtension( aFileName, FILEEXT::KiCadSchematicFileExtension ) );
    schematicFileName.MakeAbsolute();

    if( !schematicFileName.IsOk() || schematicFileName.GetName().IsEmpty() )
        return false;

    if( ( !schematicFileName.DirExists() && !schematicFileName.Mkdir() ) || !schematicFileName.IsDirWritable() )
        return false;

    const wxString oldSheetFile = aSchematic.Root().GetFileName();
    const wxString oldScreenFile = aSchematic.RootScreen()->GetFileName();

    aSchematic.Root().SetFileName( schematicFileName.GetFullName() );
    aSchematic.RootScreen()->SetFileName( schematicFileName.GetFullPath() );

    wxFileName projectFile( schematicFileName );
    projectFile.SetExt( FILEEXT::ProjectFileExtension );

    // What can be known to fail does so before anything is written
    SCH_SCREENS screens( aSchematic.Root() );

    if( const wxString file = screens.FindFileWrittenTwice(); !file.IsEmpty() )
    {
        aError = wxString::Format( _( "Two sheets with different contents would both be saved to '%s'." ), file );
    }
    else
    {
        for( SCH_SCREEN* screen = screens.GetFirst(); screen && aError.IsEmpty(); screen = screens.GetNext() )
        {
            if( screen != aSchematic.RootScreen() && !TRACKED_FILES::Instance().MayReplace( screen->GetFileName() ) )
                aError = TRACKED_FILES::RefusalMessage( screen->GetFileName() );
        }
    }

    if( aError.IsEmpty() && !MoveProject( aProject, projectFile.GetFullPath(), true ) )
    {
        aError = wxString::Format( _( "The schematic was not saved, because its project file '%s' could not be "
                                      "written." ),
                                   projectFile.GetFullPath() );
    }

    if( !aError.IsEmpty() )
    {
        aSchematic.Root().SetFileName( oldSheetFile );
        aSchematic.RootScreen()->SetFileName( oldScreenFile );
        return false;
    }

    const bool saved = saveScreens( aSchematic );

    UpdateProjectFile( aSchematic, aProject );

    if( !saved )
    {
        aSchematic.RootScreen()->SetContentModified();
        aError = wxString::Format( _( "The project file '%s' was written, but not every sheet could be. What is open "
                                      "is '%s' now, with unsaved changes." ),
                                   projectFile.GetFullPath(), schematicFileName.GetFullPath() );
    }

    return saved;
}

} // namespace SCH_API_SAVE
