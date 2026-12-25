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

#include <sch_live_files.h>

#include <algorithm>

#include <nlohmann/json.hpp>
#include <wx/filename.h>
#include <wx/log.h>

#include <advanced_config.h>
#include <api/api_handler_sch.h>
#include <api/sch_api_save.h>
#include <borrowed_settings.h>
#include <ki_exception.h>
#include <kiface_base.h>
#include <kiplatform/io.h>
#include <kiway.h>
#include <kiway_player.h>
#include <local_history.h>
#include <project.h>
#include <project/project_file.h>
#include <reporter.h>
#include <richio.h>
#include <sch_draw_panel.h>
#include <sch_edit_frame.h>
#include <sch_file_versions.h>
#include <sch_io/kicad_sexpr/sch_io_kicad_sexpr.h>
#include <sch_screen.h>
#include <sch_sheet.h>
#include <sch_sheet_path.h>
#include <schematic.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <tools/sch_actions.h>
#include <tools/sch_selection_tool.h>
#include <trace_helpers.h>
#include <tracked_files.h>
#include <view/view.h>
#include <widgets/hierarchy_pane.h>
#include <widgets/sch_properties_panel.h>
#include <wildcards_and_files_ext.h>


/// The absolute path of a screen's file, empty for the virtual root's and an untitled one
static wxString sheetFile( const SCH_SCREEN* aScreen, const PROJECT& aProject )
{
    if( !aScreen || aScreen->GetFileName().IsEmpty() )
        return wxEmptyString;

    return wxFileName( aProject.AbsolutePath( aScreen->GetFileName() ) ).GetFullPath();
}


std::vector<wxString> SchSheetFiles( SCHEMATIC& aSchematic, const PROJECT& aProject )
{
    std::vector<wxString> files;

    if( !aSchematic.IsValid() )
        return files;

    const wxString root = sheetFile( aSchematic.RootScreen(), aProject );

    if( root.IsEmpty() )
        return files;

    files.push_back( root );

    SCH_SCREENS screens( aSchematic.Root() );

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        const wxString path = sheetFile( screens.GetScreen( i ), aProject );

        if( !path.IsEmpty() && std::find( files.begin(), files.end(), path ) == files.end() )
            files.push_back( path );
    }

    return files;
}


std::vector<wxString> SchDocumentFiles( SCHEMATIC& aSchematic, const PROJECT& aProject )
{
    std::vector<wxString> files = SchSheetFiles( aSchematic, aProject );

    if( !files.empty() && !aProject.IsNullProject() )
        files.push_back( aProject.GetProjectFullName() );

    return files;
}


TRACKED_FILES::REFUSED SchIncompleteFiles( SCHEMATIC& aSchematic, const PROJECT& aProject )
{
    TRACKED_FILES::REFUSED       incomplete;
    std::map<wxString, wxString> targets;

    if( !aSchematic.IsValid() )
        return incomplete;

    SCH_SCREENS screens( aSchematic.Root() );

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        if( const wxString& error = screens.GetScreen( i )->GetLoadError(); !error.IsEmpty() )
            incomplete[sheetFile( screens.GetScreen( i ), aProject )] = error;
    }

    for( const auto& [index, info] : aSchematic.MissingTopLevelSheets() )
    {
        incomplete[SCHEMATIC::TopLevelSheetFile( info, aProject.GetProjectPath(), false ).GetFullPath()] =
                _( "The file is missing." );
    }

    // Each is loaded on its own, so whichever is saved last would undo the edits to the other
    for( const wxString& path : SchSheetFiles( aSchematic, aProject ) )
    {
        auto [it, added] = targets.emplace( KIPLATFORM::IO::ResolveSymlinkTarget( path ), path );

        if( !added )
        {
            incomplete[path] = incomplete[it->second] =
                    wxString::Format( _( "'%s' and '%s' are the same file under two names." ), it->second, path );
        }
    }

    return incomplete;
}


/// Saving numbers each screen for its file, and what is shown needs the numbers in the hierarchy
static void restorePageNumbers( SCHEMATIC& aSchematic )
{
    for( const SCH_SHEET_PATH& sheet : aSchematic.Hierarchy() )
        sheet.LastScreen()->SetVirtualPageNumber( sheet.GetVirtualPageNumber() );
}


std::map<wxString, std::string> SerializeSheetFiles( SCHEMATIC& aSchematic, const PROJECT& aProject )
{
    std::map<wxString, std::string> contents;
    SCH_IO_KICAD_SEXPR              io;
    SCH_SCREENS                     screens( aSchematic.Root() );

    const KICAD_FORMAT::FORMAT_MODE mode = ADVANCED_CFG::GetCfg().m_CompactSave
                                                   ? KICAD_FORMAT::FORMAT_MODE::COMPACT_TEXT_PROPERTIES
                                                   : KICAD_FORMAT::FORMAT_MODE::NORMAL;

    screens.BuildClientSheetPathList();

    for( size_t i = 0; i < screens.GetCount(); i++ )
    {
        SCH_SCREEN*    screen = screens.GetScreen( i );
        const wxString path = sheetFile( screen, aProject );

        if( path.IsEmpty() )
            continue;

        screen->SetVirtualPageNumber( screen->GetClientSheetPaths().size() == 1 ? 1 : 0 );

        STRING_FORMATTER formatter;
        io.FormatSchematicToFormatter( &formatter, screens.GetSheet( i ), &aSchematic );

        std::string content = std::move( formatter.MutableString() );
        KICAD_FORMAT::Prettify( content, mode );
        contents[path] = std::move( content );
    }

    restorePageNumbers( aSchematic );
    return contents;
}


class SCH_LIVE_DOCUMENT : public LIVE_DOCUMENT
{
public:
    explicit SCH_LIVE_DOCUMENT( SCH_EDIT_FRAME& aFrame ) :
            m_frame( aFrame )
    {
    }

    std::vector<wxString> Files() const override { return SchSheetFiles( m_frame.Schematic(), m_frame.Prj() ); }

    std::vector<wxString> ModifiedFiles() const override
    {
        std::vector<wxString> files;

        if( !m_frame.Schematic().IsValid() )
            return files;

        SCH_SCREENS screens( m_frame.Schematic().Root() );

        for( size_t i = 0; i < screens.GetCount(); i++ )
        {
            const wxString path = sheetFile( screens.GetScreen( i ), m_frame.Prj() );

            if( !path.IsEmpty() && screens.GetScreen( i )->IsContentModified() )
                files.push_back( path );
        }

        return files;
    }

    TRACKED_FILES::REFUSED Incomplete() const override
    {
        return SchIncompleteFiles( m_frame.Schematic(), m_frame.Prj() );
    }

    bool Busy() const override { return m_frame.interactiveOperationInProgress(); }

    wxString LoadBlocker() const override
    {
        // It has to be closed before the schematic, and its results would be gone
        if( m_frame.Kiway().Player( FRAME_SIMULATOR, false ) )
            return _( "the simulator is closed" );

        if( m_frame.m_propertiesPanel->IsTyping() || m_frame.m_hierarchy->IsTyping() )
            return _( "the text you are typing is entered" );

        return wxEmptyString;
    }

    bool CommitOpen() const override { return m_frame.m_apiHandler && m_frame.m_apiHandler->HasOpenCommit(); }

    int FormatVersion() const override { return SEXPR_SCHEMATIC_FILE_VERSION; }

    int StableFormatVersion() const override { return SEXPR_SCHEMATIC_FILE_VERSION_STABLE; }

    void ReadOnlyChanged() override { m_frame.updateTitle(); }

    void ClearModified() override
    {
        SCH_SCREENS screens( m_frame.Schematic().Root() );

        for( SCH_SCREEN* screen = screens.GetFirst(); screen; screen = screens.GetNext() )
            screen->SetContentModified( false );
    }

    std::map<wxString, std::string> Serialize() override
    {
        return SerializeSheetFiles( m_frame.Schematic(), m_frame.Prj() );
    }

    wxString CheckLoadable( bool aProjectOnly ) override
    {
        const std::vector<wxString> files = Files();

        // The reader of the legacy format has no way to tell a damaged file from a complete one
        if( files.empty() || wxFileName( files.front() ).GetExt() != FILEEXT::KiCadSchematicFileExtension )
            return wxEmptyString;

        PROJECT&                          project = m_frame.Prj();
        std::vector<TOP_LEVEL_SHEET_INFO> topLevelSheets;
        std::vector<wxString>             topLevelFiles;

        // The project file may have changed too, so the list of sheets is the one on disk
        std::optional<std::string> content = TRACKED_FILES::ReadFile( project.GetProjectFullName() );
        TRACKED_FILES::CheckRead( project.GetProjectFullName(), content );

        // One without any content is a project with default settings
        if( content && content->find_first_not_of( " \t\r\n" ) != std::string::npos )
        {
            const nlohmann::json                  json = nlohmann::json::parse( *content, nullptr, true, true );
            const nlohmann::json::json_pointer    key( "/schematic/top_level_sheets" );

            if( json.contains( key ) )
                topLevelSheets = json.at( key ).get<std::vector<TOP_LEVEL_SHEET_INFO>>();
        }

        if( aProjectOnly && ( topLevelSheets.empty() || m_frame.Schematic().TopLevelSheetsMatch( topLevelSheets ) ) )
            return wxEmptyString;

        for( const TOP_LEVEL_SHEET_INFO& info : topLevelSheets )
        {
            topLevelFiles.push_back(
                    SCHEMATIC::TopLevelSheetFile( info, project.GetProjectPath(), false ).GetFullPath() );
        }

        if( topLevelFiles.empty() )
            topLevelFiles.push_back( files.front() );

        BORROWED_SETTINGS  settings( project.GetProjectFile() );
        SCHEMATIC          schematic( &project );
        SCH_IO_KICAD_SEXPR io;

        schematic.CreateDefaultScreens();

        // The schematic never adopts them
        std::vector<std::unique_ptr<SCH_SHEET>> loaded;
        wxString                                missing;

        for( const wxString& path : topLevelFiles )
        {
            loaded.emplace_back( io.LoadSchematicFile( path, &schematic ) );

            // What is wrong below the top level is only reported here
            if( missing.IsEmpty() && ( !loaded.back() || !io.GetError().IsEmpty() ) )
            {
                missing = wxString::Format( _( "'%s' cannot be loaded: %s" ), wxFileName( path ).GetFullName(),
                                            io.GetError() );
            }
        }

        return missing;
    }

    bool Reload() override
    {
        SCH_SELECTION_TOOL* selectionTool = m_frame.GetToolManager()->GetTool<SCH_SELECTION_TOOL>();
        const double        scale = m_frame.GetCanvas()->GetView()->GetScale();
        const VECTOR2D      center = m_frame.GetCanvas()->GetView()->GetCenter();
        const KIID_PATH     sheetId = m_frame.GetCurrentSheet().Path();
        std::vector<KIID>   selected;

        for( EDA_ITEM* item : selectionTool->GetSelection() )
            selected.push_back( item->m_Uuid );

        // The selection filter and the hierarchy pane are set from the local settings again
        m_frame.SaveProjectLocalSettings();

        if( !m_frame.ReloadFromDisk( KICTL_UNATTENDED ) )
            return false;

        std::optional<SCH_SHEET_PATH> sheet = m_frame.Schematic().Hierarchy().GetSheetPathByKIIDPath( sheetId );

        // The sheet may be gone
        if( !sheet )
            return true;

        if( *sheet != m_frame.GetCurrentSheet() )
            m_frame.GetToolManager()->RunAction<SCH_SHEET_PATH*>( SCH_ACTIONS::changeSheet, &*sheet );

        m_frame.GetCanvas()->GetView()->SetScale( scale );
        m_frame.GetCanvas()->GetView()->SetCenter( center );

        for( const KIID& id : selected )
        {
            if( SCH_ITEM* item = m_frame.GetCurrentSheet().ResolveItem( id ) )
                selectionTool->AddItemToSel( item );
        }

        m_frame.GetCanvas()->Refresh();
        return true;
    }

    bool Save() override
    {
        PROJECT&                    project = m_frame.Prj();
        const std::vector<wxString> files = Files();
        const bool                  saved = SCH_API_SAVE::SaveSchematic( m_frame.Schematic(), project );

        restorePageNumbers( m_frame.Schematic() );
        m_frame.updateTitle();

        if( !saved )
            return false;

        if( !Kiface().IsSingle() )
        {
            WX_STRING_REPORTER ignored;
            m_frame.GetSettingsManager()->TriggerBackupIfNeeded( ignored );
        }

        // The recovery files are for what isn't saved
        if( m_frame.m_autoSaveTimer )
            m_frame.m_autoSaveTimer->Stop();

        m_frame.m_autoSavePending = false;
        m_frame.m_autoSaveRequired = false;

        if( !project.IsNullProject() )
            m_frame.Kiway().LocalHistory().RemoveAutosaveFiles( project.GetProjectPath(), files );

        return true;
    }

    wxString SaveError() const override
    {
        const wxString file = SCH_SCREENS( m_frame.Schematic().Root() ).FindFileWrittenTwice();

        if( file.IsEmpty() )
            return wxEmptyString;

        return wxString::Format( _( "Your edits could not be saved: two sheets with different contents are both to be "
                                    "saved to '%s'." ),
                                 file );
    }

    void SyncProject() override
    {
        // The empty schematic a failed load leaves would replace the project's sheets and ERC exclusions
        if( wxFileName( m_frame.Schematic().GetFileName() ).IsAbsolute() )
            SCH_API_SAVE::SyncProjectFile( m_frame.Schematic(), m_frame.Prj() );
    }

    wxString HistoryType() const override { return wxS( "sch" ); }

private:
    SCH_EDIT_FRAME& m_frame;
};


std::unique_ptr<LIVE_DOCUMENT> MakeSchLiveDocument( SCH_EDIT_FRAME& aFrame )
{
    return std::make_unique<SCH_LIVE_DOCUMENT>( aFrame );
}
