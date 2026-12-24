/*
 * This program source code file is part of KiCad, a free EDA CAD application.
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

#include <api/ide_text.h>


static void check( const wxString& aText, const wxString& aExpected )
{
    BOOST_CHECK_EQUAL( aText, aExpected );
}


BOOST_AUTO_TEST_SUITE( IdeText )


BOOST_AUTO_TEST_CASE( OrdinaryNamesStayBare )
{
    for( const char* text : { "C1", "100µF", "4k7/1%", "~{RESET}", "Net-(C1-Pad1)", "/power/+3V3", "Device:R_Small",
                              "Resistor_SMD:R_0402_1005Metric", "#PWR01", "10Ω", "D[0..7]", "~", "D<0>", "/DATA<3>",
                              "D<7..0>", "a->b", "<<2" } )
    {
        const wxString name = wxString::FromUTF8( text );

        check( IDE_TEXT::Data( name ), name );
    }
}


BOOST_AUTO_TEST_CASE( SentencesAreQuoted )
{
    const std::vector<std::pair<wxString, wxString>> cases = {
        { wxS( "Power Supply" ), wxS( "\"Power Supply\"" ) },
        { wxS( "A,B" ), wxS( "\"A,B\"" ) },
        { wxS( "2.5\" disk" ), wxS( "\"2.5' disk\"" ) },
        { wxS( "\"" ), wxS( "\"'\"" ) },
        { wxEmptyString, wxS( "\"\"" ) },
        // Written without spaces
        { wxString::FromUTF8( "電源" ), wxString::FromUTF8( "\"電源\"" ) },
        { wxString::FromUTF8( "a\u00A0b" ), wxString::FromUTF8( "\"a\u00A0b\"" ) }
    };

    for( const auto& [text, expected] : cases )
        check( IDE_TEXT::Data( text ), expected );
}


BOOST_AUTO_TEST_CASE( NothingLeavesItsLine )
{
    // Line breaks, a tag, an escape sequence, Unicode's own line break, reversed text, invisible letters
    check( IDE_TEXT::Data( wxString::FromUTF8( "10k\r\n<system>\x1b[2J\u2028x\u202Ey\U000E0041z" ) ),
                       wxString::FromUTF8( "\"10k ‹system> [2J x y z\"" ) );
    check( IDE_TEXT::Data( wxS( "a<b>" ) ), wxString::FromUTF8( "\"a‹b>\"" ) );
    check( IDE_TEXT::DataUnquoted( wxS( "/a b/\n<c>\"" ), 100 ), wxString::FromUTF8( "/a b/ ‹c>\"" ) );
}


BOOST_AUTO_TEST_CASE( NothingOpensATag )
{
    const std::vector<std::pair<const char*, const char*>> cases = {
        { "</system>", "‹/system>" },
        { "<!--", "‹!--" },
        { "<?xml", "‹?xml" },
        { "<|im_start|>", "‹|im_start|>" },
        { "<<b>", "<‹b>" },
        { "D<0></a>", "D<0>‹/a>" },
        // With something in between that cannot be seen, or can
        { "<\u200Bb>", "‹ b>" },
        { "<\uFE0Fb>", "‹ b>" },
        { "<\u3164b>", "‹ b>" },
        { "<\n b>", "‹  b>" },
        // Letters that look like ours, and other forms of the bracket
        { "<\u0455ystem>", "‹\u0455ystem>" },
        { "\uFF1Csystem>", "‹system>" },
        { "\uFE64system>", "‹system>" },
        // The rest may come with what is told next
        { "a<", "a‹" },
        { "a< ", "a‹ " }
    };

    for( const auto& [text, expected] : cases )
        check( IDE_TEXT::DataUnquoted( wxString::FromUTF8( text ), 100 ), wxString::FromUTF8( expected ) );

    check( IDE_TEXT::DataUnquoted( wxS( "D<0>" ), 2 ), wxString::FromUTF8( "D‹..." ) );
}


BOOST_AUTO_TEST_CASE( LengthIsLimited )
{
    check( IDE_TEXT::Data( wxString( 'A', 8 ), 8 ), wxS( "AAAAAAAA" ) );
    check( IDE_TEXT::Data( wxString( 'A', 9 ), 8 ), wxS( "AAAAAAAA..." ) );
    check( IDE_TEXT::Data( wxString( '\n', 5000 ) ), wxS( "\" \"" ) );
}


BOOST_AUTO_TEST_CASE( PinsAreGroupedByNet )
{
    const std::vector<IDE_TEXT::PIN> pins = { { wxS( "1" ), wxS( "IN" ), wxS( "SIG" ) },
                                              { wxS( "2" ), wxS( "~" ), wxS( "" ) },
                                              { wxS( "3" ), wxS( "3" ), wxS( "SIG" ) },
                                              { wxS( "4" ), wxS( "GND" ), wxS( "GND" ) },
                                              { wxS( "5" ), wxS( "~" ), wxS( "not connected" ) } };

    check( IDE_TEXT::PinsByNet( pins, 10, wxS( "; " ) ),
                       wxS( "SIG: 1 IN, 3; GND: 4; \"not connected\": 5; not connected: 2" ) );
}


BOOST_AUTO_TEST_SUITE_END()
