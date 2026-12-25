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

#include <boost/test/unit_test.hpp>

#include <document_changes.h>
#include <eda_item.h>

using KIND = DOCUMENT_CHANGES::KIND;

namespace
{
class NAMED_ITEM : public EDA_ITEM
{
public:
    NAMED_ITEM( const wxString& aName, KICAD_T aType = PCB_TRACE_T ) :
            EDA_ITEM( aType ),
            m_name( aName )
    {
    }

    wxString GetClass() const override { return wxT( "NAMED_ITEM" ); }

    wxString GetItemDescription( UNITS_PROVIDER* aUnitsProvider, bool aFull ) const override { return m_name; }

    wxString m_name;
};


/// What the frame does with its lists, on one step
struct STEP : public PICKED_ITEMS_LIST
{
    STEP( const wxString& aName )
    {
        SetId( KIID() );
        SetDescription( aName );
    }

    void Append( EDA_ITEM& aItem, UNDO_REDO aChange = UNDO_REDO::CHANGED )
    {
        PushItem( ITEM_PICKER( nullptr, &aItem, aChange ) );
    }
};
} // namespace


BOOST_AUTO_TEST_SUITE( DocumentChanges )


BOOST_AUTO_TEST_CASE( MadeUndoneRedone )
{
    DOCUMENT_CHANGES  changes( nullptr );
    bool              complete = false;
    const std::string start = changes.Now();

    BOOST_CHECK( changes.Since( start, complete ).empty() );
    BOOST_CHECK( complete );

    NAMED_ITEM track( wxT( "track" ) );
    NAMED_ITEM part( wxT( "part" ), PCB_FOOTPRINT_T );
    STEP       step( wxT( "Move" ) );
    step.Append( track, UNDO_REDO::NEWITEM );
    step.Append( part );

    changes.StepMade( step );
    const std::string made = changes.Now();

    // The text of that moment stays
    track.m_name = wxT( "another" );

    changes.StepTaken( &step, false );
    step.SetPickedItemStatus( UNDO_REDO::DELETED, 0 );
    changes.StepUndone( step );
    changes.StepTaken( &step, true );
    step.SetPickedItemStatus( UNDO_REDO::NEWITEM, 0 );
    changes.StepPutBack( step );

    std::vector<const DOCUMENT_CHANGES::ENTRY*> all = changes.Since( start, complete );

    BOOST_CHECK( complete );
    BOOST_REQUIRE_EQUAL( all.size(), 3 );
    BOOST_CHECK( all[0]->kind == KIND::MADE );
    BOOST_CHECK( all[1]->kind == KIND::UNDONE );
    BOOST_CHECK( all[2]->kind == KIND::REDONE );
    BOOST_CHECK_EQUAL( all[0]->added, 1 );
    BOOST_CHECK_EQUAL( all[0]->changed, 1 );
    BOOST_CHECK_EQUAL( all[1]->removed, 1 );
    BOOST_REQUIRE_EQUAL( all[0]->items.size(), 2 );
    BOOST_CHECK_EQUAL( all[0]->items[0].description, wxString( wxT( "part" ) ) );
    BOOST_CHECK_EQUAL( all[0]->items[1].description, wxString( wxT( "track" ) ) );
    BOOST_CHECK_EQUAL( changes.Since( made, complete ).size(), 2 );
}


// The schematic editor takes the last step off the list at each new one, to look at it, and the zone filler to append to it
BOOST_AUTO_TEST_CASE( PutBack )
{
    DOCUMENT_CHANGES changes( nullptr );
    bool             complete = false;
    NAMED_ITEM       wire( wxT( "wire" ) );
    NAMED_ITEM       zone( wxT( "zone" ) );
    STEP             step( wxEmptyString );
    step.Append( wire );

    const std::string start = changes.Now();
    changes.StepMade( step );
    changes.StepTaken( &step, false );
    changes.StepPutBack( step );
    BOOST_CHECK_EQUAL( changes.Since( start, complete ).size(), 1 );

    const std::string before = changes.Now();
    changes.StepTaken( &step, false );
    step.Append( zone );
    step.SetDescription( wxT( "Named late" ) );
    changes.StepPutBack( step );

    std::vector<const DOCUMENT_CHANGES::ENTRY*> appended = changes.Since( before, complete );
    BOOST_REQUIRE_EQUAL( appended.size(), 1 );
    BOOST_CHECK( appended[0]->kind == KIND::EXTENDED );
    BOOST_REQUIRE_EQUAL( appended[0]->items.size(), 1 );
    BOOST_CHECK_EQUAL( appended[0]->items[0].description, wxString( wxT( "zone" ) ) );
    BOOST_CHECK_EQUAL( changes.Since( start, complete )[0]->message, wxString( wxT( "Named late" ) ) );

    // Not put back at all
    changes.StepTaken( &step, false );

    std::vector<const DOCUMENT_CHANGES::ENTRY*> all = changes.Since( start, complete );
    BOOST_REQUIRE_EQUAL( all.size(), 3 );
    BOOST_CHECK( all[2]->kind == KIND::UNDONE );
    BOOST_CHECK_EQUAL( all[2]->message, wxString( wxT( "Named late" ) ) );
    BOOST_CHECK( complete );
}


// The API replaces a footprint by another one with its ID
BOOST_AUTO_TEST_CASE( Replaced )
{
    DOCUMENT_CHANGES  changes( nullptr );
    bool              complete = false;
    const std::string start = changes.Now();
    NAMED_ITEM        before( wxT( "before" ) );
    NAMED_ITEM        after( wxT( "after" ) );
    const_cast<KIID&>( after.m_Uuid ) = before.m_Uuid;

    for( bool newFirst : { false, true } )
    {
        STEP step( wxT( "Replace" ) );

        if( newFirst )
            step.Append( after, UNDO_REDO::NEWITEM );

        step.Append( before, UNDO_REDO::DELETED );

        if( !newFirst )
            step.Append( after, UNDO_REDO::NEWITEM );

        changes.StepMade( step );
    }

    for( const DOCUMENT_CHANGES::ENTRY* entry : changes.Since( start, complete ) )
    {
        BOOST_CHECK_EQUAL( entry->added + entry->removed, 0 );
        BOOST_CHECK_EQUAL( entry->changed, 1 );
        BOOST_REQUIRE_EQUAL( entry->items.size(), 1 );
        BOOST_CHECK( entry->items[0].change == UNDO_REDO::CHANGED );
        BOOST_CHECK_EQUAL( entry->items[0].description, wxString( wxT( "after" ) ) );
    }
}


// A step that does several things to an item tells what came of it, also when it was undone: then the last comes first
BOOST_AUTO_TEST_CASE( SeveralChangesOfAnItem )
{
    constexpr UNDO_REDO ADDED = UNDO_REDO::NEWITEM;
    constexpr UNDO_REDO CHANGED = UNDO_REDO::CHANGED;
    constexpr UNDO_REDO REMOVED = UNDO_REDO::DELETED;

    struct CASE
    {
        std::vector<UNDO_REDO>   step;
        std::optional<UNDO_REDO> told;
    };

    const std::vector<CASE> cases = {
        { { ADDED, CHANGED }, ADDED },
        { { CHANGED, REMOVED }, REMOVED },      // the first one undone, too
        { { ADDED, CHANGED, REMOVED }, std::nullopt },
        { { ADDED, REMOVED }, std::nullopt },
        { { REMOVED, ADDED }, CHANGED },
        { { REMOVED, ADDED, REMOVED }, REMOVED },
        { { CHANGED, CHANGED }, CHANGED },
    };

    for( const CASE& test : cases )
    {
        DOCUMENT_CHANGES  changes( nullptr );
        bool              complete = false;
        const std::string start = changes.Now();
        NAMED_ITEM        item( wxT( "item" ) );
        STEP              step( wxT( "Several" ) );

        for( UNDO_REDO change : test.step )
            step.Append( item, change );

        changes.StepMade( step );

        std::vector<const DOCUMENT_CHANGES::ENTRY*> told = changes.Since( start, complete );
        BOOST_REQUIRE_EQUAL( told.size(), 1 );
        BOOST_CHECK_EQUAL( told[0]->added, test.told == ADDED );
        BOOST_CHECK_EQUAL( told[0]->changed, test.told == CHANGED );
        BOOST_CHECK_EQUAL( told[0]->removed, test.told == REMOVED );
        BOOST_REQUIRE_EQUAL( told[0]->items.size(), test.told.has_value() );

        if( test.told )
            BOOST_CHECK( told[0]->items[0].change == *test.told );
    }
}


BOOST_AUTO_TEST_CASE( WithoutStep )
{
    DOCUMENT_CHANGES  changes( nullptr );
    bool              complete = false;
    const std::string start = changes.Now();

    changes.ChangedWithoutStep();
    changes.ChangedWithoutStep();
    BOOST_CHECK_EQUAL( changes.Since( start, complete ).size(), 1 );

    // One that asks again is told of the next one
    const std::string later = changes.Now();
    BOOST_CHECK( changes.Since( later, complete ).empty() );
    changes.ChangedWithoutStep();
    BOOST_CHECK_EQUAL( changes.Since( later, complete ).size(), 1 );
    BOOST_CHECK( complete );
}


BOOST_AUTO_TEST_CASE( Incomplete )
{
    DOCUMENT_CHANGES  changes( nullptr );
    bool              complete = false;
    const std::string start = changes.Now();
    NAMED_ITEM        item( wxT( "item" ) );
    std::string       second;

    for( size_t ii = 0; ii < DOCUMENT_CHANGES::MAX_ENTRIES; ++ii )
    {
        STEP step( wxT( "Edit" ) );
        step.Append( item );
        changes.StepMade( step );

        if( ii == 0 )
            second = changes.Now();
    }

    BOOST_CHECK_EQUAL( changes.Since( start, complete ).size(), DOCUMENT_CHANGES::MAX_ENTRIES );
    BOOST_CHECK( complete );

    changes.ChangedWithoutStep();
    BOOST_CHECK_EQUAL( changes.Since( start, complete ).size(), DOCUMENT_CHANGES::MAX_ENTRIES );
    BOOST_CHECK( !complete );
    BOOST_CHECK_EQUAL( changes.Since( second, complete ).size(), DOCUMENT_CHANGES::MAX_ENTRIES );
    BOOST_CHECK( complete );

    const std::string loaded = changes.Now();
    changes.Clear();
    BOOST_CHECK( changes.Since( loaded, complete ).empty() );
    BOOST_CHECK( !complete );
    changes.Since( "nonsense", complete );
    BOOST_CHECK( !complete );
    changes.Since( changes.Now() + "x", complete );
    BOOST_CHECK( !complete );
}


BOOST_AUTO_TEST_SUITE_END()
