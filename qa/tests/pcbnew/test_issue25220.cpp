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
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <pcbnew_utils/board_file_utils.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/file_utils.h>

#include <board.h>
#include <board_commit.h>
#include <embedded_files_undo_item.h>
#include <filename_resolver.h>
#include <footprint.h>
#include <tool/tool_manager.h>

#include <fstream>

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25220
//
// The board's own copy of an embedded file hid the new one of an updated footprint, in the 3D viewer and when saved.


using FILE_TYPE = EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE;

struct EMBEDDED_UPDATE_FIXTURE
{
    // A board as loaded from a file, where U1 and U2 have the same embedded model
    EMBEDDED_UPDATE_FIXTURE() :
            m_board( std::make_unique<BOARD>() ),
            m_tool( new KI_TEST::DUMMY_TOOL() ),
            m_dir( "kicad_qa_issue25220" )
    {
        for( const wxString& ref : { wxS( "U1" ), wxS( "U2" ) } )
        {
            FOOTPRINT* fp = new FOOTPRINT( m_board.get() );

            fp->SetReference( ref );
            fp->Models().emplace_back();
            setModel( fp, wxS( "model.step" ), "cube" );
            m_board->Add( fp );
        }

        m_board = saveAndReload();
        BOOST_REQUIRE( m_board->GetEmbeddedFile( wxS( "model.step" ) ) );

        m_mgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_mgr.RegisterTool( m_tool );
    }

    static void setModel( FOOTPRINT* aFootprint, const wxString& aName, const std::string& aContent,
                          FILE_TYPE aType = FILE_TYPE::MODEL )
    {
        auto file = std::make_shared<EMBEDDED_FILES::EMBEDDED_FILE>();

        file->name = aName;
        file->type = aType;
        file->decompressedData.assign( aContent.begin(), aContent.end() );
        BOOST_REQUIRE( EMBEDDED_FILES::CompressAndEncode( *file ) == EMBEDDED_FILES::RETURN_CODE::OK );
        file->is_valid = true;

        aFootprint->GetEmbeddedFiles()->ClearEmbeddedFiles();
        aFootprint->GetEmbeddedFiles()->AddFile( file );
        aFootprint->Models().front().m_Filename = file->GetLink();
    }

    std::unique_ptr<BOARD> saveAndReload()
    {
        std::string path = ( m_dir.Path() / "board.kicad_pcb" ).string();
        KI_TEST::DumpBoardToFile( *m_board, path );
        return KI_TEST::ReadBoardFromFile( path );
    }

    // Content of the model the 3D viewer shows
    static std::string shown( const BOARD& aBoard, const wxString& aRef )
    {
        FILENAME_RESOLVER resolver;
        FOOTPRINT*        fp = aBoard.FindFootprintByReference( aRef );
        wxString          path = resolver.ResolvePath( fp->Models().front().m_Filename, wxEmptyString,
                                                       { fp->GetEmbeddedFiles(), aBoard.GetEmbeddedFiles() } );

        std::ifstream in( path.ToStdString() );
        return std::string( std::istreambuf_iterator<char>( in ), {} );
    }

    void checkShownAndSaved( const wxString& aRef, const std::string& aContent )
    {
        BOOST_CHECK_EQUAL( shown( *m_board, aRef ), aContent );
        BOOST_CHECK_EQUAL( shown( *saveAndReload(), aRef ), aContent );
    }

    // Exchange a footprint for aUpdated.  Return whether a change was reported.
    bool update( FOOTPRINT* aUpdated, bool aResetModels = true )
    {
        BOARD_COMMIT commit( m_tool );
        bool         changed = false;

        m_board->ExchangeFootprint( m_board->FindFootprintByReference( aUpdated->GetReference() ), aUpdated, commit,
                                    FLIP_DIRECTION::TOP_BOTTOM, true, true, true, true, true, true, true, true,
                                    aResetModels, false, &changed );
        commit.Push( wxT( "Update Footprint" ) );
        return changed;
    }

    FOOTPRINT* cloneOf( const wxString& aRef )
    {
        return static_cast<FOOTPRINT*>( m_board->FindFootprintByReference( aRef )->Clone() );
    }

    std::unique_ptr<BOARD>   m_board;
    TOOL_MANAGER             m_mgr;
    KI_TEST::DUMMY_TOOL*     m_tool;
    KI_TEST::SCOPED_TEMP_DIR m_dir;
};


BOOST_FIXTURE_TEST_SUITE( Issue25220, EMBEDDED_UPDATE_FIXTURE )


BOOST_AUTO_TEST_CASE( ReplacedFileIsShownAndSaved )
{
    BOOST_CHECK( !update( cloneOf( wxS( "U1" ) ) ) );

    // Footprints placed since the board was loaded have no board copy
    for( bool boardCopy : { true, false } )
    {
        // Without one, saving takes the file of the footprint that is written first
        for( const wxString& ref : { wxS( "U1" ), wxS( "U2" ) } )
        {
            BOOST_TEST_CONTEXT( ref << ", board copy " << boardCopy )
            {
                const std::string content = ( boardCopy ? "cylinder of " : "ball of " ) + ref.ToStdString();
                FOOTPRINT*        updated = cloneOf( ref );

                if( !boardCopy )
                    m_board->GetEmbeddedFiles()->RemoveFile( wxS( "model.step" ) );

                setModel( updated, wxS( "model.step" ), content );
                BOOST_CHECK( update( updated ) );
                checkShownAndSaved( ref, content );
            }
        }
    }
}


BOOST_AUTO_TEST_CASE( RemovedThenAddedFile )
{
    FOOTPRINT*   fp = m_board->FindFootprintByReference( wxS( "U1" ) );
    BOARD_COMMIT remove( m_tool );

    // The board's copy stays, since other footprints, models and fields can link to it
    remove.Modify( fp );
    fp->GetEmbeddedFiles()->ClearEmbeddedFiles();
    remove.Push( wxT( "Edit Footprint Properties" ) );
    checkShownAndSaved( wxS( "U1" ), "cube" );

    BOARD_COMMIT add( m_tool );
    add.Modify( fp );
    setModel( fp, wxS( "model.step" ), "cylinder" );
    add.Push( wxT( "Edit Footprint Properties" ) );
    checkShownAndSaved( wxS( "U1" ), "cylinder" );
}


// Compressed STEP and IGES files are not embedded as type MODEL
BOOST_AUTO_TEST_CASE( KeptModelKeepsItsFile )
{
    FOOTPRINT* updated = cloneOf( wxS( "U1" ) );
    setModel( updated, wxS( "part.step.gz" ), "cube", FILE_TYPE::OTHER );
    update( updated );

    updated = cloneOf( wxS( "U1" ) );
    setModel( updated, wxS( "part.step.gz" ), "cylinder", FILE_TYPE::OTHER );
    update( updated, false );
    checkShownAndSaved( wxS( "U1" ), "cube" );

    // The library's version of a file that no kept model links to is used
    updated = cloneOf( wxS( "U1" ) );
    setModel( updated, wxS( "part.step.gz" ), "cylinder", FILE_TYPE::OTHER );
    m_board->FindFootprintByReference( wxS( "U1" ) )->Models().front().m_Filename = wxS( "other.step" );
    update( updated, false );
    updated->Models().front().m_Filename = wxS( "kicad-embed://part.step.gz" );
    checkShownAndSaved( wxS( "U1" ), "cylinder" );
}


BOOST_AUTO_TEST_CASE( UndoAndRedo )
{
    FOOTPRINT source( m_board.get() );
    source.Models().emplace_back();
    setModel( &source, wxS( "model.step" ), "cylinder" );

    EMBEDDED_FILES_SWAP_ITEM undoItem( source.EmbeddedFileMap() );

    for( const std::string& content : { "cylinder", "cube", "cylinder" } )
    {
        undoItem.Toggle( m_board.get() );
        BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), content );
    }
}


BOOST_AUTO_TEST_SUITE_END()
