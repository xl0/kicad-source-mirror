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

#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <font/font.h>
#include <font/fontconfig.h>


/// Run @a aTask( index ) on several threads that all start at the same moment
static void runTogether( int aThreadCount, const std::function<void( int )>& aTask )
{
    std::atomic<int>         waiting = aThreadCount;
    std::vector<std::thread> threads;

    for( int ii = 0; ii < aThreadCount; ++ii )
    {
        threads.emplace_back(
                [&, ii]()
                {
                    waiting--;

                    while( waiting > 0 )
                        std::this_thread::yield();

                    aTask( ii );
                } );
    }

    for( std::thread& thread : threads )
        thread.join();
}


static constexpr int THREAD_COUNT = 8;


BOOST_AUTO_TEST_SUITE( FontCache )


/**
 * Footprint libraries resolve their fonts on worker threads while the main thread draws text.
 * All of them must get the same font object for the same request.
 * https://gitlab.com/kicad/code/kicad/-/issues/25878
 */
BOOST_AUTO_TEST_CASE( GetFontFromSeveralThreads )
{
    const std::vector<wxString> fontFiles = { KI_TEST::GetTestDataRootDir()
                                              + "../resources/fonts/NotoSans-Regular.ttf" };

    for( int round = 0; round < 50; ++round )
    {
        // Every round asks for a font which is not in the cache yet
        const wxString             name = wxString::Format( wxS( "Noto Sans QA %d" ), round );
        std::vector<KIFONT::FONT*> fonts( THREAD_COUNT );

        runTogether( THREAD_COUNT,
                     [&]( int aIndex )
                     {
                         fonts[aIndex] = KIFONT::FONT::GetFont( name, false, false, &fontFiles );
                     } );

        BOOST_REQUIRE( fonts[0] );
        BOOST_REQUIRE( fonts[0]->IsOutline() );

        for( KIFONT::FONT* font : fonts )
            BOOST_REQUIRE_EQUAL( font, fonts[0] );
    }
}


/**
 * The font selector refreshes the font list on its own thread, the properties panel and the
 * schematic loader ask for it on the main thread.
 */
BOOST_AUTO_TEST_CASE( ListFontsFromSeveralThreads )
{
    const std::vector<wxString> fontFiles = { KI_TEST::GetTestDataRootDir()
                                              + "../resources/fonts/NotoSans-Regular.ttf" };
    std::vector<std::string>    expected;

    Fontconfig()->ListFonts( expected, "en", &fontFiles, true );
    BOOST_REQUIRE( !expected.empty() );

    for( int round = 0; round < 50; ++round )
    {
        // Starts with an empty cache, which the threads fill
        fontconfig::FONTCONFIG                config;
        std::vector<std::vector<std::string>> lists( THREAD_COUNT );

        runTogether( THREAD_COUNT,
                     [&]( int aIndex )
                     {
                         config.ListFonts( lists[aIndex], "en" );
                     } );

        for( const std::vector<std::string>& list : lists )
            BOOST_REQUIRE_EQUAL_COLLECTIONS( list.begin(), list.end(), expected.begin(), expected.end() );
    }
}


BOOST_AUTO_TEST_SUITE_END()
