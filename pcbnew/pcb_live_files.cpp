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

#include <pcb_live_files.h>

#include <wx/filename.h>
#include <wx/log.h>

#include <advanced_config.h>
#include <api/api_handler_pcb.h>
#include <board.h>
#include <board_tables/generated_table_refresh.h>
#include <ki_exception.h>
#include <kiface_base.h>
#include <kiway.h>
#include <kiway_player.h>
#include <local_history.h>
#include <pcb_draw_panel_gal.h>
#include <pcb_edit_frame.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <pcb_screen.h>
#include <project.h>
#include <project/project_file.h>
#include <reporter.h>
#include <richio.h>
#include <settings/settings_manager.h>
#include <tool/tool_manager.h>
#include <tools/pcb_selection_tool.h>
#include <trace_helpers.h>
#include <view/view.h>
#include <widgets/pcb_properties_panel.h>
#include <widgets/vertex_editor_pane.h>
#include <wildcards_and_files_ext.h>


std::string SerializeBoardFile( BOARD& aBoard )
{
    PCB_IO_KICAD_SEXPR io;
    STRING_FORMATTER   formatter;

    io.FormatBoardToFormatter( &formatter, &aBoard );

    std::string content = std::move( formatter.MutableString() );

    KICAD_FORMAT::Prettify( content, ADVANCED_CFG::GetCfg().m_CompactSave
                                             ? KICAD_FORMAT::FORMAT_MODE::COMPACT_TEXT_PROPERTIES
                                             : KICAD_FORMAT::FORMAT_MODE::NORMAL );
    return content;
}


static wxString boardPath( const BOARD& aBoard, const PROJECT& aProject )
{
    if( aBoard.GetFileName().IsEmpty() )
        return wxEmptyString;

    return wxFileName( aProject.AbsolutePath( aBoard.GetFileName() ) ).GetFullPath();
}


std::vector<wxString> PcbDocumentFiles( const BOARD& aBoard, const PROJECT& aProject )
{
    const wxString path = boardPath( aBoard, aProject );

    if( path.IsEmpty() )
        return {};

    if( aProject.IsNullProject() )
        return { path };

    return { path, aProject.GetProjectFullName() };
}


class PCB_LIVE_DOCUMENT : public LIVE_DOCUMENT
{
public:
    explicit PCB_LIVE_DOCUMENT( PCB_EDIT_FRAME& aFrame ) :
            m_frame( aFrame )
    {
    }

    std::vector<wxString> Files() const override
    {
        const BOARD* board = m_frame.GetBoard();
        wxString     path = board ? boardPath( *board, m_frame.Prj() ) : wxString();

        return path.IsEmpty() ? std::vector<wxString>() : std::vector<wxString>{ path };
    }

    std::vector<wxString> ModifiedFiles() const override
    {
        return m_frame.IsContentModified() ? Files() : std::vector<wxString>();
    }

    bool Busy() const override { return m_frame.interactiveOperationInProgress(); }

    wxString LoadBlocker() const override
    {
        const PCB_VERTEX_EDITOR_PANE* vertices = m_frame.m_vertexEditorPane;

        return m_frame.m_propertiesPanel->IsTyping() || ( vertices && vertices->IsTyping() )
                       ? _( "the text you are typing is entered" )
                       : wxString();
    }

    bool CommitOpen() const override { return m_frame.m_apiHandler && m_frame.m_apiHandler->HasOpenCommit(); }

    int FormatVersion() const override { return SEXPR_BOARD_FILE_VERSION; }

    int StableFormatVersion() const override { return SEXPR_BOARD_FILE_VERSION_STABLE; }

    void ReadOnlyChanged() override { m_frame.UpdateTitle(); }

    void ClearModified() override { m_frame.GetScreen()->SetContentModified( false ); }

    std::map<wxString, std::string> Serialize() override
    {
        return { { Files().front(), SerializeBoardFile( *m_frame.GetBoard() ) } };
    }

    wxString CheckLoadable( bool aProjectOnly ) override
    {
        const std::vector<wxString> files = Files();

        if( aProjectOnly || files.empty() )
            return wxEmptyString;

        const wxString path = files.front();

        // The reader of the legacy format has no way to tell a damaged file from a complete one
        if( wxFileName( path ).GetExt() == FILEEXT::KiCadPcbFileExtension )
        {
            PCB_IO_KICAD_SEXPR     io;
            std::unique_ptr<BOARD> board = io.LoadBoard( path );

            if( !board )
                THROW_IO_ERRORF( _( "'%s' holds no board." ), path );
        }

        return wxEmptyString;
    }

    bool Reload() override
    {
        KIGFX::VIEW*        view = m_frame.GetCanvas()->GetView();
        PCB_SELECTION_TOOL* selectionTool = m_frame.GetToolManager()->GetTool<PCB_SELECTION_TOOL>();
        const double        scale = view->GetScale();
        const VECTOR2D      center = view->GetCenter();
        const PCB_LAYER_ID  layer = m_frame.GetActiveLayer();
        std::vector<KIID>   selected;

        for( EDA_ITEM* item : selectionTool->GetSelection() )
            selected.push_back( item->m_Uuid );

        // What is shown and how is taken from the local settings again
        m_frame.saveProjectSettings();

        if( !m_frame.ReloadFromDisk( KICTL_UNATTENDED ) )
            return false;

        if( m_frame.GetBoard()->IsLayerEnabled( layer ) )
            m_frame.SetActiveLayer( layer );

        view->SetScale( scale );
        view->SetCenter( center );

        for( const KIID& id : selected )
        {
            if( BOARD_ITEM* item = m_frame.GetBoard()->ResolveItem( id, true ) )
                selectionTool->AddItemToSel( item );
        }

        m_frame.GetCanvas()->Refresh();
        return true;
    }

    bool Save() override
    {
        BOARD&         board = *m_frame.GetBoard();
        PROJECT&       project = m_frame.Prj();
        const wxString path = Files().front();

        m_frame.saveProjectSettings();
        m_frame.syncProjectFile();
        board.SynchronizeProperties();
        board.SynchronizeNetsAndNetClasses( false );
        RefreshGeneratedTables( board );

        try
        {
            PCB_IO_KICAD_SEXPR io;
            io.SaveBoard( path, board );
        }
        catch( const IO_ERROR& e )
        {
            wxLogTrace( traceAutoSave, wxS( "[live] cannot save '%s': %s" ), path, e.What() );
            return false;
        }

        if( wxFileName::FileExists( project.GetProjectFullName() ) )
            m_frame.GetSettingsManager()->SaveProject();

        if( !Kiface().IsSingle() )
        {
            WX_STRING_REPORTER ignored;
            m_frame.GetSettingsManager()->TriggerBackupIfNeeded( ignored );
        }

        m_frame.GetScreen()->SetContentModified( false );
        m_frame.UpdateTitle();

        // The recovery files are for what isn't saved
        if( m_frame.m_autoSaveTimer )
            m_frame.m_autoSaveTimer->Stop();

        m_frame.m_autoSavePending = false;
        m_frame.m_autoSaveRequired = false;

        if( !project.IsNullProject() )
            m_frame.Kiway().LocalHistory().RemoveAutosaveFiles( project.GetProjectPath(), { path } );

        return true;
    }

    void SyncProject() override { m_frame.syncProjectFile(); }

    bool UsesRules() const override { return true; }

    void RulesChanged() override { m_frame.recompileDesignRules(); }

    wxString HistoryType() const override { return wxS( "pcb" ); }

private:
    PCB_EDIT_FRAME& m_frame;
};


std::unique_ptr<LIVE_DOCUMENT> MakePcbLiveDocument( PCB_EDIT_FRAME& aFrame )
{
    return std::make_unique<PCB_LIVE_DOCUMENT>( aFrame );
}
