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
#include <tool/tool_manager.h>
#include <pcbnew_utils/board_test_utils.h>

#include <board.h>
#include <board_commit.h>
#include <constraints/constraint_builder.h>
#include <constraints/pcb_constraint.h>
#include <footprint.h>
#include <pad.h>
#include <pcb_shape.h>


BOOST_AUTO_TEST_SUITE( ConstraintSolverCommit )


struct COMMIT_FIXTURE
{
    BOARD                board;
    TOOL_MANAGER         mgr;
    KI_TEST::DUMMY_TOOL* tool;

    COMMIT_FIXTURE() : tool( new KI_TEST::DUMMY_TOOL() )
    {
        mgr.SetEnvironment( &board, nullptr, nullptr, nullptr, nullptr );
        mgr.RegisterTool( tool );
    }
};


BOOST_FIXTURE_TEST_CASE( AddPushThenRemovePush, COMMIT_FIXTURE )
{
    PCB_CONSTRAINT* c = new PCB_CONSTRAINT( &board, PCB_CONSTRAINT_TYPE::PARALLEL );
    KIID            id = c->m_Uuid;

    BOARD_COMMIT addCommit( tool );
    addCommit.Add( c );
    addCommit.Push( wxT( "add constraint" ) );

    BOOST_CHECK_EQUAL( board.Constraints().size(), 1 );
    BOOST_CHECK( board.ResolveItem( id, true ) == c );

    // Removing must not trip the CHT_REMOVE wxASSERT(false) default for an unhandled type.
    BOARD_COMMIT removeCommit( tool );
    removeCommit.Remove( c );
    removeCommit.Push( wxT( "remove constraint" ) );

    BOOST_CHECK( board.Constraints().empty() );
    BOOST_CHECK( board.ResolveItem( id, true ) == nullptr );
}


BOOST_FIXTURE_TEST_CASE( AddRevertLeavesNothing, COMMIT_FIXTURE )
{
    PCB_CONSTRAINT* c = new PCB_CONSTRAINT( &board, PCB_CONSTRAINT_TYPE::HORIZONTAL );

    BOARD_COMMIT commit( tool );
    commit.Add( c );

    // Revert before Push undoes the staged add and frees the constraint.
    commit.Revert();

    BOOST_CHECK( board.Constraints().empty() );
}


BOOST_FIXTURE_TEST_CASE( ModifyRevertRestoresValue, COMMIT_FIXTURE )
{
    PCB_CONSTRAINT* c = new PCB_CONSTRAINT( &board, PCB_CONSTRAINT_TYPE::FIXED_LENGTH );
    c->SetValue( 1.0 );

    BOARD_COMMIT addCommit( tool );
    addCommit.Add( c );
    addCommit.Push( wxT( "add" ) );

    BOARD_COMMIT modifyCommit( tool );
    modifyCommit.Modify( c );
    c->SetValue( 2.0 );
    modifyCommit.Revert();

    BOOST_REQUIRE( c->HasValue() );
    BOOST_CHECK_CLOSE( *c->GetValue(), 1.0, 1e-9 );
}


// Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25627
//
// Deleting items left constraints behind that no longer had any member.  A constraint that keeps a
// member stays, see DeleteShapeLeavesConstraintInErrorState.
BOOST_FIXTURE_TEST_CASE( Issue25627_DeletionTakesOrphanedConstraints, COMMIT_FIXTURE )
{
    auto addShape = [&]()
    {
        PCB_SHAPE* shape = new PCB_SHAPE( &board, SHAPE_T::SEGMENT );
        board.Add( shape );
        return shape;
    };

    auto addConstraint = [&]( PCB_CONSTRAINT_TYPE aType, const std::vector<BOARD_ITEM*>& aMembers )
    {
        PCB_CONSTRAINT* constraint = new PCB_CONSTRAINT( &board, aType );

        for( BOARD_ITEM* member : aMembers )
            constraint->AddMember( member->m_Uuid );

        board.Add( constraint );
        return constraint;
    };

    auto isOnBoard = [&]( const KIID& aId )
    {
        return board.ResolveItem( aId, true ) != nullptr;
    };

    PCB_SHAPE* a = addShape();
    PCB_SHAPE* b = addShape();
    PCB_SHAPE* c = addShape();
    FOOTPRINT* footprint = new FOOTPRINT( &board );
    PAD*       pad = new PAD( footprint );

    footprint->Add( pad );
    board.Add( footprint );

    const KIID onA = addConstraint( PCB_CONSTRAINT_TYPE::HORIZONTAL, { a } )->m_Uuid;
    const KIID onAB = addConstraint( PCB_CONSTRAINT_TYPE::PARALLEL, { a, b } )->m_Uuid;
    const KIID onBC = addConstraint( PCB_CONSTRAINT_TYPE::PARALLEL, { b, c } )->m_Uuid;
    const KIID onC = addConstraint( PCB_CONSTRAINT_TYPE::HORIZONTAL, { c } )->m_Uuid;
    const KIID onPad = addConstraint( PCB_CONSTRAINT_TYPE::FIXED_POSITION, { pad } )->m_Uuid;

    auto deleteItem = [&]( BOARD_ITEM* aItem )
    {
        BOARD_COMMIT commit( tool );
        commit.Remove( aItem );
        RemoveOrphanedConstraints( &board, commit );
        commit.Push( wxT( "delete" ) );
    };

    deleteItem( a );

    BOOST_CHECK( !isOnBoard( onA ) );
    BOOST_CHECK( isOnBoard( onAB ) );
    BOOST_CHECK( isOnBoard( onBC ) );

    // The other member of onAB went in the deletion before
    deleteItem( b );

    BOOST_CHECK( !isOnBoard( onAB ) );
    BOOST_CHECK( isOnBoard( onBC ) );
    BOOST_CHECK( isOnBoard( onPad ) );

    // The pad goes with its footprint
    deleteItem( footprint );

    BOOST_CHECK( !isOnBoard( onPad ) );
    BOOST_CHECK( isOnBoard( onC ) );

    // The removal belongs to the commit of the deletion, so it is taken back with it
    BOARD_COMMIT commit( tool );
    commit.Remove( c );
    RemoveOrphanedConstraints( &board, commit );
    BOOST_CHECK_EQUAL( commit.StagedItems().size(), 3 );
    commit.Revert();

    BOOST_CHECK( isOnBoard( onBC ) );
    BOOST_CHECK( isOnBoard( onC ) );
}


BOOST_AUTO_TEST_SUITE_END()
