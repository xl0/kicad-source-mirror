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

#include <dialogs/dialog_kicad_diff.h>
#include <drawing_sheet/ds_painter.h>
#include <qa_utils/env_var_utils.h>
#include <qa_utils/wx_utils/unit_test_utils.h>
#include <view/view_item.h>
#include <widgets/widget_diff_canvas.h>

#include <wx/app.h>
#include <wx/treectrl.h>
#include <wx/utils.h>


namespace
{
class TEST_DIFF_DIALOG : public DIALOG_KICAD_DIFF
{
public:
    TEST_DIFF_DIALOG( const KICAD_DIFF::DOCUMENT_DIFF& aDiff ) :
            DIALOG_KICAD_DIFF( nullptr, wxS( "before" ), wxS( "after" ), aDiff )
    {
    }

    using DIALOG_KICAD_DIFF::m_treeChanges;
};


struct LIBRARY_ITEM : public KIGFX::VIEW_ITEM
{
    wxString GetClass() const override { return wxS( "LIBRARY_ITEM" ); }

    const BOX2I ViewBBox() const override { return BOX2I( { 0, 0 }, { 1000000, 1000000 } ); }

    std::vector<int> ViewGetLayers() const override { return { 0 }; }
};


/// Counts how often a library item is drawn, and is slow, so that no two paints fall into one refresh period.
class SLOW_PAINTER : public KIGFX::DS_PAINTER
{
public:
    SLOW_PAINTER( KIGFX::GAL* aGal, int& aCount ) :
            KIGFX::DS_PAINTER( aGal ),
            m_count( aCount )
    {
    }

    bool Draw( const KIGFX::VIEW_ITEM* aItem, int aLayer ) override
    {
        if( !dynamic_cast<const LIBRARY_ITEM*>( aItem ) )
            return KIGFX::DS_PAINTER::Draw( aItem, aLayer );

        m_count++;
        wxMilliSleep( 50 );
        return true;
    }

private:
    int& m_count;
};


void processEvents()
{
    for( int i = 0; i < 20; ++i )
    {
        wxTheApp->Yield();
        wxTheApp->ProcessIdle();
        wxMilliSleep( 10 );
    }
}
} // namespace


BOOST_AUTO_TEST_SUITE( DiffDialog, *boost::unit_test::precondition(
                                           []( boost::unit_test::test_unit_id )
                                           {
                                               return KI_TEST::CanDoDisplayTests();
                                           } ) )


/**
 * Choosing another item painted the canvas after each step of the change, up to six frames for one click.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/25553
 */
BOOST_AUTO_TEST_CASE( ChosenLibraryItemIsPaintedOnce )
{
    KI_TEST::SCOPED_PROCESS_ENV_VAR software( wxS( "KICAD_SOFTWARE_RENDERING" ), wxString( wxS( "1" ) ) );

    LIBRARY_ITEM              item;
    int                       paints = 0;
    KICAD_DIFF::DOCUMENT_DIFF diff;

    for( const wxString& name : { wxS( "A" ), wxS( "B" ) } )
    {
        KICAD_DIFF::ITEM_CHANGE change;
        change.id.push_back( KIID() );
        change.kind = KICAD_DIFF::CHANGE_KIND::MODIFIED;
        change.refdes = name;
        change.bbox = item.ViewBBox();
        diff.changes.push_back( change );
    }

    TEST_DIFF_DIALOG* dialog = new TEST_DIFF_DIALOG( diff );

    dialog->DrawChosenLibraryItem(
            [&]( WIDGET_DIFF_CANVAS& aCanvas, const wxString& )
            {
                aCanvas.SetContextPainter( std::make_unique<SLOW_PAINTER>( aCanvas.GetGAL(), paints ) );
                aCanvas.SetContextItems( { &item } );
                aCanvas.ZoomToFit();
            } );

    dialog->Show( true );
    processEvents();

    wxTreeItemIdValue cookie;
    wxTreeCtrl*       tree = dialog->m_treeChanges;
    wxTreeItemId      group = tree->GetFirstChild( tree->GetRootItem(), cookie );

    paints = 0;
    tree->SelectItem( tree->GetLastChild( group ) );
    processEvents();

    BOOST_CHECK_EQUAL( paints, 1 );

    dialog->Destroy();
    processEvents();
}


BOOST_AUTO_TEST_SUITE_END()
