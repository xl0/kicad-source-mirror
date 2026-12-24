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

#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_loader.h>
#include <pcb_live_files.h>
#include <project.h>
#include <settings/settings_manager.h>
#include <title_block.h>
#include <tracked_files.h>

#include <wx/filefn.h>
#include <wx/log.h>


BOOST_AUTO_TEST_SUITE( PcbLiveFiles )


// The serialized form is compared with what a save writes, so they have to be the same bytes, and
// a board saved without an edit must leave its file alone
BOOST_AUTO_TEST_CASE( UneditedBoardIsNotWritten )
{
    KI_TEST::SCOPED_TEMP_DIR dir( wxS( "kicad_qa_live_pcb" ) );
    SETTINGS_MANAGER         manager;

    for( const wxString& name : { wxS( "complex_hierarchy" ), wxS( "custom_pads" ), wxS( "groups_load_save" ),
                                  wxS( "intersectingzones" ), wxS( "component_classes" ) } )
    {
        BOOST_TEST_CONTEXT( name )
        {
            const wxString source = wxString( KI_TEST::GetPcbnewTestDataDir() ) + name;
            const wxString target = dir.PathStr() + wxFILE_SEP_PATH + name;
            wxString       path = target + wxS( ".kicad_pcb" );

            BOOST_REQUIRE( wxCopyFile( source + wxS( ".kicad_pcb" ), path ) );
            BOOST_REQUIRE( wxCopyFile( source + wxS( ".kicad_pro" ), target + wxS( ".kicad_pro" ) ) );
            BOOST_REQUIRE( manager.LoadProject( target + wxS( ".kicad_pro" ) ) );

            std::unique_ptr<BOARD> board =
                    BOARD_LOADER::Load( path, PCB_IO_MGR::KICAD_SEXP, &manager.Prj() );
            BOOST_REQUIRE( board );

            const std::string original = TRACKED_FILES::ReadFile( path ).value();
            const std::string serialized = SerializeBoardFile( *board );

            TRACKED_FILES::Instance().Track( path, original, serialized );

            BOOST_CHECK( BOARD_LOADER::SaveBoard( path, *board ) );
            BOOST_CHECK( TRACKED_FILES::ReadFile( path ) == original );

            // An edit is written, just as serialized
            board->GetTitleBlock().SetTitle( wxS( "Edited" ) );

            BOOST_CHECK( BOARD_LOADER::SaveBoard( path, *board ) );
            BOOST_CHECK( TRACKED_FILES::ReadFile( path ) == SerializeBoardFile( *board ) );
            BOOST_CHECK( TRACKED_FILES::ReadFile( path ) != original );

            // And an unseen change isn't overwritten
            BOOST_REQUIRE( wxCopyFile( source + wxS( ".kicad_pcb" ), path ) );
            board->GetTitleBlock().SetTitle( wxS( "Edited again" ) );

            {
                wxLogNull quiet;
                BOOST_CHECK( !BOARD_LOADER::SaveBoard( path, *board ) );
            }

            BOOST_CHECK( TRACKED_FILES::ReadFile( path ) == original );

            TRACKED_FILES::Instance().Untrack( path );
            board->ClearProject();
            board.reset();
            manager.UnloadProject( &manager.Prj(), false );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
