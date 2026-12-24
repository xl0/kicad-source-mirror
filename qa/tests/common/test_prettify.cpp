/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.TXT for contributors.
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

/**
 * @file
 * Prettify() decides what a saved file looks like to the byte.  It was made faster; the version before
 * is kept here, and both must agree on whatever they are given.
 */

#include <qa_utils/wx_utils/unit_test_utils.h>

#include <fmt/format.h>

#include <algorithm>
#include <random>
#include <string>

#include <io/kicad/kicad_io_utils.h>


static void referencePrettify( std::string& aSource, KICAD_FORMAT::FORMAT_MODE aMode )
{
    // Configuration
    const char quoteChar = '"';
    const char indentChar = '\t';
    const int  indentSize = 1;

    // In order to visually compress PCB files, it is helpful to special-case long lists of (xy ...)
    // lists, which we allow to exist on a single line until we reach column 99.
    const int  xySpecialCaseColumnLimit = 99;

    // If whitespace occurs inside a list after this threshold, it will be converted into a newline
    // and the indentation will be increased.  This is mainly used for image and group objects,
    // which contain potentially long sets of string tokens within a single list.
    const int  consecutiveTokenWrapThreshold = 72;

    const bool textSpecialCase = aMode == KICAD_FORMAT::FORMAT_MODE::COMPACT_TEXT_PROPERTIES;
    const bool libSpecialCase  = aMode == KICAD_FORMAT::FORMAT_MODE::LIBRARY_TABLE;

    std::string formatted;
    formatted.reserve( aSource.length() );

    auto cursor = aSource.begin();
    auto seek = cursor;

    int  listDepth = 0;
    int  libDepth = 0;
    char lastNonWhitespace = 0;
    bool inQuote = false;
    bool hasInsertedSpace = false;
    bool inMultiLineList = false;
    bool inXY = false;
    bool inShortForm = false;
    bool inLibRow = false;
    int  shortFormDepth = 0;
    int  column = 0;
    int  backslashCount = 0;    // Count of successive backslash read since any other char

    auto isWhitespace = []( const char aChar )
            {
                return ( aChar == ' ' || aChar == '\t' || aChar == '\n' || aChar == '\r' );
            };

    auto nextNonWhitespace =
            [&]( std::string::iterator aIt )
            {
                seek = aIt;

                while( seek != aSource.end() && isWhitespace( *seek ) )
                    seek++;

                if( seek == aSource.end() )
                    return (char)0;

                return *seek;
            };

    auto isXY =
            [&]( std::string::iterator aIt )
            {
                seek = aIt;

                if( ++seek == aSource.end() || *seek != 'x' )
                    return false;

                if( ++seek == aSource.end() || *seek != 'y' )
                    return false;

                if( ++seek == aSource.end() || *seek != ' ' )
                    return false;

                return true;
            };

    auto isShortForm =
            [&]( std::string::iterator aIt )
            {
                seek = aIt;
                std::string token;

                while( ++seek != aSource.end() && isalpha( *seek ) )
                    token += *seek;

                return token == "font" || token == "stroke" || token == "fill" || token == "teardrop"
                        || token == "offset" || token == "rotate" || token == "scale";
            };

    auto isLib =
            [&]( std::string::iterator aIt )
            {
                seek = aIt;
                std::string token;

                while( ++seek != aSource.end() && isalpha( *seek ) )
                    token += *seek;

                return token == "lib";
            };

    while( cursor != aSource.end() )
    {
        // A comment line is not s-expression syntax and must keep its spacing, quotes and parens
        if( listDepth == 0 && *cursor == '#' && ( formatted.empty() || formatted.back() == '\n' ) )
        {
            auto lineEnd = std::find( cursor, aSource.end(), '\n' );

            formatted.append( cursor, lineEnd );
            formatted.push_back( '\n' );

            if( lineEnd == aSource.end() )
                break;

            cursor = std::next( lineEnd );
            continue;
        }

        char next = nextNonWhitespace( cursor );

        if( isWhitespace( *cursor ) && !inQuote )
        {
            if( !hasInsertedSpace           // Only permit one space between chars
                && listDepth > 0            // Do not permit spaces in outer list
                && lastNonWhitespace != '(' // Remove extra space after start of list
                && next != ')'              // Remove extra space before end of list
                && next != '(' )            // Remove extra space before newline
            {
                if( inXY || column < consecutiveTokenWrapThreshold )
                {
                    // Note that we only insert spaces here, no matter what kind of whitespace is
                    // in the input.  Newlines will be inserted as needed by the logic below.
                    formatted.push_back( ' ' );
                    column++;
                }
                else if( inShortForm || inLibRow )
                {
                    formatted.push_back( ' ' );
                }
                else
                {
                    formatted += fmt::format( "\n{}",
                                              std::string( listDepth * indentSize, indentChar ) );
                    column = listDepth * indentSize;
                    inMultiLineList = true;
                }

                hasInsertedSpace = true;
            }
        }
        else
        {
            hasInsertedSpace = false;

            if( *cursor == '(' && !inQuote )
            {
                bool currentIsXY = isXY( cursor );
                bool currentIsShortForm = textSpecialCase && isShortForm( cursor );
                bool currentIsLib = libSpecialCase && isLib( cursor );

                if( formatted.empty() || formatted.back() == '\n' )
                {
                    formatted.push_back( '(' );
                    column++;
                }
                else if( inXY && currentIsXY && column < xySpecialCaseColumnLimit )
                {
                    // List-of-points special case
                    formatted += " (";
                    column += 2;
                }
                else if( inShortForm || inLibRow )
                {
                    formatted += " (";
                    column += 2;
                }
                else
                {
                    formatted += fmt::format( "\n{}(",
                                              std::string( listDepth * indentSize, indentChar ) );
                    column = listDepth * indentSize + 1;
                }

                inXY = currentIsXY;

                if( currentIsShortForm )
                {
                    inShortForm = true;
                    shortFormDepth = listDepth;
                }
                else if( currentIsLib )
                {
                    inLibRow = true;
                    libDepth = listDepth;
                }

                listDepth++;
            }
            else if( *cursor == ')' && !inQuote )
            {
                if( listDepth > 0 )
                    listDepth--;

                if( inShortForm )
                {
                    formatted.push_back( ')' );
                    column++;
                }
                else if( inLibRow && listDepth == libDepth )
                {
                    formatted.push_back( ')' );
                    inLibRow = false;
                }
                else if( lastNonWhitespace == ')' || inMultiLineList )
                {
                    formatted += fmt::format( "\n{})",
                                              std::string( listDepth * indentSize, indentChar ) );
                    column = listDepth * indentSize + 1;
                    inMultiLineList = false;
                }
                else
                {
                    formatted.push_back( ')' );
                    column++;
                }

                if( shortFormDepth == listDepth )
                {
                    inShortForm = false;
                    shortFormDepth = 0;
                }
            }
            else
            {
                // The output formatter escapes double-quotes (like \")
                // But a corner case is a sequence like \\"
                // therefore a '\' is attached to a '"' if a odd number of '\' is detected
                if( *cursor == '\\' )
                    backslashCount++;
                else if( *cursor == quoteChar && ( backslashCount & 1 ) == 0 )
                    inQuote = !inQuote;

                if( *cursor != '\\' )
                    backslashCount = 0;

                formatted.push_back( *cursor );
                column++;
            }

            lastNonWhitespace = *cursor;
        }

        ++cursor;
    }

    // newline required at end of line / file for POSIX compliance. Keeps git diffs clean.
    formatted += '\n';

    aSource = std::move( formatted );
}


static void checkSame( const std::string& aText )
{
    for( KICAD_FORMAT::FORMAT_MODE mode : { KICAD_FORMAT::FORMAT_MODE::NORMAL,
                                            KICAD_FORMAT::FORMAT_MODE::COMPACT_TEXT_PROPERTIES,
                                            KICAD_FORMAT::FORMAT_MODE::LIBRARY_TABLE } )
    {
        std::string expected = aText;
        std::string actual = aText;

        referencePrettify( expected, mode );
        KICAD_FORMAT::Prettify( actual, mode );

        BOOST_REQUIRE_MESSAGE( actual == expected, "mode " << static_cast<int>( mode ) << ", input:\n"
                                                           << aText.substr( 0, 2000 ) << "\nexpected:\n"
                                                           << expected.substr( 0, 2000 ) << "\nactual:\n"
                                                           << actual.substr( 0, 2000 ) );
    }
}


BOOST_AUTO_TEST_SUITE( PrettifyAgainstReference )


BOOST_AUTO_TEST_CASE( OddInput )
{
    for( const char* text : { "", " ", "\n", "(", ")", "\"", "\\", "#", "()", "( )", ")(", "# comment", "# comment\n(a)",
                              "\"\n# in a string\"", "(a \"\\\\\") b", "(a \"\\\"\" b)", "(a \\\" b)", "(a\\\\\\\" b)",
                              "(a \"open", "(a (b \"(\\", "(a) (b) # c\n#d\n(e)", "(a#b #c)", "a b  c", "(a\r\n\tb)",
                              "(pts (xy 1 2) (xy 3 4)(xy)(xy 5 6))", "(a (font (size 1 1)) (stroke (width 1)))",
                              "(lib (name \"a\")(uri \"b (c)\"))", "(font)", "(font", "(xy ", "(x", "(xy" } )
    {
        checkSame( text );
    }
}


BOOST_AUTO_TEST_CASE( LongData )
{
    std::string base64 = "(kicad_pcb (image (at 0 0) (data";
    std::string tokens = "(group \"\" (members";
    std::string points = "(polygon (pts";

    for( int i = 0; i < 5000; ++i )
    {
        base64 += "\n\"" + std::string( 76, static_cast<char>( 'A' + i % 26 ) ) + "\"";
        tokens += " \"" + std::to_string( i ) + "-4f6a\"";
        points += " (xy " + std::to_string( i ) + ".5 -" + std::to_string( i * 7 ) + ")";
    }

    checkSame( base64 + ")) (embedded_files (file (data |KLUv/WBgB0UAAA==|))))" );
    checkSame( tokens + "))" );
    checkSame( points + "))" );
    checkSame( "(property \"a\" \"" + std::string( 1100000, 'x' ) + "\" (at 0 0 0))" );
}


BOOST_AUTO_TEST_CASE( RandomInput )
{
    static const char* const pieces[] = { "(", "(", "(", ")", ")", ")", " ", " ", "  ", "\n", "\t", "\r", "\"", "\"", "\\", "\\\\", "\\\"", "#",
                                          "(xy ", "(xy 1.5 -2)", "(font ", "(stroke", "(fill (type none))", "(offset (xy 1 2))",
                                          "(rotate ", "(scale", "(teardrop", "(lib ", "(lib", "(library", "(pin", "(at 1 2 90)",
                                          "a", "0.25", "-12.7", "yes", "\"text\"", "\"(\"", "\")\"", "\"a # b\"", "|KLUv/WBgB0U=|",
                                          "\"KLUv/WBgB0UAAKLUv/WBgB0UAAKLUv/WBgB0UAAKLUv/WBgB0UAAKLUv/WBgB0UAA==\"", "\xC2\xB5m",
                                          "\n# comment (\"\n", "%", "{}", "'" };

    std::mt19937 rng( 1 );

    auto below = [&rng]( size_t aLimit )
                 {
                     return static_cast<size_t>( rng() % aLimit );
                 };

    for( int run = 0; run < 100000; ++run )
    {
        std::string text;

        for( size_t count = below( run % 100 == 0 ? 1000 : 40 ); count > 0; --count )
            text += pieces[below( std::size( pieces ) )];

        checkSame( text );
    }
}


BOOST_AUTO_TEST_SUITE_END()
