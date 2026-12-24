/*
 * This program source code file is part of KiCad, a free EDA CAD application.
 *
 * Copyright The KiCad Developers, see AUTHORS.txt for contributors.
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 3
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
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25030
 *
 * A drag that pulls a pin off another pin, a label or a junction adds a wire between them, but the
 * drag warned that they got disconnected.
 */

#include <boost/test/unit_test.hpp>

#include <sch_line.h>
#include <sch_symbol.h>
#include <tools/sch_drag_net_collision.h>


struct DRAG_NET_WARNING_FIXTURE
{
    void AddLine( const VECTOR2I& aStart, const VECTOR2I& aEnd, int aLayer = LAYER_WIRE )
    {
        auto line = std::make_unique<SCH_LINE>( aStart, aLayer );
        line->SetEndPoint( aEnd );
        m_items.push_back( line.get() );
        m_lines.push_back( std::move( line ) );
    }

    bool IsLinked( const VECTOR2I& aStart, const VECTOR2I& aEnd )
    {
        return SCH_DRAG_NET_COLLISION_MONITOR::IsLinkedByLines( m_items, &m_dragged, aStart, &m_fixed, aEnd );
    }

    SCH_SYMBOL                             m_dragged;
    SCH_SYMBOL                             m_fixed;
    std::vector<std::unique_ptr<SCH_LINE>> m_lines;
    std::vector<SCH_ITEM*>                 m_items = { &m_dragged };
};


BOOST_FIXTURE_TEST_SUITE( Issue25030DragNetWarning, DRAG_NET_WARNING_FIXTURE )


BOOST_AUTO_TEST_CASE( AddedWireKeepsPinsConnected )
{
    AddLine( { 500, 600 }, { 0, 0 } );

    BOOST_CHECK( IsLinked( { 500, 600 }, { 0, 0 } ) );
    BOOST_CHECK( IsLinked( { 0, 0 }, { 500, 600 } ) );
}


BOOST_AUTO_TEST_CASE( BentWireKeepsPinsConnected )
{
    // In no particular order or direction, and with an empty segment as the drag has them at times
    AddLine( { 0, 0 }, { 0, 300 } );
    AddLine( { 500, 600 }, { 500, 300 } );
    AddLine( { 500, 300 }, { 500, 300 } );
    AddLine( { 0, 300 }, { 500, 300 } );

    BOOST_CHECK( IsLinked( { 500, 600 }, { 0, 0 } ) );
    BOOST_CHECK( IsLinked( { 0, 0 }, { 500, 600 } ) );
}


BOOST_AUTO_TEST_CASE( DisconnectedPins )
{
    // Without any wire, as in a move
    BOOST_CHECK( !IsLinked( { 500, 600 }, { 0, 0 } ) );

    // A wire at only one of the pins, others that cross without a common end, and one elsewhere
    AddLine( { 500, 600 }, { 500, -100 } );
    AddLine( { 0, 0 }, { 1000, 0 } );
    AddLine( { 2000, 0 }, { 2000, 600 } );

    BOOST_CHECK( !IsLinked( { 500, 600 }, { 0, 0 } ) );
}


BOOST_AUTO_TEST_CASE( LinesPinsCannotConnectTo )
{
    AddLine( { 500, 600 }, { 0, 0 }, LAYER_NOTES );
    AddLine( { 500, 600 }, { 0, 0 }, LAYER_BUS );

    BOOST_CHECK( !IsLinked( { 500, 600 }, { 0, 0 } ) );
}


BOOST_AUTO_TEST_SUITE_END()
