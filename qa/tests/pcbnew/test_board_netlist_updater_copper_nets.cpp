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
 * with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

/**
 * @file
 * Copper keeps a net when a netlist update renames the net it was on.
 */

#include <board.h>
#include <board_commit.h>
#include <random>
#include <board_design_settings.h>
#include <footprint.h>
#include <generators/pcb_via_stitch.h>
#include <netinfo.h>
#include <netlist_reader/board_netlist_updater.h>
#include <netlist_reader/pcb_netlist.h>
#include <pad.h>
#include <pcb_shape.h>
#include <pcb_track.h>
#include <project.h>
#include <settings/settings_manager.h>
#include <teardrop/teardrop.h>
#include <tool/tool_manager.h>
#include <zone.h>
#include <pcbnew_utils/board_test_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>


namespace
{

/// A row of one-pad parts R1, R2... on net /OLD, 5 mm apart, joined by one track per gap
struct COPPER_NETS_FIXTURE
{
    COPPER_NETS_FIXTURE()
    {
        m_settingsManager.LoadProject( "" );
        m_board = std::make_unique<BOARD>();
        m_board->SetProject( &m_settingsManager.Prj() );
        m_toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
        m_toolMgr.RegisterTool( new KI_TEST::DUMMY_TOOL() );

        m_old = new NETINFO_ITEM( m_board.get(), wxS( "/OLD" ) );
        m_board->Add( m_old );

        for( int ii = 0; ii < PARTS; ii++ )
        {
            FOOTPRINT* fp = new FOOTPRINT( m_board.get() );
            fp->SetReference( wxString::Format( wxS( "R%d" ), ii + 1 ) );
            fp->SetFPID( LIB_ID( wxS( "TestLib" ), wxS( "R" ) ) );

            PAD* pad = new PAD( fp );
            pad->SetNumber( wxS( "1" ) );
            pad->SetAttribute( PAD_ATTRIB::SMD );
            pad->SetLayerSet( LSET( { F_Cu } ) );
            pad->SetSize( PADSTACK::ALL_LAYERS, VECTOR2I( mm( 1 ), mm( 1 ) ) );
            fp->Add( pad );
            fp->SetPosition( VECTOR2I( mm( 5 * ii ), 0 ) );
            m_board->Add( fp );
            pad->SetNet( m_old );
        }

        for( int ii = 0; ii + 1 < PARTS; ii++ )
        {
            PCB_TRACK* track = new PCB_TRACK( m_board.get() );
            track->SetStart( VECTOR2I( mm( 5 * ii ), 0 ) );
            track->SetEnd( VECTOR2I( mm( 5 * ( ii + 1 ) ), 0 ) );
            track->SetWidth( mm( 0.2 ) );
            track->SetLayer( F_Cu );
            m_board->Add( track );
            track->SetNet( m_old );
            m_gaps.push_back( track );
        }

        m_loose = new PCB_TRACK( m_board.get() );
        m_loose->SetStart( VECTOR2I( 0, mm( 20 ) ) );
        m_loose->SetEnd( VECTOR2I( mm( 5 ), mm( 20 ) ) );
        m_loose->SetWidth( mm( 0.2 ) );
        m_loose->SetLayer( F_Cu );
        m_board->Add( m_loose );
        m_loose->SetNet( m_old );

        m_via = new PCB_VIA( m_board.get() );
        m_via->SetPosition( VECTOR2I( mm( 5 ), 0 ) );
        m_via->SetWidth( PADSTACK::ALL_LAYERS, mm( 0.6 ) );
        m_via->SetDrill( mm( 0.3 ) );
        m_board->Add( m_via );
        m_via->SetNet( m_old );
    }

    static int mm( double aMm ) { return pcbIUScale.mmToIU( aMm ); }

    /// A zone over the row of parts, from one x to another in mm, or at another y
    ZONE* addZone( double aFrom, double aTo, NETINFO_ITEM* aNet, double aY = 0 )
    {
        ZONE* zone = new ZONE( m_board.get() );
        zone->SetLayer( F_Cu );
        zone->AppendCorner( VECTOR2I( mm( aFrom ), mm( aY - 2 ) ), -1 );
        zone->AppendCorner( VECTOR2I( mm( aTo ), mm( aY - 2 ) ), -1 );
        zone->AppendCorner( VECTOR2I( mm( aTo ), mm( aY + 2 ) ), -1 );
        zone->AppendCorner( VECTOR2I( mm( aFrom ), mm( aY + 2 ) ), -1 );
        m_board->Add( zone );
        zone->SetNet( aNet );
        return zone;
    }

    PCB_TRACK* addTrack( const VECTOR2D& aStart, const VECTOR2D& aEnd, NETINFO_ITEM* aNet )
    {
        PCB_TRACK* track = new PCB_TRACK( m_board.get() );
        track->SetStart( VECTOR2I( mm( aStart.x ), mm( aStart.y ) ) );
        track->SetEnd( VECTOR2I( mm( aEnd.x ), mm( aEnd.y ) ) );
        track->SetWidth( mm( 0.2 ) );
        track->SetLayer( F_Cu );
        m_board->Add( track );
        track->SetNet( aNet );
        return track;
    }

    /// Copper in a footprint that does not touch the footprint's pad
    PCB_SHAPE* addShape( const wxString& aReference, NETINFO_ITEM* aNet )
    {
        FOOTPRINT* fp = m_board->FindFootprintByReference( aReference );
        PCB_SHAPE* shape = new PCB_SHAPE( fp, SHAPE_T::SEGMENT );
        shape->SetStart( fp->GetPosition() + VECTOR2I( 0, mm( 3 ) ) );
        shape->SetEnd( fp->GetPosition() + VECTOR2I( mm( 1 ), mm( 3 ) ) );
        shape->SetWidth( mm( 0.2 ) );
        shape->SetLayer( F_Cu );
        fp->Add( shape );
        shape->SetNet( aNet );
        return shape;
    }

    PAD* pad( const wxString& aReference )
    {
        return m_board->FindFootprintByReference( aReference )->Pads().front();
    }

    /// Update the board from a netlist with these nets of R1.1, R2.1...  Empty: the pin is not in it.
    void update( const std::vector<wxString>& aNets, bool aDryRun = false )
    {
        BOOST_REQUIRE_EQUAL( aNets.size(), PARTS );
        m_board->BuildConnectivity();

        NETLIST netlist;

        for( int ii = 0; ii < PARTS; ii++ )
        {
            const wxString ref = wxString::Format( wxS( "R%d" ), ii + 1 );
            COMPONENT*     component = new COMPONENT( LIB_ID( wxS( "TestLib" ), wxS( "R" ) ), ref, ref, KIID_PATH(),
                                                      std::vector<KIID>{ KIID() } );

            if( !aNets[ii].IsEmpty() )
                component->AddNet( wxS( "1" ), aNets[ii], wxEmptyString, wxS( "passive" ) );

            netlist.AddComponent( component );
        }

        BOARD_NETLIST_UPDATER updater( &m_toolMgr, m_board.get() );
        m_reporter.Clear();
        updater.SetReporter( &m_reporter );
        updater.SetIsDryRun( aDryRun );
        updater.SetLookupByTimestamp( false );
        updater.SetReplaceFootprints( false );
        updater.SetDeleteUnusedFootprints( false );
        BOOST_REQUIRE( updater.UpdateNetlist( netlist ) );
        m_changed = updater.GetCopperNetChangedCount();
        m_lost = updater.GetCopperNetLostCount();
    }

    /// What the last update reported about connections, in the words of the real update
    std::vector<wxString> reportedConnections() const
    {
        std::vector<wxString> messages;

        for( const KI_TEST::CAPTURING_REPORTER::MESSAGE& message : m_reporter.GetMessages() )
        {
            wxString text = message.text;
            text.Replace( wxS( "Reconnect " ), wxS( "Reconnected " ) );

            if( text.StartsWith( wxS( "Reconnected" ) ) || text.StartsWith( wxS( "Add net" ) ) )
                messages.push_back( text );
        }

        return messages;
    }

    bool reported( const wxString& aText ) const
    {
        return std::any_of( m_reporter.GetMessages().begin(), m_reporter.GetMessages().end(),
                            [&]( const auto& aMessage )
                            {
                                return aMessage.text.Contains( aText );
                            } );
    }

    void checkTracks( const wxString& aNet )
    {
        for( const PCB_TRACK* track : m_board->Tracks() )
            BOOST_CHECK_EQUAL( track->GetNetname(), aNet );
    }

    static constexpr int   PARTS = 4;
    SETTINGS_MANAGER       m_settingsManager;
    std::unique_ptr<BOARD> m_board;
    TOOL_MANAGER           m_toolMgr;
    NETINFO_ITEM*          m_old = nullptr;
    std::vector<PCB_TRACK*> m_gaps;             ///< The tracks from each part to the next
    PCB_VIA*               m_via = nullptr;     ///< On the pad of R2
    PCB_TRACK*             m_loose = nullptr;   ///< A track that touches no pad
    int                    m_changed = 0;       ///< Copper whose net the last update changed
    int                    m_lost = 0;          ///< Of that, what has none now

    KI_TEST::CAPTURING_REPORTER m_reporter;
};

} // namespace


BOOST_AUTO_TEST_SUITE( BoardNetlistUpdaterCopperNets )


BOOST_FIXTURE_TEST_CASE( RenamedNetTakesItsCopperAlong, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ) } );

    checkTracks( wxS( "/NEW" ) );
    BOOST_CHECK( !m_board->FindNet( wxS( "/OLD" ) ) );
}


// The last pad goes to another new net: its wrong connection is the DRC's business, and the rest of
// the copper must not end without a net
BOOST_FIXTURE_TEST_CASE( RenamedNetWithOnePadMovedElsewhere, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) } );

    checkTracks( wxS( "/NEW" ) );
}


// As above, but to a net that is on the board already, which used to take over the copper
BOOST_FIXTURE_TEST_CASE( RenamedNetWithOnePadMovedToExistingNet, COPPER_NETS_FIXTURE )
{
    m_board->Add( new NETINFO_ITEM( m_board.get(), wxS( "/PRESENT" ) ) );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/PRESENT" ) } );

    checkTracks( wxS( "/NEW" ) );
}


BOOST_FIXTURE_TEST_CASE( KeptNetKeepsItsCopper, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/OLD" ), wxS( "/OLD" ), wxS( "/OLD" ), wxS( "/OTHER" ) } );

    checkTracks( wxS( "/OLD" ) );
}


BOOST_FIXTURE_TEST_CASE( RenamedNetTakesZoneByMostOfItsPads, COPPER_NETS_FIXTURE )
{
    ZONE* zone = addZone( -2, 20, m_old );

    update( { wxS( "/A_OTHER" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ) } );

    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/NEW" ) );
}


// Issue 15825: with a new annotation two nets swap their names, so that both old names are still there
BOOST_FIXTURE_TEST_CASE( SwappedNetNamesTakeTheirCopperAlong, COPPER_NETS_FIXTURE )
{
    NETINFO_ITEM* second = new NETINFO_ITEM( m_board.get(), wxS( "/SECOND" ) );
    m_board->Add( second );

    // R1 and R2 stay on /OLD, R3 and R4 with the track between them are on /SECOND
    m_board->FindFootprintByReference( wxS( "R3" ) )->Pads().front()->SetNet( second );
    m_board->FindFootprintByReference( wxS( "R4" ) )->Pads().front()->SetNet( second );
    m_board->Delete( m_gaps[1] );
    m_gaps[2]->SetNet( second );

    ZONE* zone = addZone( -2, 7, m_old );
    ZONE* secondZone = addZone( 8, 20, second );
    ZONE* padless = addZone( 50, 60, m_old );

    update( { wxS( "/SECOND" ), wxS( "/SECOND" ), wxS( "/OLD" ), wxS( "/OLD" ) } );

    BOOST_CHECK_EQUAL( m_gaps[0]->GetNetname(), wxS( "/SECOND" ) );
    BOOST_CHECK_EQUAL( m_gaps[2]->GetNetname(), wxS( "/OLD" ) );
    BOOST_CHECK_EQUAL( m_loose->GetNetname(), wxS( "/SECOND" ) );
    BOOST_CHECK_EQUAL( m_via->GetNetname(), wxS( "/SECOND" ) );
    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/SECOND" ) );
    BOOST_CHECK_EQUAL( secondZone->GetNetname(), wxS( "/OLD" ) );
    BOOST_CHECK_EQUAL( padless->GetNetname(), wxS( "/SECOND" ) );
}


BOOST_FIXTURE_TEST_CASE( NetWithAPadLeftKeepsItsZone, COPPER_NETS_FIXTURE )
{
    ZONE* zone = addZone( -2, 20, m_old );

    update( { wxS( "/OLD" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ) } );

    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/OLD" ) );
    BOOST_CHECK_EQUAL( m_loose->GetNetname(), wxS( "/OLD" ) );
}


// Nothing tells where the zone belongs, so the update must not take its net away
BOOST_FIXTURE_TEST_CASE( ZoneOfANetWithoutPadsKeepsItsNet, COPPER_NETS_FIXTURE )
{
    NETINFO_ITEM* lonely = new NETINFO_ITEM( m_board.get(), wxS( "/LONELY" ) );
    m_board->Add( lonely );

    ZONE* zone = addZone( 50, 60, lonely );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ) } );

    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/LONELY" ) );
    BOOST_CHECK( m_board->FindNet( wxS( "/LONELY" ) ) );
}


BOOST_FIXTURE_TEST_CASE( DryRunLeavesTheCopper, COPPER_NETS_FIXTURE )
{
    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) }, true );

    checkTracks( wxS( "/OLD" ) );
    BOOST_CHECK( m_loose->GetNet() == m_old );
}


BOOST_FIXTURE_TEST_CASE( DryRunReportsWhatTheUpdateDoes, COPPER_NETS_FIXTURE )
{
    addZone( 14, 20, m_old );
    addTrack( { 17, 1 }, { 19, 1 }, m_old );
    addShape( wxS( "R4" ), m_old );
    KI_TEST::FillZones( m_board.get() );

    const std::vector<wxString> nets = { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) };

    update( nets, true );
    const std::vector<wxString> announced = reportedConnections();

    update( nets );
    const std::vector<wxString> done = reportedConnections();

    BOOST_CHECK( !done.empty() );
    BOOST_CHECK_EQUAL_COLLECTIONS( announced.begin(), announced.end(), done.begin(), done.end() );
}


// Updates exchange nets for others.  Undo and redo bring them back before the others go, as
// PCB_BASE_EDIT_FRAME::PutDataInPreviousState() does: a net must not get a code that is taken.
BOOST_AUTO_TEST_CASE( NetsThatComeBackAreFoundByCode )
{
    struct UPDATE
    {
        std::vector<NETINFO_ITEM*> before;
        std::vector<NETINFO_ITEM*> after;
    };

    std::mt19937 random( 1 );

    for( int run = 0; run < 200; run++ )
    {
        BOARD                                      board;
        std::vector<std::unique_ptr<NETINFO_ITEM>> all;
        std::vector<NETINFO_ITEM*>                 nets;
        std::vector<UPDATE>                        updates;
        size_t                                     done = 0;

        auto newNet =
                [&]()
                {
                    wxString name = wxString::Format( wxS( "/N%d" ), (int) all.size() );
                    return all.emplace_back( std::make_unique<NETINFO_ITEM>( &board, name ) ).get();
                };

        auto exchange =
                [&]( const std::vector<NETINFO_ITEM*>& aGoing, const std::vector<NETINFO_ITEM*>& aComing )
                {
                    for( NETINFO_ITEM* net : aComing )
                        board.Add( net, ADD_MODE::BULK_APPEND );

                    for( NETINFO_ITEM* net : aGoing )
                        board.Remove( net, REMOVE_MODE::BULK );
                };

        for( unsigned ii = 0; ii < 3 + random() % 20; ii++ )
        {
            nets.push_back( newNet() );
            board.Add( nets.back() );
        }

        bool found = true;

        for( int step = 0; step < 12 && found; step++ )
        {
            const int what = random() % 3;

            if( what == 1 && done > 0 )
            {
                done--;
                exchange( updates[done].after, updates[done].before );
            }
            else if( what == 2 && done < updates.size() )
            {
                exchange( updates[done].before, updates[done].after );
                done++;
            }
            else
            {
                updates.resize( done );
                UPDATE& update = updates.emplace_back();
                done++;

                for( NETINFO_ITEM* net : board.GetNetInfo() )
                {
                    net->SetIsCurrent( net->GetNetCode() <= 0 || random() % 3 );

                    if( !net->IsCurrent() )
                        update.before.push_back( net );
                }

                for( size_t ii = 0; ii < update.before.size(); ii++ )
                {
                    update.after.push_back( newNet() );
                    board.Add( update.after.back() );
                }

                board.RemoveUnusedNets( nullptr );
            }

            BOOST_CHECK_EQUAL( board.GetNetInfo().NetsByName().size(), nets.size() + 1 );

            for( const auto& [name, net] : board.GetNetInfo().NetsByName() )
                found &= board.FindNet( net->GetNetCode() ) == net;
        }

        BOOST_CHECK_MESSAGE( found, "a net has a code that is not its own, in run " << run );

        for( std::unique_ptr<NETINFO_ITEM>& net : all )
        {
            if( board.FindNet( net->GetNetname() ) == net.get() )
                net.release();      // The board's
        }
    }
}


// The start of a net's name says nothing: /OLD is neither /OL nor /OLDER
BOOST_FIXTURE_TEST_CASE( NetNamesThatBeginAlike, COPPER_NETS_FIXTURE )
{
    NETINFO_ITEM* older = new NETINFO_ITEM( m_board.get(), wxS( "/OLDER" ) );
    m_board->Add( older );

    ZONE* zone = addZone( -2, 20, m_old );
    ZONE* olderZone = addZone( 50, 60, older );

    update( { wxS( "/OL" ), wxS( "/OL" ), wxS( "/OL" ), wxS( "/OL" ) } );

    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/OL" ) );
    BOOST_CHECK_EQUAL( olderZone->GetNetname(), wxS( "/OLDER" ) );
    BOOST_CHECK_EQUAL( m_lost, 0 );
}


// The pads of a net go to two nets: copper that touches no pad goes with the zone it touches, and a
// zone that touches no pad with the pads that tracks connect it to
BOOST_FIXTURE_TEST_CASE( SplitNetTakesCopperApart, COPPER_NETS_FIXTURE )
{
    m_board->Delete( m_gaps[2] );       // It would short the two nets

    ZONE*      zone = addZone( 14, 20, m_old );
    PCB_TRACK* inZone = addTrack( { 17, 1 }, { 19, 1 }, m_old );
    ZONE*      reached = addZone( 14, 20, m_old, 10 );
    PCB_TRACK* link = addTrack( { 15, 0 }, { 15, 10 }, m_old );
    KI_TEST::FillZones( m_board.get() );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) } );

    BOOST_CHECK_EQUAL( zone->GetNetname(), wxS( "/OTHER" ) );
    BOOST_CHECK_EQUAL( inZone->GetNetname(), wxS( "/OTHER" ) );
    BOOST_CHECK_EQUAL( reached->GetNetname(), wxS( "/OTHER" ) );
    BOOST_CHECK_EQUAL( link->GetNetname(), wxS( "/OTHER" ) );
    BOOST_CHECK_EQUAL( m_gaps[0]->GetNetname(), wxS( "/NEW" ) );
    BOOST_CHECK_EQUAL( m_loose->GetNetname(), wxS( "/NEW" ) );
    BOOST_CHECK_EQUAL( m_lost, 0 );
}


BOOST_FIXTURE_TEST_CASE( ShapesOfAFootprintFollowItsPads, COPPER_NETS_FIXTURE )
{
    FOOTPRINT* extra = static_cast<FOOTPRINT*>( m_board->FindFootprintByReference( wxS( "R1" ) )->Duplicate( false ) );
    extra->SetReference( wxS( "X1" ) );
    extra->SetPosition( VECTOR2I( 0, mm( 40 ) ) );
    m_board->Add( extra );

    PCB_SHAPE* extraShape = addShape( wxS( "X1" ), m_old );
    PCB_SHAPE* shape = addShape( wxS( "R1" ), m_old );
    PCB_SHAPE* movedShape = addShape( wxS( "R4" ), m_old );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) } );

    // Not in the netlist, so that its pad stays
    BOOST_CHECK_EQUAL( pad( wxS( "X1" ) )->GetNetname(), wxS( "/OLD" ) );
    BOOST_CHECK_EQUAL( extraShape->GetNetname(), wxS( "/OLD" ) );
    BOOST_CHECK_EQUAL( shape->GetNetname(), wxS( "/NEW" ) );
    BOOST_CHECK_EQUAL( movedShape->GetNetname(), wxS( "/OTHER" ) );
}


BOOST_FIXTURE_TEST_CASE( CopperWithoutANetIsReported, COPPER_NETS_FIXTURE )
{
    update( { wxEmptyString, wxEmptyString, wxEmptyString, wxEmptyString } );

    checkTracks( wxEmptyString );
    BOOST_CHECK_EQUAL( m_changed, PARTS + 1 );      // The gaps, the loose track and the via
    BOOST_CHECK_EQUAL( m_lost, PARTS + 1 );
    BOOST_CHECK( reported( wxS( "/OLD are left without a net" ) ) );
}


// In the smaller half of a net that was split, stitching goes with its vias, and with the copper it guards
BOOST_FIXTURE_TEST_CASE( StitchingFollowsASplitNet, COPPER_NETS_FIXTURE )
{
    m_board->Delete( m_gaps[2] );       // It would short the two nets
    addZone( 14, 20, m_old );
    addTrack( { 17, -1 }, { 19, -1 }, m_old );

    PCB_VIA* via = new PCB_VIA( m_board.get() );
    via->SetPosition( VECTOR2I( mm( 17 ), mm( 1 ) ) );
    via->SetWidth( PADSTACK::ALL_LAYERS, mm( 0.6 ) );
    via->SetDrill( mm( 0.3 ) );
    m_board->Add( via );
    via->SetNet( m_old );

    PCB_VIA_STITCH* stitch = new PCB_VIA_STITCH( m_board.get() );
    stitch->SetNetName( wxS( "/OLD" ) );
    m_board->Add( stitch );
    stitch->AddItem( via );

    SHAPE_POLY_SET outline;
    outline.NewOutline();
    outline.Append( mm( 16 ), mm( -2 ) );
    outline.Append( mm( 20 ), mm( -2 ) );
    outline.Append( mm( 20 ), mm( 2 ) );
    outline.Append( mm( 16 ), mm( 2 ) );

    PCB_VIA_STITCH* guard = new PCB_VIA_STITCH( m_board.get() );
    guard->SetMode( PCB_VIA_STITCH_MODE::GUARD );
    guard->SetOutline( outline );
    guard->SetGuardedNetName( wxS( "/OLD" ) );
    m_board->Add( guard );

    KI_TEST::FillZones( m_board.get() );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) } );

    BOOST_CHECK_EQUAL( via->GetNetname(), wxS( "/OTHER" ) );
    BOOST_CHECK_EQUAL( stitch->GetNetName(), wxS( "/OTHER" ) );
    BOOST_CHECK_EQUAL( guard->GetGuardedNetName(), wxS( "/OTHER" ) );
}


// A zone stays on a net that other pads stay on.  That may be wrong, so it is reported.
BOOST_FIXTURE_TEST_CASE( ZoneWhosePadsLeftIsReported, COPPER_NETS_FIXTURE )
{
    m_board->Delete( m_gaps[2] );

    ZONE* left = addZone( 14, 20, m_old );
    left->SetZoneName( wxS( "left behind" ) );
    ZONE* kept = addZone( -2, 11, m_old );
    kept->SetZoneName( wxS( "kept" ) );
    KI_TEST::FillZones( m_board.get() );

    for( bool dryRun : { true, false } )
    {
        update( { wxS( "/OLD" ), wxS( "/OLD" ), wxS( "/OTHER" ), wxS( "/OTHER" ) }, dryRun );

        BOOST_CHECK_EQUAL( left->GetNetname(), wxS( "/OLD" ) );
        BOOST_CHECK( reported( wxS( "'left behind' stays on net /OLD, but the pads connected to it moved to /OTHER" ) ) );
        BOOST_CHECK( !reported( wxS( "'kept'" ) ) );
    }
}


// One zone lies in another one, on two nets that swap their names
BOOST_FIXTURE_TEST_CASE( ZonesWithPrioritiesSwapTheirNets, COPPER_NETS_FIXTURE )
{
    NETINFO_ITEM* second = new NETINFO_ITEM( m_board.get(), wxS( "/SECOND" ) );
    m_board->Add( second );

    pad( wxS( "R3" ) )->SetNet( second );
    pad( wxS( "R4" ) )->SetNet( second );
    m_board->Delete( m_gaps[1] );
    m_gaps[2]->SetNet( second );

    ZONE* outer = addZone( -3, 20, second );
    ZONE* inner = addZone( -2, 7, m_old );
    inner->SetAssignedPriority( 1 );
    KI_TEST::FillZones( m_board.get() );

    update( { wxS( "/SECOND" ), wxS( "/SECOND" ), wxS( "/OLD" ), wxS( "/OLD" ) } );

    BOOST_CHECK_EQUAL( inner->GetNetname(), wxS( "/SECOND" ) );
    BOOST_CHECK_EQUAL( outer->GetNetname(), wxS( "/OLD" ) );
    BOOST_CHECK_EQUAL( inner->GetAssignedPriority(), 1 );
}


// Teardrops are zones, and the update builds them anew
BOOST_FIXTURE_TEST_CASE( TeardropsFollowTheirPads, COPPER_NETS_FIXTURE )
{
    m_board->Delete( m_gaps[2] );       // It would short the two nets
    addTrack( { 15, 0 }, { 15, 10 }, m_old );
    m_board->GetDesignSettings().GetTeadropParamsList()->GetParameters( TARGET_RECT )->m_Enabled = true;

    for( FOOTPRINT* fp : m_board->Footprints() )
        fp->Pads().front()->GetTeardropParams().m_Enabled = true;

    KI_TEST::DUMMY_TOOL* tool = new KI_TEST::DUMMY_TOOL();
    TOOL_MANAGER         toolMgr;
    toolMgr.SetEnvironment( m_board.get(), nullptr, nullptr, nullptr, nullptr );
    toolMgr.RegisterTool( tool );
    m_board->BuildConnectivity();

    BOARD_COMMIT     commit( tool );
    TEARDROP_MANAGER teardrops( m_board.get(), &toolMgr );
    teardrops.UpdateTeardrops( commit, nullptr, nullptr, true );
    commit.Push( wxS( "Add teardrops" ), SKIP_UNDO | SKIP_SET_DIRTY );

    const size_t count = m_board->Zones().size();
    BOOST_REQUIRE( count > 0 );

    update( { wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/NEW" ), wxS( "/OTHER" ) } );

    BOOST_CHECK_EQUAL( m_board->Zones().size(), count );

    for( const ZONE* teardrop : m_board->Zones() )
    {
        const bool atLastPart = teardrop->GetBoundingBox().GetCenter().x > mm( 12.5 );
        BOOST_CHECK_EQUAL( teardrop->GetNetname(), wxString( atLastPart ? wxS( "/OTHER" ) : wxS( "/NEW" ) ) );
    }

    BOOST_CHECK_EQUAL( m_lost, 0 );
}


BOOST_AUTO_TEST_SUITE_END()
