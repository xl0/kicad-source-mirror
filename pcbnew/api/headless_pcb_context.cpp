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

#include <api/headless_pcb_context.h>
#include <board.h>
#include <board_loader.h>
#include <board_tables/generated_table_refresh.h>
#include <common.h>
#include <component_classes/component_class_manager.h>
#include <drc/drc_engine.h>
#include <footprint.h>
#include <gestfich.h>
#include <kiway.h>
#include <local_history.h>
#include <netlist_reader/board_netlist_updater.h>
#include <netlist_reader/netlist_reader.h>
#include <netlist_reader/pcb_netlist_utils.h>
#include <pcb_io/kicad_sexpr/pcb_io_kicad_sexpr.h>
#include <pcb_live_files.h>
#include <pcbnew_settings.h>
#include <pgm_base.h>
#include <project.h>
#include <reporter.h>
#include <settings/settings_manager.h>
#include <spread_footprints.h>
#include <tool/tool_manager.h>
#include <tools/drc_tool.h>
#include <tracked_files.h>
#include <wx/debug.h>


HEADLESS_PCB_CONTEXT::HEADLESS_PCB_CONTEXT( std::unique_ptr<BOARD> aBoard, PROJECT* aProject,
                        APP_SETTINGS_BASE* aSettings,
                        KIWAY* aKiway ) :
        m_board( std::move( aBoard ) ),
        m_project( aProject ),
        m_kiway( aKiway ),
        m_toolManager( std::make_unique<TOOL_MANAGER>() )
{
    wxCHECK( m_board, /* void */ );
    wxCHECK( m_project, /* void */ );

    m_board->SetProject( m_project );
    m_toolManager->SetEnvironment( m_board.get(), nullptr, nullptr, aSettings, nullptr );
    trackFile();
}


void HEADLESS_PCB_CONTEXT::trackFile()
{
    if( !m_trackedFile.IsEmpty() )
        TRACKED_FILES::Instance().Untrack( m_trackedFile );

    std::vector<wxString> files = PcbDocumentFiles( *m_board, *m_project );

    m_trackedFile = files.empty() ? wxString() : files.front();

    if( !files.empty() )
        LIVE_FILES::TrackLoaded( { { m_trackedFile, SerializeBoardFile( *m_board ) } } );

    if( m_refuseOlder )
        RefuseOlderFormat();
}


void HEADLESS_PCB_CONTEXT::noteReadOnly( bool aReadOnly )
{
    TRACKED_FILES::Instance().NoteDocument( this, { m_trackedFile }, m_project->GetProjectFullName(), aReadOnly );
}


void HEADLESS_PCB_CONTEXT::RefuseOlderFormat()
{
    m_refuseOlder = true;
    noteReadOnly( LIVE_FILES::OlderFormat( { m_trackedFile }, SEXPR_BOARD_FILE_VERSION ) );
}


bool HEADLESS_PCB_CONTEXT::Convert( wxString& aError )
{
    if( !TRACKED_FILES::Instance().IsReadOnly( m_trackedFile ) )
        return true;

    if( aError = LIVE_FILES::RefuseWindowlessSave( *m_project, m_kiway ? &m_kiway->LocalHistory() : nullptr,
                                                         FILEEXT::KiCadPcbFileExtension );
         !aError.IsEmpty() )
        return false;

    noteReadOnly( false );

    const wxString where = LIVE_FILES::ConvertFiles( *m_project, m_kiway ? &m_kiway->LocalHistory() : nullptr,
                                                     { m_trackedFile },
                                                     [&]()
                                                     {
                                                         return SaveBoard( aError );
                                                     },
                                                     aError );

    // Read-only again if the file is still what it was
    RefuseOlderFormat();
    return !where.IsEmpty();
}


HEADLESS_PCB_CONTEXT::~HEADLESS_PCB_CONTEXT()
{
    TRACKED_FILES::Instance().DropDocument( this );

    if( !m_trackedFile.IsEmpty() )
        TRACKED_FILES::Instance().Untrack( m_trackedFile );

    // Sever the board↔project linkage before destruction. The PROJECT holds a raw pointer
    // (m_BoardSettings) to the board's design settings. If the board is destroyed while the
    // project still exists, that pointer becomes dangling.
    if( m_board )
        m_board->ClearProject();
}


BOARD* HEADLESS_PCB_CONTEXT::GetBoard() const
{
    return m_board.get();
}


PROJECT& HEADLESS_PCB_CONTEXT::Prj() const
{
    // Shouldn't be able to construct this without a project
    wxASSERT( m_project );
    return *m_project;
}


TOOL_MANAGER* HEADLESS_PCB_CONTEXT::GetToolManager() const
{
    return m_toolManager.get();
}


wxString HEADLESS_PCB_CONTEXT::GetCurrentFileName() const
{
    if( !m_board )
        return wxEmptyString;

    return m_board->GetFileName();
}


void HEADLESS_PCB_CONTEXT::SetContentModified( bool aModified )
{
    m_contentModified = aModified;
    m_timesUnmodified += !aModified;

    // The editor does this from OnModify
    if( aModified && m_board )
        RefreshGeneratedTables( *m_board );
}


bool HEADLESS_PCB_CONTEXT::SaveBoard( wxString& aError )
{
    if( !m_board )
        return false;

    if( aError = LIVE_FILES::RefuseWindowlessSave( *m_project, m_kiway ? &m_kiway->LocalHistory() : nullptr,
                                                         FILEEXT::KiCadPcbFileExtension );
         !aError.IsEmpty() )
        return false;

    wxString fileName = m_board->GetFileName();

    if( fileName.IsEmpty() || !BOARD_LOADER::SaveBoard( fileName, *m_board ) )
        return false;

    SetContentModified( false );

    if( m_kiway )
        m_kiway->LocalHistory().RemoveAutosaveFiles( m_project->GetProjectPath(), { fileName } );

    wxFileName pro = fileName;
    pro.SetExt( FILEEXT::ProjectFileExtension );
    pro.MakeAbsolute();

    Pgm().GetSettingsManager().SaveProjectAs( pro.GetFullPath(), m_board->GetProject(),
                                                 !m_project->IsReadOnly() );

    if( const wxString reason = LIVE_FILES::ProjectSaveError( *m_project ); !reason.IsEmpty() )
    {
        aError = _( "The board was saved, but the changed project settings were not." ) + wxS( " " ) + reason;
        return false;
    }

    return true;
}


bool HEADLESS_PCB_CONTEXT::SaveBoardAs( const wxString& aFileName, wxString& aError )
{
    if( !m_board || aFileName.IsEmpty() )
        return false;

    wxFileName boardPath( EnsureFileExtension( aFileName, FILEEXT::KiCadPcbFileExtension ) );
    boardPath.MakeAbsolute();

    if( boardPath.GetName().IsEmpty() )
        return false;

    if( ( !boardPath.DirExists() && !boardPath.Mkdir() ) || !boardPath.IsDirWritable() )
        return false;

    wxString outPath = boardPath.GetFullPath();

    wxFileName pro( boardPath );
    pro.SetExt( FILEEXT::ProjectFileExtension );

    // First, because nothing is to be written if somebody has that project open, or its file can't be written
    if( !Pgm().GetSettingsManager().SaveProjectAs( pro.GetFullPath(), m_project ) )
    {
        aError = wxString::Format( _( "The board was not saved, because its project file '%s' could not be written." ),
                                   pro.GetFullPath() );
        return false;
    }

    m_board->SetFileName( outPath );

    if( !BOARD_LOADER::SaveBoard( outPath, *m_board ) )
    {
        SetContentModified();
        aError = wxString::Format( _( "The project file '%s' was written, but the board could not be. What is open is "
                                      "'%s' now, with unsaved changes." ),
                                   pro.GetFullPath(), outPath );
        return false;
    }

    Pgm().GetSettingsManager().SaveProject( pro.GetFullPath(), m_project );
    SetContentModified( false );

    trackFile();

    return true;
}


bool HEADLESS_PCB_CONTEXT::SavePcbCopy( const wxString& aFileName, bool aCreateProject,
                                        bool aHeadless, bool aOverwrite )
{
    if( !m_board || aFileName.IsEmpty() )
        return false;

    wxFileName pro = aFileName;
    pro.SetExt( FILEEXT::ProjectFileExtension );
    pro.MakeAbsolute();

    wxFileName currentRules( m_board->GetDesignRulesPath() );
    wxFileName rulesFile = aFileName;
    rulesFile.SetExt( FILEEXT::DesignRulesFileExtension );
    rulesFile.MakeAbsolute();

    wxString outPath = aFileName;

    if( !BOARD_LOADER::SaveBoard( outPath, *m_board ) )
        return false;

    if( aCreateProject && ( aOverwrite || !pro.FileExists() ) )
    {
        if( !Pgm().GetSettingsManager().SaveProjectCopy( pro.GetFullPath(), m_board->GetProject() ) )
            return false;
    }

    if( aCreateProject && currentRules.FileExists() && ( aOverwrite || !rulesFile.FileExists() ) )
    {
        wxString msg;

        if( !KiCopyFile( currentRules.GetFullPath(), rulesFile.GetFullPath(), msg ) )
            return false;
    }

    return true;
}


bool HEADLESS_PCB_CONTEXT::ReadNetlistFromFile( const wxString& aFilename, NETLIST& aNetlist, REPORTER& aReporter )
{
    wxString msg;

    try
    {
        std::unique_ptr<NETLIST_READER> netlistReader(
                NETLIST_READER::GetNetlistReader( &aNetlist, aFilename, wxEmptyString ) );

        if( !netlistReader.get() )
        {
            msg.Printf( _( "Cannot open netlist file '%s'." ), aFilename );
            aReporter.Report( msg, RPT_SEVERITY_ERROR );
            return false;
        }

        netlistReader->LoadNetlist();
        LoadNetlistFootprints( GetBoard(), aNetlist, aReporter );
    }
    catch( const IO_ERROR& ioe )
    {
        msg.Printf( _( "Error loading netlist.\n%s" ), ioe.What().GetData() );
        aReporter.Report( msg, RPT_SEVERITY_ERROR );
        return false;
    }

    return true;
}


std::unique_ptr<BOARD_NETLIST_UPDATER> HEADLESS_PCB_CONTEXT::MakeNetlistUpdater()
{
    return std::make_unique<BOARD_NETLIST_UPDATER>( GetToolManager(), GetBoard() );
}


void HEADLESS_PCB_CONTEXT::OnNetlistChanged( BOARD_NETLIST_UPDATER& aUpdater, bool aInteractive )
{
    BOARD* board = GetBoard();

    // Re-sync nets and  netclasses
    board->SynchronizeNetsAndNetClasses( false );

    // Recompute component classes
    board->GetComponentClassManager().InvalidateComponentClasses();
    board->GetComponentClassManager().RebuildRequiredCaches();

    // Resync DRC rules to account for new aggregate netclass / component class rules
    if( DRC_TOOL* drcTool = m_toolManager->GetTool<DRC_TOOL>() )
    {
        if( drcTool->GetDRCEngine() )
        {
            try
            {
                drcTool->GetDRCEngine()->InitEngine( board->GetDesignRulesPath() );
            }
            catch( PARSE_ERROR& )
            {
            }
        }
    }

    std::vector<FOOTPRINT*> newFootprints = aUpdater.GetAddedFootprints();
    SpreadFootprints( &newFootprints, { 0, 0 }, true );

    board->CompileRatsnest();

    SetContentModified();
}


bool HEADLESS_PCB_CONTEXT::RevertToSaved( wxString& aError )
{
    wxCHECK( m_board && m_project, false );

    wxString fileName = m_board->GetFileName();

    if( fileName.IsEmpty() || !wxFileExists( fileName ) )
        return false;

    PCB_IO_MGR::PCB_FILE_T pluginType = PCB_IO_MGR::FindPluginTypeFromBoardPath( fileName, KICTL_KICAD_ONLY );

    if( pluginType == PCB_IO_MGR::FILE_TYPE_NONE )
        return false;

    TRACKED_FILES::READS   reads;
    std::unique_ptr<BOARD> reloaded;

    try
    {
        reloaded = BOARD_LOADER::Load( fileName, pluginType, m_project );
    }
    catch( ... )
    {
        return false;
    }

    if( !reloaded )
        return false;

    m_board.swap( reloaded );
    m_toolManager->SetEnvironment( m_board.get(), nullptr, nullptr, GetAppSettings<PCBNEW_SETTINGS>( "pcbnew" ),
                                   nullptr );

    // The generators' router holds the items of the old board
    m_toolManager->ResetTools( TOOL_BASE::MODEL_RELOAD );

    reloaded.reset();
    m_board->SetProject( m_project );
    SetContentModified( false );
    trackFile();

    return true;
}
