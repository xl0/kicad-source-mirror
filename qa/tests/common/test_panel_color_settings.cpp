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
#include <qa_utils/wx_utils/unit_test_utils.h>

#include <dialogs/panel_color_settings.h>
#include <layer_ids.h>
#include <pgm_base.h>
#include <settings/color_settings.h>
#include <settings/settings_manager.h>
#include <widgets/color_swatch.h>

#include <wx/filename.h>
#include <wx/frame.h>


namespace
{
bool canRunDisplayTests( boost::unit_test::test_unit_id )
{
    return KI_TEST::CanDoDisplayTests();
}


class TEST_COLOR_PANEL : public PANEL_COLOR_SETTINGS
{
public:
    TEST_COLOR_PANEL( wxWindow* aParent, COLOR_SETTINGS* aTheme ) :
            PANEL_COLOR_SETTINGS( aParent )
    {
        m_colorNamespace = "board";
        m_validLayers = { F_Cu, LAYER_PCB_BACKGROUND };
        m_currentSettings = new COLOR_SETTINGS( *aTheme );
        createThemeList( aTheme->GetFilename() );
        updateSwatches();
    }

    ~TEST_COLOR_PANEL() { delete m_currentSettings; }

    COLOR4D GetShownColor( int aLayer ) { return m_swatches.at( aLayer )->GetSwatchColor(); }

private:
    void createSwatches() override
    {
        for( int layer : m_validLayers )
            createSwatch( layer, LayerName( layer ) );
    }
};
} // namespace


BOOST_AUTO_TEST_SUITE( PanelColorSettings, *boost::unit_test::precondition( canRunDisplayTests ) )


/**
 * Resetting a theme changed only the panel's own copy, so the old colors stayed in use.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/19428
 */
BOOST_AUTO_TEST_CASE( ResetIsAppliedToTheme )
{
    const wxString themeName = wxS( "qa_reset_theme" );
    const COLOR4D  custom( 0.0, 1.0, 0.0, 1.0 );

    SETTINGS_MANAGER& mgr = Pgm().GetSettingsManager();
    COLOR_SETTINGS*   theme = mgr.AddNewColorSettings( themeName );
    const COLOR4D     defaultColor = theme->GetDefaultColor( F_Cu );

    theme->SetName( themeName );
    theme->SetReadOnly( false );
    theme->SetColor( F_Cu, custom );
    mgr.SaveColorSettings( theme, "board" );

    BOOST_REQUIRE( defaultColor != custom );

    wxFrame*          frame = new wxFrame( nullptr, wxID_ANY, wxS( "Color settings test" ) );
    TEST_COLOR_PANEL* panel = new TEST_COLOR_PANEL( frame, theme );

    BOOST_CHECK( panel->GetShownColor( F_Cu ) == custom );

    panel->ResetPanel();
    BOOST_CHECK( panel->GetShownColor( F_Cu ) == defaultColor );
    BOOST_CHECK( mgr.GetColorSettings( themeName )->GetColor( F_Cu ) == defaultColor );

    // Coming back from another page reloads the panel from the theme
    panel->Show( false );
    panel->Show( true );
    BOOST_CHECK( panel->GetShownColor( F_Cu ) == defaultColor );

    // The theme file has it, too
    COLOR_SETTINGS saved( themeName );
    saved.LoadFromFile( SETTINGS_MANAGER::GetColorSettingsPath() );
    BOOST_CHECK( saved.GetColor( F_Cu ) == defaultColor );

    frame->Destroy();
    wxRemoveFile( wxFileName( SETTINGS_MANAGER::GetColorSettingsPath(), themeName, wxS( "json" ) ).GetFullPath() );
}


BOOST_AUTO_TEST_SUITE_END()
