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

#include <qa_utils/wx_utils/unit_test_utils.h>
#include <reporter.h>
#include <sim/sim_model.h>
#include <sim/sim_property.h>


namespace
{
/// Property in the state it has while its text is being edited.
class EDITED_SIM_PROPERTY : public SIM_STRING_PROPERTY
{
public:
    EDITED_SIM_PROPERTY( SIM_MODEL& aModel, int aParamIndex ) :
            SIM_STRING_PROPERTY( "param", "param", aModel, aParamIndex )
    {
        m_needsEval = true;
    }
};
} // namespace


BOOST_AUTO_TEST_SUITE( Issue22335SimExponent )


/**
 * A number typed with an exponent is not an expression: a simulation parameter keeps it as typed,
 * without rounding. Expressions are evaluated.
 *
 * Regression test for https://gitlab.com/kicad/code/kicad/-/issues/22335
 */
BOOST_AUTO_TEST_CASE( NumberKeptAsTyped )
{
    WX_STRING_REPORTER         reporter;
    std::vector<wxString>      pins = { "1", "2" };
    std::unique_ptr<SIM_MODEL> model = SIM_MODEL::Create( SIM_MODEL::TYPE::R, pins, reporter );
    EDITED_SIM_PROPERTY        property( *model, 0 );

    const std::vector<std::pair<wxString, wxString>> cases = {
        { "1e3", "1e3" },
        { "1.2345678e3", "1.2345678e3" },
        { "1.1e3", "1.1e3" },
        { "1.23456789012e5", "1.23456789012e5" },
        { "1.23456789012e-14", "1.23456789012e-14" },
        { "1e-18", "1e-18" },
        { "4.7k", "4.7k" },
        { "1k+500", "1.5k" },
        { "1e3+500", "1.5k" },
    };

    for( const auto& [text, expected] : cases )
    {
        BOOST_TEST_CONTEXT( text )
        {
            wxVariant variant;

            BOOST_CHECK( property.StringToValue( variant, text ) );
            BOOST_CHECK_EQUAL( variant.GetString(), expected );
            BOOST_CHECK_EQUAL( wxString( model->GetParam( 0 ).value ), expected );
        }
    }
}


BOOST_AUTO_TEST_SUITE_END()
