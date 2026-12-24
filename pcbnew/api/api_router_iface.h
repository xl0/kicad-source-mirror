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

#ifndef KICAD_API_ROUTER_IFACE_H
#define KICAD_API_ROUTER_IFACE_H

#include <algorithm>
#include <memory>
#include <set>
#include <tuple>
#include <vector>

#include <api/api_router.h>
#include <board_commit.h>
#include <footprint.h>
#include <netinfo.h>
#include <pad.h>
#include <pcb_track.h>
#include <router/pns_arc.h>
#include <router/pns_kicad_iface.h>
#include <router/pns_segment.h>
#include <router/pns_via.h>
#include <zone.h>


/// The editor's interface to the board without its view and tool, and with the changes held back until they are wanted
class API_ROUTER_IFACE : public PNS_KICAD_IFACE
{
public:
    /// @param aStaged is the client's own commit, first, and those of others.
    API_ROUTER_IFACE( std::vector<const BOARD_COMMIT*> aStaged ) :
            m_staged( std::move( aStaged ) )
    {
    }

    /// Whether what the world has locked and the board has not gets a lock on the board
    void KeepLocks( bool aKeep ) { m_keepLocks = aKeep; }

    void EraseView() override {}
    bool IsAnyLayerVisible( const PNS_LAYER_RANGE& aLayer ) const override { return true; }
    bool IsItemVisible( const PNS::ITEM* aItem ) const override { return true; }
    void HideItem( PNS::ITEM* aItem ) override {}
    void DisplayItem( const PNS::ITEM* aItem, int aClearance, bool aEdit, int aFlags ) override {}
    void DisplayPathLine( const SHAPE_LINE_CHAIN& aLine, int aImportance ) override {}
    void DisplayRatline( const SHAPE_LINE_CHAIN& aRatline, PNS::NET_HANDLE aNet ) override {}
    void UpdateNet( PNS::NET_HANDLE aNet ) override {}
    EDA_UNITS GetUnits() const override { return EDA_UNITS::MM; }

    // The router may commit several times before Stage(): only what comes of it all in the end counts.

    void AddItem( PNS::ITEM* aItem ) override
    {
        // Holes come along as items of their own, but the board has them as part of their via or pad
        if( aItem->OfKind( PNS::ITEM::HOLE_T ) )
            return;

        m_added.push_back( { aItem, copyOf( *aItem ) } );

        // A piece of a track that was cut up has the track as its parent, which must be the parent of one item only
        if( !aItem->GetSourceItem() )
            aItem->SetSourceItem( aItem->Parent() );

        aItem->SetParent( nullptr );
    }

    void UpdateItem( PNS::ITEM* aItem ) override
    {
        if( aItem->OfKind( PNS::ITEM::HOLE_T ) )
            return;

        forgetUpdate( *aItem );
        m_updated.push_back( copyOf( *aItem ) );
    }

    void RemoveItem( PNS::ITEM* aItem ) override
    {
        if( aItem->OfKind( PNS::ITEM::HOLE_T )
            || std::erase_if( m_added, [&]( const ADDED& aAdded ) { return aAdded.original == aItem; } ) )
        {
            return;
        }

        forgetUpdate( *aItem );
        m_removed.push_back( copyOf( *aItem ) );
    }

    /// aCopy takes the place of an item of the router's world, which will be freed: its address may then be another's.
    void Replaced( const PNS::ITEM* aOriginal, const PNS::ITEM* aCopy )
    {
        for( ADDED& added : m_added )
        {
            if( added.original == aOriginal )
                added.original = aCopy;
        }
    }

    void Commit() override {}

    /// Drop what the router has committed, to start over with a fresh world.
    void Forget()
    {
        m_removed.clear();
        m_added.clear();
        m_updated.clear();
    }

    /// Put what the router has committed into aCommit.
    void Stage( BOARD_COMMIT& aCommit, API_ROUTER::RESULT& aResult )
    {
        struct LOAN
        {
            LOAN( std::unique_ptr<BOARD_COMMIT>& aHolder, BOARD_COMMIT& aLent ) :
                    m_holder( aHolder )
            {
                m_holder.reset( &aLent );
            }

            ~LOAN() { (void) m_holder.release(); }

            std::unique_ptr<BOARD_COMMIT>& m_holder;
        };

        LOAN                     loan( m_commit, aCommit );
        std::vector<BOARD_ITEM*> discarded;

        for( const std::unique_ptr<PNS::ITEM>& item : m_removed )
        {
            BOARD_ITEM* parent = item->Parent();

            if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                aResult.removed.push_back( parent->m_Uuid );

            // One that was added in this same commit is freed, once nothing asks for its group or mask any more
            if( !item->OfKind( PNS::ITEM::SOLID_T ) && ( aCommit.GetStatus( parent ) & CHT_TYPE ) == CHT_ADD )
            {
                if( EDA_GROUP* group = parent->GetParentGroup() )
                    m_itemGroups[parent] = group;

                m_removedItems.insert( parent );
                discarded.push_back( parent );
            }
            else
            {
                PNS_KICAD_IFACE::RemoveItem( item.get() );
            }
        }

        // The router's order is that of addresses in memory
        std::stable_sort( m_added.begin(), m_added.end(),
                          []( const ADDED& aLeft, const ADDED& aRight )
                          { return PlaceOf( *aLeft.item ) < PlaceOf( *aRight.item ); } );

        for( const auto& [original, item] : m_added )
        {
            PNS_KICAD_IFACE::AddItem( item.get() );

            if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                aResult.created.push_back( item->Parent() );
        }

        std::set<BOARD_ITEM*> moved;

        for( const std::unique_ptr<PNS::ITEM>& item : m_updated )
        {
            PNS_KICAD_IFACE::UpdateItem( item.get() );

            if( !item->OfKind( PNS::ITEM::SOLID_T ) )
                aResult.updated.push_back( item->Parent() );
        }

        for( const auto& [pad, offset] : m_fpOffsets )
            moved.insert( pad->GetParentFootprint() );

        aResult.updated.insert( aResult.updated.end(), moved.begin(), moved.end() );

        stageMovesAndGroups( nullptr );

        for( BOARD_ITEM* item : discarded )
            aCommit.RemoveOrDiscard( item );

        Forget();
    }

    /// To put items in an order that is the same each time
    static std::tuple<int, int, int, int, int, int, int> PlaceOf( const PNS::ITEM& aItem )
    {
        const VECTOR2I a = aItem.Anchor( 0 );
        const VECTOR2I b = aItem.Anchor( aItem.AnchorCount() - 1 );
        const auto*    net = static_cast<const NETINFO_ITEM*>( aItem.Net() );

        return { net ? net->GetNetCode() : 0, a.x, a.y, b.x, b.y, aItem.Layers().Start(), aItem.Kind() };
    }

    /// A track, arc or via of the board like an item of the router's, for the design rules to look at; null for others.
    std::unique_ptr<PCB_TRACK> StandInFor( const PNS::ITEM& aItem ) const
    {
        std::unique_ptr<PCB_TRACK> track;

        if( aItem.OfKind( PNS::ITEM::VIA_T ) )
        {
            const PNS::VIA&          source = static_cast<const PNS::VIA&>( aItem );
            std::unique_ptr<PCB_VIA> via = std::make_unique<PCB_VIA>( m_board );

            via->SetViaType( source.ViaType() );
            via->SetLayerPair( GetBoardLayerFromPNSLayer( aItem.Layers().Start() ),
                               GetBoardLayerFromPNSLayer( aItem.Layers().End() ) );
            via->SetWidth( PADSTACK::ALL_LAYERS, source.Diameter( 0 ) );
            via->SetDrill( source.Drill() );
            via->SetPosition( source.Pos() );
            track = std::move( via );
        }
        else if( aItem.OfKind( PNS::ITEM::ARC_T ) )
        {
            const SHAPE_ARC&         source = static_cast<const PNS::ARC&>( aItem ).CArc();
            std::unique_ptr<PCB_ARC> arc = std::make_unique<PCB_ARC>( m_board );

            arc->SetStart( source.GetP0() );
            arc->SetMid( source.GetArcMid() );
            arc->SetEnd( source.GetP1() );
            arc->SetWidth( source.GetWidth() );
            track = std::move( arc );
        }
        else if( aItem.OfKind( PNS::ITEM::SEGMENT_T ) )
        {
            const PNS::SEGMENT& source = static_cast<const PNS::SEGMENT&>( aItem );

            track = std::make_unique<PCB_TRACK>( m_board );
            track->SetStart( source.Seg().A );
            track->SetEnd( source.Seg().B );
            track->SetWidth( source.Width() );
        }
        else
        {
            return nullptr;
        }

        if( !aItem.OfKind( PNS::ITEM::VIA_T ) )
            track->SetLayer( GetBoardLayerFromPNSLayer( aItem.Layers().Start() ) );

        // The rules keep no results for it, as its address will be another's soon
        track->SetFlags( ROUTER_TRANSIENT );
        track->SetNet( static_cast<NETINFO_ITEM*>( aItem.Net() ) );
        return track;
    }

protected:
    void adjustSyncedItems( std::vector<BOARD_ITEM*>& aDrawings, std::vector<ZONE*>& aZones,
                            std::vector<FOOTPRINT*>& aFootprints, std::vector<PCB_TRACK*>& aTracks ) const override
    {
        std::set<EDA_ITEM*> removed;

        std::vector<std::pair<EDA_ITEM*, int>> staged;

        for( const BOARD_COMMIT* commit : m_staged )
        {
            for( const auto& [item, change] : commit->StagedItems() )
            {
                // What another client removes is there until the commit is pushed
                if( commit == m_staged.front() || ( change & CHT_TYPE ) != CHT_REMOVE )
                    staged.emplace_back( item, change );
            }
        }

        for( const auto& [item, change] : staged )
        {
            if( ( change & CHT_TYPE ) == CHT_REMOVE )
                removed.insert( item );

            if( change != CHT_ADD || !item->IsBOARD_ITEM() )
                continue;

            switch( item->Type() )
            {
            case PCB_ZONE_T:      aZones.push_back( static_cast<ZONE*>( item ) );          break;
            case PCB_FOOTPRINT_T: aFootprints.push_back( static_cast<FOOTPRINT*>( item ) ); break;
            case PCB_TRACE_T:
            case PCB_ARC_T:
            case PCB_VIA_T:       aTracks.push_back( static_cast<PCB_TRACK*>( item ) );    break;
            case PCB_GROUP_T:
            case PCB_GENERATOR_T: break;    // their members are staged themselves
            default:              aDrawings.push_back( static_cast<BOARD_ITEM*>( item ) ); break;
            }
        }

        auto isRemoved = [&]( EDA_ITEM* aItem ) { return removed.count( aItem ) > 0; };

        std::erase_if( aDrawings, isRemoved );
        std::erase_if( aZones, isRemoved );
        std::erase_if( aFootprints, isRemoved );
        std::erase_if( aTracks, isRemoved );
    }

private:
    struct ADDED
    {
        const PNS::ITEM*           original;    ///< in the router's world, or taken out of it for a while
        std::unique_ptr<PNS::ITEM> item;
    };

    void forgetUpdate( const PNS::ITEM& aItem )
    {
        // A pad may be several items
        if( !aItem.OfKind( PNS::ITEM::SOLID_T ) )
            std::erase_if( m_updated, [&]( const auto& aOther ) { return aOther->Parent() == aItem.Parent(); } );
    }

    std::unique_ptr<PNS::ITEM> copyOf( const PNS::ITEM& aItem ) const
    {
        std::unique_ptr<PNS::ITEM> copy( aItem.Clone() );

        // A lock of lockLooseContacts() is not for the board; one half of a track that was cut up loses its own
        const BOARD_ITEM* source = aItem.Parent() ? aItem.Parent() : aItem.GetSourceItem();

        if( source && source->IsLocked() )
            copy->Mark( copy->Marker() | PNS::MK_LOCKED );
        else if( !m_keepLocks )
            copy->Unmark( PNS::MK_LOCKED );

        return copy;
    }

    std::vector<const BOARD_COMMIT*> m_staged;
    bool                             m_keepLocks = false;

    // Copies, as the router frees its own
    std::vector<std::unique_ptr<PNS::ITEM>> m_removed;
    std::vector<ADDED>                      m_added;
    std::vector<std::unique_ptr<PNS::ITEM>> m_updated;
};

#endif
