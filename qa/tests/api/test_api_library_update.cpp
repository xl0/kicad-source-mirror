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

// Updates of placed symbols and footprints from libraries that have changed since

#include "api_e2e_utils.h"

#include <boost/test/unit_test.hpp>

#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/file_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <wx/ffile.h>
#include <wx/filename.h>

#include <api/board/board_commands.pb.h>
#include <api/common/commands/editor_commands.pb.h>
#include <api/common/commands/library_commands.pb.h>
#include <api/schematic/schematic_commands.pb.h>
#include <api/schematic/schematic_editing.pb.h>
#include <api/schematic/schematic_types.pb.h>
#include <board.h>
#include <board_commit.h>
#include <footprint.h>
#include <netinfo.h>
#include <pad.h>
#include <tool/tool_manager.h>

using namespace kiapi::common::commands;
using namespace kiapi::common::types;
using kiapi::board::commands::PlaceFootprintFromLibrary;
using kiapi::board::commands::UpdateFootprintsFromLibrary;
using kiapi::board::commands::UpdateFootprintsFromLibraryResponse;
using kiapi::board::types::FootprintInstance;
using kiapi::schematic::commands::PlaceSymbolFromLibrary;
using kiapi::schematic::commands::UpdateSymbolsFromLibrary;
using kiapi::schematic::commands::UpdateSymbolsFromLibraryResponse;
using kiapi::schematic::types::SchematicSymbolInstance;


struct LIBRARY_UPDATE_FIXTURE : public API_SERVER_E2E_FIXTURE
{
    LIBRARY_UPDATE_FIXTURE() :
            m_dir( "kicad_api_library_update" )
    {
        const wxString source = wxString::FromUTF8( KI_TEST::GetTestDataRootDir() ) + wxS( "cli/basic_test/basic_test." );

        for( const wxString& extension : { wxS( "kicad_pro" ), wxS( "kicad_sch" ), wxS( "kicad_pcb" ) } )
            BOOST_REQUIRE( wxCopyFile( source + extension, Path( wxS( "basic_test." ) + extension ), true ) );

        wxFileName::Mkdir( Path( wxS( "Mine.pretty" ) ) );
        Write( wxS( "sym-lib-table" ), wxS( "(sym_lib_table (version 7) (lib (name \"Mine\") (type \"KiCad\") "
                                            "(uri \"${KIPRJMOD}/Mine.kicad_sym\") (options \"\") (descr \"\")))" ) );
        Write( wxS( "fp-lib-table" ), wxS( "(fp_lib_table (version 7) (lib (name \"Mine\") (type \"KiCad\") "
                                           "(uri \"${KIPRJMOD}/Mine.pretty\") (options \"\") (descr \"\")))" ) );
    }

    wxString Path( const wxString& aName ) const { return m_dir.PathStr() + wxFileName::GetPathSeparator() + aName; }

    /// Each time later than before, as the time stamps of libraries count seconds
    void Write( const wxString& aName, const wxString& aText )
    {
        wxFFile file( Path( aName ), wxS( "wb" ) );
        BOOST_REQUIRE( file.IsOpened() && file.Write( aText ) && file.Close() );

        m_time += wxTimeSpan::Seconds( 10 );
        wxFileName( Path( aName ) ).SetTimes( &m_time, &m_time, nullptr );
    }

    /// A symbol with one pin
    void WriteSymbol( const wxString& aDatasheet, const wxString& aPinX )
    {
        const wxString effects = wxS( "(effects (font (size 1.27 1.27)))" );

        Write( wxS( "Mine.kicad_sym" ),
               wxS( "(kicad_symbol_lib (version 20241209) (generator \"qa\") (symbol \"PART\" (exclude_from_sim no) (in_bom yes) "
                    "(on_board yes) (property \"Reference\" \"U\" (at 0 2.54 0) " ) + effects
               + wxS( ") (property \"Value\" \"PART\" (at 0 5.08 0) " ) + effects
               + wxS( ") (property \"Footprint\" \"\" (at 0 0 0) " ) + effects
               + wxS( ") (property \"Datasheet\" \"" ) + aDatasheet + wxS( "\" (at 0 0 0) " ) + effects
               + wxS( ") (symbol \"PART_1_1\" (pin input line (at " ) + aPinX + wxS( " 0 0) (length 2.54) (name \"IN\" " ) + effects
               + wxS( ") (number \"1\" " ) + effects + wxS( ")))))" ) );
    }

    /// A footprint with two pads
    void WriteFootprint( const wxString& aSize, const wxString& aSecondX )
    {
        const wxString size = wxS( " 0) (size " ) + aSize + wxS( " 1) (layers \"F.Cu\" \"F.Mask\"))" );

        Write( wxS( "Mine.pretty/PART.kicad_mod" ),
               wxS( "(footprint \"PART\" (version 20241229) (generator \"qa\") (layer \"F.Cu\") (attr smd) (pad \"1\" smd rect (at 0" )
               + size + wxS( " (pad \"2\" smd rect (at " ) + aSecondX + size + wxS( ")" ) );
    }

    template <typename RESPONSE, typename REQUEST>
    RESPONSE Send( const REQUEST& aRequest )
    {
        kiapi::common::ApiResponse reply;
        RESPONSE                   response;
        BOOST_REQUIRE_MESSAGE( Client().SendCommand( aRequest, &reply ), Client().LastError() );
        BOOST_REQUIRE_MESSAGE( reply.status().status() == kiapi::common::AS_OK, reply.status().error_message() );
        BOOST_REQUIRE( reply.message().UnpackTo( &response ) );
        return response;
    }

    DocumentSpecifier Open( DocumentType aType, const wxString& aName )
    {
        BOOST_REQUIRE_MESSAGE( Start(), LastError() );

        DocumentSpecifier document;
        BOOST_REQUIRE_MESSAGE( Client().OpenDocument( Path( aName ), aType, &document, true ), Client().LastError() );

        LoadAllLibraries load;
        load.add_type( aType == DOCTYPE_PCB ? LT_FOOTPRINT : LT_SYMBOL );
        Send<LibraryCommandStatus>( load );
        return document;
    }

    template <typename ITEM, typename PLACE>
    ITEM Place( const DocumentSpecifier& aDocument, int64_t aX )
    {
        PLACE place;
        ITEM  item;
        *place.mutable_header()->mutable_document() = aDocument;
        place.mutable_lib_id()->set_library_nickname( "Mine" );
        place.mutable_lib_id()->set_entry_name( "PART" );
        place.mutable_position()->set_x_nm( aX );
        place.mutable_position()->set_y_nm( 254000000 );
        BOOST_REQUIRE( Send<PlaceFromLibraryResponse>( place ).item().UnpackTo( &item ) );
        return item;
    }

    void Change( const DocumentSpecifier& aDocument, const google::protobuf::Message& aItem )
    {
        UpdateItems change;
        *change.mutable_header()->mutable_document() = aDocument;
        BOOST_REQUIRE( change.add_items()->PackFrom( aItem ) );

        const UpdateItemsResponse changed = Send<UpdateItemsResponse>( change );
        BOOST_REQUIRE_MESSAGE( changed.updated_items_size() == 1, changed.ShortDebugString() );
        BOOST_REQUIRE_MESSAGE( changed.updated_items( 0 ).status().code() == ISC_OK, changed.ShortDebugString() );
    }

    template <typename ITEM>
    ITEM Read( const DocumentSpecifier& aDocument, const ITEM& aItem )
    {
        GetItemsById get;
        ITEM         item;
        *get.mutable_header()->mutable_document() = aDocument;
        *get.add_items() = aItem.id();

        const GetItemsResponse found = Send<GetItemsResponse>( get );
        BOOST_REQUIRE_EQUAL( found.items_size(), 1 );
        BOOST_REQUIRE( found.items( 0 ).UnpackTo( &item ) );
        return item;
    }

    KI_TEST::SCOPED_TEMP_DIR m_dir;
    wxDateTime               m_time = wxDateTime::Now();
};


BOOST_AUTO_TEST_SUITE( ApiLibraryUpdate )


BOOST_FIXTURE_TEST_CASE( Symbols, LIBRARY_UPDATE_FIXTURE )
{
    WriteSymbol( wxS( "old.pdf" ), wxS( "-5.08" ) );

    const DocumentSpecifier document = Open( DOCTYPE_SCHEMATIC, wxS( "basic_test.kicad_sch" ) );
    SchematicSymbolInstance follows = Place<SchematicSymbolInstance, PlaceSymbolFromLibrary>( document, 127000000 );
    SchematicSymbolInstance edited = Place<SchematicSymbolInstance, PlaceSymbolFromLibrary>( document, 152400000 );

    edited.mutable_datasheet_field()->mutable_text()->set_text( "mine.pdf" );
    Change( document, edited );

    WriteSymbol( wxS( "new.pdf" ), wxS( "-7.62" ) );

    UpdateSymbolsFromLibrary update;
    *update.mutable_header()->mutable_document() = document;
    *update.add_symbols() = follows.id();
    *update.add_symbols() = edited.id();
    update.set_dry_run( true );

    const std::string                      before = Read( document, follows ).SerializeAsString();
    const UpdateSymbolsFromLibraryResponse told = Send<UpdateSymbolsFromLibraryResponse>( update );

    BOOST_CHECK_EQUAL( Read( document, follows ).SerializeAsString(), before );
    BOOST_REQUIRE_EQUAL( told.symbols_size(), 2 );

    for( const auto& result : told.symbols() )
    {
        const bool isEdited = result.symbol().value() == edited.id().value();

        BOOST_CHECK_EQUAL( result.status(), LUS_UPDATED );
        BOOST_REQUIRE_EQUAL( result.pins_size(), 1 );
        BOOST_CHECK_EQUAL( result.pins( 0 ).kind(), PCHK_MOVED );
        BOOST_CHECK_EQUAL( result.fields_size(), isEdited ? 0 : 1 );
        BOOST_REQUIRE_EQUAL( result.kept_fields_size(), isEdited ? 1 : 0 );

        if( isEdited )
        {
            BOOST_CHECK_EQUAL( result.kept_fields( 0 ).old_text(), "mine.pdf" );
            BOOST_CHECK_EQUAL( result.kept_fields( 0 ).new_text(), "new.pdf" );
        }
    }

    // The pins are on no net, so that nothing is in the way
    update.set_dry_run( false );
    BOOST_CHECK_EQUAL( Send<UpdateSymbolsFromLibraryResponse>( update ).status(), kiapi::schematic::commands::MS_OK );
    BOOST_CHECK_EQUAL( Read( document, follows ).datasheet_field().text().text(), "new.pdf" );
    BOOST_CHECK_EQUAL( Read( document, edited ).datasheet_field().text().text(), "mine.pdf" );
    BOOST_CHECK_EQUAL( Read( document, edited ).reference_field().text().text(), edited.reference_field().text().text() );

    const UpdateSymbolsFromLibraryResponse again = Send<UpdateSymbolsFromLibraryResponse>( update );

    for( const auto& result : again.symbols() )
        BOOST_CHECK_EQUAL( result.status(), LUS_UNCHANGED );

    update.mutable_options()->add_reset_fields( "Datasheet" );
    Send<UpdateSymbolsFromLibraryResponse>( update );
    BOOST_CHECK_EQUAL( Read( document, edited ).datasheet_field().text().text(), "new.pdf" );
}


BOOST_FIXTURE_TEST_CASE( Footprints, LIBRARY_UPDATE_FIXTURE )
{
    WriteFootprint( wxS( "1" ), wxS( "2" ) );

    const DocumentSpecifier document = Open( DOCTYPE_PCB, wxS( "basic_test.kicad_pcb" ) );
    FootprintInstance       free = Place<FootprintInstance, PlaceFootprintFromLibrary>( document, 127000000 );
    FootprintInstance       locked = Place<FootprintInstance, PlaceFootprintFromLibrary>( document, 152400000 );

    locked.set_locked( kiapi::common::types::LS_LOCKED );
    Change( document, locked );

    WriteFootprint( wxS( "1.5" ), wxS( "3" ) );

    UpdateFootprintsFromLibrary update;
    *update.mutable_header()->mutable_document() = document;
    *update.add_footprints() = free.id();
    *update.add_footprints() = locked.id();
    update.set_dry_run( true );
    update.mutable_options()->set_keep_anchor( true );

    const std::string                         before = Read( document, free ).SerializeAsString();
    const UpdateFootprintsFromLibraryResponse told = Send<UpdateFootprintsFromLibraryResponse>( update );

    BOOST_CHECK_EQUAL( told.footprints_size(), 2 );

    for( const auto& result : told.footprints() )
        BOOST_CHECK_EQUAL( result.status(), LUS_UPDATED );

    BOOST_CHECK_EQUAL( Read( document, free ).SerializeAsString(), before );

    // Not named, the locked one stays as it is
    update.clear_footprints();
    update.set_dry_run( false );

    const UpdateFootprintsFromLibraryResponse all = Send<UpdateFootprintsFromLibraryResponse>( update );
    int                                       updated = 0;

    for( const auto& result : all.footprints() )
    {
        if( result.footprint().value() == free.id().value() )
        {
            BOOST_CHECK_EQUAL( result.status(), LUS_UPDATED );
            BOOST_CHECK( !result.still_differs() );
            BOOST_CHECK_EQUAL( result.pads_size(), 1 );
            updated++;
        }
        else if( result.footprint().value() == locked.id().value() )
        {
            BOOST_CHECK_EQUAL( result.status(), LUS_LOCKED );
            updated++;
        }
    }

    BOOST_CHECK_EQUAL( updated, 2 );
    BOOST_CHECK_NE( Read( document, free ).SerializeAsString(), before );
    BOOST_CHECK_EQUAL( Read( document, free ).position().x_nm(), free.position().x_nm() );
}


/// What the exchange gives a footprint, before anything of it is on the board
BOOST_AUTO_TEST_CASE( PreparedExchange )
{
    BOARD         board;
    NETINFO_ITEM* net = new NETINFO_ITEM( &board, wxS( "SCL" ) );
    board.Add( net );

    auto addPad =
            []( FOOTPRINT& aFootprint, const wxString& aNumber, int aX )
            {
                PAD* pad = new PAD( &aFootprint );
                pad->SetNumber( aNumber );
                pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( 100000, 100000 ) );
                pad->SetPosition( VECTOR2I( aX, 0 ) );
                aFootprint.Add( pad );
                return pad;
            };

    FOOTPRINT* existing = new FOOTPRINT( &board );
    addPad( *existing, wxS( "1" ), 0 )->SetNetCode( net->GetNetCode() );
    addPad( *existing, wxS( "2" ), 1000000 );
    existing->SetAttributes( FP_THROUGH_HOLE | FP_DNP );
    board.Add( existing );

    FOOTPRINT fresh( nullptr );
    addPad( fresh, wxS( "1" ), 0 );
    addPad( fresh, wxS( "2" ), 1000000 );
    PAD* another = addPad( fresh, wxS( "1" ), 3000000 );
    PAD* unknown = addPad( fresh, wxS( "3" ), 4000000 );
    fresh.SetAttributes( FP_SMD );

    bool updated = false;

    board.PrepareFootprintExchange( existing, &fresh, FLIP_DIRECTION::TOP_BOTTOM, true, false, false, false, false, false, false,
                                    false, true, false, &updated );

    BOOST_CHECK( updated );
    BOOST_CHECK_EQUAL( fresh.m_Uuid.AsString(), existing->m_Uuid.AsString() );
    BOOST_CHECK_MESSAGE( another->GetNetCode() == net->GetNetCode(), "pads of one number are one pin" );
    BOOST_CHECK_MESSAGE( unknown->GetNetCode() == NETINFO_LIST::UNCONNECTED, "new pins have no net" );
    BOOST_CHECK_EQUAL( fresh.GetAttributes(), existing->GetAttributes() );
    BOOST_REQUIRE_EQUAL( board.Footprints().size(), 1 );
    BOOST_CHECK_EQUAL( board.Footprints().front(), existing );
    BOOST_CHECK_EQUAL( existing->Pads().size(), 2 );

    fresh.SetParent( nullptr );
}


BOOST_AUTO_TEST_SUITE_END()
