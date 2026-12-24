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

#include <filesystem>
#include <fstream>

// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25220
//
// A loaded board holds its own copy of each footprint's embedded files.  That copy hid the file of an updated
// footprint in the 3D viewer and in the saved board.


namespace
{

const wxString MODEL = wxS( "model.step" );


std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>
embeddedFile( const wxString& aName, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE aType, const std::string& aContent )
{
    auto file = std::make_shared<EMBEDDED_FILES::EMBEDDED_FILE>();

    file->name = aName;
    file->type = aType;
    file->decompressedData.assign( aContent.begin(), aContent.end() );
    BOOST_REQUIRE( EMBEDDED_FILES::CompressAndEncode( *file ) == EMBEDDED_FILES::RETURN_CODE::OK );
    file->is_valid = true;

    return file;
}


std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE> modelFile( const std::string& aContent )
{
    return embeddedFile( MODEL, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::MODEL, aContent );
}


struct EMBEDDED_UPDATE_FIXTURE
{
    // Two footprints with the same embedded model, as loaded from a file
    EMBEDDED_UPDATE_FIXTURE() :
            m_board( std::make_unique<BOARD>() ),
            m_tool( new KI_TEST::DUMMY_TOOL() ),
            m_dir( "kicad_qa_issue25220" )
    {
        for( const wxString& ref : { wxS( "U1" ), wxS( "U2" ) } )
        {
            FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
            FP_3DMODEL model;

            model.m_Filename = wxS( "kicad-embed://" ) + MODEL;
            fp->SetReference( ref );
            fp->Models().push_back( model );
            fp->AddFile( modelFile( "cube" ) );
            m_board->Add( fp );
        }

        m_board = saveAndReload();
        BOOST_REQUIRE( m_board->GetEmbeddedFile( MODEL ) );

        m_mgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_mgr.RegisterTool( m_tool );
    }

    std::unique_ptr<BOARD> saveAndReload()
    {
        std::filesystem::path path = m_dir.Path() / "board.kicad_pcb";
        KI_TEST::DumpBoardToFile( *m_board, path );
        return KI_TEST::ReadBoardFromFile( path );
    }

    static FOOTPRINT* footprint( const BOARD& aBoard, const wxString& aRef )
    {
        for( FOOTPRINT* fp : aBoard.Footprints() )
        {
            if( fp->GetReference() == aRef )
                return fp;
        }

        BOOST_FAIL( "no footprint " << aRef );
        return nullptr;
    }

    // Content of the model the 3D viewer shows
    static std::string shown( const BOARD& aBoard, const wxString& aRef )
    {
        FILENAME_RESOLVER resolver;
        FOOTPRINT*        fp = footprint( aBoard, aRef );
        wxString          path = resolver.ResolvePath( fp->Models().front().m_Filename, wxEmptyString,
                                                       { fp->GetEmbeddedFiles(), aBoard.GetEmbeddedFiles() } );

        if( path.IsEmpty() )
            return std::string();

        std::ifstream in( path.ToStdString() );
        return std::string( std::istreambuf_iterator<char>( in ), {} );
    }

    /// Replace the model of @a aRef, or remove it when @a aFile is null.  @return whether a change was reported.
    bool update( const wxString& aRef, const std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>& aFile )
    {
        FOOTPRINT*   existing = footprint( *m_board, aRef );
        FOOTPRINT*   updated = static_cast<FOOTPRINT*>( existing->Clone() );
        BOARD_COMMIT commit( m_tool );
        bool         changed = false;

        updated->GetEmbeddedFiles()->RemoveFile( MODEL );

        if( aFile )
            updated->GetEmbeddedFiles()->AddFile( aFile );

        m_board->ExchangeFootprint( existing, updated, commit, FLIP_DIRECTION::TOP_BOTTOM, true, true, true, true,
                                    true, true, true, true, true, false, &changed );
        commit.Push( wxT( "Update Footprint" ) );
        return changed;
    }

    // Embed a file in U1, link it from a model or the datasheet field, and reload the board
    void embedInU1( const std::shared_ptr<EMBEDDED_FILES::EMBEDDED_FILE>& aFile, bool aIsModel )
    {
        FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );

        fp->GetEmbeddedFiles()->AddFile( aFile );

        if( aIsModel )
            fp->Models().front().m_Filename = aFile->GetLink();
        else
            fp->GetField( FIELD_T::DATASHEET )->SetText( aFile->GetLink() );

        m_board = saveAndReload();
        m_mgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        BOOST_REQUIRE( m_board->GetEmbeddedFile( aFile->name ) );
    }

    /// Update U1 to a library footprint that has none of its embedded files and an empty datasheet field.
    FOOTPRINT* updateToPlainFootprint( BOARD_COMMIT& aCommit, bool aResetTexts, bool aResetModels )
    {
        FOOTPRINT* existing = footprint( *m_board, wxS( "U1" ) );
        FOOTPRINT* updated = static_cast<FOOTPRINT*>( existing->Clone() );

        updated->GetEmbeddedFiles()->ClearEmbeddedFiles();
        updated->GetField( FIELD_T::DATASHEET )->SetText( wxEmptyString );

        m_board->ExchangeFootprint( existing, updated, aCommit, FLIP_DIRECTION::TOP_BOTTOM, true, aResetTexts, true,
                                    true, true, aResetTexts, true, true, aResetModels );
        return updated;
    }

    std::unique_ptr<BOARD>   m_board;
    TOOL_MANAGER             m_mgr;
    KI_TEST::DUMMY_TOOL*     m_tool;
    KI_TEST::SCOPED_TEMP_DIR m_dir;
};

} // namespace


BOOST_FIXTURE_TEST_SUITE( Issue25220, EMBEDDED_UPDATE_FIXTURE )


BOOST_AUTO_TEST_CASE( UnchangedFileReportsNoUpdate )
{
    BOOST_CHECK( !update( wxS( "U1" ), modelFile( "cube" ) ) );
    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "cube" );
}


BOOST_AUTO_TEST_CASE( ReplacedFileIsShownAndSaved )
{
    // Whichever footprint is written first
    for( const wxString& ref : { wxS( "U1" ), wxS( "U2" ) } )
    {
        BOOST_TEST_CONTEXT( ref )
        {
            const std::string content = "cylinder of " + ref.ToStdString();

            BOOST_CHECK( update( ref, modelFile( content ) ) );
            BOOST_CHECK_EQUAL( shown( *m_board, ref ), content );
            BOOST_CHECK_EQUAL( shown( *saveAndReload(), ref ), content );
        }
    }
}


// Footprints placed since the board was loaded have their files on their own
BOOST_AUTO_TEST_CASE( ReplacedFileWithoutBoardCopy )
{
    // Whichever footprint is written first
    for( const wxString& ref : { wxS( "U1" ), wxS( "U2" ) } )
    {
        BOOST_TEST_CONTEXT( ref )
        {
            const std::string content = "cylinder of " + ref.ToStdString();

            m_board->GetEmbeddedFiles()->RemoveFile( MODEL );

            BOOST_CHECK( update( ref, modelFile( content ) ) );
            BOOST_CHECK_EQUAL( shown( *m_board, ref ), content );
            BOOST_CHECK_EQUAL( shown( *saveAndReload(), ref ), content );
        }
    }
}


BOOST_AUTO_TEST_CASE( RemovedThenAddedFile )
{
    for( const wxString& ref : { wxS( "U1" ), wxS( "U2" ) } )
    {
        BOOST_TEST_CONTEXT( ref )
        {
            const std::string content = "cylinder of " + ref.ToStdString();

            update( ref, nullptr );
            BOOST_CHECK( update( ref, modelFile( content ) ) );
            BOOST_CHECK_EQUAL( shown( *m_board, ref ), content );
            BOOST_CHECK_EQUAL( shown( *saveAndReload(), ref ), content );
        }
    }
}


BOOST_AUTO_TEST_CASE( FileNewToTheFootprint )
{
    footprint( *m_board, wxS( "U1" ) )->GetEmbeddedFiles()->RemoveFile( MODEL );

    BOOST_CHECK( update( wxS( "U1" ), modelFile( "cylinder" ) ) );
    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "cylinder" );
    BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U1" ) ), "cylinder" );
}


// Footprints keep their old copies when another one replaces the file, so undo cannot go by those
BOOST_AUTO_TEST_CASE( UndoAndRedoRestoreTheBoardCopy )
{
    update( wxS( "U1" ), modelFile( "cylinder" ) );

    FOOTPRINT*                       fp = footprint( *m_board, wxS( "U2" ) );
    const std::unique_ptr<FOOTPRINT> before( static_cast<FOOTPRINT*>( fp->Clone() ) );

    fp->GetEmbeddedFiles()->RemoveFile( MODEL );
    fp->GetEmbeddedFiles()->AddFile( modelFile( "ball" ) );

    auto undoItem = UpdateBoardEmbeddedFiles( m_board.get(), { { before.get(), fp } } );
    BOOST_REQUIRE( undoItem );
    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "ball" );

    undoItem->Toggle( m_board.get() );
    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "cylinder" );

    undoItem->Toggle( m_board.get() );
    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "ball" );
}


// Other footprints and the schematic's fields may rely on the board's copy, so only the user removes it
BOOST_AUTO_TEST_CASE( BoardCopyIsNeverRemoved )
{
    BOARD_COMMIT commit( m_tool );

    for( FOOTPRINT* fp : m_board->Footprints() )
    {
        commit.Modify( fp );
        fp->GetEmbeddedFiles()->RemoveFile( MODEL );
        fp->Models().clear();
    }

    commit.Push( wxT( "Update Footprints" ) );
    BOOST_CHECK( m_board->GetEmbeddedFile( MODEL ) );
}


// Footprint Properties removes the file with the model row, also when another row has the same one
BOOST_AUTO_TEST_CASE( FileOfRemainingModelStays )
{
    for( bool boardCopy : { true, false } )
    {
        BOOST_TEST_CONTEXT( "board copy " << boardCopy )
        {
            FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );
            FOOTPRINT* other = footprint( *m_board, wxS( "U2" ) );

            // Otherwise saving takes the file from this one
            other->GetEmbeddedFiles()->RemoveFile( MODEL );

            if( !boardCopy )
                m_board->GetEmbeddedFiles()->RemoveFile( MODEL );

            if( !fp->GetEmbeddedFile( MODEL ) )
                fp->GetEmbeddedFiles()->AddFile( modelFile( "cube" ) );

            fp->Models().push_back( fp->Models().front() );

            BOARD_COMMIT commit( m_tool );
            commit.Modify( fp );
            fp->Models().erase( fp->Models().begin() );
            fp->GetEmbeddedFiles()->RemoveFile( MODEL );
            commit.Push( wxT( "Edit Footprint Properties" ) );

            BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "cube" );
            BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U1" ) ), "cube" );
        }
    }
}


// The old file of one footprint must not hide the version another one has
BOOST_AUTO_TEST_CASE( LostFileDoesNotReplaceAnother )
{
    FOOTPRINT* other = footprint( *m_board, wxS( "U2" ) );

    m_board->GetEmbeddedFiles()->RemoveFile( MODEL );
    other->GetEmbeddedFiles()->RemoveFile( MODEL );
    other->GetEmbeddedFiles()->AddFile( modelFile( "ball" ) );

    BOOST_CHECK( update( wxS( "U1" ), nullptr ) );
    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U2" ) ), "ball" );
    BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U2" ) ), "ball" );
}


// Nor the version of a footprint that is added in the same commit
BOOST_AUTO_TEST_CASE( LostFileDoesNotReplaceAdded )
{
    FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );
    FOOTPRINT* added = static_cast<FOOTPRINT*>( fp->Duplicate( false ) );

    m_board->GetEmbeddedFiles()->RemoveFile( MODEL );
    footprint( *m_board, wxS( "U2" ) )->GetEmbeddedFiles()->RemoveFile( MODEL );
    added->SetReference( wxS( "U3" ) );
    added->GetEmbeddedFiles()->RemoveFile( MODEL );
    added->GetEmbeddedFiles()->AddFile( modelFile( "ball" ) );

    BOARD_COMMIT commit( m_tool );
    commit.Modify( fp );
    fp->GetEmbeddedFiles()->RemoveFile( MODEL );
    commit.Add( added );
    commit.Push( wxT( "Update Footprints" ) );

    BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U3" ) ), "ball" );
    BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U3" ) ), "ball" );
}


// Versions that go away in the same commit are not in the way, though their footprints are still on the board
BOOST_AUTO_TEST_CASE( LostFileIsKeptWhenOthersGoAway )
{
    for( bool exchange : { true, false } )
    {
        BOOST_TEST_CONTEXT( ( exchange ? "exchanged" : "deleted" ) )
        {
            FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );
            FOOTPRINT* other = footprint( *m_board, wxS( "U2" ) );

            m_board->GetEmbeddedFiles()->RemoveFile( MODEL );

            for( FOOTPRINT* each : { fp, other } )
                each->GetEmbeddedFiles()->RemoveFile( MODEL );

            fp->GetEmbeddedFiles()->AddFile( modelFile( "cube" ) );
            other->GetEmbeddedFiles()->AddFile( modelFile( "ball" ) );

            BOARD_COMMIT commit( m_tool );
            commit.Modify( fp );
            fp->GetEmbeddedFiles()->RemoveFile( MODEL );

            if( exchange )
            {
                FOOTPRINT* updated = static_cast<FOOTPRINT*>( other->Clone() );

                updated->GetEmbeddedFiles()->RemoveFile( MODEL );
                updated->Models().clear();
                m_board->ExchangeFootprint( other, updated, commit, FLIP_DIRECTION::TOP_BOTTOM, true, true, true, true,
                                            true, true, true, true, true );
            }
            else
            {
                commit.Remove( other );
            }

            commit.Push( wxT( "Update Footprints" ) );

            BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "cube" );
            BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U1" ) ), "cube" );
        }
    }
}


// Board Setup can embed a file that footprints link without a copy of their own
BOOST_AUTO_TEST_CASE( RemovedFileStaysWhileLinked )
{
    footprint( *m_board, wxS( "U2" ) )->GetEmbeddedFiles()->RemoveFile( MODEL );

    update( wxS( "U1" ), nullptr );
    BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U2" ) ), "cube" );
}


// The defaults of Update Footprints from Library keep field texts, so the files they link must stay
BOOST_AUTO_TEST_CASE( FileOfKeptFieldStays )
{
    const wxString name = wxS( "ds.pdf" );
    embedInU1( embeddedFile( name, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::DATASHEET, "datasheet" ), false );

    // Also when only the footprint has the file, as one placed since the board was loaded
    for( bool boardCopy : { true, false } )
    {
        BOOST_TEST_CONTEXT( "board copy " << boardCopy )
        {
            if( !boardCopy )
                m_board->GetEmbeddedFiles()->RemoveFile( name );

            BOARD_COMMIT commit( m_tool );
            updateToPlainFootprint( commit, false, true );
            commit.Push( wxT( "Update Footprint" ) );

            FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );
            BOOST_CHECK( fp->GetField( FIELD_T::DATASHEET )->GetText().EndsWith( name ) );
            BOOST_CHECK( fp->GetEmbeddedFile( name ) );
            BOOST_CHECK( saveAndReload()->GetEmbeddedFile( name ) );
        }
    }
}


BOOST_AUTO_TEST_CASE( FileOfVariantFieldStays )
{
    const wxString name = wxS( "ds.pdf" );
    embedInU1( embeddedFile( name, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::DATASHEET, "datasheet" ), false );

    FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );
    fp->GetField( FIELD_T::DATASHEET )->SetText( wxEmptyString );
    fp->AddVariant( wxS( "alt" ) )->SetFieldValue( wxS( "Datasheet" ), wxS( "kicad-embed://ds.pdf" ) );

    BOARD_COMMIT commit( m_tool );
    updateToPlainFootprint( commit, true, true );
    commit.Push( wxT( "Update Footprint" ) );
    BOOST_CHECK( footprint( *m_board, wxS( "U1" ) )->GetEmbeddedFile( name ) );
    BOOST_CHECK( saveAndReload()->GetEmbeddedFile( name ) );
}


BOOST_AUTO_TEST_CASE( FileOfResetFieldIsDropped )
{
    const wxString name = wxS( "ds.pdf" );
    embedInU1( embeddedFile( name, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::DATASHEET, "datasheet" ), false );

    // Nothing links to it any more, so the board does not take it over
    m_board->GetEmbeddedFiles()->RemoveFile( name );

    BOARD_COMMIT commit( m_tool );
    updateToPlainFootprint( commit, true, true );
    commit.Push( wxT( "Update Footprint" ) );
    BOOST_CHECK( !saveAndReload()->GetEmbeddedFile( name ) );
}


// Update PCB from Schematic resets the fields to the library's, then sets them from the symbol in the same commit
BOOST_AUTO_TEST_CASE( FileOfFieldSetAfterExchangeStays )
{
    const wxString name = wxS( "ds.pdf" );
    embedInU1( embeddedFile( name, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::DATASHEET, "datasheet" ), false );

    const wxString link = footprint( *m_board, wxS( "U1" ) )->GetField( FIELD_T::DATASHEET )->GetText();

    // Also when only the footprint has the file, as one placed since the board was loaded
    for( bool boardCopy : { true, false } )
    {
        BOOST_TEST_CONTEXT( "board copy " << boardCopy )
        {
            FOOTPRINT* fp = footprint( *m_board, wxS( "U1" ) );

            if( !boardCopy )
            {
                m_board->GetEmbeddedFiles()->RemoveFile( name );
                fp->GetEmbeddedFiles()->AddFile( embeddedFile(
                        name, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::DATASHEET, "datasheet" ) );
            }

            BOARD_COMMIT commit( m_tool );
            updateToPlainFootprint( commit, true, true )->GetField( FIELD_T::DATASHEET )->SetText( link );
            commit.Push( wxT( "Update Netlist" ) );
            BOOST_CHECK( m_board->GetEmbeddedFile( name ) );
            BOOST_CHECK( saveAndReload()->GetEmbeddedFile( name ) );
        }
    }
}


// Compressed STEP and IGES files are not embedded as type MODEL
BOOST_AUTO_TEST_CASE( FileOfKeptModelStays )
{
    for( const wxString& name : { wxS( "part.step.gz" ), wxS( "part.igs" ) } )
    {
        BOOST_TEST_CONTEXT( name )
        {
            embedInU1( embeddedFile( name, EMBEDDED_FILES::EMBEDDED_FILE::FILE_TYPE::OTHER, "part" ), true );

            BOARD_COMMIT keep( m_tool );
            updateToPlainFootprint( keep, true, false );
            keep.Push( wxT( "Update Footprint" ) );
            BOOST_CHECK_EQUAL( shown( *m_board, wxS( "U1" ) ), "part" );
            BOOST_CHECK_EQUAL( shown( *saveAndReload(), wxS( "U1" ) ), "part" );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
