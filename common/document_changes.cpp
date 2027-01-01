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
 * with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include <document_changes.h>

#include <algorithm>
#include <charconv>
#include <unordered_map>
#include <utility>

#include <api/api_change_scope.h>
#include <eda_item.h>
#include <fmt/format.h>


void DOCUMENT_CHANGES::Clear()
{
    m_load = KIID();
    m_entries.clear();
    m_lastNumber = 0;
    m_lastDropped = 0;
    m_taken.reset();
}


void DOCUMENT_CHANGES::StepMade( const PICKED_ITEMS_LIST& aStep )
{
    settle();
    add( KIND::MADE, &aStep );
}


void DOCUMENT_CHANGES::StepUndone( const PICKED_ITEMS_LIST& aStep )
{
    m_taken.reset();
    add( KIND::UNDONE, &aStep );
}


void DOCUMENT_CHANGES::StepTaken( const PICKED_ITEMS_LIST* aStep, bool aToRedo )
{
    settle();

    if( !aStep )
        return;

    ENTRY entry;
    entry.kind = KIND::UNDONE;
    entry.step = aStep->GetId();
    entry.message = aStep->GetDescription();
    entry.byApi = API_CHANGE_SCOPE::IsActive();
    entry.client = API_CHANGE_SCOPE::GetClient();
    entry.madeByApi = aStep->IsMadeByApi();
    m_taken = TAKEN{ std::move( entry ), aStep->GetCount(), aToRedo };
}


void DOCUMENT_CHANGES::StepPutBack( const PICKED_ITEMS_LIST& aStep )
{
    const std::optional<TAKEN> taken = std::exchange( m_taken, std::nullopt );

    if( !taken || taken->entry.step != aStep.GetId() )
        return;

    if( taken->toRedo )
    {
        add( KIND::REDONE, &aStep );
        return;
    }

    // Some commands name their step only when they put it back
    for( ENTRY& entry : m_entries )
    {
        if( entry.step == aStep.GetId() )
            entry.message = aStep.GetDescription();
    }

    if( aStep.GetCount() > taken->count )
        add( KIND::EXTENDED, &aStep, taken->count );
}


void DOCUMENT_CHANGES::ChangedWithoutStep()
{
    settle();

    // Many in a row are one, but one that a client doesn't know yet
    if( !m_entries.empty() )
    {
        const ENTRY& last = m_entries.back();

        if( last.kind == KIND::NO_STEP && last.byApi == API_CHANGE_SCOPE::IsActive()
            && last.client == API_CHANGE_SCOPE::GetClient() && last.message == m_nameWithoutStep )
        {
            m_entries.pop_back();
        }
    }

    add( KIND::NO_STEP, nullptr ).message = m_nameWithoutStep;
}


void DOCUMENT_CHANGES::StepIsPersons( const KIID& aStep )
{
    for( ENTRY& entry : m_entries )
    {
        if( entry.step == aStep )
        {
            entry.byApi = false;
            entry.client.clear();
            entry.madeByApi = false;
        }
    }
}


std::string DOCUMENT_CHANGES::Now()
{
    settle();
    return fmt::format( "{}:{}", m_load.AsStdString(), m_lastNumber );
}


std::vector<const DOCUMENT_CHANGES::ENTRY*> DOCUMENT_CHANGES::Since( const std::string& aNow, bool& aComplete )
{
    settle();

    const std::string load = m_load.AsStdString() + ":";
    uint64_t          known = 0;

    aComplete = aNow.starts_with( load );

    if( aComplete )
    {
        const char* end = aNow.data() + aNow.size();
        const auto  parsed = std::from_chars( aNow.data() + load.size(), end, known );

        aComplete = parsed.ec == std::errc() && parsed.ptr == end && known >= m_lastDropped;
    }

    std::vector<const ENTRY*> entries;

    for( const ENTRY& entry : m_entries )
    {
        if( entry.number > known )
            entries.push_back( &entry );
    }

    return entries;
}


DOCUMENT_CHANGES::ENTRY& DOCUMENT_CHANGES::add( KIND aKind, const PICKED_ITEMS_LIST* aStep, unsigned aFirstItem )
{
    ENTRY entry;
    entry.number = ++m_lastNumber;
    entry.kind = aKind;
    entry.byApi = API_CHANGE_SCOPE::IsActive();
    entry.client = API_CHANGE_SCOPE::GetClient();

    if( aStep )
    {
        entry.step = aStep->GetId();
        entry.message = aStep->GetDescription();
        entry.madeByApi = aStep->IsMadeByApi();

        // One step can do several things to an item, such as add a zone and fill it: what counts is whether it was there before,
        // and whether it is there now
        struct NET_CHANGE
        {
            const EDA_ITEM* item;
            UNDO_REDO       change;
            bool            before;
            bool            after;
        };

        std::vector<NET_CHANGE>          nets;
        std::unordered_map<KIID, size_t> byId;

        for( unsigned ii = aFirstItem; ii < aStep->GetCount(); ++ii )
        {
            const EDA_ITEM* item = aStep->GetPickedItem( ii );
            const UNDO_REDO change = aStep->GetPickedItemStatus( ii );

            // The nets come with what is on them
            if( !item || change == UNDO_REDO::REPEAT_ITEM || item->Type() == PCB_NETINFO_T )
                continue;

            const auto [it, isNew] = byId.try_emplace( item->m_Uuid, nets.size() );

            if( isNew )
            {
                nets.push_back( { item, change, change != UNDO_REDO::NEWITEM, change != UNDO_REDO::DELETED } );
                continue;
            }

            NET_CHANGE& net = nets[it->second];

            if( change != UNDO_REDO::NEWITEM && change != UNDO_REDO::DELETED )
                continue;

            net.change = UNDO_REDO::CHANGED;

            if( change == UNDO_REDO::NEWITEM )
            {
                net.item = item;
                net.after = true;
            }
            else if( net.item == item )
            {
                net.after = false;
            }
            else
            {
                // The API replaces footprints: another one with the same ID comes, and the old one goes, in any order
                net.before = true;
            }
        }

        std::vector<std::pair<const EDA_ITEM*, UNDO_REDO>> items;

        for( const NET_CHANGE& net : nets )
        {
            if( net.before != net.after )
                items.emplace_back( net.item, net.after ? UNDO_REDO::NEWITEM : UNDO_REDO::DELETED );
            else if( net.after )
                items.emplace_back( net.item, net.change );
        }

        for( const auto& [item, change] : items )
        {
            ++( change == UNDO_REDO::NEWITEM   ? entry.added
                : change == UNDO_REDO::DELETED ? entry.removed
                                               : entry.changed );
        }

        std::ranges::stable_partition( items,
                                       []( const auto& aItem )
                                       {
                                           const KICAD_T type = aItem.first->Type();
                                           return type == PCB_FOOTPRINT_T || type == SCH_SYMBOL_T || type == SCH_SHEET_T;
                                       } );

        if( items.size() > MAX_ITEMS )
            items.resize( MAX_ITEMS );

        for( const auto& [item, change] : items )
        {
            wxString what;

            switch( change )
            {
            case UNDO_REDO::PAGESETTINGS:   what = wxT( "Page settings" );   break;
            case UNDO_REDO::DRILLORIGIN:    what = wxT( "Drill origin" );    break;
            case UNDO_REDO::GRIDORIGIN:     what = wxT( "Grid origin" );     break;
            case UNDO_REDO::VARIANTS:       what = wxT( "Design variants" ); break;
            case UNDO_REDO::EMBEDDED_FILES: what = wxT( "Embedded files" );  break;

            default:
                entry.items.push_back( { item->m_Uuid,
                                         change == UNDO_REDO::NEWITEM || change == UNDO_REDO::DELETED ? change
                                                                                                      : UNDO_REDO::CHANGED,
                                         item->GetFriendlyName(), item->GetItemDescription( m_units, true ) } );
                continue;
            }

            entry.items.push_back( { niluuid, UNDO_REDO::CHANGED, what, what } );
        }
    }

    if( m_entries.size() == MAX_ENTRIES )
    {
        m_lastDropped = m_entries.front().number;
        m_entries.pop_front();
    }

    return m_entries.emplace_back( std::move( entry ) );
}


void DOCUMENT_CHANGES::settle()
{
    const std::optional<TAKEN> taken = std::exchange( m_taken, std::nullopt );

    if( !taken || taken->toRedo )
        return;

    ENTRY& undone = add( KIND::UNDONE, nullptr );
    const uint64_t number = undone.number;

    undone = taken->entry;
    undone.number = number;
}
