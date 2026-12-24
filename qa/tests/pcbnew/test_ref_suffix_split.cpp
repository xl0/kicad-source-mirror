/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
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

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <board.h>
#include <footprint.h>
#include <mail_type.h>
#include <ref_suffix_split.h>


BOOST_AUTO_TEST_SUITE( RefSuffixSplit )


BOOST_AUTO_TEST_CASE( CopiesShareTheFirstPagesBase )
{
    const std::string id = "00000000-0000-0000-0000-0000000000";
    const std::string a = "/" + id + "b1/";
    const std::string b = "/" + id + "b2/";
    const std::string c = "/" + id + "b3/";

    BOARD board;

    auto add =
            [&]( const std::string& aSheet, const char* aSymbol, const wxString& aRef )
            {
                FOOTPRINT* footprint = new FOOTPRINT( &board );
                footprint->SetPath( KIID_PATH( wxString( aSheet + id + aSymbol ) ) );
                footprint->SetReference( aRef );
                board.Add( footprint, ADD_MODE::APPEND );
                return footprint->m_Uuid;
            };

    // Sheet C comes first in page order, so its unsuffixed copy numbers the shared base
    std::optional<SHEET_REF_SUFFIXES> suffixes = ParseRefSuffixes( std::string( MAIL_SCH_REF_SUFFIXES_TAG ) + "\n"
                                                                   + c + "\t\n" + b + "\t_M2\n" + a + "\t_M1\n/\t\n"
                                                                   + b + id + "a5\t_M1\n" );
    BOOST_REQUIRE( suffixes );

    KIID first = add( a, "a1", wxS( "R4_M1" ) );
    KIID second = add( b, "a1", wxS( "R4_M2" ) );
    KIID stale = add( a, "a3", wxS( "R6" ) );
    KIID bare = add( c, "a1", wxS( "R4" ) );
    KIID twin = add( "/", "a4", wxS( "R8" ) );
    add( c, "a4", wxS( "R8" ) );
    KIID package = add( b, "a5", wxS( "U9_M1" ) );

    std::map<KIID, FOOTPRINT_REF_SPLIT> splits = SplitRefSuffixes( board.Footprints(), &*suffixes, true );

    BOOST_CHECK( splits[first].Representative == bare && splits[second].Representative == bare );
    BOOST_CHECK( splits[stale].Unknown );
    BOOST_CHECK( splits[twin].Representative == twin );

    // A package on another sheet's suffix keeps that suffix
    BOOST_CHECK_EQUAL( splits[package].Base, wxS( "U9" ) );

    // Without a schematic, a suffix cannot be told from part of the reference
    BOOST_CHECK( SplitRefSuffixes( board.Footprints(), nullptr, true )[first].Unknown );
}


BOOST_AUTO_TEST_CASE( NumericSuffixNeedsTheSchematic )
{
    BOARD      board;
    FOOTPRINT* child = new FOOTPRINT( &board );
    child->SetPath( KIID_PATH( wxS( "/11111111-1111-1111-1111-111111111111/"
                                    "22222222-2222-2222-2222-222222222222" ) ) );
    child->SetReference( wxS( "R72" ) );
    board.Add( child, ADD_MODE::APPEND );

    BOOST_CHECK( SplitRefSuffixes( board.Footprints(), nullptr, true )[child->m_Uuid].Unknown );
    BOOST_CHECK( !SplitRefSuffixes( board.Footprints(), nullptr, false )[child->m_Uuid].Unknown );

    KIID_PATH sheet = child->GetPath();
    sheet.pop_back();
    SHEET_REF_SUFFIXES suffixes;
    suffixes[sheet.AsString() + wxS( "/" )].Suffix = wxS( "2" );

    FOOTPRINT_REF_SPLIT split = SplitRefSuffixes( board.Footprints(), &suffixes, true )[child->m_Uuid];
    BOOST_CHECK( !split.Unknown );
    BOOST_CHECK_EQUAL( split.Base, wxS( "R7" ) );
    BOOST_CHECK_EQUAL( split.Suffix, wxS( "2" ) );
}


// A symbol whose variants use different footprints has one board footprint for each, all with its reference
//
// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/23178
BOOST_AUTO_TEST_CASE( VariantFootprintsShareTheReference )
{
    const wxString symbol = wxS( "/11111111-1111-1111-1111-111111111111" );
    const wxString other = wxS( "/22222222-2222-2222-2222-222222222222" );

    BOARD board;

    auto add =
            [&]( const wxString& aPath, const wxString& aFootprint )
            {
                FOOTPRINT* footprint = new FOOTPRINT( &board );
                footprint->SetPath( KIID_PATH( aPath ) );
                footprint->SetFPID( LIB_ID( wxS( "Capacitor_SMD" ), aFootprint ) );
                footprint->SetReference( wxS( "C3" ) );
                board.Add( footprint, ADD_MODE::APPEND );
                return footprint->m_Uuid;
            };

    KIID base = add( symbol, wxS( "C_0603" ) );
    KIID variant = add( symbol, wxS( "C_0805" ) );
    KIID duplicate = add( symbol, wxS( "C_0805" ) );
    KIID stranger = add( other, wxS( "C_1206" ) );
    KIID unlinked = add( wxEmptyString, wxS( "C_0603" ) );
    KIID unlinked2 = add( wxEmptyString, wxS( "C_0805" ) );

    SHEET_REF_SUFFIXES rootOnly;
    rootOnly[wxS( "/" )] = SHEET_REF_SUFFIX();

    for( const SHEET_REF_SUFFIXES* suffixes : { (const SHEET_REF_SUFFIXES*) nullptr, &std::as_const( rootOnly ) } )
    {
        std::map<KIID, FOOTPRINT_REF_SPLIT> splits = SplitRefSuffixes( board.Footprints(), suffixes, false );

        BOOST_CHECK( splits[base].Shared && splits[variant].Shared );
        BOOST_CHECK( splits[base].Representative == base && splits[variant].Representative == base );

        // Copies of the same footprint, other symbols and unlinked footprints are still told apart
        for( const KIID& id : { duplicate, stranger, unlinked, unlinked2 } )
            BOOST_CHECK( !splits[id].Shared && splits[id].Representative == id );
    }
}


BOOST_AUTO_TEST_SUITE_END()
